// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "hid-raw-device.h"


namespace librealsense {
namespace platform {


std::shared_ptr< hid_raw_device > create_hid_raw_device( const uvc_device_info &, uint16_t )
{
    return nullptr;
}


}  // namespace platform
}  // namespace librealsense
