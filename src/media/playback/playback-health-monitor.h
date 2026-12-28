// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <src/core/serialization.h>
#include <src/health/health-publisher.h>

#include <atomic>
#include <functional>
#include <set>


namespace librealsense {


// The health monitor of a device that is read from a file. The playback device gives it the reports at their times.
class playback_health_monitor : public health::health_publisher
{
public:
    // `on_change` is called after a channel is started or stopped, with whether any channel is on
    playback_health_monitor( std::set< rs2_health_channel > recorded_channels,
                             std::function< bool() > is_playing,
                             std::function< void( bool is_any_on ) > on_change );

    void start( rs2_health_channel channel, unsigned period_ms ) override;
    void stop( rs2_health_channel channel ) override;
    rs2_health_channel_state get_state( rs2_health_channel channel ) override;
    void set_log_severity( rs2_log_severity severity ) override;
    rs2_log_severity get_log_severity() const override { return _log_severity; }

    bool is_on( rs2_health_channel channel ) const { return _is_on[channel]; }
    void play( device_serializer::nanoseconds time, health::health_report report );
    bool was_played( device_serializer::nanoseconds time, rs2_health_channel channel );
    // The file's position was moved: reports that were already given may come again
    void rewind();

private:
    std::set< rs2_health_channel > const _recorded_channels;
    std::function< bool() > const _is_playing;
    std::function< void( bool ) > const _on_change;
    std::atomic< bool > _is_on[health::CHANNEL_COUNT];
    std::atomic< rs2_log_severity > _log_severity{ RS2_LOG_SEVERITY_WARN };
    // A resumed playback reads the file again from the last frame that was given, which is before the last report
    device_serializer::nanoseconds _next_time[health::CHANNEL_COUNT] = {};
};


}  // namespace librealsense
