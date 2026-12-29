// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/error-handling.cpp
//#cmake:add-file ../../src/core/notification.cpp

#include "../catch.h"
#include <src/error-handling.h>
#include <src/core/notification.h>

#include <atomic>
#include <chrono>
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

    float query() const override
    {
        ++queries;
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


bool wait_for( std::atomic< int > const & value, int expected )
{
    for( int i = 0; i < 200 && value < expected; ++i )
        std::this_thread::sleep_for( std::chrono::milliseconds( 10 ) );
    return value == expected;
}


}  // namespace


TEST_CASE( "error polling pauses while the errors arrive in another way" )
{
    auto const error = std::make_shared< last_error >();
    auto const alive = std::make_shared< std::atomic< bool > >( true );
    auto const processor = std::make_shared< notifications_processor >();
    counter notified;
    processor->set_callback( { &notified, []( rs2_notifications_callback * ) {} } );
    std::atomic< bool > is_paused{ true };

    polling_error_handler poller( 5, error, alive, processor, std::make_shared< decoder >(), [&] { return is_paused.load(); } );
    poller.start();

    error->value = ERROR_CODE;
    std::this_thread::sleep_for( SEVERAL_POLLS );
    CHECK( error->queries == 0 );  // the camera keeps the error
    CHECK( notified.count == 0 );

    is_paused = false;
    CHECK( wait_for( notified.count, 1 ) );
    std::this_thread::sleep_for( SEVERAL_POLLS );
    CHECK( notified.count == 1 );

    is_paused = true;
    std::this_thread::sleep_for( SEVERAL_POLLS );  // a poll that already started ends
    int const queries = error->queries;
    error->value = ERROR_CODE;
    std::this_thread::sleep_for( SEVERAL_POLLS );
    CHECK( error->queries == queries );
    CHECK( notified.count == 1 );
    poller.stop();
}
