// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <src/platform/hid-raw-device.h>
#include "mf-backend.h"
#include <src/librealsense-exception.h>
#include "win/win-helpers.h"
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>
#include <rsutils/string/windows.h>

#include <SetupAPI.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <mutex>
#include <thread>

#pragma comment( lib, "hid.lib" )


namespace librealsense {
namespace platform {


namespace {


// Reports the driver buffers while the reader is late: 2.5 s of the 200 Hz pose (the default of 32 is 160 ms)
constexpr ULONG INPUT_BUFFER_COUNT = 512;

// A HID collection device (HID\...&ColNN) is at most this many levels under the USB device of the camera
constexpr int MAX_PARENT_LEVELS = 3;


struct handle_closer
{
    void operator()( HANDLE h ) const
    {
        if( h && h != INVALID_HANDLE_VALUE )
            ::CloseHandle( h );
    }
};
using unique_handle = std::unique_ptr< void, handle_closer >;


struct hid_caps
{
    USHORT usage_page = 0;
    USHORT usage = 0;
    USHORT input_size = 0;    // with the report ID byte
    USHORT feature_size = 0;  // with the report ID byte
};


bool get_caps( HANDLE h, hid_caps & caps )
{
    PHIDP_PREPARSED_DATA data = nullptr;
    if( ! ::HidD_GetPreparsedData( h, &data ) )
        return false;
    HIDP_CAPS c = {};
    bool const ok = ::HidP_GetCaps( data, &c ) == HIDP_STATUS_SUCCESS;
    ::HidD_FreePreparsedData( data );
    caps = { c.UsagePage, c.Usage, c.InputReportByteLength, c.FeatureReportByteLength };
    return ok;
}


// Each top-level HID collection is a device of its own (HID\...&ColNN), under the USB interface, under the device
bool is_under( cm_node node, DEVINST ancestor )
{
    for( int i = 0; i < MAX_PARENT_LEVELS && node.valid(); ++i )
    {
        node = node.get_parent();
        if( node.get() == ancestor )
            return true;
    }
    return false;
}


class hid_raw_win : public hid_raw_device
{
public:
    hid_raw_win( std::wstring const & path, hid_caps const & caps )
        : _path( path )
        , _name( rsutils::string::windows::win_to_utf( path ) )
        , _caps( caps )
    {
    }

    ~hid_raw_win() override
    {
        try
        {
            close();
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "HID raw device close failed: " << e.what() );
        }
    }

    void open() override
    {
        std::lock_guard< std::mutex > lock( _mutex );
        if( _handle )
            return;
        HANDLE h = ::CreateFileW( _path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr );
        if( h == INVALID_HANDLE_VALUE )
            throw windows_backend_exception( rsutils::string::from() << "failed to open " << get_path() );
        _handle.reset( h );
        if( ! ::HidD_SetNumInputBuffers( h, INPUT_BUFFER_COUNT ) )
            LOG_DEBUG( get_path() << ": HidD_SetNumInputBuffers failed" );
        ::HidD_FlushQueue( h );
    }

    void close() override
    {
        stop_reading();
        std::lock_guard< std::mutex > lock( _mutex );
        _handle.reset();
    }

    bool is_open() const override { return _handle != nullptr; }

    bool set_feature_report( const std::vector< uint8_t > & report ) override
    {
        check_open();
        // HidD_SetFeature needs the exact length of the collection's feature report
        std::vector< uint8_t > buf( report );
        buf.resize( std::max< size_t >( _caps.feature_size, buf.size() ), 0 );
        if( ::HidD_SetFeature( _handle.get(), buf.data(), ULONG( buf.size() ) ) )
            return true;
        auto const error = ::GetLastError();
        if( error == ERROR_GEN_FAILURE )  // stall
            return false;
        throw windows_backend_exception( rsutils::string::from()
                                         << get_path() << ": HidD_SetFeature failed, error " << error );
    }

    std::vector< uint8_t > get_feature_report( uint8_t report_id, size_t size ) override
    {
        check_open();
        if( size == 0 )
            throw invalid_value_exception( "get_feature_report: the size must include the report ID byte" );
        std::vector< uint8_t > buf( std::max< size_t >( _caps.feature_size, size ), 0 );
        buf[0] = report_id;
        if( ! ::HidD_GetFeature( _handle.get(), buf.data(), ULONG( buf.size() ) ) )
            throw windows_backend_exception( rsutils::string::from()
                                             << get_path() << ": HidD_GetFeature failed, error " << ::GetLastError() );
        buf.resize( size );
        return buf;
    }

    void start_reading( report_callback callback ) override
    {
        check_open();
        stop_reading();
        _stop_event.reset( new manual_reset_event() );
        if( ! _stop_event->get_handle() )
            throw windows_backend_exception( "CreateEvent failed" );
        _reader = std::thread( [this, callback]() { read_loop( callback ); } );
    }

