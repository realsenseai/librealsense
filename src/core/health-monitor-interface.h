// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "extension.h"

#include <librealsense2/hpp/rs_health.hpp>

#include <functional>


namespace librealsense {


namespace health {
struct health_report;
}


// Control of the errors, logs and temperatures that a camera sends on its own
class health_monitor_interface
{
public:
    virtual ~health_monitor_interface() = default;

    virtual void set_callback( rs2_health_callback_sptr callback ) = 0;
    virtual void start( rs2_health_channel channel, unsigned period_ms ) = 0;
    virtual void stop( rs2_health_channel channel ) = 0;
    virtual rs2_health_channel_state get_state( rs2_health_channel channel ) = 0;
    virtual void set_log_severity( rs2_log_severity severity ) = 0;
    virtual rs2_log_severity get_log_severity() const = 0;

    // For the SDK itself, next to the application's callback: gets every report of the channels that are started, those
    // without data too. Once remove_listener() returns, the listener is not called.
    using report_listener = std::function< void( health::health_report const & ) >;
    virtual int add_listener( report_listener listener ) = 0;
    virtual void remove_listener( int id ) = 0;
};

MAP_EXTENSION( RS2_EXTENSION_HEALTH_MONITOR, health_monitor_interface );


}  // namespace librealsense
