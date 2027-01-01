// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-report.h"

#include <chrono>


namespace librealsense {
namespace health {


using host_time = std::chrono::steady_clock::time_point;


// Extends the camera's 32-bit microseconds, which wrap every 71.6 minutes, to 64 bits. The host's clock tells how many
// wraps passed, so a long silence is not a problem.
class camera_clock
{
public:
    int64_t extend( uint32_t time_us, uint16_t session, host_time arrival );

private:
    bool _is_set = false;
    uint16_t _session = 0;
    int64_t _reference_us = 0;
    host_time _reference_arrival;
};


// Turns the raw reports, in their order of arrival, into the ones that the application gets
class report_reader
{
public:
    explicit report_reader( error_describer describe_error )
        : _describe_error( std::move( describe_error ) )
    {
    }

    // The camera numbers the reports of a channel from 0 each time the channel is turned on
    void on_channel_started( rs2_health_channel channel );
    // The link that carries the reports was off for a moment. Reports sent meanwhile are not a fault, except for errors,
    // which must not be lost silently.
    void on_link_restarted();

    // Returns null for a report that was sent twice. Throws invalid_value_exception for a malformed one.
    std::unique_ptr< health_report > read( const raw_report & data, host_time arrival );

private:
    struct channel_tracker
    {
        bool has_last = false;
        raw_report last;
        bool expect_restart = false;  // the numbering may still restart at 0
        bool ignore_gap = false;
        // Not told yet, because they were found on empty reports
        unsigned pending_lost_items = 0;
        unsigned pending_lost_reports = 0;
    };

    error_describer _describe_error;
    camera_clock _clock;
    bool _has_session = false;
    uint16_t _session = 0;
    channel_tracker _channels[CHANNEL_COUNT];
};


}  // namespace health
}  // namespace librealsense
