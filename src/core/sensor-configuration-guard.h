// License: Apache 2.0. See LICENSE file in root directory.
#pragma once

#include <memory>

namespace librealsense
{
    class sensor_base;

    // Optional device-wide admission around a sensor configuration transaction.
    // The lease spans the entire open/start/close, including failure cleanup.
    class sensor_configuration_guard
    {
    public:
        virtual ~sensor_configuration_guard() = default;
        virtual std::shared_ptr< void > acquire( sensor_base &, bool check_configuration ) = 0;
        virtual void verify_after_open() {}
    };
}
