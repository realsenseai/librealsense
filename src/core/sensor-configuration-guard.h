// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <memory>

namespace librealsense
{
    class sensor_base;

    // Optional device-wide admission around a sensor configuration transaction.
    // Checking is_opened() alone leaves a race while another sensor is opening;
    // the lease spans open/start/close and their failure cleanup.
    class sensor_configuration_guard
    {
    public:
        virtual ~sensor_configuration_guard() = default;
        virtual std::shared_ptr< void > acquire( sensor_base &, bool check_configuration ) = 0;
        virtual void verify_after_open() {}
    };
}
