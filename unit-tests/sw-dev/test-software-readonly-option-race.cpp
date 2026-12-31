// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "../catch.h"
#include <librealsense2/rs.hpp>
#include <librealsense2/hpp/rs_internal.hpp>

#include <atomic>
#include <cmath>
#include <thread>
#include <vector>


TEST_CASE( "software read-only option update is not stale under concurrent queries", "[software-device]" )
{
    float const init = 0.001f;
    float const step = 0.001f;
    rs2::software_device dev;
    auto sensor = dev.add_sensor( "SoftwareSensor" );
    sensor.add_read_only_option( RS2_OPTION_DEPTH_UNITS, init );
    REQUIRE( sensor.get_option( RS2_OPTION_DEPTH_UNITS ) == init );

    std::atomic< bool > stop{ false };
    std::vector< std::thread > readers;
    readers.reserve( 4 );
    for( int i = 0; i < 4; ++i )
    {
        readers.emplace_back(
            [&]()
            {
                while( ! stop.load( std::memory_order_relaxed ) )
                {
                    volatile float v = sensor.get_option( RS2_OPTION_DEPTH_UNITS );
                    (void)v;
                }
            } );
    }
    struct join_on_exit
    {
        std::atomic< bool > & stop;
        std::vector< std::thread > & readers;
        ~join_on_exit()
        {
            stop.store( true, std::memory_order_relaxed );
            for( auto & reader : readers )
                reader.join();
        }
    } join_guard{ stop, readers };

    float expected = init;
    float got = init;
    bool stale = false;
    for( int i = 1; i <= 20000 && ! stale; ++i )
    {
        expected = init + step * float( i % 999 );
        if( expected == init )
            expected += step;
        sensor.set_read_only_option( RS2_OPTION_DEPTH_UNITS, expected );
        got = sensor.get_option( RS2_OPTION_DEPTH_UNITS );
        stale = std::fabs( got - expected ) > 1e-6f;
    }
    REQUIRE_FALSE( stale );
    REQUIRE( std::fabs( got - expected ) <= 1e-6f );
}
