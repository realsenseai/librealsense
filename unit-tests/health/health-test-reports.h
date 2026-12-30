// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <src/health/health-report.h>
#include <src/fw-logs/fw-log-data.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>


// Builds the reports that a camera would send
struct report_builder
{
    librealsense::health::report_header header{};
    std::vector< uint8_t > payload;

    explicit report_builder( rs2_health_channel channel, uint8_t sequence = 0, uint32_t time_us = 1000000 )
    {
        header.report_id = librealsense::health::report_id_of( channel );
        header.version = librealsense::health::REPORT_VERSION_D500;
        header.signature = librealsense::health::REPORT_SIGNATURE;
        header.sequence = sequence;
        header.session = 7;
        header.time_us = time_us;
    }

    template< class T >
    report_builder & append( T const & data )
    {
        auto const bytes = reinterpret_cast< const uint8_t * >( &data );
        payload.insert( payload.end(), bytes, bytes + sizeof( data ) );
        return *this;
    }

    report_builder & error( uint8_t code, uint32_t time_us )
    {
        return append( librealsense::health::data_item{ time_us, int8_t( code ), 1 } );
    }

    // A log record of `params_size` bytes after its header, filled with `fill`
    report_builder & log( uint16_t params_size, uint8_t fill )
    {
        librealsense::fw_logs::extended_fw_log_binary log{};
        log.magic_number = 0xA5;
        log.total_params_size_bytes = params_size;
        append( log );
        payload.insert( payload.end(), params_size, fill );
        return *this;
    }

    // A log record of a D400
    report_builder & d400_log( uint16_t event, uint16_t param )
    {
        librealsense::fw_logs::fw_log_binary log{};
        log.magic_number = librealsense::fw_logs::fw_logs_magic_number;
        log.severity = librealsense::health::FW_LOG_ERROR;
        log.event_id = event;
        log.p1 = param;
        log.timestamp = 123456;
        return append( log );
    }

    report_builder & temperatures( int8_t soc, int8_t projector, int8_t imu, bool imu_valid = true )
    {
        librealsense::health::temperatures_payload data{};
        data.temperatures[RS2_HEALTH_TEMPERATURE_SOC] = { header.time_us, soc, 1 };
        data.temperatures[RS2_HEALTH_TEMPERATURE_PROJECTOR] = { header.time_us, projector, 1 };
        data.temperatures[RS2_HEALTH_TEMPERATURE_IMU] = { header.time_us, imu, uint8_t( imu_valid ) };
        return append( data );
    }

    report_builder & lost( uint8_t items )
    {
        header.lost_items = items;
        header.status |= librealsense::health::STATUS_DATA_LOST;
        return *this;
    }

    librealsense::health::raw_report build() const
    {
        auto h = header;
        h.payload_size = uint8_t( std::min( payload.size(), librealsense::health::PAYLOAD_SIZE ) );
        if( payload.empty() )
            h.status |= librealsense::health::STATUS_NO_DATA;
        librealsense::health::raw_report raw{};
        std::memcpy( raw.data(), &h, sizeof( h ) );
        if( h.payload_size )
            std::memcpy( raw.data() + sizeof( h ), payload.data(), h.payload_size );
        return raw;
    }
};


template< class Condition >
bool wait_for( Condition condition, std::chrono::seconds timeout = std::chrono::seconds( 5 ) )
{
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    while( ! condition() )
    {
        if( std::chrono::steady_clock::now() > deadline )
            return false;
        std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
    }
    return true;
}
