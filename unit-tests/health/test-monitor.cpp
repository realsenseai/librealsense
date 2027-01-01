// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/health/health-report.cpp
//#cmake:add-file ../../src/health/health-reader.cpp
//#cmake:add-file ../../src/health/health-monitor.cpp
//#cmake:add-file ../../src/health/hid-health-transport.cpp

#include "../catch.h"
#include "health-test-reports.h"
#include <src/health/health-monitor.h>
#include <src/health/hid-health-transport.h>
#include <src/librealsense-exception.h>

#include <atomic>
#include <future>
#include <map>
#include <mutex>

using namespace librealsense;
using namespace librealsense::health;
using std::chrono::milliseconds;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;
constexpr auto TEMPERATURES = RS2_HEALTH_CHANNEL_TEMPERATURES;

constexpr monitor_timing FAST_TIMING{ milliseconds( 10 ), milliseconds( 20 ), milliseconds( 0 ) };


// The camera's side of the vendor HID collection
class fake_hid : public platform::hid_raw_device
{
public:
    fake_hid()
    {
        for( uint8_t id = FIRST_REPORT_ID; id <= LAST_REPORT_ID; ++id )
            controls[id] = { id, CONTROL_VERSION, 0, uint8_t( id == 5 ? FW_LOG_WARNING : 0 ), 1000 };
    }

    void open() override { _is_open = true; }
    void close() override
    {
        stop_reading();
        _is_open = false;
    }
    bool is_open() const override { return _is_open; }

    bool set_feature_report( std::vector< uint8_t > const & data ) override
    {
        std::lock_guard< std::mutex > lock( mutex );
        control_report report;
        REQUIRE( data.size() == sizeof( report ) );
        std::memcpy( &report, data.data(), sizeof( report ) );
        if( refuse || report.report_id == refused_id )
            return false;
        controls[report.report_id] = report;
        ++writes;
        return true;
    }

    std::vector< uint8_t > get_feature_report( uint8_t id, size_t size ) override
    {
        std::lock_guard< std::mutex > lock( mutex );
        if( ! has_health || id == unreadable_id )
            throw backend_exception( "stall" );
        auto const bytes = reinterpret_cast< const uint8_t * >( &controls[id] );
        return { bytes, bytes + size };
    }

    void start_reading( report_callback callback ) override { _callback = callback; }
    void stop_reading() override { _callback = nullptr; }
    std::string get_path() const override { return "fake"; }

    void send( report_builder const & builder )
    {
        auto const raw = builder.build();
        if( _callback )
            _callback( raw.data(), raw.size() );
    }

    control_report control( rs2_health_channel channel )
    {
        std::lock_guard< std::mutex > lock( mutex );
        return controls[report_id_of( channel )];
    }

    void usb_reset()
    {
        std::lock_guard< std::mutex > lock( mutex );
        for( auto & control : controls )
            control.second.enable = 0;
    }

    std::mutex mutex;
    std::map< uint8_t, control_report > controls;
    std::atomic< bool > refuse{ false };
    std::atomic< int > refused_id{ 0 };
    std::atomic< int > unreadable_id{ 0 };
    bool has_health = true;
    std::atomic< int > writes{ 0 };

private:
    bool _is_open = false;
    report_callback _callback;
};


// Calls a lambda, and releases the report as a C++ application does
class test_callback : public rs2_health_callback
{
public:
    explicit test_callback( std::function< void( rs2_health_report const & ) > on_report )
        : _on_report( std::move( on_report ) )
    {
    }
    void on_report( rs2_health_report * report ) override
    {
        std::unique_ptr< rs2_health_report > holder( report );
        _on_report( *report );
    }
    void release() override { delete this; }

private:
    std::function< void( rs2_health_report const & ) > _on_report;
};


