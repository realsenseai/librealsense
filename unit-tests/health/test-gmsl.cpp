// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/health/health-report.cpp
//#cmake:add-file ../../src/health/health-reader.cpp
//#cmake:add-file ../../src/health/health-monitor.cpp
//#cmake:add-file ../../src/health/shared-imu-device.cpp
//#cmake:add-file ../../src/health/gmsl-health-transport.cpp

#include "../catch.h"
#include "health-test-reports.h"
#include <src/health/gmsl-health-transport.h>
#include <src/health/health-monitor.h>
#include <src/core/notification.h>
#include <src/librealsense-exception.h>

#include <map>

using namespace librealsense;
using namespace librealsense::health;
using platform::stream_profile;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;

stream_profile imu_profile( uint32_t width, uint32_t fps )
{
    return { width, 1, fps, 0x47524559, 0 };
}


// The IMU node. Not a thread of its own: the test is the one that sends.
class fake_node : public platform::uvc_device
{
public:
    std::vector< stream_profile > profiles{ imu_profile( 38, 100 ), imu_profile( 256, 200 ), imu_profile( 256, 100 ) };
    std::map< uint8_t, int32_t > controls;
    int refused_control = -1;
    int refused_fps = 0;
    bool fail_commit = false;

    platform::power_state power = platform::D3;
    bool is_streaming = false;
    stream_profile profile{};
    int commits = 0;
    int continuations = 0;

    // Returns whether the node could send
    bool send( const uint8_t * data, size_t size )
    {
        if( ! is_streaming || ! _is_started )
            return false;
        platform::frame_object frame{ size, 0, data, nullptr, 0 };
        _callback( profile, frame, [this] { ++continuations; } );
        return true;
    }
    bool send( report_builder const & builder )
    {
        auto const raw = builder.build();
        return send( raw.data(), raw.size() );
    }
    bool send_imu()
    {
        std::vector< uint8_t > const data( 256, 1 );
        return send( data.data(), data.size() );
    }

    void probe_and_commit( stream_profile p, platform::frame_callback callback, int ) override
    {
        CHECK( power == platform::D0 );
        CHECK_FALSE( is_streaming );
        if( fail_commit || p.fps == uint32_t( refused_fps ) )
            throw std::runtime_error( "commit failed" );
        ++commits;
        profile = p;
        _callback = callback;
    }
    void stream_on( std::function< void( const notification & ) > error_handler ) override
    {
        is_streaming = true;
        on_error = error_handler;
    }
    void start_callbacks() override { _is_started = true; }
    void stop_callbacks() override { _is_started = false; }
    void close( stream_profile ) override { is_streaming = _is_started = false; }

    void set_power_state( platform::power_state state ) override { power = state; }
    platform::power_state get_power_state() const override { return power; }
    void init_xu( platform::extension_unit const & ) override {}
    bool set_xu( platform::extension_unit const & xu, uint8_t control, const uint8_t * data, int size ) override
    {
        CHECK( xu.unit == GMSL_HEALTH_XU.unit );
        CHECK( power == platform::D0 );
        if( control == refused_control )
            return false;
        int32_t value = 0;
        std::memcpy( &value, data, size );
        controls[control] = value;
        return true;
    }
    bool get_xu( platform::extension_unit const &, uint8_t control, uint8_t * data, int size ) const override
    {
        auto const it = controls.find( control );
        int32_t const value = it == controls.end() ? 0 : it->second;
        std::memcpy( data, &value, size );
        return true;
    }
    platform::control_range get_xu_range( platform::extension_unit const &, uint8_t, int ) const override
    {
        if( refused_control == 0 )
            throw not_implemented_exception( "no such control" );
        return { 0, 1, 1, 0 };
    }
    bool get_pu( rs2_option, int32_t & ) const override { return false; }
    bool set_pu( rs2_option, int32_t ) override { return false; }
    platform::control_range get_pu_range( rs2_option ) const override { return {}; }
    std::vector< stream_profile > get_profiles() const override { return profiles; }
    void lock() const override {}
    void unlock() const override {}
    std::string get_device_location() const override { return ""; }
    platform::usb_spec get_usb_specification() const override { return platform::usb_undefined; }
    bool is_platform_jetson() const override { return true; }

