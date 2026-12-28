// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <memory>


namespace librealsense {


class device;
class health_sensor;

namespace platform {
class backend;
struct uvc_device_info;
}

namespace health {
class shared_imu_device;
}


// Null when the camera has no health monitor over USB, or the host gives no access to it
std::shared_ptr< health_sensor > create_usb_health_sensor( platform::backend &, platform::uvc_device_info const &, device & owner );

std::shared_ptr< health_sensor > create_gmsl_health_sensor( std::shared_ptr< health::shared_imu_device >, device & owner );


}  // namespace librealsense
