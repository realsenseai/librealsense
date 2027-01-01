// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-history.h"
#include "terminal.h"

#include <chrono>
#include <string>
#include <vector>


struct channel_status
{
    rs2_health_channel id;
    rs2_health_channel_state state;
    std::string failure;  // why it did not start, or empty
};


struct camera_status
{
    enum class connection { CONNECTED, DISCONNECTED, RECORDING, RECORDING_ENDED };

    std::string name;
    std::string serial;
    std::string details;
    connection link;
    std::vector< channel_status > channels;
};


std::string name_of( rs2_health_temperature temperature );

std::string to_text( health_event const & event );

// "14:03:27", or the camera's own time for a recording, whose reports have no time of day
std::string to_time_text( health_event const & event, bool is_recording );

// `size.rows` lines of `size.columns`
std::vector< std::string > draw_dashboard( camera_status const & camera, health_history const & history, std::chrono::seconds running,
                                           terminal::dimensions size );
