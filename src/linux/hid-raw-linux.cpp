// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <src/platform/hid-raw-device.h>
#include "backend-v4l2.h"
#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <linux/hidraw.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>


namespace librealsense {
namespace platform {


namespace {


// Larger than any input report of the device
constexpr size_t REPORT_BUFFER_SIZE = 1024;


std::string real_path( std::string const & path )
{
    char buf[PATH_MAX];
    return ::realpath( path.c_str(), buf ) ? std::string( buf ) : std::string();
}


// Report descriptor items (HID 1.11, 6.2.2): a prefix byte of tag, type and size code, then the data
constexpr uint8_t LONG_ITEM_PREFIX = 0xFE;   // followed by the data size, the long tag and the data
constexpr uint8_t ITEM_SIZE_MASK = 0x03;     // size code 3 means 4 data bytes
constexpr uint8_t ITEM_TAG_AND_TYPE_MASK = 0xFC;
constexpr uint8_t USAGE_PAGE_ITEM = 0x04;    // global item, tag 0


// Walks the report descriptor items looking for a Usage Page item equal to `page`
bool descriptor_has_usage_page( std::vector< uint8_t > const & desc, uint16_t page )
{
    for( size_t i = 0; i < desc.size(); )
    {
        uint8_t const prefix = desc[i];
        if( prefix == LONG_ITEM_PREFIX )
        {
            if( i + 1 >= desc.size() )
                break;
            i += 3 + desc[i + 1];
            continue;
        }
        size_t const size_code = prefix & ITEM_SIZE_MASK;
        size_t const size = size_code == 3 ? 4 : size_code;
        if( i + 1 + size > desc.size() )
            break;
        if( ( prefix & ITEM_TAG_AND_TYPE_MASK ) == USAGE_PAGE_ITEM && size >= 2 )
        {
            uint16_t const value = uint16_t( desc[i + 1] | desc[i + 2] << 8 );
            if( value == page )
                return true;
        }
        i += 1 + size;
    }
    return false;
}


// Closes the file descriptor it holds
class unique_fd
{
public:
    unique_fd() = default;
    unique_fd( unique_fd const & ) = delete;
    unique_fd & operator=( unique_fd const & ) = delete;
    ~unique_fd() { reset(); }

    void reset( int fd = -1 )
    {
        if( _fd >= 0 )
            ::close( _fd );
        _fd = fd;
    }
    int get() const { return _fd; }
    int release()
    {
        int const fd = _fd;
        _fd = -1;
        return fd;
    }

private:
    int _fd = -1;
};


class hid_raw_linux : public hid_raw_device
{
public:
    explicit hid_raw_linux( std::string const & node )
        : _node( node )
    {
    }

    ~hid_raw_linux() override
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
        if( is_open() )
            return;
        unique_fd fd;
        fd.reset( ::open( _node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC ) );
        if( fd.get() < 0 )
            throw linux_backend_exception( rsutils::string::from()
                                           << "failed to open " << _node << " (check the udev rules)" );
        uint8_t buf[REPORT_BUFFER_SIZE];
        int drained = 0;
        while( ::read( fd.get(), buf, sizeof( buf ) ) > 0 )
            ++drained;
        if( drained )
            LOG_DEBUG( _node << ": dropped " << drained << " queued input reports" );
        std::lock_guard< std::mutex > lock( _mutex );
        if( _fd.get() < 0 )
            _fd.reset( fd.release() );
    }

    void close() override
    {
        stop_reading();
        std::lock_guard< std::mutex > lock( _mutex );
        _fd.reset();
    }

    bool is_open() const override { return _fd.get() >= 0; }

    bool set_feature_report( const std::vector< uint8_t > & report ) override
    {
        check_open();
        std::vector< uint8_t > buf( report );
        if( ::ioctl( _fd.get(), HIDIOCSFEATURE( buf.size() ), buf.data() ) >= 0 )
            return true;
        if( errno == EPIPE )  // stall
            return false;
        throw linux_backend_exception( rsutils::string::from() << _node << ": HIDIOCSFEATURE failed" );
    }

