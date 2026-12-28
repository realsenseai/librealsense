// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/health/health-report.cpp
//#cmake:add-file ../../src/health/health-reader.cpp

#include "../catch.h"
#include "health-test-reports.h"
#include <src/health/health-reader.h>
#include <src/librealsense-exception.h>

using namespace librealsense;
using namespace librealsense::health;
using std::chrono::hours;
using std::chrono::microseconds;
using std::chrono::seconds;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;
constexpr auto TEMPERATURES = RS2_HEALTH_CHANNEL_TEMPERATURES;
constexpr auto METRICS = RS2_HEALTH_CHANNEL_METRICS;

host_time const START = host_time() + hours( 100 );

raw_report temperatures( uint8_t sequence, uint32_t time_us = 1000000 )
{
    return report_builder( TEMPERATURES, sequence, time_us + sequence ).temperatures( 40, 41, 42 ).build();
}


}  // namespace


TEST_CASE( "Health report fields", "[health]" )
{
    SECTION( "header" )
    {
        auto const raw = report_builder( ERRORS, 200, 5000000 ).error( 12, 4000000 ).lost( 3 ).build();
        auto report = report_reader().read( raw, START );
        REQUIRE( report );
        CHECK( report->channel == ERRORS );
        CHECK( report->timestamp == 5000. );
        CHECK( report->number == 200 );
        CHECK( report->lost_reports == 0 );
        CHECK( report->data == raw );
        CHECK( report_parser( raw ).header().lost_items == 3 );
    }
    SECTION( "errors" )
    {
        auto const raw = report_builder( ERRORS ).error( 12, 4000000 ).error( 150, 4500000 ).build();
        report_parser const report( raw );
        auto const errors = report.errors();
        REQUIRE( errors.size() == 2 );
        CHECK( errors[0].code == 12 );
        CHECK( errors[0].time_us == 4000000 );
        CHECK( errors[1].code == 150 );  // above the signed 8 bits of the field
        CHECK( report.logs().empty() );
        float celsius = -1;
        CHECK_FALSE( report.temperature( RS2_HEALTH_TEMPERATURE_SOC, celsius ) );
    }
    SECTION( "an item that is not valid is skipped" )
    {
        auto const raw = report_builder( ERRORS ).append( data_item{ 1, 9, 0 } ).error( 12, 1 ).build();
        auto const errors = report_parser( raw ).errors();
        REQUIRE( errors.size() == 1 );
        CHECK( errors[0].code == 12 );
    }
    SECTION( "logs keep their headers" )
    {
        auto const raw = report_builder( LOGS ).log( 0, 0 ).log( 10, 0x11 ).build();
        auto const logs = report_parser( raw ).logs();
        REQUIRE( logs.size() == 2 );
        CHECK( logs[0].size() == sizeof( fw_logs::extended_fw_log_binary ) );
        CHECK( logs[1].size() == sizeof( fw_logs::extended_fw_log_binary ) + 10 );
        CHECK( logs[1][0] == 0xA5 );
        CHECK( logs[1].back() == 0x11 );
    }
    SECTION( "a cut log record has the size its header tells" )
    {
        auto const raw = report_builder( LOGS ).log( 400, 0x11 ).build();
        auto const logs = report_parser( raw ).logs();
        REQUIRE( logs.size() == 1 );
        CHECK( logs[0].size() == sizeof( fw_logs::extended_fw_log_binary ) + 400 );
        CHECK( logs[0][PAYLOAD_SIZE - 1] == 0x11 );
        CHECK( logs[0][PAYLOAD_SIZE] == 0 );
    }
    SECTION( "bytes that are not a log record are ignored" )
    {
        auto const raw = report_builder( LOGS ).log( 0, 0 ).append( uint32_t( 0 ) ).build();
        CHECK( report_parser( raw ).logs().size() == 1 );
    }
    SECTION( "temperatures" )
    {
        auto const raw = report_builder( TEMPERATURES ).temperatures( 55, -5, 30, false ).build();
        report_parser const report( raw );
        float celsius = 0;
        CHECK( report.temperature( RS2_HEALTH_TEMPERATURE_SOC, celsius ) );
        CHECK( celsius == 55 );
        CHECK( report.temperature( RS2_HEALTH_TEMPERATURE_PROJECTOR, celsius ) );
        CHECK( celsius == -5 );
        CHECK_FALSE( report.temperature( RS2_HEALTH_TEMPERATURE_IMU, celsius ) );
        CHECK( celsius == -5 );
    }
    SECTION( "metrics are raw" )
    {
        auto const raw = report_builder( METRICS ).append( uint64_t( 1 ) ).build();
        auto report = report_reader().read( raw, START );
        REQUIRE( report );
        CHECK( report->channel == METRICS );
        CHECK( report->data == raw );
    }
}


TEST_CASE( "Malformed health reports", "[health]" )
{
    report_reader reader;
    report_builder builder( TEMPERATURES );
    builder.temperatures( 1, 2, 3 );

    SECTION( "signature" ) { builder.header.signature = 0xABCE; }
    SECTION( "report ID too low" ) { builder.header.report_id = 3; }
    SECTION( "report ID too high" ) { builder.header.report_id = 8; }
    SECTION( "older version" ) { builder.header.version = 1; }
    SECTION( "newer version" ) { builder.header.version = 4; }
    CHECK_THROWS_AS( reader.read( builder.build(), START ), invalid_value_exception );
}

TEST_CASE( "Health report with an oversized payload", "[health]" )
{
    auto raw = report_builder( LOGS ).log( 10, 1 ).build();
    raw[offsetof( report_header, payload_size )] = 243;
    CHECK_THROWS_AS( report_reader().read( raw, START ), invalid_value_exception );
}