    std::function< void( const notification & ) > on_error;

private:
    platform::frame_callback _callback;
    bool _is_started = false;
};


struct fixture
{
    std::shared_ptr< fake_node > node = std::make_shared< fake_node >();
    std::shared_ptr< shared_imu_device > imu
        = std::make_shared< shared_imu_device >( std::vector< std::shared_ptr< platform::uvc_device > >{ node } );
    bool is_paused = false;
    gmsl_health_transport transport{ imu, [this] { return is_paused; } };
    int reports = 0, link_restarts = 0, imu_frames = 0, errors = 0;

    void open_health()
    {
        transport.open( { [this]( const uint8_t *, size_t ) { ++reports; }, [this] { ++link_restarts; } } );
    }
    // As uvc_sensor does it
    void open_sensor( stream_profile const & profile )
    {
        imu->set_power_state( platform::D0 );
        imu->probe_and_commit(
            profile,
            [this]( stream_profile, platform::frame_object, std::function< void() > continuation )
            {
                ++imu_frames;
                continuation();
            },
            4 );
        imu->stream_on( [this]( const notification & ) { ++errors; } );
        imu->start_callbacks();
    }
    void close_sensor( stream_profile const & profile )
    {
        imu->stop_callbacks();
        imu->close( profile );
        imu->set_power_state( platform::D3 );
    }
};


}  // namespace


TEST_CASE_METHOD( fixture, "Health support over GMSL", "[health]" )
{
    CHECK( gmsl_health_transport::is_supported( *node ) );
    node->refused_control = 0;
    CHECK_FALSE( gmsl_health_transport::is_supported( *node ) );
}


TEST_CASE_METHOD( fixture, "IMU profiles that carry health reports", "[health]" )
{
    CHECK( imu->get_profiles().size() == 2 );
    for( auto const & profile : imu->get_profiles() )
        CHECK( profile.width == 256 );

    // GMSL tunnel mode has the narrow ones only
    node->profiles = { imu_profile( 38, 100 ) };
    CHECK( imu->get_profiles().size() == 1 );
    CHECK_THROWS_AS( open_health(), not_implemented_exception );
    CHECK( node->power == platform::D3 );
    CHECK( node->commits == 0 );
}


TEST_CASE_METHOD( fixture, "IMU sensor without health", "[health]" )
{
    open_sensor( imu_profile( 256, 200 ) );
    CHECK( node->profile == imu_profile( 256, 200 ) );
    CHECK( node->send_imu() );
    CHECK( imu_frames == 1 );
    node->on_error( { RS2_NOTIFICATION_CATEGORY_FRAMES_TIMEOUT, 0, RS2_LOG_SEVERITY_WARN, "" } );
    CHECK( errors == 1 );
    close_sensor( node->profile );
    CHECK_FALSE( node->is_streaming );
    CHECK( node->power == platform::D3 );
}


TEST_CASE_METHOD( fixture, "Health without the IMU sensor", "[health]" )
{
    open_health();
    CHECK( node->power == platform::D0 );
    CHECK( node->profile == imu_profile( 256, 100 ) );
    CHECK( imu->get_power_state() == platform::D3 );  // as the sensor sees it

    CHECK( node->send( report_builder( ERRORS ) ) );
    CHECK( node->send_imu() );
    node->on_error( { RS2_NOTIFICATION_CATEGORY_FRAMES_TIMEOUT, 0, RS2_LOG_SEVERITY_WARN, "" } );
    CHECK( reports == 1 );
    CHECK( imu_frames == 0 );
    CHECK( node->continuations == 2 );

    transport.close();
    CHECK_FALSE( node->is_streaming );
    CHECK( node->power == platform::D3 );
}


