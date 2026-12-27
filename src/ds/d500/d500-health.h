// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <memory>


namespace librealsense {


class health_monitor_interface;

namespace platform {
class backend;
struct uvc_device_info;
}


// Null when the camera has no health monitor over USB, or the host gives no access to it
std::shared_ptr< health_monitor_interface > create_usb_health_monitor( platform::backend &,
                                                                       platform::uvc_device_info const & );


}  // namespace librealsense