struct fixture
{
    std::shared_ptr< fake_hid > hid = std::make_shared< fake_hid >();
    std::unique_ptr< health_monitor > monitor = std::make_unique< health_monitor >(
        std::make_unique< hid_health_transport >( hid ),
        []( int ) { return "an error"; },
        FAST_TIMING );
    std::atomic< int > received{ 0 };

    fixture()
    {
        monitor->set_callback( std::make_shared< test_callback >( [this]( rs2_health_report const & ) { ++received; } ) );
    }
};

report_builder temperatures( uint8_t sequence )
{
    return report_builder( TEMPERATURES, sequence, 1000000 + sequence ).temperatures( 40, 41, 42 );
}


}  // namespace


TEST_CASE( "Health support over USB", "[health]" )
{
    auto hid = std::make_shared< fake_hid >();
    CHECK( hid_health_transport( hid ).is_supported() );
    CHECK_FALSE( hid->is_open() );
    hid->has_health = false;
    CHECK_FALSE( hid_health_transport( hid ).is_supported() );
    CHECK_FALSE( hid->is_open() );
}


TEST_CASE_METHOD( fixture, "Health channel start and stop", "[health]" )
{
    CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_OFF );
    monitor->start( TEMPERATURES, 200 );
    CHECK( hid->control( TEMPERATURES ).enable == 1 );
    CHECK( hid->control( TEMPERATURES ).period_ms == 200 );
    CHECK( hid->control( ERRORS ).enable == 0 );
    CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );

    hid->send( temperatures( 0 ) );
    CHECK( wait_for( [&] { return received == 1; } ) );

    SECTION( "start again changes the period only" )
    {
        monitor->start( TEMPERATURES, 60000 );
        CHECK( hid->control( TEMPERATURES ).period_ms == 60000 );
        hid->send( temperatures( 1 ) );
        CHECK( wait_for( [&] { return received == 2; } ) );
    }
    SECTION( "stop" )
    {
        monitor->start( ERRORS, 1000 );
        monitor->stop( TEMPERATURES );
        CHECK( hid->control( TEMPERATURES ).enable == 0 );
        CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_OFF );
        // One more was on its way
        hid->send( temperatures( 1 ) );
        hid->send( report_builder( ERRORS ).error( 1, 1 ) );
        CHECK( wait_for( [&] { return received == 2; } ) );
        monitor->stop( ERRORS );
        CHECK_FALSE( hid->is_open() );
        monitor->stop( ERRORS );  // nothing to do
    }
    SECTION( "stop when the camera does not answer" )
    {
        hid->refuse = true;
        monitor->stop( TEMPERATURES );
        CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_OFF );
        CHECK_FALSE( hid->is_open() );
    }
    SECTION( "a channel that was not started" )
    {
        hid->send( report_builder( ERRORS ).error( 1, 1 ) );
        hid->send( temperatures( 1 ) );
        CHECK( wait_for( [&] { return received == 2; } ) );
        CHECK( monitor->get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_OFF );
    }
    SECTION( "the monitor is destroyed" )
    {
        hid->controls[4].enable = 1;  // by another application
        monitor.reset();
        CHECK( hid->control( TEMPERATURES ).enable == 0 );
        CHECK( hid->control( ERRORS ).enable == 1 );
        CHECK_FALSE( hid->is_open() );
    }
}


TEST_CASE_METHOD( fixture, "Health channel start failures", "[health]" )
{
    hid->refuse = true;
    CHECK_THROWS( monitor->start( ERRORS, 1000 ) );
    CHECK( monitor->get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_OFF );
    CHECK_FALSE( hid->is_open() );

    hid->refuse = false;
    monitor->start( ERRORS, 1000 );
    hid->refuse = true;
    CHECK_THROWS( monitor->start( ERRORS, 2000 ) );
    CHECK( monitor->get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );
    CHECK( hid->control( ERRORS ).period_ms == 1000 );
    hid->refuse = false;
}


