// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "d500-health.h"

#include "d500-private.h"
#include <src/backend.h>
#include <src/core/notification.h>
#include <src/ds/ds-device-common.h>
#include <src/health/gmsl-health-transport.h>
#include <src/health/health-monitor.h>
#include <src/health/hid-health-transport.h>


namespace librealsense {


namespace {


std::string describe_error( int code )
{
    // The names that the error polling gives to its notifications
    return ds_notification_decoder( ds::d500_fw_error_report ).decode( code ).description;
}


}  // namespace


std::shared_ptr< health_monitor_interface > create_usb_health_monitor( platform::backend & backend,
                                                                       platform::uvc_device_info const & info )
{
    using transport_type = health::hid_health_transport;
    auto hid = backend.create_hid_raw_device( info, transport_type::USAGE_PAGE, transport_type::USAGE );
    if( ! hid )
        return {};
    auto transport = std::make_unique< transport_type >( std::move( hid ) );
    if( ! transport->is_supported() )
        return {};
    return std::make_shared< health::health_monitor >( std::move( transport ), describe_error );
}


std::shared_ptr< health_monitor_interface > create_gmsl_health_monitor( std::shared_ptr< health::shared_imu_device > imu )
{
    return std::make_shared< health::health_monitor >( std::make_unique< health::gmsl_health_transport >( std::move( imu ) ),
                                                       describe_error );
}


}  // namespace librealsense
