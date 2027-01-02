// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "health-transport.h"

#include <src/platform/uvc-device.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>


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


// The node must be powered
bool has_health_controls( platform::uvc_device const & node );


// The IMU node of a GMSL camera, which also carries the health reports. The IMU sensor uses it as a device of its own,
// and the node streams for as long as the sensor or the health monitor needs it.
class shared_imu_device : public platform::multi_pins_uvc_device
{
    using super = platform::multi_pins_uvc_device;

public:
    explicit shared_imu_device( std::vector< std::shared_ptr< platform::uvc_device > > const & nodes )
        : super( nodes )
    {
    }

    // For the health monitor. Powers the node, which stays powered until close_health().
    void open_health( health_transport::callbacks );
    void close_health() noexcept;

    // For the IMU sensor
    void probe_and_commit( platform::stream_profile, platform::frame_callback, int buffers ) override;
    void stream_on( std::function< void( const notification & ) > error_handler ) override;
    void start_callbacks() override;
    void stop_callbacks() override;
    void close( platform::stream_profile ) override;
    void close_pin( platform::stream_profile profile ) override { close( profile ); }
    void set_power_state( platform::power_state ) override;
    platform::power_state get_power_state() const override;
    // Only the profiles that can carry a health report, on a camera that sends them. The node must be powered.
    std::vector< platform::stream_profile > get_profiles() const override;

private:
    void commit( platform::stream_profile const &, int buffers );
    void run();
    void shut();
    void update_power();
    void release_health() noexcept;
    void on_buffer( platform::stream_profile const &, platform::frame_object const &, std::function< void() > const & );

    // The node. Not taken by the thread that reads it, because closing the node waits for that thread.
    mutable std::mutex _mutex;
    platform::power_state _sensor_power = platform::D3;
    bool _is_sensor_open = false;
    bool _is_health_open = false;
    bool _is_committed = false;
    bool _is_running = false;
    platform::stream_profile _profile{};

    // Where the buffers go. Each is held during its callback, so none runs once it was removed. Taken after _mutex, or
    // without it.
    std::mutex _sensor_route_mutex;
    std::atomic< bool > _is_sensor_started{ false };  // without the mutex, so that a frame callback can stop the sensor
    platform::frame_callback _sensor_callback;
    std::function< void( const notification & ) > _sensor_error_handler;
    std::mutex _health_route_mutex;
    health_transport::callbacks _health_callbacks;
};


}  // namespace health
}  // namespace librealsense
