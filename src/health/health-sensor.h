// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-monitor.h"
#include "health-sensor-interface.h"

#include <src/sensor.h>

#include <atomic>
#include <memory>
#include <vector>


namespace librealsense {


// The health channels of a camera, each a stream that can be opened and closed while the others run
class health_sensor
    : public sensor_base
    , public health_sensor_interface
{
public:
    static constexpr unsigned DEFAULT_PERIOD_MS = 1000;

    health_sensor( device * owner, std::unique_ptr< health::health_transport > transport, health::monitor_timing timing = {} );
    ~health_sensor() override;

    // Ends the thread, which may use the other sensors of the device
    void shutdown() { _monitor.shutdown(); }

    std::vector< std::shared_ptr< stream_interface > > const & get_streams() const { return _streams; }

    stream_profiles init_stream_profiles() override;
    stream_profiles const & get_raw_stream_profiles() const override { return initialized_profiles(); }

    void open( const stream_profiles & requests ) override;
    void close() override;
    void close_streams( const stream_profiles & profiles ) override;
    void start( rs2_frame_callback_sptr callback ) override;
    void stop() override;

private:
    class period_option;
    class log_severity_option;

    void set_period( rs2_health_channel channel, unsigned period_ms );
    void start_channels( const stream_profiles & profiles );
    void on_report( health::health_report const & report );

    std::vector< std::shared_ptr< stream_interface > > _streams;  // by channel
    std::atomic< unsigned > _periods_ms[health::CHANNEL_COUNT];  // read without the lock, which a callback may hold for long
    unsigned _unpublished[health::CHANNEL_COUNT] = {};  // reports lost here since the last frame
    health::health_monitor _monitor;                    // its lock guards all the state
};


}  // namespace librealsense
