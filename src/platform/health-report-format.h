// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <cstddef>
#include <cstdint>


namespace librealsense {
namespace platform {


constexpr uint8_t HEALTH_FIRST_REPORT_ID = 4;
constexpr uint8_t HEALTH_LAST_REPORT_ID = 7;
constexpr size_t HEALTH_REPORT_SIZE = 256;
constexpr uint16_t HEALTH_REPORT_SIGNATURE = 0xABCD;


// Tells a health report from the other data on the same link
inline bool is_health_report( const uint8_t * data, size_t size )
{
    return size >= HEALTH_REPORT_SIZE && data[0] >= HEALTH_FIRST_REPORT_ID && data[0] <= HEALTH_LAST_REPORT_ID
        && ( data[2] | data[3] << 8 ) == HEALTH_REPORT_SIGNATURE;
}


}  // namespace platform
}  // namespace librealsense
