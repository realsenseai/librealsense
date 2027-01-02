// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "d500-device.h"
#include "d500-options.h"
#include "stream.h"
#include <src/platform/stream-profile.h>

#include <atomic>
#include <memory>
#include <vector>


namespace librealsense
{
    class frame_interface;

    // Supports two color streams on separate USB pins or a shared USB/GMSL carrier in the depth sensor.
    class d500_dual_color : public virtual d500_device
    {
    public:
        d500_dual_color( std::shared_ptr< const d500_info > const & dev_info );


    protected:
        std::shared_ptr< stream_interface > _color_stream_1;
        std::shared_ptr< stream_interface > _color_stream_2;
        // Optional sibling pin when the depth raw endpoint cannot address the RGB PU.
        std::shared_ptr< uvc_sensor > _raw_rgb_ep;
        // Dual RGB Passive Depth mode; null when the firmware does not publish the control.
        std::shared_ptr< passive_depth_mode_option > _passive_depth_mode;

    private:
        // Stream-combination rules for the shared imagers, registered as validators at construction.
        void frame_rates_allowed_or_throw( const stream_profiles & requests ) const;
        static void color_resolutions_allowed_or_throw( const stream_profiles & requests );
        bool color_shares_imagers();
        bool laser_off() const { return ! has_projector() || ( _passive_depth_mode && _passive_depth_mode->is_full_passive() ); }

        void register_color_extrinsics();
        void register_color_metadata();
        void register_passive_depth_option();
        void register_ae_policy_option();
        void register_rectification_option();
        void register_color_options( std::shared_ptr< const d500_info > const & dev_info );
        std::shared_ptr< uvc_sensor > pick_rgb_pu_raw_endpoint(
            std::shared_ptr< const d500_info > const & dev_info,
            const platform::processing_unit & rgb_pu );

        // Stream-id resolver: route color pins (NV12/M420/YUY2) to Color 1 / Color 2 streams, or to both when one
        // pin carries both sources multiplexed. Sets the USB carrier state used by metadata validation and its logical rate.
        void resolve_color_stream( const std::vector< platform::stream_profile > & all,
                                   const platform::stream_profile & p, rs2_stream & type, std::vector< int > & indexes,
                                   uint32_t & logical_fps );
        // Frame resolver for the multiplexed pin: Color 1 / Color 2 from the frame's source index metadata
        bool resolve_color_frame( const frame_interface * frame, int & index );
        static bool is_color_pin( const std::vector< platform::stream_profile > & all, uint32_t pin );

        std::atomic< bool > _warned_no_source_index{ false };
        bool supports_usb_rgb_mux() const;
        bool _usb_shared_rgb_carrier = false;
    };
}
