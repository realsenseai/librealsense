// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "shared-imu-device.h"


namespace librealsense {
namespace health {


// The driver has a control for each health setting and no XU; this unit is how the backend tells them from other controls
const platform::extension_unit GMSL_HEALTH_XU = { 0, 0xF0, 0, {} };

enum gmsl_health_control : uint8_t
{
    GMSL_HEALTH_ENABLE = 1,  // and one more for each channel, in the order of rs2_health_channel
    GMSL_HEALTH_PERIOD = 5,  // the same
    GMSL_HEALTH_LOG_SEVERITY = 9
};


// GMSL: reports are lines of the IMU node, and each setting is a control of it
class gmsl_health_transport : public health_transport
{
public:
    // `is_paused` tells whether the running streams leave no room for reports
    gmsl_health_transport( std::shared_ptr< shared_imu_device > imu, std::function< bool() > is_paused )
        : _imu( std::move( imu ) )
        , _is_paused( std::move( is_paused ) )
    {
    }

    // Whether the driver and the FW have the controls. The device must be powered.
    static bool is_supported( platform::uvc_device & );

    void open( callbacks callbacks ) override { _imu->open_health( std::move( callbacks ) ); }
    void close() noexcept override { _imu->close_health(); }
    void enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity ) override;
    void disable( rs2_health_channel channel ) override;
    bool is_paused() const override { return _is_paused(); }

private:
    // `size` is the one that the driver's control takes
    int32_t get( uint8_t control, int size );
    void set( uint8_t control, int size, int32_t value );

    std::shared_ptr< shared_imu_device > _imu;
    std::function< bool() > _is_paused;
};


}  // namespace health
}  // namespace librealsense
