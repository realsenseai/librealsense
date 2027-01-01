// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>

#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>


struct health_event
{
    enum class source { CAMERA_ERROR, FW_LOG, TOOL };

    source from;
    rs2_log_severity severity;
    std::string text;
    std::chrono::system_clock::time_point time;
    double camera_time;  // ms
    unsigned repeats;
};


struct temperature_history
{
    float last, min, max;
    std::deque< float > samples;
};


struct channel_history
{
    unsigned items = 0;  // errors, log records or temperature reports
    unsigned lost_items = 0;
    unsigned lost_reports = 0;
};


// What the camera sent since the tool started
class health_history
{
public:
    using log_reader = std::function< std::string( rs2::firmware_log_message const & ) >;

    // Returns the events of the report. `arrival` gives them a time of day.
    std::vector< health_event > add( rs2::health_report const & report, std::chrono::system_clock::time_point arrival,
                                     log_reader const & read_log );
    health_event add_note( std::string const & text, rs2_log_severity severity );

    void clear_events();

    // An event that repeats right after itself is there once, with the number of times and the last time
    std::deque< health_event > const & events() const { return _events; }
    unsigned errors_since_clear() const { return _errors_since_clear; }
    std::map< std::string, unsigned > const & errors() const { return _errors; }
    std::map< rs2_health_temperature, temperature_history > const & temperatures() const { return _temperatures; }
    channel_history const & channel( rs2_health_channel channel ) const { return _channels[channel]; }

private:
    void add_event( health_event const & event );

    std::deque< health_event > _events;
    std::map< std::string, unsigned > _errors;
    std::map< rs2_health_temperature, temperature_history > _temperatures;
    channel_history _channels[RS2_HEALTH_CHANNEL_COUNT];
    unsigned _errors_since_clear = 0;
};