TEST_CASE_METHOD( fixture, "Health channel start count", "[health]" )
{
    CHECK( monitor->get_start_count( ERRORS ) == 0 );
    monitor->start( ERRORS, 1000 );
    CHECK( monitor->get_start_count( ERRORS ) == 1 );
    monitor->start( ERRORS, 2000 );  // only another period
    CHECK( monitor->get_start_count( ERRORS ) == 1 );
    monitor->stop( ERRORS );
    monitor->start( ERRORS, 1000 );
    CHECK( monitor->get_start_count( ERRORS ) == 2 );
    hid->usb_reset();
    CHECK( wait_for( [&] { return monitor->get_start_count( ERRORS ) == 3; } ) );
    CHECK( monitor->get_start_count( TEMPERATURES ) == 0 );
}


TEST_CASE_METHOD( fixture, "Health log severity", "[health]" )
{
    CHECK( monitor->get_log_severity() == RS2_LOG_SEVERITY_WARN );
    CHECK_THROWS_AS( monitor->set_log_severity( RS2_LOG_SEVERITY_DEBUG ), invalid_value_exception );

    monitor->set_log_severity( RS2_LOG_SEVERITY_ERROR );
    CHECK( hid->writes == 0 );  // sent when the channel starts
    monitor->start( LOGS, 500 );
    CHECK( hid->control( LOGS ).log_severity == FW_LOG_ERROR );

    monitor->set_log_severity( RS2_LOG_SEVERITY_INFO );
    CHECK( hid->control( LOGS ).log_severity == FW_LOG_INFORMATION );
    CHECK( hid->control( LOGS ).period_ms == 500 );
    CHECK( monitor->get_log_severity() == RS2_LOG_SEVERITY_INFO );

    hid->refuse = true;
    CHECK_THROWS( monitor->set_log_severity( RS2_LOG_SEVERITY_FATAL ) );
    CHECK( monitor->get_log_severity() == RS2_LOG_SEVERITY_INFO );
    hid->refuse = false;
}


TEST_CASE_METHOD( fixture, "Health channel goes silent", "[health]" )
{
    monitor->start( TEMPERATURES, 100 );
    CHECK( wait_for( [&] { return monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_SILENT; } ) );
    // A report without data is a sign of life, though it is not delivered
    hid->send( report_builder( TEMPERATURES ) );
    CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );
    CHECK( received == 0 );
}


TEST_CASE_METHOD( fixture, "Health after a USB reset", "[health]" )
{
    monitor->start( TEMPERATURES, 200 );
    monitor->start( ERRORS, 300 );

    SECTION( "the channels are turned on again" )
    {
        hid->usb_reset();
        CHECK( wait_for( [&] { return hid->control( TEMPERATURES ).enable && hid->control( ERRORS ).enable; } ) );
        CHECK( hid->control( TEMPERATURES ).period_ms == 200 );
        CHECK( hid->control( ERRORS ).period_ms == 300 );
        CHECK( hid->control( LOGS ).enable == 0 );
    }
    SECTION( "a channel whose restore fails is tried again" )
    {
        auto const refused = GENERATE( ERRORS, TEMPERATURES );
        auto const other = refused == ERRORS ? TEMPERATURES : ERRORS;
        hid->refused_id = report_id_of( refused );
        hid->usb_reset();
        CHECK( wait_for( [&] { return hid->control( other ).enable != 0; } ) );
        CHECK( hid->control( refused ).enable == 0 );
        hid->refused_id = 0;
        CHECK( wait_for( [&] { return hid->control( refused ).enable != 0; } ) );
    }
    SECTION( "a channel that can't be read" )
    {
        hid->unreadable_id = report_id_of( ERRORS );
        hid->usb_reset();
        CHECK( wait_for( [&] { return hid->control( TEMPERATURES ).enable && hid->control( ERRORS ).enable; } ) );
    }
    SECTION( "a control call before the reset is noticed" )
    {
        hid->usb_reset();
        monitor->start( LOGS, 1000 );
        CHECK( wait_for( [&] { return hid->control( TEMPERATURES ).enable && hid->control( ERRORS ).enable; } ) );
        CHECK( hid->control( LOGS ).enable == 1 );
    }
    SECTION( "one channel that another application turned off stays off" )
    {
        {
            std::lock_guard< std::mutex > lock( hid->mutex );
            hid->controls[report_id_of( ERRORS )].enable = 0;
        }
        std::this_thread::sleep_for( 5 * FAST_TIMING.check_channels );
        CHECK( hid->control( ERRORS ).enable == 0 );
    }
}


