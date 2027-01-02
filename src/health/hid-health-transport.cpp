// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "hid-health-transport.h"

#include <src/librealsense-exception.h>
#include <rsutils/easylogging/easyloggingpp.h>
#include <rsutils/string/from.h>

#include <cstring>


namespace librealsense {
namespace health {


bool hid_health_transport::is_supported()
{
    try
    {
        _hid->open();
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "No access to the health monitor over USB: " << e.what() );
        close();
        return false;
    }

    bool supported = false;
    try
    {
        supported = read_control( RS2_HEALTH_CHANNEL_ERRORS ).version == CONTROL_VERSION;
    }
    catch( std::exception const & e )
    {
        LOG_DEBUG( "No health monitor over USB: " << e.what() );
    }
    close();
    return supported;
}


void hid_health_transport::open( callbacks callbacks )
{
    _hid->open();
    try
    {
        _hid->start_reading( callbacks.on_report );
    }
    catch( ... )
    {
        close();
        throw;
    }
}


void hid_health_transport::close() noexcept
{
    try
    {
        if( _hid->is_open() )
            _hid->close();
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "Health HID close failed: " << e.what() );
    }
}


control_report hid_health_transport::read_control( rs2_health_channel channel )
{
    auto const data = _hid->get_feature_report( report_id_of( channel ), sizeof( control_report ) );
    control_report report;
    if( data.size() < sizeof( report ) )
        throw backend_exception( rsutils::string::from() << "health control report of " << data.size() << " bytes" );
    std::memcpy( &report, data.data(), sizeof( report ) );
    return report;
}


bool hid_health_transport::write_control( control_report const & report )
{
    auto const data = reinterpret_cast< const uint8_t * >( &report );
    return _hid->set_feature_report( { data, data + sizeof( report ) } );
}


void hid_health_transport::enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity )
{
    uint8_t const log_severity = channel == RS2_HEALTH_CHANNEL_LOGS ? severity : 0;
    if( ! write_control( { report_id_of( channel ), CONTROL_VERSION, 1, log_severity, period_ms } ) )
        throw backend_exception( rsutils::string::from() << "the camera refused to start health channel " << channel );
}


void hid_health_transport::disable( rs2_health_channel channel )
{
    // Keep the other settings: the camera checks them even when the channel is turned off
    auto report = read_control( channel );
    report.enable = 0;
    if( ! write_control( report ) )
        throw backend_exception( rsutils::string::from() << "the camera refused to stop health channel " << channel );
}


bool hid_health_transport::was_turned_off( rs2_health_channel channel )
{
    return ! read_control( channel ).enable;
}


}  // namespace health
}  // namespace librealsense
