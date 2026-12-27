// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-reader.h"
#include "health-transport.h"

#include <src/core/health-monitor-interface.h>

#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>


// What the callback gets
struct rs2_health_report : librealsense::health::health_report
{
    explicit rs2_health_report( librealsense::health::health_report && report )
        : librealsense::health::health_report( std::move( report ) )
    {
    }
};


namespace librealsense {
namespace health {


struct monitor_timing
{
    std::chrono::milliseconds tick{ 500 };
    std::chrono::milliseconds check_channels{ 2000 };  // for channels that the camera turned off
    std::chrono::milliseconds report_margin{ 300 };    // how late a report may be
};


// The health monitor of a camera, over any transport. A thread of its own calls the application, so a slow callback does
// not delay the thread that reads the link.
class health_monitor : public health_monitor_interface
{
public:
    health_monitor( std::unique_ptr< health_transport > transport,
                    error_describer describe_error,
                    monitor_timing timing = {} );
    ~health_monitor() override;

    void set_callback( rs2_health_callback_sptr callback ) override;
    void start( rs2_health_channel channel, unsigned period_ms ) override;
    void stop( rs2_health_channel channel ) override;
    rs2_health_channel_state get_state( rs2_health_channel channel ) override;
    void set_log_severity( rs2_log_severity severity ) override;
    rs2_log_severity get_log_severity() const override;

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

    // Held by control calls and while the callback runs, so stop() waits for the callback. Recursive because the callback
    // may make control calls. Taken before _state_mutex.
    std::recursive_mutex _mutex;
    report_reader _reader;
    rs2_health_callback_sptr _callback;
    host_time _next_channels_check;
    bool _logged_malformed = false;

    // Never held while calling out, so the reading thread and get_state() don't wait for the application
    mutable std::mutex _state_mutex;
    std::condition_variable _wake;
    bool _is_stopping = false;
    bool _link_restarted = false;
    bool _was_paused = false;
    host_time _last_pause;
    rs2_log_severity _log_severity = RS2_LOG_SEVERITY_WARN;
    channel_state _channels[CHANNEL_COUNT];
    std::deque< queued_report > _queue;

    std::thread _worker;
};


}  // namespace health
}  // namespace librealsense
