// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-protocol.h"

#include <functional>


namespace librealsense {
namespace health {


// Carries the reports from the camera and the settings to it. The control methods are called by one thread at a time.
class health_transport
{
public:
    // Both are called by the thread that reads the link
    struct callbacks
    {
        std::function< void( const uint8_t * data, size_t size ) > on_report;
        std::function< void() > on_link_restarted;
    };

    virtual ~health_transport() = default;

    // Reports arrive from open() until close(). No callback runs once close() has returned.
    virtual void open( callbacks ) = 0;
    virtual void close() noexcept = 0;

    // Turns a channel on, or changes the settings of one that is on. Throws, with nothing changed, when the camera
    // refuses. The severity is for the logs channel only.
    virtual void enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity ) = 0;
    virtual void disable( rs2_health_channel channel ) = 0;

    // Whether the camera turned the channel off by itself, for a link where it does so
    virtual bool was_turned_off( rs2_health_channel ) { return false; }

    // Whether the running streams leave the camera no room for reports
    virtual bool is_paused() const { return false; }
};


}  // namespace health
}  // namespace librealsense
