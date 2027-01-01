// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2027 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include <unit-tests/catch.h>
#include <src/core/notification.h>
#include <src/error-handling.h>
#include <src/option.h>
#include <librealsense2/hpp/rs_sensor.hpp>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <vector>

using namespace librealsense;

namespace
{
class error_decoder : public notification_decoder
{
public:
    notification decode( int code ) override
    {
        return { RS2_NOTIFICATION_CATEGORY_HARDWARE_ERROR, code, RS2_LOG_SEVERITY_ERROR, std::to_string( code ) };
    }
};

class error_control : public readonly_option
{
public:
    mutable std::deque< int > replies;
    mutable std::vector< std::chrono::steady_clock::time_point > reads;

    float query() const override
    {
        if( replies.empty() )
            return 0;
        reads.push_back( std::chrono::steady_clock::now() );
        auto code = replies.front();
        replies.pop_front();
        if( code < 0 )
            throw std::runtime_error( "error control read failed" );
        return static_cast< float >( code );
    }

    option_range get_range() const override { return { 0, 255, 1, 0 }; }
    bool is_enabled() const override { return true; }
    const char * get_description() const override { return "Firmware error"; }
};
}

TEST_CASE( "Firmware errors arriving between read-clear queries do not silence polling", "[notifications]" )
{
    auto control = std::make_shared< error_control >();
    std::vector< std::string > expected;
    SECTION( "A second code and a later poll are both delivered" )
    {
        control->replies = { 116, 28, 134, 0 };
        expected = { "116", "28", "134" };
    }
    SECTION( "A cleared control allows the next poll to report normally" )
    {
        control->replies = { 116, 0, 134, 0 };
        expected = { "116", "134" };
    }
    SECTION( "A continuously asserted error is bounded to two reads per polling interval" )
    {
        control->replies = { 27, 27, 27, 27, 134, 0 };
        expected = { "27", "27", "27", "27", "134" };
    }
    SECTION( "A failed second query cannot discard the first notification" )
    {
        control->replies = { 116, -1, 134, 0 };
        expected = { "116", "134" };
    }

    std::mutex mutex;
    std::condition_variable cv;
    std::vector< std::string > received;
    auto record = [&]( rs2::notification n ) {
        std::lock_guard< std::mutex > lock( mutex );
        received.push_back( n.get_description() );
        cv.notify_one();
    };
    auto processor = std::make_shared< notifications_processor >();
    processor->set_callback( std::make_shared< rs2::notifications_callback< decltype( record ) > >( record ) );
    auto alive = std::make_shared< std::atomic< bool > >( true );
    constexpr unsigned int interval_ms = 10;
    polling_error_handler handler( interval_ms, control, alive, processor, std::make_shared< error_decoder >() );
    handler.start();
    std::unique_lock< std::mutex > lock( mutex );
    cv.wait_for( lock, std::chrono::seconds( 2 ), [&] { return received.size() >= expected.size(); } );
    CHECK( received == expected );
    lock.unlock();
    handler.stop();

    // A drain-until-zero loop would consume the entire burst on the first tick.
    for( size_t i = 2; i < control->reads.size(); i += 2 )
        CHECK( control->reads[i] - control->reads[i - 1] >= std::chrono::milliseconds( interval_ms ) );
}
