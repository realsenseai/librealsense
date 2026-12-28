// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-protocol.h"

#include <array>
#include <memory>
#include <vector>


namespace librealsense {
namespace health {


using raw_report = std::array< uint8_t, REPORT_SIZE >;


struct error_item
{
    int code;
    uint32_t time_us;  // 32-bit camera clock
};


// The fields of one report, before anything that depends on earlier reports. Throws invalid_value_exception when the
// report is malformed.
class report_parser
{
public:
    explicit report_parser( const raw_report & data );

    rs2_health_channel channel() const { return rs2_health_channel( _header.report_id - FIRST_REPORT_ID ); }
    const report_header & header() const { return _header; }
    bool is_empty() const { return ( _header.status & STATUS_NO_DATA ) || ! _header.payload_size; }

    std::vector< error_item > errors() const;  // the oldest first
    // Each with its own header, as the FW logger gets them
    std::vector< std::vector< uint8_t > > logs() const;
    bool temperature( rs2_health_temperature which, float & celsius ) const;

private:
    const raw_report & _data;
    report_header _header;
};


// A report, with what depends on the ones before it
struct health_report
{
    raw_report data;
    rs2_health_channel channel;
    unsigned long long number = 0;  // the sequence, with its wraps counted
    double timestamp = 0;           // ms
    unsigned lost_reports = 0;
};


}  // namespace health
}  // namespace librealsense
