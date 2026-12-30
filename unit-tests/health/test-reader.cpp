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
using std::chrono::milliseconds;
using std::chrono::seconds;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;
constexpr auto TEMPERATURES = RS2_HEALTH_CHANNEL_TEMPERATURES;
constexpr auto METRICS = RS2_HEALTH_CHANNEL_METRICS;

host_time const START = host_time() + hours( 100 );

report_reader make_reader()
{
    return report_reader( []( int code ) { return "error " + std::to_string( code ); } );
}

raw_report temperatures( uint8_t sequence, uint32_t time_us = 1000000 )
{
    return report_builder( TEMPERATURES, sequence, time_us + sequence ).temperatures( 40, 41, 42 ).build();
}


}  // namespace


TEST_CASE( "Health report fields", "[health]" )
{
    auto reader = make_reader();

    SECTION( "errors" )
    {
        auto report = reader.read(
            report_builder( ERRORS, 0, 5000000 ).error( 12, 4000000 ).error( 150, 4500000 ).lost( 3 ).build(), START );
        REQUIRE( report );
        CHECK( report->channel == ERRORS );
        CHECK( report->timestamp == 5000. );
        CHECK( report->lost_items == 3 );
        CHECK( report->lost_reports == 0 );
        REQUIRE( report->errors.size() == 2 );
        CHECK( report->errors[0].code == 12 );
        CHECK( report->errors[0].description == "error 12" );
        CHECK( report->errors[0].timestamp == 4000. );
        CHECK( report->errors[1].code == 150 );  // above the signed 8 bits of the field
        CHECK( report->logs.empty() );
        float celsius = -1;
        CHECK_FALSE( report->get_temperature( RS2_HEALTH_TEMPERATURE_SOC, celsius ) );
    }
    SECTION( "an item that is not valid is skipped" )
    {
        auto report = reader.read(
            report_builder( ERRORS ).append( data_item{ 1, 9, 0 } ).error( 12, 1 ).build(), START );
        REQUIRE( report );
        REQUIRE( report->errors.size() == 1 );
        CHECK( report->errors[0].code == 12 );
    }
    SECTION( "logs keep their headers" )
    {
        auto report = reader.read( report_builder( LOGS ).log( 0, 0 ).log( 10, 0x11 ).build(), START );
        REQUIRE( report );
        REQUIRE( report->logs.size() == 2 );
        CHECK( report->logs[0].size() == sizeof( fw_logs::extended_fw_log_binary ) );
        CHECK( report->logs[1].size() == sizeof( fw_logs::extended_fw_log_binary ) + 10 );
        CHECK( report->logs[1][0] == 0xA5 );
        CHECK( report->logs[1].back() == 0x11 );
    }
    SECTION( "logs of a D400 have a fixed size" )
    {
        report_builder builder( LOGS );
        builder.header.version = REPORT_VERSION;
        for( uint16_t i = 0; i < 12; ++i )  // as many as fit
            builder.d400_log( i, 0xFFFF );
        auto report = reader.read( builder.build(), START );
        REQUIRE( report );
        REQUIRE( report->logs.size() == 12 );
        for( size_t i = 0; i < 12; ++i )
        {
            auto const & log = report->logs[i];
            REQUIRE( log.size() == sizeof( fw_logs::fw_log_binary ) );
            CHECK( std::equal( log.begin(), log.end(), builder.payload.begin() + i * log.size() ) );
        }
    }
    SECTION( "a cut log record has the size its header tells" )
    {
        auto report = reader.read( report_builder( LOGS ).log( 400, 0x11 ).build(), START );
        REQUIRE( report );
        REQUIRE( report->logs.size() == 1 );
        CHECK( report->logs[0].size() == sizeof( fw_logs::extended_fw_log_binary ) + 400 );
        CHECK( report->logs[0][PAYLOAD_SIZE - 1] == 0x11 );
        CHECK( report->logs[0][PAYLOAD_SIZE] == 0 );
    }
    SECTION( "bytes that are not a log record are ignored" )
    {
        auto report = reader.read( report_builder( LOGS ).log( 0, 0 ).append( uint32_t( 0 ) ).build(), START );
        REQUIRE( report );
        CHECK( report->logs.size() == 1 );
    }
    SECTION( "temperatures" )
    {
        auto report = reader.read( report_builder( TEMPERATURES ).temperatures( 55, -5, 30, false ).build(), START );
        REQUIRE( report );
        float celsius = 0;
        CHECK( report->get_temperature( RS2_HEALTH_TEMPERATURE_SOC, celsius ) );
        CHECK( celsius == 55 );
        CHECK( report->get_temperature( RS2_HEALTH_TEMPERATURE_PROJECTOR, celsius ) );
        CHECK( celsius == -5 );
        CHECK_FALSE( report->get_temperature( RS2_HEALTH_TEMPERATURE_IMU, celsius ) );
        CHECK( celsius == -5 );
    }
    SECTION( "sequence number and time are those of the camera" )
    {
        auto report = reader.read( report_builder( TEMPERATURES, 255, 4294967295u ).temperatures( 1, 2, 3 ).build(), START );
        REQUIRE( report );
        CHECK( report->sequence() == 255 );
        CHECK( report->time_us() == 4294967295u );
        report = reader.read( report_builder( TEMPERATURES, 0, 999 ).temperatures( 1, 2, 3 ).build(), START + milliseconds( 1 ) );
        REQUIRE( report );
        CHECK( report->sequence() == 0 );
        CHECK( report->time_us() == 999 );
        CHECK( report->timestamp == Catch::Approx( 4294968.295 ).epsilon( 1e-9 ) );
    }
    SECTION( "metrics are raw" )
    {
        auto const raw = report_builder( METRICS ).append( uint64_t( 1 ) ).build();
        auto report = reader.read( raw, START );
        REQUIRE( report );
        CHECK( report->channel == METRICS );
        CHECK( report->data == raw );
    }
}