    std::vector< uint8_t > get_feature_report( uint8_t report_id, size_t size ) override
    {
        check_open();
        if( size == 0 )
            throw invalid_value_exception( "get_feature_report: the size must include the report ID byte" );
        std::vector< uint8_t > buf( size, 0 );
        buf[0] = report_id;
        int const n = ::ioctl( _fd.get(), HIDIOCGFEATURE( buf.size() ), buf.data() );
        if( n < 0 )
            throw linux_backend_exception( rsutils::string::from() << _node << ": HIDIOCGFEATURE failed" );
        buf.resize( size_t( n ) );
        return buf;
    }

    void start_reading( report_callback callback ) override
    {
        check_open();
        stop_reading();
        _stop_fd.reset( ::eventfd( 0, EFD_CLOEXEC ) );
        if( _stop_fd.get() < 0 )
            throw linux_backend_exception( "eventfd failed" );
        _reader = std::thread( [this, callback]() { read_loop( callback ); } );
    }

    void stop_reading() override
    {
        if( ! _reader.joinable() )
            return;
        uint64_t const one = 1;
        if( ::write( _stop_fd.get(), &one, sizeof( one ) ) < 0 )
            LOG_WARNING( _node << ": failed to signal the reader to stop" );
        _reader.join();
        _stop_fd.reset();
    }

    std::string get_path() const override { return _node; }

private:
    void check_open() const
    {
        if( _fd.get() < 0 )
            throw wrong_api_call_sequence_exception( _node + " is not open" );
    }

    void read_loop( report_callback const & callback )
    {
        std::vector< uint8_t > buf( REPORT_BUFFER_SIZE );
        pollfd fds[2] = { { _fd.get(), POLLIN, 0 }, { _stop_fd.get(), POLLIN, 0 } };
        while( true )
        {
            if( ::poll( fds, 2, -1 ) < 0 )
            {
                if( errno == EINTR )
                    continue;
                LOG_ERROR( _node << ": poll failed, errno " << errno );
                return;
            }
            if( fds[1].revents )
                return;
            if( fds[0].revents & ( POLLERR | POLLHUP | POLLNVAL ) )
            {
                LOG_WARNING( _node << ": device gone" );
                return;
            }
            auto const n = ::read( _fd.get(), buf.data(), buf.size() );
            if( n > 0 )
            {
                try
                {
                    callback( buf.data(), size_t( n ) );
                }
                catch( std::exception const & e )
                {
                    LOG_ERROR( _node << ": report callback failed: " << e.what() );
                }
            }
            else if( n < 0 && errno != EAGAIN && errno != EINTR )
            {
                LOG_WARNING( _node << ": read failed, errno " << errno );
                return;
            }
        }
    }

    std::string const _node;
    std::mutex _mutex;
    unique_fd _fd;
    unique_fd _stop_fd;
    std::thread _reader;
};


}  // namespace


std::shared_ptr< hid_raw_device >
v4l_backend::create_hid_raw_device( const uvc_device_info & uvc, uint16_t usage_page, uint16_t /*usage*/ ) const
{
    // One hidraw node holds all the top-level collections of a HID interface, so the usage page alone finds it
    // From /sys/devices/.../M-N/M-N:1.0/video4linux/videoX up to the USB device /sys/devices/.../M-N
    std::string const usb_dir = real_path( uvc.device_path + "/../../.." );
    if( usb_dir.empty() )
        return nullptr;

    std::unique_ptr< DIR, int ( * )( DIR * ) > dir( ::opendir( "/sys/class/hidraw" ), ::closedir );
    if( ! dir )
        return nullptr;
    while( auto entry = ::readdir( dir.get() ) )
    {
        std::string const name = entry->d_name;
        if( name.compare( 0, 6, "hidraw" ) != 0 )
            continue;
        std::string const hid_dir = real_path( "/sys/class/hidraw/" + name + "/device" );
        if( hid_dir.compare( 0, usb_dir.size() + 1, usb_dir + "/" ) != 0 )
            continue;
        std::ifstream f( hid_dir + "/report_descriptor", std::ios::binary );
        std::vector< uint8_t > const desc( ( std::istreambuf_iterator< char >( f ) ), std::istreambuf_iterator< char >() );
        if( descriptor_has_usage_page( desc, usage_page ) )
        {
            LOG_DEBUG( "HID usage page 0x" << std::hex << usage_page << std::dec << " found on /dev/" << name );
            return std::make_shared< hid_raw_linux >( "/dev/" + name );
        }
    }
    return nullptr;
}


}  // namespace platform
}  // namespace librealsense
