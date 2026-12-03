// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <map>

#include "d500-depth-mapping.h"
#include "d500-pose.h"
#include <src/perception-sensor.h>
#include "core/video.h"

namespace librealsense
{
    // Object Detection, the Mapping streams and the pose on one sensor; a stream the device lacks is left out
    // (D585 legacy: OD only)
    class d500_perception : public d500_depth_mapping, public d500_pose
    {
    public:
        d500_perception( std::shared_ptr< const d500_info > const & );

        // `xu_host` is the sensor whose node publishes the inference XU, or null for the OD sensor itself
        std::shared_ptr< synthetic_sensor > create_object_detection_device( std::shared_ptr< context > ctx,
                                                                            std::shared_ptr< platform::multi_pins_uvc_device > od_device,
                                                                            const std::string & physical_port,
                                                                            bool with_object_detection,
                                                                            std::shared_ptr< uvc_sensor > xu_host );

    private:
        std::shared_ptr< platform::uvc_device > find_od_device( std::shared_ptr< const d500_info > const &, std::string & port );

    protected:
        std::shared_ptr< stream_interface > _object_detection_stream;
        uint8_t _object_detection_device_idx = 0;
    };

    class d500_perception_sensor : public d500_depth_mapping_sensor,
                                   public perception_sensor
    {
    public:
        explicit d500_perception_sensor( d500_perception * owner, std::shared_ptr< uvc_sensor > uvc_sensor,
                                         std::shared_ptr< stream_interface > object_detection_stream );

        // The pose reader stays hidden: its profile is offered here and its open, start, stop and close are routed to it
        void attach_pose( std::shared_ptr< d500_pose_sensor > pose );

        stream_profiles init_stream_profiles() override;
        stream_profiles get_active_streams() const override;
        void open( const stream_profiles & requests ) override;
        void close() override;
        void close_streams( const stream_profiles & profiles ) override;
        void start( rs2_frame_callback_sptr callback ) override;
        void stop() override;
        bool is_streaming() const override;
        rs2_frame_callback_sptr get_frames_callback() const override;
        void set_frames_callback( rs2_frame_callback_sptr callback ) override;
        int register_before_streaming_changes_callback( std::function< void( bool ) > callback ) override;
        void unregister_before_start_callback( int token ) override;

        std::string get_depth_mapping_params() const override;
        void set_depth_mapping_params( const std::string & params_json_str ) const override;

    protected:
        std::shared_ptr< stream_interface > _object_detection_stream;

    private:
        void open_perception_streams( const stream_profiles & requests );

        std::shared_ptr< d500_pose_sensor > _pose;
        rs2_frame_callback_sptr _callback;
        std::map< int, int > _pose_slots;  // before-streaming-changes token -> the same callback's token on the pose reader
        bool _started = false;  // start() was called and no stop() or close of everything since
    };
}