TEST_CASE( "Malformed health reports", "[health]" )
{
    auto reader = make_reader();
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
    CHECK_THROWS_AS( make_reader().read( raw, START ), invalid_value_exception );
}

TEST_CASE( "Health report of the other supported version", "[health]" )
{
    report_builder builder( TEMPERATURES );
    builder.header.version = REPORT_VERSION;
    CHECK( make_reader().read( builder.temperatures( 1, 2, 3 ).build(), START ) );
}


TEST_CASE( "Lost health reports", "[health]" )
{
    auto reader = make_reader();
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


TEST_CASE( "Health report without data", "[health]" )
{
    auto reader = make_reader();
    REQUIRE( reader.read( report_builder( ERRORS, 0 ).error( 1, 1 ).build(), START ) );
    for( auto const & empty : { report_builder( ERRORS, 3 ).lost( 4 ), report_builder( ERRORS, 5 ).lost( 1 ) } )
    {
        auto report = reader.read( empty.build(), START );
        REQUIRE( report );
        CHECK( report->is_empty() );
        CHECK( report->lost_items == 0 );
        CHECK( report->lost_reports == 0 );
    }

    // What was lost is told with the next report that has data, once
    auto report = reader.read( report_builder( ERRORS, 6 ).error( 1, 1 ).lost( 2 ).build(), START );
    REQUIRE( report );
    CHECK( report->lost_items == 7 );
    CHECK( report->lost_reports == 3 );
    report = reader.read( report_builder( ERRORS, 7 ).error( 1, 1 ).build(), START );
    REQUIRE( report );
    CHECK( report->lost_items == 0 );
    CHECK( report->lost_reports == 0 );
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


TEST_CASE( "Error times", "[health]" )
{
    auto reader = make_reader();
    constexpr double WRAP_MS = 4294967.296;
    reader.read( report_builder( ERRORS, 0, 4294000000u ).error( 1, 4293000000u ).build(), START );

    auto report = reader.read( report_builder( ERRORS, 1, 1000000 )
                                   .error( 1, 4294500000u )  // before the wrap
                                   .error( 2, 900000 )
                                   .error( 3, 1000020 )  // while the report was being built
                                   .build(),
                               START + microseconds( 1967296 ) );
    REQUIRE( report );
    REQUIRE( report->errors.size() == 3 );
    CHECK( report->timestamp == Catch::Approx( WRAP_MS + 1000 ).epsilon( 1e-9 ) );
    CHECK( report->errors[0].timestamp == Catch::Approx( 4294500. ).epsilon( 1e-9 ) );
    CHECK( report->errors[1].timestamp == Catch::Approx( WRAP_MS + 900 ).epsilon( 1e-9 ) );
    CHECK( report->errors[2].timestamp == Catch::Approx( WRAP_MS + 1000.02 ).epsilon( 1e-9 ) );
}
