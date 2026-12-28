// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "shared-imu-device.h"

#include <src/core/notification.h>
#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>

#include <algorithm>


namespace librealsense {
namespace health {


namespace {


const char * const TOO_SHORT = "health reports are not available over this GMSL link: its IMU lines are too short";


bool carries_health( platform::stream_profile const & profile )
{
    return size_t( profile.width ) * profile.height >= REPORT_SIZE;
}


bool has_health_controls( platform::uvc_device const & node )
{
    try
    {
        auto const max = node.get_xu_range( GMSL_HEALTH_XU, GMSL_HEALTH_ENABLE, sizeof( uint8_t ) ).max;
        return std::any_of( max.begin(), max.end(), []( uint8_t byte ) { return byte != 0; } );
    }
    catch( std::exception const & e )
    {
        LOG_DEBUG( "No health controls on the IMU node: " << e.what() );
        return false;
    }
}


}  // namespace


std::vector< platform::stream_profile > shared_imu_device::get_profiles() const
{
    auto profiles = super::get_profiles();
    if( std::any_of( profiles.begin(), profiles.end(), carries_health ) && has_health_controls( *this ) )
        profiles.erase( std::remove_if( profiles.begin(),
                                        profiles.end(),
                                        []( platform::stream_profile const & p ) { return ! carries_health( p ); } ),
                        profiles.end() );
    return profiles;
}


void shared_imu_device::commit( platform::stream_profile const & profile, int buffers )
{
    super::probe_and_commit(
        profile,
        [this]( platform::stream_profile p, platform::frame_object f, std::function< void() > continuation )
        { on_buffer( p, f, continuation ); },
        buffers );
    _profile = profile;
    _is_committed = true;
}


void shared_imu_device::run()
{
    if( _is_running )
        return;
    super::stream_on(
        [this]( const notification & n )
        {
            std::lock_guard< std::mutex > lock( _sensor_route_mutex );
            if( _sensor_error_handler )
                _sensor_error_handler( n );
        } );
    super::start_callbacks();
    _is_running = true;
}


void shared_imu_device::shut()
{
    if( ! _is_committed )
        return;
    if( _is_running )
        super::stop_callbacks();
    _is_running = _is_committed = false;
    super::close( _profile );
}


void shared_imu_device::update_power()
{
    auto const needed = _sensor_power == platform::D0 || _is_health_open ? platform::D0 : platform::D3;
    if( super::get_power_state() != needed )
        super::set_power_state( needed );
}


void shared_imu_device::open_health( health_transport::callbacks callbacks )
{
    std::lock_guard< std::mutex > lock( _mutex );
    _is_health_open = true;
    try
    {
        update_power();
        if( ! _is_committed )
        {
            auto const profiles = get_profiles();
            auto const slowest = std::min_element( profiles.begin(),
                                                   profiles.end(),
                                                   []( platform::stream_profile const & a, platform::stream_profile const & b )
                                                   { return a.fps < b.fps; } );
            if( slowest == profiles.end() || ! carries_health( *slowest ) )
                throw not_implemented_exception( TOO_SHORT );
            commit( *slowest, DEFAULT_V4L2_FRAME_BUFFERS );
        }
        else if( ! carries_health( _profile ) )
            throw not_implemented_exception( TOO_SHORT );
        {
            std::lock_guard< std::mutex > route_lock( _health_route_mutex );
            _health_callbacks = std::move( callbacks );
        }
        run();
    }
    catch( ... )
    {
        {
            std::lock_guard< std::mutex > route_lock( _health_route_mutex );
            _health_callbacks = {};
        }
        _is_health_open = false;
        try
        {
            if( ! _is_sensor_open )
                shut();
            update_power();
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "IMU node close failed: " << e.what() );
        }
        throw;
    }
}


void shared_imu_device::close_health() noexcept
{
    try
    {
        std::lock_guard< std::mutex > lock( _mutex );
        {
            std::lock_guard< std::mutex > route_lock( _health_route_mutex );
            _health_callbacks = {};
        }
        _is_health_open = false;
        if( ! _is_sensor_open )
            shut();
        update_power();
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "IMU node close failed: " << e.what() );
    }
}