TEST_CASE_METHOD( fixture, "Control calls made by the health callback", "[health]" )
{
    std::atomic< bool > done{ false };
    monitor->set_callback( std::make_shared< test_callback >(
        [&]( rs2_health_report const & )
        {
            monitor->start( ERRORS, 1000 );
            monitor->set_callback( nullptr );
            monitor->stop( TEMPERATURES );
            monitor->stop( ERRORS );
            done = true;
        } ) );
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    CHECK( wait_for( [&] { return done.load(); } ) );
    CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_OFF );
}


TEST_CASE_METHOD( fixture, "Slow health callback", "[health]" )
{
    std::promise< void > entered, proceed;
    auto can_proceed = proceed.get_future().share();
    std::atomic< bool > returned{ false };
    monitor->set_callback( std::make_shared< test_callback >(
        [&]( rs2_health_report const & )
        {
            if( ! returned )
            {
                entered.set_value();
                can_proceed.wait();
                returned = true;
            }
        } ) );
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    entered.get_future().wait();

    // Neither the thread that reads the link nor a state query waits for it
    hid->send( temperatures( 1 ) );
    CHECK( monitor->get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );

    // stop() does
    auto stopped = std::async( std::launch::async,
                               [&]
                               {
                                   monitor->stop( TEMPERATURES );
                                   return returned.load();
                               } );
    CHECK( stopped.wait_for( milliseconds( 50 ) ) == std::future_status::timeout );
    proceed.set_value();
    CHECK( stopped.get() );
}


TEST_CASE_METHOD( fixture, "Exception in the health callback", "[health]" )
{
    std::atomic< int > calls{ 0 };
    monitor->set_callback( std::make_shared< test_callback >(
        [&]( rs2_health_report const & )
        {
            ++calls;
            throw std::runtime_error( "from the application" );
        } ) );
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    hid->send( temperatures( 1 ) );
    CHECK( wait_for( [&] { return calls == 2; } ) );
}


TEST_CASE_METHOD( fixture, "Health listeners", "[health]" )
{
    std::mutex mutex;
    std::vector< std::string > calls;
    auto called = [&]( std::string const & by, health_report const & report )
    {
        std::lock_guard< std::mutex > lock( mutex );
        calls.push_back( by + std::to_string( report.sequence() ) );
    };
    auto calls_are = [&]( std::vector< std::string > const & expected )
    {
        return wait_for( [&] { std::lock_guard< std::mutex > lock( mutex ); return calls == expected; } );
    };
    int const first = monitor->add_listener( [&]( health_report const & report ) { called( "first ", report ); } );
    monitor->add_listener( [&]( health_report const & report ) { called( "second ", report ); } );
    monitor->set_callback( std::make_shared< test_callback >( [&]( rs2_health_report const & report ) { called( "callback ", report ); } ) );
    monitor->start( ERRORS, 1000 );

    hid->send( report_builder( ERRORS, 0, 1 ) );  // without data
    CHECK( calls_are( { "first 0", "second 0" } ) );
    hid->send( report_builder( ERRORS, 1, 2 ).error( 1, 1 ) );
    CHECK( calls_are( { "first 0", "second 0", "first 1", "second 1", "callback 1" } ) );

    calls.clear();
    monitor->remove_listener( first );
    monitor->set_callback( nullptr );
    hid->send( report_builder( ERRORS, 2, 3 ).error( 1, 1 ) );
    CHECK( calls_are( { "second 2" } ) );
}
