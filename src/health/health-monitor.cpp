// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-monitor.h"

#include <src/core/enum-helpers.h>
#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <algorithm>


namespace librealsense {
namespace health {


namespace {


constexpr size_t MAX_QUEUED_REPORTS = 256;


fw_log_severity to_fw_log_severity( rs2_log_severity severity )
{
    switch( severity )
    {
    case RS2_LOG_SEVERITY_INFO: return FW_LOG_INFORMATION;
    case RS2_LOG_SEVERITY_WARN: return FW_LOG_WARNING;
    case RS2_LOG_SEVERITY_ERROR: return FW_LOG_ERROR;
    case RS2_LOG_SEVERITY_FATAL: return FW_LOG_CRITICAL;
    case RS2_LOG_SEVERITY_NONE: return FW_LOG_DISABLE;
    default:
        throw invalid_value_exception( rsutils::string::from()
                                       << "the camera can't send FW logs of severity " << get_string( severity ) );
    }
}


}  // namespace


health_monitor::health_monitor( std::unique_ptr< health_transport > transport,
                                error_describer describe_error,
                                monitor_timing timing )
    : _transport( std::move( transport ) )
    , _timing( timing )
    , _reader( std::move( describe_error ) )
{
}


health_monitor::~health_monitor()
{
    {
        std::lock_guard< std::mutex > lock( _state_mutex );
        _is_stopping = true;
    }
    _wake.notify_all();
    if( _worker.joinable() )
        _worker.join();

    if( ! is_any_channel_on() )
        return;
    for( size_t i = 0; i < CHANNEL_COUNT; ++i )
    {
        if( ! _channels[i].is_on )
            continue;
        try
        {
            _transport->disable( rs2_health_channel( i ) );
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "Health channel " << i << " was not turned off: " << e.what() );
        }
    }
    _transport->close();
}


bool health_monitor::is_any_channel_on() const
{
    return std::any_of( std::begin( _channels ), std::end( _channels ), []( channel_state const & c ) { return c.is_on; } );
}


void health_monitor::set_callback( rs2_health_callback_sptr callback )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    _callback.swap( callback );
}


void health_monitor::open_transport()
{
    _transport->open( { [this]( const uint8_t * data, size_t size ) { on_raw_report( data, size ); },
                        [this]
                        {
                            std::lock_guard< std::mutex > lock( _state_mutex );
                            _link_restarted = true;
                        } } );
}


void health_monitor::start( rs2_health_channel channel, unsigned period_ms )
{
    if( period_ms < PERIOD_MIN_MS || period_ms > PERIOD_MAX_MS || period_ms % PERIOD_STEP_MS )
        throw invalid_value_exception( rsutils::string::from()
                                       << "health period of " << period_ms << " ms is not " << PERIOD_MIN_MS << " to "
                                       << PERIOD_MAX_MS << " ms in steps of " << PERIOD_STEP_MS << " ms" );

    std::lock_guard< std::recursive_mutex > lock( _mutex );
    bool const is_first = ! is_any_channel_on();
    // Before this channel is on, or the camera's reset is not recognized
    restore_channels();
    bool const was_on = _channels[channel].is_on && ! _channels[channel].needs_restore;
    if( is_first )
        open_transport();
    try
    {
        _transport->enable( channel, period_ms, to_fw_log_severity( _log_severity ) );
    }
    catch( ... )
    {
        if( is_first )
            _transport->close();
        throw;
    }
    if( ! was_on )
        _reader.on_channel_started( channel );

    host_time const now = std::chrono::steady_clock::now();
    if( is_first )
        _next_channels_check = now + _timing.check_channels;
    {
        std::lock_guard< std::mutex > state_lock( _state_mutex );
        auto & state = _channels[channel];
        state.is_on = true;
        state.period_ms = period_ms;
        state.last_report = now;
        state.needs_restore = false;
    }
    if( ! _worker.joinable() )
        _worker = std::thread( [this] { work(); } );
    _wake.notify_all();
}


void health_monitor::stop( rs2_health_channel channel )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    if( ! _channels[channel].is_on )
        return;
    try
    {
        _transport->disable( channel );
    }
    catch( std::exception const & e )
    {
        // Its reports, if any still come, are dropped
        LOG_WARNING( "Health channel " << get_string( channel ) << " was not turned off in the camera: " << e.what() );
    }
    bool is_last;
    {
        std::lock_guard< std::mutex > state_lock( _state_mutex );
        _channels[channel] = {};
        // They would be taken for reports of the next start
        _queue.erase( std::remove_if( _queue.begin(),
                                      _queue.end(),
                                      [channel]( queued_report const & r ) { return r.data[0] == report_id_of( channel ); } ),
                      _queue.end() );
        is_last = ! is_any_channel_on();
    }
    if( is_last )
        _transport->close();
}


rs2_health_channel_state health_monitor::get_state( rs2_health_channel channel )
{
    bool const is_paused = _transport->is_paused();
    std::lock_guard< std::mutex > lock( _state_mutex );
    auto const & state = _channels[channel];
    if( ! state.is_on )
        return RS2_HEALTH_CHANNEL_STATE_OFF;

    auto const now = std::chrono::steady_clock::now();
    auto const timeout = 3 * ( std::chrono::milliseconds( state.period_ms ) + _timing.report_margin );
    if( now - state.last_report <= timeout )
        return RS2_HEALTH_CHANNEL_STATE_ACTIVE;
    // Reports are not due at once after a pause
    if( is_paused || ( _was_paused && now - _last_pause <= timeout ) )
        return RS2_HEALTH_CHANNEL_STATE_PAUSED;
    return RS2_HEALTH_CHANNEL_STATE_SILENT;
}


