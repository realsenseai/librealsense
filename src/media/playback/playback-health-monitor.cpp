// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "playback-health-monitor.h"

#include <algorithm>


namespace librealsense {


playback_health_monitor::playback_health_monitor( std::set< rs2_health_channel > recorded_channels,
                                                  std::function< bool() > is_playing,
                                                  std::function< void( bool ) > on_change )
    : _recorded_channels( std::move( recorded_channels ) )
    , _is_playing( std::move( is_playing ) )
    , _on_change( std::move( on_change ) )
{
    for( auto & is_on : _is_on )
        is_on = false;
}


void playback_health_monitor::start( rs2_health_channel channel, unsigned period_ms )
{
    health::check_period( period_ms );
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    _is_on[channel] = true;
    _on_change( true );
}


void playback_health_monitor::stop( rs2_health_channel channel )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    if( ! _is_on[channel].exchange( false ) )
        return;
    _on_change( std::any_of( std::begin( _is_on ), std::end( _is_on ), []( std::atomic< bool > const & is_on ) { return is_on.load(); } ) );
}


rs2_health_channel_state playback_health_monitor::get_state( rs2_health_channel channel )
{
    if( ! _is_on[channel] )
        return RS2_HEALTH_CHANNEL_STATE_OFF;
    if( ! _recorded_channels.count( channel ) )
        return RS2_HEALTH_CHANNEL_STATE_SILENT;
    return _is_playing() ? RS2_HEALTH_CHANNEL_STATE_ACTIVE : RS2_HEALTH_CHANNEL_STATE_PAUSED;
}


void playback_health_monitor::set_log_severity( rs2_log_severity severity )
{
    health::to_fw_log_severity( severity );  // throws
    _log_severity = severity;
}


void playback_health_monitor::play( device_serializer::nanoseconds time, health::health_report report )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    if( ! _is_on[report.channel] || was_played( time, report.channel ) )
        return;
    _next_time[report.channel] = time + device_serializer::nanoseconds( 1 );
    publish( std::move( report ) );
}


bool playback_health_monitor::was_played( device_serializer::nanoseconds time, rs2_health_channel channel )
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    return time < _next_time[channel];
}


void playback_health_monitor::rewind()
{
    std::lock_guard< std::recursive_mutex > lock( _mutex );
    for( auto & next_time : _next_time )
        next_time = device_serializer::nanoseconds( 0 );
}


}  // namespace librealsense
