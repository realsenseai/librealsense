// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-publisher.h"
#include "health-reader.h"
#include "health-transport.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>


namespace librealsense {
namespace health {


struct monitor_timing
{
    std::chrono::milliseconds tick{ 500 };
    std::chrono::milliseconds check_channels{ 2000 };  // for channels that the camera turned off
    std::chrono::milliseconds report_margin{ 300 };    // how late a report may be
    int missed_reports{ 3 };                           // before a channel counts as silent
};


// The health monitor of a camera, over any transport. A thread of its own calls the application, so a slow callback does
// not delay the thread that reads the link.
class health_monitor : public health_publisher
{
public:
    health_monitor( std::unique_ptr< health_transport > transport,
                    error_describer describe_error,
                    monitor_timing timing = {} );
    ~health_monitor() override;

    void start( rs2_health_channel channel, unsigned period_ms ) override;
    void stop( rs2_health_channel channel ) override;
    rs2_health_channel_state get_state( rs2_health_channel channel ) override;
    void set_log_severity( rs2_log_severity severity ) override;
    rs2_log_severity get_log_severity() const override;

    // How many times the channel was turned on, also after the camera turned it off. Tells a restart that the state missed.
    unsigned get_start_count( rs2_health_channel channel ) const;

private:
    struct channel_state
    {
        bool is_on = false;
        unsigned period_ms = 0;
        host_time last_report;  // or when it was turned on
        bool needs_restore = false;  // the camera turned it off
    };

    struct queued_report
    {
        raw_report data;
        host_time arrival;
        bool link_restarted;
    };

    void on_raw_report( const uint8_t * data, size_t size );
    void work();
    void deliver( queued_report const & );
    void on_tick();
    void restore_channels();
    bool is_any_channel_on() const;  // under _state_mutex
    void open_transport();

    std::unique_ptr< health_transport > const _transport;
    monitor_timing const _timing;

    // The base's _mutex is taken before _state_mutex
    report_reader _reader;
    host_time _next_channels_check;
    bool _logged_malformed = false;

    // Never held while calling out, so the reading thread and get_state() don't wait for the application
    mutable std::mutex _state_mutex;
    std::condition_variable _wake;
    bool _is_stopping = false;
    bool _link_restarted = false;
    rs2_log_severity _log_severity = RS2_LOG_SEVERITY_WARN;
    channel_state _channels[CHANNEL_COUNT];
    unsigned _start_counts[CHANNEL_COUNT] = {};  // stop() doesn't reset them
    std::deque< queued_report > _queue;

    std::thread _worker;
};


}  // namespace health
}  // namespace librealsense
