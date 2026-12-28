// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-report.h"

#include <src/core/extension.h>
#include <src/frame.h>

#include <memory>
#include <mutex>
#include <string>
#include <vector>


namespace librealsense {


// A raw health report, live or from a file, parsed on first access. The getters throw when it is malformed.
class health_frame : public frame
{
public:
    struct error
    {
        int code;
        std::string description;
        rs2_time_t timestamp;  // ms, on the clock of the frame's timestamp
    };

    health_frame() = default;
    health_frame( health_frame && other );
    health_frame & operator=( health_frame && other );

    unsigned get_lost_items() const { return get_content().lost_items; }
    unsigned get_lost_reports() const;
    std::vector< error > const & get_errors() const { return get_content().errors; }
    std::vector< std::vector< uint8_t > > const & get_logs() const { return get_content().logs; }
    bool get_temperature( rs2_health_temperature which, float & celsius ) const;

private:
    struct content
    {
        unsigned lost_items;
        std::vector< error > errors;
        std::vector< std::vector< uint8_t > > logs;
    };
    content const & get_content() const;
    health::raw_report get_raw() const;

    mutable std::mutex _content_mutex;
    mutable std::unique_ptr< content > _content;
};

MAP_EXTENSION( RS2_EXTENSION_HEALTH_FRAME, librealsense::health_frame );


}  // namespace librealsense