TEST_CASE_METHOD( fixture, "Health and the IMU sensor together", "[health]" )
{
    bool const health_first = GENERATE( true, false );
    uint32_t const sensor_fps = GENERATE( 100, 200 );
    CAPTURE( health_first, sensor_fps );
    if( health_first )
        open_health();
    open_sensor( imu_profile( 256, sensor_fps ) );
    if( ! health_first )
        open_health();
    // Health takes any rate, and starts at the lowest
    bool const restart = health_first && sensor_fps == 200;
    CHECK( node->commits == ( restart ? 2 : 1 ) );
    CHECK( link_restarts == ( restart ? 1 : 0 ) );
    CHECK( node->profile == imu_profile( 256, sensor_fps ) );

    CHECK( node->send( report_builder( ERRORS ) ) );
    CHECK( node->send_imu() );
    CHECK( reports == 1 );
    CHECK( imu_frames == 1 );
    CHECK( node->continuations == 2 );

    SECTION( "the sensor closes first" )
    {
        auto const restarts = link_restarts;
        close_sensor( node->profile );
        CHECK( node->power == platform::D0 );
        CHECK( node->send( report_builder( ERRORS ) ) );
        CHECK( node->send_imu() );
        CHECK( reports == 2 );
        CHECK( imu_frames == 1 );
        CHECK( link_restarts == restarts );
        transport.close();
    }
    SECTION( "health closes first" )
    {
        transport.close();
        CHECK( node->power == platform::D0 );
        CHECK( node->send( report_builder( ERRORS ) ) );
        CHECK( node->send_imu() );
        CHECK( reports == 1 );
        CHECK( imu_frames == 2 );
        close_sensor( node->profile );
    }
    CHECK_FALSE( node->is_streaming );
    CHECK( node->power == platform::D3 );
}


TEST_CASE_METHOD( fixture, "IMU sensor that fails to open keeps health running", "[health]" )
{
    open_health();
    node->refused_fps = 200;
    imu->set_power_state( platform::D0 );
    CHECK_THROWS( imu->probe_and_commit( imu_profile( 256, 200 ), nullptr, 4 ) );
    CHECK( node->is_streaming );
    CHECK( node->profile.fps == 100 );
    CHECK( link_restarts == 1 );
    CHECK( node->send( report_builder( ERRORS ) ) );
    CHECK( reports == 1 );
    imu->close( imu_profile( 256, 200 ) );
    imu->set_power_state( platform::D3 );

    // Now no profile works
    node->fail_commit = true;
    imu->set_power_state( platform::D0 );
    CHECK_THROWS( imu->probe_and_commit( imu_profile( 256, 200 ), nullptr, 4 ) );
    CHECK_FALSE( node->is_streaming );

    node->fail_commit = false;
    imu->close( imu_profile( 256, 200 ) );
    imu->set_power_state( platform::D3 );
    CHECK( node->power == platform::D0 );
    transport.close();
    CHECK( node->power == platform::D3 );
}


TEST_CASE_METHOD( fixture, "Health controls over GMSL", "[health]" )
{
    open_health();
    transport.enable( ERRORS, 500, FW_LOG_WARNING );
    CHECK( node->controls == std::map< uint8_t, int32_t >{ { 1, 1 }, { 5, 500 } } );
    transport.enable( LOGS, 200, FW_LOG_ERROR );
    CHECK( node->controls[2] == 1 );
    CHECK( node->controls[6] == 200 );
    CHECK( node->controls[9] == FW_LOG_ERROR );

    // A refusal leaves the settings as they were
    node->refused_control = 2;
    CHECK_THROWS( transport.enable( LOGS, 1000, FW_LOG_INFORMATION ) );
    CHECK( node->controls[6] == 200 );
    CHECK( node->controls[9] == FW_LOG_ERROR );
    node->refused_control = -1;

    transport.disable( LOGS );
    CHECK( node->controls[2] == 0 );
    CHECK( node->controls[1] == 1 );
    transport.close();
}


TEST_CASE_METHOD( fixture, "Health paused by the video rates", "[health]" )
{
    health_monitor monitor( std::make_unique< gmsl_health_transport >( imu, [this] { return is_paused; } ),
                            []( int ) { return ""; },
                            { std::chrono::milliseconds( 10 ), std::chrono::milliseconds( 1000 ), std::chrono::milliseconds( 0 ) } );
    is_paused = true;
    monitor.start( ERRORS, 100 );
    CHECK( monitor.get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );  // not overdue yet
    std::this_thread::sleep_for( std::chrono::milliseconds( 350 ) );
    CHECK( monitor.get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_PAUSED );
    is_paused = false;
    CHECK( monitor.get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_PAUSED );  // time to send again
    std::this_thread::sleep_for( std::chrono::milliseconds( 350 ) );
    CHECK( monitor.get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_SILENT );
}