TEST_CASE( "Health report of the other supported version", "[health]" )
{
    report_builder builder( TEMPERATURES );
    builder.header.version = REPORT_VERSION;
    CHECK( report_reader().read( builder.temperatures( 1, 2, 3 ).build(), START ) );
}


TEST_CASE( "Lost health reports", "[health]" )
{
    report_reader reader;
    auto lost_after = [&]( raw_report const & raw )
    {
        auto report = reader.read( raw, START );
        REQUIRE( report );
        return report->lost_reports;
    };
    reader.on_channel_started( TEMPERATURES );
    CHECK( lost_after( temperatures( 0 ) ) == 0 );
    CHECK( lost_after( temperatures( 1 ) ) == 0 );

    SECTION( "a gap" )
    {
        CHECK( lost_after( temperatures( 5 ) ) == 3 );
        CHECK( lost_after( temperatures( 6 ) ) == 0 );
    }
    SECTION( "the sequence wraps" )
    {
        lost_after( temperatures( 255 ) );
        CHECK( lost_after( temperatures( 0 ) ) == 0 );
        lost_after( temperatures( 254 ) );
        CHECK( lost_after( temperatures( 1 ) ) == 2 );
    }
    SECTION( "a report that arrives twice is delivered once" )
    {
        CHECK_FALSE( reader.read( temperatures( 1 ), START ) );
        CHECK( lost_after( temperatures( 2 ) ) == 0 );
    }
    SECTION( "channels are counted apart" )
    {
        CHECK( lost_after( report_builder( ERRORS, 77 ).error( 1, 1 ).build() ) == 0 );
        CHECK( lost_after( temperatures( 2 ) ) == 0 );
        CHECK( lost_after( report_builder( ERRORS, 79 ).error( 1, 1 ).build() ) == 1 );
    }
    SECTION( "a new session starts over" )
    {
        report_builder builder( TEMPERATURES, 0 );
        builder.header.session = 8;
        CHECK( lost_after( builder.temperatures( 1, 2, 3 ).build() ) == 0 );
    }
    SECTION( "the channel is started again" )
    {
        reader.on_channel_started( TEMPERATURES );
        SECTION( "" ) { CHECK( lost_after( temperatures( 0, 2000000 ) ) == 0 ); }
        SECTION( "and a report from before comes late" )
        {
            CHECK( lost_after( temperatures( 9 ) ) == 0 );
            CHECK( lost_after( temperatures( 0, 2000000 ) ) == 0 );
            CHECK( lost_after( temperatures( 2, 2000000 ) ) == 1 );
        }
    }
    SECTION( "the link restarts" )
    {
        lost_after( report_builder( ERRORS, 0 ).error( 1, 1 ).build() );
        reader.on_link_restarted();
        CHECK( lost_after( temperatures( 9 ) ) == 0 );
        CHECK( lost_after( temperatures( 11 ) ) == 1 );
        CHECK( lost_after( report_builder( ERRORS, 3 ).error( 1, 1 ).build() ) == 2 );
    }
}


TEST_CASE( "Health report numbers", "[health]" )
{
    report_reader reader;
    auto number_of = [&]( uint8_t sequence )
    {
        auto report = reader.read( temperatures( sequence ), START );
        REQUIRE( report );
        return report->number;
    };
    reader.on_channel_started( TEMPERATURES );
    CHECK( number_of( 254 ) == 254 );
    CHECK( number_of( 1 ) == 257 );  // the wrap is counted
    CHECK( number_of( 2 ) == 258 );
    reader.on_channel_started( TEMPERATURES );
    CHECK( number_of( 0 ) == 0 );
}


TEST_CASE( "Health report without data", "[health]" )
{
    report_reader reader;
    REQUIRE( reader.read( report_builder( ERRORS, 0 ).error( 1, 1 ).build(), START ) );
    auto const raw = report_builder( ERRORS, 3 ).lost( 4 ).build();
    auto report = reader.read( raw, START );
    REQUIRE( report );
    CHECK( report->number == 3 );
    CHECK( report->lost_reports == 2 );
    CHECK( report_parser( raw ).is_empty() );
    CHECK( report_parser( raw ).errors().empty() );
}


TEST_CASE( "Camera clock", "[health]" )
{
    constexpr int64_t WRAP = int64_t( 1 ) << 32;
    camera_clock clock;
    CHECK( clock.extend( 4000000000u, 1, START ) == 4000000000 );

    SECTION( "wraps" )
    {
        CHECK( clock.extend( 100, 1, START + microseconds( WRAP - 4000000000 ) ) == WRAP + 100 );
        // Sent before the wrap, read after it
        CHECK( clock.extend( 4294967000u, 1, START + microseconds( WRAP - 4000000000 ) ) == 4294967000 );
        CHECK( clock.extend( 200, 1, START + seconds( 300 ) ) == WRAP + 200 );
    }
    SECTION( "wraps several times in silence" )
    {
        // The two clocks are a second apart after 10 hours
        int64_t const expected = 4000000000 + int64_t( 36001 ) * 1000000;
        CHECK( clock.extend( uint32_t( expected ), 1, START + hours( 10 ) ) == expected );
    }
    SECTION( "a new session of the same run goes on" )
    {
        int64_t const expected = 4000000000 + int64_t( 7200 ) * 1000000;
        CHECK( clock.extend( uint32_t( expected ), 2, START + hours( 2 ) ) == expected );
    }
    SECTION( "the camera restarted" )
    {
        CHECK( clock.extend( 3000000, 2, START + seconds( 10 ) ) == 3000000 );
        CHECK( clock.extend( 4000000, 2, START + seconds( 11 ) ) == 4000000 );
    }
}
