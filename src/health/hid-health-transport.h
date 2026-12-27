// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-transport.h"

#include <src/platform/hid-raw-device.h>

#include <memory>


namespace librealsense {
namespace health {


// USB: reports are input reports of a vendor HID collection, and each channel is controlled by a feature report
class hid_health_transport : public health_transport
{
public:
    static constexpr uint16_t USAGE_PAGE = 0xFF00;
    static constexpr uint16_t USAGE = 0x01;

    explicit hid_health_transport( std::shared_ptr< platform::hid_raw_device > hid )
        : _hid( std::move( hid ) )
    {
    }

    // The collection alone doesn't tell: Linux finds a HID device by its usage page, which other features share
    bool is_supported();

    void open( callbacks ) override;
    void close() noexcept override;
    void enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity ) override;
    void disable( rs2_health_channel channel ) override;
    // A USB reset turns every channel off, and the host's handle stays valid
    bool was_turned_off( rs2_health_channel channel ) override;

private:
    control_report read_control( rs2_health_channel channel );
    bool write_control( control_report const & );

    std::shared_ptr< platform::hid_raw_device > _hid;
};


}  // namespace health
}  // namespace librealsense
