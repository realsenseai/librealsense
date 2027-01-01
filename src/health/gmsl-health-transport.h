// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "shared-imu-device.h"


namespace librealsense {
namespace health {


// GMSL: reports are lines of the IMU node, and each setting is a control of it
class gmsl_health_transport : public health_transport
{
public:
    explicit gmsl_health_transport( std::shared_ptr< shared_imu_device > imu )
        : _imu( std::move( imu ) )
    {
    }

    void open( callbacks callbacks ) override { _imu->open_health( std::move( callbacks ) ); }
    void close() noexcept override { _imu->close_health(); }
    void enable( rs2_health_channel channel, unsigned period_ms, fw_log_severity severity ) override;
    void disable( rs2_health_channel channel ) override;

private:
    // `size` is the one that the driver's control takes
    int32_t get( uint8_t control, int size );
    void set( uint8_t control, int size, int32_t value );

    std::shared_ptr< shared_imu_device > _imu;
};


}  // namespace health
}  // namespace librealsense
