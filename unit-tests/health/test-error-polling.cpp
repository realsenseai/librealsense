// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include "../catch.h"
#include "health-test-reports.h"
#include <src/error-handling.h>
#include <src/core/notification.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

using namespace librealsense;


namespace {


constexpr int ERROR_CODE = 7;
constexpr std::chrono::milliseconds SEVERAL_POLLS( 200 );


// Holds the camera's last error: a query clears it
class last_error : public option
{
public:
    std::atomic< int > value{ 0 };
    mutable std::atomic< int > queries{ 0 };
    mutable std::atomic< int > failures{ 0 };  // how many of the next queries fail

    float query() const override
    {
        ++queries;
        if( failures > 0 )
        {
            --failures;
            throw std::runtime_error( "no answer" );
        }
        return float( const_cast< last_error * >( this )->value.exchange( 0 ) );
    }
    void set( float ) override {}
    option_range get_range() const override { return { 0, 255, 1, 0 }; }
    bool is_enabled() const override { return true; }
    const char * get_description() const override { return ""; }
    void enable_recording( std::function< void( const option & ) > ) override {}
};


class decoder : public notification_decoder
{
public:
    notification decode( int value ) override
    {
        return { RS2_NOTIFICATION_CATEGORY_HARDWARE_ERROR, value, RS2_LOG_SEVERITY_ERROR, "" };
    }
};


class counter : public rs2_notifications_callback
{
public:
    std::atomic< int > count{ 0 };
    void on_notification( rs2_notification * ) override { ++count; }
    void release() override {}
};


struct fixture
{
    std::shared_ptr< last_error > error = std::make_shared< last_error >();
    std::shared_ptr< std::atomic< bool > > alive = std::make_shared< std::atomic< bool > >( true );
    std::shared_ptr< notifications_processor > processor = std::make_shared< notifications_processor >();
    counter notified;
    std::atomic< bool > is_paused{ false };
    std::atomic< unsigned > pauses{ 1 };  // changes when a pause ends and another begins
    std::atomic< bool > raise_at_next_pause{ false };  // an error after the last poll that saw no pause
    polling_error_handler poller{ 5, error, alive, processor, std::make_shared< decoder >(), [this] { return get_pause(); } };

    fixture() { processor->set_callback( { &notified, []( rs2_notifications_callback * ) {} } ); }
    ~fixture() { poller.stop(); }

    unsigned get_pause()
    {
        if( ! is_paused )
            return 0;
        if( raise_at_next_pause.exchange( false ) )
            error->value = ERROR_CODE;
        return pauses;
    }

    // Returns once the queries that the pause still allows are over
    void pause()
    {
        is_paused = true;
        std::this_thread::sleep_for( SEVERAL_POLLS );
    }

    void check_no_query()
    {
        int const queries = error->queries;
        int const count = notified.count;
        std::this_thread::sleep_for( SEVERAL_POLLS );
        CHECK( error->queries == queries );
        CHECK( notified.count == count );
    }
};


}  // namespace


TEST_CASE_METHOD( fixture, "error polling pauses while the errors arrive in another way" )
{
    poller.start();
    pause();
    error->value = ERROR_CODE;
    check_no_query();  // the camera keeps the error
    CHECK( notified.count == 0 );

    is_paused = false;
    CHECK( wait_for( [&] { return notified.count == 1; } ) );
    pause();
    error->value = ERROR_CODE;
    check_no_query();
    CHECK( notified.count == 1 );
}


TEST_CASE_METHOD( fixture, "an error from just before the pause is notified once" )
{
    error->value = ERROR_CODE;
    is_paused = true;  // before the first poll
    poller.start();
    CHECK( wait_for( [&] { return notified.count == 1; } ) );
    check_no_query();
    CHECK( error->queries == 2 );  // the error, and that it is cleared

    // At every pause
    is_paused = false;
    std::this_thread::sleep_for( SEVERAL_POLLS );
    raise_at_next_pause = true;
    is_paused = true;
    CHECK( wait_for( [&] { return notified.count == 2; } ) );
    check_no_query();

    // Also when no poll saw that the last one ended
    error->value = ERROR_CODE;
    ++pauses;
    CHECK( wait_for( [&] { return notified.count == 3; } ) );
    check_no_query();
}


TEST_CASE_METHOD( fixture, "a query that fails when the pause begins is repeated" )
{
    error->failures = 1;
    error->value = ERROR_CODE;
    is_paused = true;
    poller.start();
    CHECK( wait_for( [&] { return notified.count == 1; } ) );
    check_no_query();
}


TEST_CASE_METHOD( fixture, "a pause does not query while the polling is off" )
{
    error->value = ERROR_CODE;
    SECTION( "never started" ) {}
    SECTION( "stopped" )
    {
        error->value = 0;
        poller.start();
        std::this_thread::sleep_for( SEVERAL_POLLS );
        poller.stop();
        error->value = ERROR_CODE;
    }
    SECTION( "gave up" )
    {
        error->failures = 1000;
        poller.start();
        std::this_thread::sleep_for( SEVERAL_POLLS );
        CHECK( error->queries == 3 );
        error->failures = 0;
    }
    is_paused = true;
    check_no_query();
    CHECK( notified.count == 0 );
    CHECK( error->value == ERROR_CODE );
}
