// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-reader.h"
#include "health-transport.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>


namespace librealsense {
namespace health {


struct monitor_timing
{
    std::chrono::milliseconds tick{ 500 };
    std::chrono::milliseconds check_channels{ 2000 };  // for channels that the camera turned off
};


// Runs the health channels of a camera, over any transport. A thread of its own calls the callback, so a slow application
// does not delay the thread that reads the link.
class health_monitor
{
public:
    using report_callback = std::function< void( health_report const & ) >;

    health_monitor( std::unique_ptr< health_transport > transport, report_callback on_report, monitor_timing timing = {} );
    ~health_monitor();

    // Turns every channel off and ends the thread
    void shutdown();

    // Turns a channel on, or changes the period of one that is on
    void start( rs2_health_channel channel, unsigned period_ms );
    // Once it returns, no report of the channel is delivered
    void stop( rs2_health_channel channel );
    void set_log_severity( rs2_log_severity severity );
    rs2_log_severity get_log_severity() const;

    // Held while the callback runs and by the methods above, which the callback may call
    std::unique_lock< std::recursive_mutex > lock() { return std::unique_lock< std::recursive_mutex >( _mutex ); }

private:
    struct channel_state
    {
        bool is_on = false;
        unsigned period_ms = 0;
        host_time started;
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
    report_callback const _on_report;
    monitor_timing const _timing;

    // Taken before _state_mutex
    std::recursive_mutex _mutex;
    report_reader _reader;
    host_time _next_channels_check;
    bool _logged_malformed = false;

    // Never held while calling out, so the reading thread doesn't wait for the application
    mutable std::mutex _state_mutex;
    std::condition_variable _wake;
    bool _is_stopping = false;
    bool _link_restarted = false;
    bool _is_paused = false;
    rs2_log_severity _log_severity = RS2_LOG_SEVERITY_WARN;
    channel_state _channels[CHANNEL_COUNT];
    std::deque< queued_report > _queue;

    std::thread _worker;
};


}  // namespace health
}  // namespace librealsense
