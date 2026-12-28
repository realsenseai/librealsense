// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-test-reports.h"
#include <src/health/hid-health-transport.h>
#include <src/librealsense-exception.h>

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <thread>


// The camera's side of the vendor HID collection
class fake_hid : public librealsense::platform::hid_raw_device
{
    using control_report = librealsense::health::control_report;

public:
    fake_hid()
    {
        for( uint8_t id = librealsense::health::FIRST_REPORT_ID; id <= librealsense::health::LAST_REPORT_ID; ++id )
            controls[id] = { id, librealsense::health::CONTROL_VERSION, 0, uint8_t( id == 5 ? librealsense::health::FW_LOG_WARNING : 0 ), 1000 };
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
            throw librealsense::backend_exception( "stall" );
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
        return controls[librealsense::health::report_id_of( channel )];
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


template< class Condition >
bool wait_for( Condition condition )
{
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds( 5 );
    while( ! condition() )
    {
        if( std::chrono::steady_clock::now() > deadline )
            return false;
        std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
    }
    return true;
}
