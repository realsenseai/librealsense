// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <src/core/extension.h>


namespace librealsense {


// Marks the sensor of the health channels, live or from a file
class health_sensor_interface
{
public:
    static constexpr const char * SENSOR_NAME = "Health Monitor";

    virtual ~health_sensor_interface() = default;
};

MAP_EXTENSION( RS2_EXTENSION_HEALTH_SENSOR, librealsense::health_sensor_interface );


}  // namespace librealsense
