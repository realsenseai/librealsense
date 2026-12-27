// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "gmsl-health-transport.h"

#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>


namespace librealsense {
namespace health {


namespace {


constexpr int SWITCH_SIZE = sizeof( uint8_t );
constexpr int PERIOD_SIZE = sizeof( int32_t );


}  // namespace


bool gmsl_health_transport::is_supported( platform::uvc_device & device )
{
    try
    {
        device.get_xu_range( GMSL_HEALTH_XU, GMSL_HEALTH_ENABLE, SWITCH_SIZE );
        return true;
    }
    catch( std::exception const & e )
    {
        LOG_DEBUG( "No health monitor over GMSL: " << e.what() );
        return false;
    }
}


int32_t gmsl_health_transport::get( uint8_t control, int size )
{
    int32_t value = 0;
    if( ! _imu->get_xu( GMSL_HEALTH_XU, control, reinterpret_cast< uint8_t * >( &value ), size ) )
        throw backend_exception( rsutils::string::from() << "failed to read health control " << int( control ) );
    return value;
}


void gmsl_health_transport::set( uint8_t control, int size, int32_t value )
{
    if( ! _imu->set_xu( GMSL_HEALTH_XU, control, reinterpret_cast< const uint8_t * >( &value ), size ) )
        throw backend_exception( rsutils::string::from()
                                 << "the camera refused " << value << " for health control " << int( control ) );
}


void gmsl_health_transport::enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity )
{
    uint8_t const period_control = GMSL_HEALTH_PERIOD + channel;
    bool const has_severity = channel == RS2_HEALTH_CHANNEL_LOGS;
    int32_t const old_period = get( period_control, PERIOD_SIZE );
    int32_t const old_severity = has_severity ? get( GMSL_HEALTH_LOG_SEVERITY, SWITCH_SIZE ) : 0;
    try
    {
        set( period_control, PERIOD_SIZE, period_ms );
        if( has_severity )
            set( GMSL_HEALTH_LOG_SEVERITY, SWITCH_SIZE, severity );
        set( GMSL_HEALTH_ENABLE + channel, SWITCH_SIZE, 1 );
    }
    catch( ... )
    {
        try
        {
            set( period_control, PERIOD_SIZE, old_period );
            if( has_severity )
                set( GMSL_HEALTH_LOG_SEVERITY, SWITCH_SIZE, old_severity );
        }
        catch( std::exception const & e )
        {
            LOG_WARNING( "Health settings were not restored: " << e.what() );
        }
        throw;
    }
}


void gmsl_health_transport::disable( rs2_health_channel channel )
{
    set( GMSL_HEALTH_ENABLE + channel, SWITCH_SIZE, 0 );
}


}  // namespace health
}  // namespace librealsense
