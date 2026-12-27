// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/h/rs_health.h>

#include <cstddef>
#include <cstdint>


namespace librealsense {
namespace health {


constexpr size_t CHANNEL_COUNT = RS2_HEALTH_CHANNEL_COUNT;

// A report ID is the first byte of a report, and also of the HID feature report that controls its channel
constexpr uint8_t FIRST_REPORT_ID = 4;
constexpr uint8_t LAST_REPORT_ID = FIRST_REPORT_ID + CHANNEL_COUNT - 1;

constexpr uint8_t report_id_of( rs2_health_channel channel )
{
    return uint8_t( FIRST_REPORT_ID + channel );
}

constexpr size_t REPORT_SIZE = 256;
constexpr uint16_t REPORT_SIGNATURE = 0xABCD;
// Two numbers for the same layout: D500 sends 2, D400 sends 3 (on D400, 2 was another layout)
constexpr uint8_t REPORT_VERSION_D500 = 2;
constexpr uint8_t REPORT_VERSION = 3;
constexpr uint8_t CONTROL_VERSION = 1;

constexpr unsigned PERIOD_STEP_MS = 100;
constexpr unsigned PERIOD_MIN_MS = 100;
constexpr unsigned PERIOD_MAX_MS = 60 * 60 * 1000;

enum report_status : uint8_t
{
    STATUS_NO_DATA = 0x01,
    STATUS_PARTIAL = 0x02,    // more is queued in the camera
    STATUS_DATA_LOST = 0x04,
    STATUS_TRUNCATED = 0x08,  // a single log record, cut to fit
};

enum fw_log_severity : uint8_t
{
    FW_LOG_INFORMATION = 0,
    FW_LOG_SYSTEM_EVENTS = 1,
    FW_LOG_WARNING = 2,
    FW_LOG_ERROR = 3,
    FW_LOG_CRITICAL = 4,
    FW_LOG_DISABLE = 5,
};

#pragma pack( push, 1 )

struct report_header
{
    uint8_t report_id;
    uint8_t version;
    uint16_t signature;
    uint8_t sequence;
    uint8_t payload_size;
    uint8_t lost_items;  // since the previous report of the channel
    uint8_t status;
    uint16_t session;
    uint32_t time_us;
};

struct data_item
{
    uint32_t time_us;
    int8_t value;
    uint8_t is_valid;
};

struct temperatures_payload
{
    data_item temperatures[RS2_HEALTH_TEMPERATURE_COUNT];
    uint16_t laser_power;
    uint16_t laser_control_value;
    uint8_t projector_mode;
    uint8_t flag_b_self_test;
    uint32_t laser_time_us;
};

struct control_report
{
    uint8_t report_id;
    uint8_t version;
    uint8_t enable;
    uint8_t log_severity;
    uint32_t period_ms;
};

#pragma pack( pop )

static_assert( sizeof( report_header ) == 14, "health report header size" );
static_assert( sizeof( data_item ) == 6, "health data item size" );
static_assert( sizeof( temperatures_payload ) == 28, "health temperatures payload size" );
static_assert( sizeof( control_report ) == 8, "health control report size" );

constexpr size_t PAYLOAD_SIZE = REPORT_SIZE - sizeof( report_header );


// Tells a health report from the other data on the same link
inline bool is_health_report( const uint8_t * data, size_t size )
{
    return size >= REPORT_SIZE && data[0] >= FIRST_REPORT_ID && data[0] <= LAST_REPORT_ID
        && ( data[2] | data[3] << 8 ) == REPORT_SIGNATURE;
}


}  // namespace health
}  // namespace librealsense
