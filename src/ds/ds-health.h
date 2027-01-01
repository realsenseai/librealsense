// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <rsutils/lazy.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <string>


namespace librealsense {


class health_monitor_interface;
class uvc_sensor;

namespace platform {
class backend;
struct uvc_device_info;
}

namespace health {
class health_monitor;
class shared_imu_device;
}


// `error_names` are the ones that the error polling gives to its notifications. They must outlive the monitor.
// Both return null when the camera has no health monitor, or the host gives no access to it
std::shared_ptr< health::health_monitor > create_usb_health_monitor( platform::backend &,
                                                                     platform::uvc_device_info const &,
                                                                     std::map< int, std::string > const & error_names );
// `imu_sensor` is the one that uses the IMU device
std::shared_ptr< health::health_monitor > create_gmsl_health_monitor( std::shared_ptr< health::shared_imu_device >,
                                                                      uvc_sensor & imu_sensor,
                                                                      std::map< int, std::string > const & error_names );


// The health monitor of a device. The camera is asked for one on first use.
class ds_health
{
public:
    // Null from `create` when the camera has none
    void set( std::function< std::shared_ptr< health::health_monitor >() > create ) { _monitor = std::move( create ); }

    // For the application. Null when the camera has none.
    health_monitor_interface * get();
    // For the error polling: which pause is on, while the errors arrive in health reports; 0 if none
    unsigned get_polling_pause() const;

    void reset();

private:
    rsutils::lazy< std::shared_ptr< health::health_monitor > > _monitor;
    std::atomic< health::health_monitor * > _used_monitor{ nullptr };  // unlike the lazy one, doesn't ask the camera
};


}  // namespace librealsense