void health_monitor::set_log_severity( rs2_log_severity severity )
{
    auto const fw_severity = to_fw_log_severity( severity );
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    restore_channels();
    auto const & logs = _channels[RS2_HEALTH_CHANNEL_LOGS];
    if( logs.is_on )
        _transport->enable( RS2_HEALTH_CHANNEL_LOGS, logs.period_ms, fw_severity );
    std::lock_guard< std::mutex > state_lock( _state_mutex );
    _log_severity = severity;
}


rs2_log_severity health_monitor::get_log_severity() const
{
    std::lock_guard< std::mutex > lock( _state_mutex );
    return _log_severity;
}


void health_monitor::on_raw_report( const uint8_t * data, size_t size )
{
    if( ! is_health_report( data, size ) )
        return;
    queued_report report;
    std::copy( data, data + REPORT_SIZE, report.data.begin() );
    report.arrival = std::chrono::steady_clock::now();
    {
        std::lock_guard< std::mutex > lock( _state_mutex );
        auto & channel = _channels[data[0] - FIRST_REPORT_ID];
        channel.last_report = report.arrival;
        report.link_restarted = _link_restarted;
        _link_restarted = false;
        if( _queue.size() == MAX_QUEUED_REPORTS )
            _queue.pop_front();  // the sequence tells the application
        _queue.push_back( report );
    }
    _wake.notify_all();
}


void health_monitor::work()
{
    host_time next_tick = std::chrono::steady_clock::now() + _timing.tick;
    while( true )
    {
        queued_report report;
        bool has_report = false;
        {
            std::unique_lock< std::mutex > lock( _state_mutex );
            _wake.wait( lock, [this] { return _is_stopping || ! _queue.empty() || is_any_channel_on(); } );
            _wake.wait_until( lock, next_tick, [this] { return _is_stopping || ! _queue.empty(); } );
            if( _is_stopping )
                return;
            if( ! _queue.empty() )
            {
                report = _queue.front();
                _queue.pop_front();
                has_report = true;
            }
        }
        if( has_report )
            deliver( report );
        host_time const now = std::chrono::steady_clock::now();
        if( now >= next_tick )
        {
            on_tick();
            next_tick = now + _timing.tick;
        }
    }
}


void health_monitor::deliver( queued_report const & queued )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    if( queued.link_restarted )
        _reader.on_link_restarted();
    // Another application may have turned on channels that this one did not
    if( ! _channels[queued.data[0] - FIRST_REPORT_ID].is_on )
        return;
    try
    {
        auto report = _reader.read( queued.data, queued.arrival );
        // A copy, because the callback may set another one
        auto const callback = _callback;
        if( report && callback )
            callback->on_report( new rs2_health_report( std::move( *report ) ) );
    }
    catch( invalid_value_exception const & e )
    {
        if( ! _logged_malformed )
            LOG_WARNING( "Health report dropped: " << e.what() << " (logged once)" );
        _logged_malformed = true;
    }
    catch( std::exception const & e )
    {
        LOG_ERROR( "Exception in the health monitor callback: " << e.what() );
    }
    catch( ... )
    {
        LOG_ERROR( "Unknown exception in the health monitor callback" );
    }
}


void health_monitor::on_tick()
{
    if( _transport->is_paused() )
    {
        std::lock_guard< std::mutex > lock( _state_mutex );
        _last_pause = std::chrono::steady_clock::now();
        _was_paused = true;
    }

    std::lock_guard< std::recursive_mutex > lock( _mutex );
    host_time const now = std::chrono::steady_clock::now();
    if( now < _next_channels_check )
        return;
    _next_channels_check = now + _timing.check_channels;
    restore_channels();
}


void health_monitor::restore_channels()
{
    // A reset turns off every channel. One that is off alone was turned off by another application.
    bool is_any_off = false, is_any_still_on = false;
    for( size_t i = 0; i < CHANNEL_COUNT; ++i )
    {
        if( ! _channels[i].is_on )
            continue;
        try
        {
            ( _transport->was_turned_off( rs2_health_channel( i ) ) ? is_any_off : is_any_still_on ) = true;
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "Health channel " << i << " check failed: " << e.what() );  // the other channels tell
        }
    }
    if( is_any_off && ! is_any_still_on )
    {
        if( std::none_of( std::begin( _channels ), std::end( _channels ), []( channel_state const & c ) { return c.needs_restore; } ) )
            LOG_WARNING( "The camera turned its health channels off, probably in a USB reset; turning them on again" );
        for( auto & c : _channels )
            c.needs_restore = c.is_on;
    }

    for( size_t i = 0; i < CHANNEL_COUNT; ++i )
    {
        if( ! _channels[i].needs_restore )
            continue;
        auto const channel = rs2_health_channel( i );
        try
        {
            _transport->enable( channel, _channels[i].period_ms, to_fw_log_severity( _log_severity ) );
            _channels[i].needs_restore = false;
            _reader.on_channel_started( channel );
        }
        catch( std::exception const & e )
        {
            LOG_DEBUG( "Health channel " << get_string( channel ) << " was not turned on again: " << e.what() );
        }
    }
}


}  // namespace health
}  // namespace librealsense
