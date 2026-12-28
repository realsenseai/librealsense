// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/health/health-report.cpp
//#cmake:add-file ../../src/health/health-reader.cpp
//#cmake:add-file ../../src/health/health-monitor.cpp
//#cmake:add-file ../../src/health/hid-health-transport.cpp

#include "../catch.h"
#include "health-test-reports.h"
#include "health-fake-hid.h"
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

constexpr monitor_timing FAST_TIMING{ milliseconds( 10 ), milliseconds( 20 ) };


struct fixture
{
    std::shared_ptr< fake_hid > hid = std::make_shared< fake_hid >();
    std::atomic< int > received{ 0 };
    health_monitor::report_callback on_report = [this]( health_report const & ) { ++received; };
    std::unique_ptr< health_monitor > monitor = std::make_unique< health_monitor >(
        std::make_unique< hid_health_transport >( hid ),
        [this]( health_report const & report ) { on_report( report ); },
        FAST_TIMING );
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
    monitor->start( TEMPERATURES, 200 );
    CHECK( hid->control( TEMPERATURES ).enable == 1 );
    CHECK( hid->control( TEMPERATURES ).period_ms == 200 );
    CHECK( hid->control( ERRORS ).enable == 0 );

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
        CHECK_FALSE( hid->is_open() );
    }
    SECTION( "a channel that was not started" )
    {
        hid->send( report_builder( ERRORS ).error( 1, 1 ) );  // turned on by another application
        hid->send( temperatures( 1 ) );
        CHECK( wait_for( [&] { return received == 2; } ) );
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
    for( unsigned period : { 0u, 50u, 150u, 3600100u } )
        CHECK_THROWS_AS( monitor->start( ERRORS, period ), invalid_value_exception );
    CHECK( hid->writes == 0 );

    hid->refuse = true;
    CHECK_THROWS( monitor->start( ERRORS, 1000 ) );
    CHECK_FALSE( hid->is_open() );

    hid->refuse = false;
    monitor->start( ERRORS, 1000 );
    hid->refuse = true;
    CHECK_THROWS( monitor->start( ERRORS, 2000 ) );
    CHECK( hid->control( ERRORS ).period_ms == 1000 );
    hid->refuse = false;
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
    on_report = [&]( health_report const & )
    {
        monitor->start( ERRORS, 1000 );
        monitor->stop( TEMPERATURES );
        monitor->stop( ERRORS );
        done = true;
    };
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    CHECK( wait_for( [&] { return done.load(); } ) );
}


TEST_CASE_METHOD( fixture, "Slow health callback", "[health]" )
{
    std::promise< void > entered, proceed;
    auto can_proceed = proceed.get_future().share();
    std::atomic< bool > returned{ false };
    on_report = [&]( health_report const & )
    {
        if( ! returned )
        {
            entered.set_value();
            can_proceed.wait();
            returned = true;
        }
    };
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    entered.get_future().wait();

    // The thread that reads the link does not wait for it
    hid->send( temperatures( 1 ) );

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
    on_report = [&]( health_report const & )
    {
        ++calls;
        throw std::runtime_error( "from the application" );
    };
    monitor->start( TEMPERATURES, 100 );
    hid->send( temperatures( 0 ) );
    hid->send( temperatures( 1 ) );
    CHECK( wait_for( [&] { return calls == 2; } ) );
}
