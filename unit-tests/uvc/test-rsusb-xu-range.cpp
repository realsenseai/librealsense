// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include <unit-tests/catch.h>

#if defined( RS2_USE_WINUSB_UVC_BACKEND ) || defined( RS2_USE_LIBUVC_BACKEND ) || defined( RS2_USE_ANDROID_BACKEND )
#include <src/uvc/uvc-device.h>

using namespace librealsense::platform;

namespace
{
class range_messenger : public usb_messenger
{
public:
    explicit range_messenger( uint16_t control_size ) : _control_size( control_size ) {}

    std::vector< uint32_t > requested;
    bool short_max_reply = false;

    usb_status control_transfer( int, int request, int, int, uint8_t * buffer, uint32_t length, uint32_t & transferred, uint32_t ) override
    {
        requested.push_back( length );
        if( request == UVC_GET_LEN )
        {
            const uint8_t response[] = { static_cast< uint8_t >( _control_size ),
                                         static_cast< uint8_t >( _control_size >> 8 ) };
            transferred = std::min( length, 2U );
            std::copy_n( response, transferred, buffer );
        }
        else
        {
            transferred = std::min( length, static_cast< uint32_t >( _control_size ) );
            if( short_max_reply && request == UVC_GET_MAX )
                --transferred;
            std::fill( buffer, buffer + transferred, static_cast< uint8_t >( request ) );
        }
        return RS2_USB_STATUS_SUCCESS;
    }
    usb_status bulk_transfer( const rs_usb_endpoint &, uint8_t *, uint32_t, uint32_t &, uint32_t ) override { return RS2_USB_STATUS_OTHER; }
    usb_status reset_endpoint( const rs_usb_endpoint &, uint32_t ) override { return RS2_USB_STATUS_SUCCESS; }
    usb_status submit_request( const rs_usb_request & ) override { return RS2_USB_STATUS_OTHER; }
    usb_status cancel_request( const rs_usb_request & ) override { return RS2_USB_STATUS_SUCCESS; }
    rs_usb_request create_request( rs_usb_endpoint ) override { return nullptr; }

private:
    uint16_t _control_size;
};

class range_usb_device : public usb_device_mock
{
public:
    explicit range_usb_device( std::shared_ptr< range_messenger > m ) : _messenger( std::move( m ) ) {}
    const rs_usb_messenger open( uint8_t ) override { return _messenger; }

private:
    std::shared_ptr< range_messenger > _messenger;
};

control_range query_range( std::shared_ptr< range_messenger > messenger, int len )
{
    librealsense::platform::rs_uvc_device dev( std::make_shared< range_usb_device >( messenger ), uvc_device_info() );
    dev.set_power_state( D0 );
    return dev.get_xu_range( extension_unit(), 1, len );
}
}  // namespace

TEST_CASE( "RSUSB composite XU range requests the full device-reported width", "[rsusb]" )
{
    auto messenger = std::make_shared< range_messenger >( 38 );
    auto range = query_range( messenger, 38 );

    CHECK( messenger->requested == std::vector< uint32_t >{ 2, 38, 38, 38, 38 } );
    for( auto * bound : { &range.min, &range.max, &range.step, &range.def } )
        CHECK( bound->size() == 38 );
    CHECK( range.min[0] == UVC_GET_MIN );
    CHECK( range.max[0] == UVC_GET_MAX );
    CHECK( range.step[0] == UVC_GET_RES );
    CHECK( range.def[0] == UVC_GET_DEF );
}

TEST_CASE( "RSUSB scalar XU range reads the reported width and keeps four-byte bounds", "[rsusb]" )
{
    for( uint32_t size : { 1, 2, 4 } )
    {
        auto messenger = std::make_shared< range_messenger >( size );
        auto range = query_range( messenger, 4 );

        CHECK( messenger->requested == std::vector< uint32_t >{ 2, size, size, size, size } );
        REQUIRE( range.min.size() == 4 );
        CHECK( range.min[size - 1] == UVC_GET_MIN );
        if( size < 4 )
            CHECK( range.min[size] == 0 );
    }
}

TEST_CASE( "RSUSB XU range rejects invalid lengths and short bounds", "[rsusb]" )
{
    for( uint16_t size : { 0, 256 } )
    {
        auto messenger = std::make_shared< range_messenger >( size );
        CHECK_THROWS_AS( query_range( messenger, 38 ), std::runtime_error );
        CHECK( messenger->requested == std::vector< uint32_t >{ 2 } );
    }

    auto messenger = std::make_shared< range_messenger >( 38 );
    messenger->short_max_reply = true;
    CHECK_THROWS_AS( query_range( messenger, 38 ), std::runtime_error );
    CHECK( messenger->requested == std::vector< uint32_t >{ 2, 38 } );
}

#else

TEST_CASE( "XU range transport tests require the RSUSB backend" )
{
    SUCCEED();
}

#endif