void shared_imu_device::probe_and_commit( platform::stream_profile profile, platform::frame_callback callback, int buffers )
{
    std::lock_guard< std::mutex > lock( _mutex );
    if( _is_sensor_open )
        throw wrong_api_call_sequence_exception( "the IMU node is already open" );
    if( ! ( _is_committed && _profile == profile ) )
    {
        bool const restart = _is_running;
        auto const signal_restart = [&]
        {
            std::lock_guard< std::mutex > route_lock( _health_route_mutex );
            if( restart && _health_callbacks.on_link_restarted )
                _health_callbacks.on_link_restarted();
        };
        auto const previous = _profile;
        shut();
        try
        {
            commit( profile, buffers );
            if( restart )
                run();
        }
        catch( ... )
        {
            if( restart )
            {
                try
                {
                    shut();
                    commit( previous, DEFAULT_V4L2_FRAME_BUFFERS );
                    run();
                }
                catch( std::exception const & e )
                {
                    LOG_ERROR( "Health reports stopped, the IMU node can't be opened again: " << e.what() );
                }
                signal_restart();
            }
            throw;
        }
        signal_restart();
    }
    std::lock_guard< std::mutex > route_lock( _sensor_route_mutex );
    _sensor_callback = std::move( callback );
    _is_sensor_open = true;
}


void shared_imu_device::stream_on( std::function< void( const notification & ) > error_handler )
{
    std::lock_guard< std::mutex > lock( _mutex );
    {
        std::lock_guard< std::mutex > route_lock( _sensor_route_mutex );
        _sensor_error_handler = std::move( error_handler );
    }
    run();
}


void shared_imu_device::start_callbacks()
{
    std::lock_guard< std::mutex > lock( _sensor_route_mutex );
    _is_sensor_started = true;
}


void shared_imu_device::stop_callbacks()
{
    std::lock_guard< std::mutex > lock( _sensor_route_mutex );
    _is_sensor_started = false;
}


void shared_imu_device::close( platform::stream_profile )
{
    std::lock_guard< std::mutex > lock( _mutex );
    {
        std::lock_guard< std::mutex > route_lock( _sensor_route_mutex );
        _is_sensor_started = false;
        _sensor_callback = nullptr;
        _sensor_error_handler = nullptr;
    }
    _is_sensor_open = false;
    if( ! _is_health_open )
        shut();
}


void shared_imu_device::set_power_state( platform::power_state state )
{
    std::lock_guard< std::mutex > lock( _mutex );
    auto const previous = _sensor_power;
    _sensor_power = state;
    try
    {
        update_power();
    }
    catch( ... )
    {
        _sensor_power = previous;
        throw;
    }
}


platform::power_state shared_imu_device::get_power_state() const
{
    std::lock_guard< std::mutex > lock( _mutex );
    return _sensor_power;
}


void shared_imu_device::on_buffer( platform::stream_profile const & profile,
                                   platform::frame_object const & buffer,
                                   std::function< void() > const & continuation )
{
    auto const data = static_cast< const uint8_t * >( buffer.pixels );
    if( is_health_report( data, buffer.frame_size ) )
    {
        {
            std::lock_guard< std::mutex > lock( _health_route_mutex );
            if( _health_callbacks.on_report )
                _health_callbacks.on_report( data, buffer.frame_size );
        }
        continuation();
        return;
    }
    std::lock_guard< std::mutex > lock( _sensor_route_mutex );
    if( _is_sensor_started && _sensor_callback )
        _sensor_callback( profile, buffer, continuation );
    else
        continuation();
}


}  // namespace health
}  // namespace librealsense
