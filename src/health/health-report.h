// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-protocol.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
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

    std::vector< error_item > errors() const;
    // Each with its own header, as the FW logger gets them
    std::vector< std::vector< uint8_t > > logs() const;
    bool temperature( rs2_health_temperature which, float & celsius ) const;

private:
    const raw_report & _data;
    report_header _header;
};


struct health_error
{
    int code;
    std::string description;
    double timestamp;  // ms
};


// A report as the application gets it
struct health_report
{
    raw_report data;
    rs2_health_channel channel;
    double timestamp = 0;  // ms
    unsigned lost_items = 0;
    unsigned lost_reports = 0;
    std::vector< health_error > errors;
    std::vector< std::vector< uint8_t > > logs;

    // As the camera sent them
    uint8_t sequence() const { return report_parser( data ).header().sequence; }
    uint32_t time_us() const { return report_parser( data ).header().time_us; }

    // Such a report only tells that the channel is alive: the application does not get it
    bool is_empty() const { return report_parser( data ).is_empty(); }

    bool get_temperature( rs2_health_temperature which, float & celsius ) const
    {
        return report_parser( data ).temperature( which, celsius );
    }
};


using error_describer = std::function< std::string( int code ) >;

// `report_time_us` is the time in the report's header, extended to 64 bits
health_report make_report( const raw_report & data, int64_t report_time_us, error_describer const & describe_error );


// These throw invalid_value_exception for a value that a camera would refuse
void check_period( unsigned period_ms );
fw_log_severity to_fw_log_severity( rs2_log_severity severity );


}  // namespace health
}  // namespace librealsense