    void stop_reading() override
    {
        if( ! _reader.joinable() )
            return;
        _stop_event->set();
        _reader.join();
        _stop_event.reset();
    }

    std::string get_path() const override { return _name; }

private:
    void check_open() const
    {
        if( ! _handle )
            throw wrong_api_call_sequence_exception( get_path() + " is not open" );
    }

    void read_loop( report_callback const & callback )
    {
        manual_reset_event read_event;
        if( ! read_event.get_handle() )
        {
            LOG_ERROR( get_path() << ": CreateEvent failed" );
            return;
        }
        std::vector< uint8_t > buf( _caps.input_size );
        HANDLE const events[2] = { read_event.get_handle(), _stop_event->get_handle() };
        while( true )
        {
            OVERLAPPED ov = {};
            ov.hEvent = read_event.get_handle();
            DWORD n = 0;
            if( ! ::ReadFile( _handle.get(), buf.data(), DWORD( buf.size() ), nullptr, &ov )
                && ::GetLastError() != ERROR_IO_PENDING )
            {
                LOG_WARNING( get_path() << ": ReadFile failed, error " << ::GetLastError() );
                return;
            }
            if( ::WaitForMultipleObjects( 2, events, FALSE, INFINITE ) != WAIT_OBJECT_0 )
            {
                // Stop: the read must end before its buffer and OVERLAPPED go away
                ::CancelIoEx( _handle.get(), &ov );
                ::GetOverlappedResult( _handle.get(), &ov, &n, TRUE );
                return;
            }
            if( ! ::GetOverlappedResult( _handle.get(), &ov, &n, FALSE ) )
            {
                LOG_WARNING( get_path() << ": read failed, error " << ::GetLastError() );
                return;
            }
            if( n == 0 )
                continue;
            try
            {
                callback( buf.data(), size_t( n ) );
            }
            catch( std::exception const & e )
            {
                LOG_ERROR( get_path() << ": report callback failed: " << e.what() );
            }
        }
    }

    std::wstring const _path;
    std::string const _name;
    hid_caps const _caps;
    std::mutex _mutex;
    unique_handle _handle;
    std::unique_ptr< manual_reset_event > _stop_event;
    std::thread _reader;
};


}  // namespace


std::shared_ptr< hid_raw_device >
wmf_backend::create_hid_raw_device( const uvc_device_info & uvc, uint16_t usage_page, uint16_t usage ) const
{
    // The UVC interface (USB\VID_x&PID_y&MI_nn) is under the USB device of the camera
    std::wstring const uvc_path( uvc.device_path.begin(), uvc.device_path.end() );
    cm_node const usb_device = cm_node::from_device_path( uvc_path.c_str() ).get_parent();
    if( ! usb_device.valid() )
        return nullptr;

    GUID hid_guid;
    ::HidD_GetHidGuid( &hid_guid );
    HDEVINFO const set = ::SetupDiGetClassDevsW( &hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE );
    if( set == INVALID_HANDLE_VALUE )
        return nullptr;
    std::shared_ptr< void > set_guard( set, ::SetupDiDestroyDeviceInfoList );

    SP_DEVICE_INTERFACE_DATA iface = {};
    iface.cbSize = sizeof( iface );
    for( DWORD i = 0; ::SetupDiEnumDeviceInterfaces( set, nullptr, &hid_guid, i, &iface ); ++i )
    {
        DWORD size = 0;
        ::SetupDiGetDeviceInterfaceDetailW( set, &iface, nullptr, 0, &size, nullptr );
        if( size < sizeof( SP_DEVICE_INTERFACE_DETAIL_DATA_W ) )
            continue;
        std::vector< uint8_t > detail_buf( size );
        auto detail = reinterpret_cast< SP_DEVICE_INTERFACE_DETAIL_DATA_W * >( detail_buf.data() );
        detail->cbSize = sizeof( SP_DEVICE_INTERFACE_DETAIL_DATA_W );
        if( ! ::SetupDiGetDeviceInterfaceDetailW( set, &iface, detail, size, nullptr, nullptr ) )
            continue;
        std::wstring const path = detail->DevicePath;
        if( ! is_under( cm_node::from_device_path( path.c_str() ), usb_device.get() ) )
            continue;

        // Each top-level collection is a HID device of its own. No access rights are needed to read the
        // capabilities, so this works while another process has it open
        unique_handle h( ::CreateFileW( path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                                        nullptr ) );
        hid_caps caps;
        if( h.get() == INVALID_HANDLE_VALUE || ! get_caps( h.get(), caps ) || caps.usage_page != usage_page
            || caps.usage != usage )
            continue;
        LOG_DEBUG( "HID usage page 0x" << std::hex << usage_page << " usage 0x" << usage << std::dec << " found on "
                                       << rsutils::string::windows::win_to_utf( path ) );
        return std::make_shared< hid_raw_win >( path, caps );
    }
    return nullptr;
}


}  // namespace platform
}  // namespace librealsense
