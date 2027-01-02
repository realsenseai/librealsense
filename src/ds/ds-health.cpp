// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "ds-health.h"

#include "ds-device-common.h"
#include <src/backend.h>
#include <src/core/notification.h>
#include <src/health/gmsl-health-transport.h>
#include <src/health/health-monitor.h>
#include <src/health/hid-health-transport.h>
#include <src/uvc-sensor.h>
#include <rsutils/easylogging/easyloggingpp.h>


namespace librealsense {


namespace {


health::error_describer make_error_describer( std::map< int, std::string > const & error_names )
{
    return [&error_names]( int code ) { return ds_notification_decoder( error_names ).decode( code ).description; };
}


}  // namespace


std::shared_ptr< health::health_monitor > create_usb_health_monitor( platform::backend & backend,
                                                                     platform::uvc_device_info const & info,
                                                                     std::map< int, std::string > const & error_names )
{
    using transport_type = health::hid_health_transport;
    auto hid = backend.create_hid_raw_device( info, transport_type::USAGE_PAGE, transport_type::USAGE );
    if( ! hid )
        return {};
    auto transport = std::make_unique< transport_type >( std::move( hid ) );
    if( ! transport->is_supported() )
        return {};
    return std::make_shared< health::health_monitor >( std::move( transport ), make_error_describer( error_names ) );
}


std::shared_ptr< health::health_monitor > create_gmsl_health_monitor( std::shared_ptr< health::shared_imu_device > imu,
                                                                      uvc_sensor & imu_sensor,
                                                                      std::map< int, std::string > const & error_names )
{
    try
    {
        if( ! imu_sensor.invoke_powered( []( platform::uvc_device & node ) { return health::has_health_controls( node ); } ) )
            return {};
    }
    catch( std::exception const & e )
    {
        LOG_WARNING( "No access to the health monitor over GMSL: " << e.what() );
        return {};
    }
    return std::make_shared< health::health_monitor >( std::make_unique< health::gmsl_health_transport >( std::move( imu ) ),
                                                       make_error_describer( error_names ) );
}


health_monitor_interface * ds_health::get()
{
    auto const monitor = _monitor->get();
    _used_monitor = monitor;
    return monitor;
}


unsigned ds_health::get_polling_pause() const
{
    auto const monitor = _used_monitor.load();
    if( ! monitor )
        return 0;
    // Read before the state: a restart in between is then noticed at the next poll
    auto const start_count = monitor->get_start_count( RS2_HEALTH_CHANNEL_ERRORS );
    bool const is_active = monitor->get_state( RS2_HEALTH_CHANNEL_ERRORS ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE;
    return is_active ? start_count : 0;
}


void ds_health::reset()
{
    _used_monitor = nullptr;
    _monitor.reset();
}


}  // namespace librealsense
