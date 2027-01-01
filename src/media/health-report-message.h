// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <src/health/health-report.h>

#include <functional>
#include <set>
#include <string>


namespace librealsense {


// A health report in a recording, the same in every file format: a string message on its channel's topic. It holds the
// report as the camera sent it, and what the SDK found out from the reports before it, which a playback can't after a seek.
std::string health_report_to_message( health::health_report const & );

// Throws invalid_value_exception when the message is not a health report
health::health_report health_report_from_message( std::string const & );

std::string health_topic( uint32_t device_index, rs2_health_channel );

constexpr char const * HEALTH_TOPICS_REGEX = R"RRR(/device_\d+/health/.*)RRR";
bool is_health_topic( std::string const & topic );

std::set< rs2_health_channel > find_health_channels( uint32_t device_index,
                                                     std::function< bool( std::string const & topic ) > const & has_topic );


}  // namespace librealsense
