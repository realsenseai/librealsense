// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "d500-depth-mapping.h"
#include "d500-pose.h"
#include <src/perception-sensor.h>
#include "core/video.h"
#include <src/nn/nn-info.h>

#include <mutex>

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

        // The stored Custom NN model's description, read when the stream opens; null when not available. A frame
        // generation it doesn't describe has it read again in the background.
        std::shared_ptr< const nn::model_description > get_custom_nn_description( uint32_t frame_generation );

    private:
        friend class d500_perception_sensor;

        // frame_generation: the model of the frame that asked for the read, 0 when the stream opens
        void read_custom_nn_description( uint32_t frame_generation = 0 );

        std::shared_ptr< platform::uvc_device > find_od_device( std::shared_ptr< const d500_info > const &, std::string & port );

    protected:
        std::shared_ptr< stream_interface > _object_detection_stream;
        std::shared_ptr< stream_interface > _custom_nn_stream;
        mutable std::mutex _custom_nn_mutex;
        std::shared_ptr< const nn::model_description > _custom_nn_description;
        uint32_t _custom_nn_reread_generation = 0;
        uint8_t _object_detection_device_idx = 0;
    };

    class d500_perception_sensor : public d500_depth_mapping_sensor,
                                   public perception_sensor
    {
    public:
        explicit d500_perception_sensor( d500_perception * owner, std::shared_ptr< raw_sensor_base > raw_sensor,
                                         std::shared_ptr< stream_interface > object_detection_stream,
                                         std::shared_ptr< stream_interface > pose_stream,
                                         std::shared_ptr< stream_interface > custom_nn_stream );

        stream_profiles init_stream_profiles() override;
        void open( const stream_profiles & requests ) override;
        void close() override;
        stream_profiles get_camera_active_streams() const override;
        void close_streams( const stream_profiles & profiles ) override;
        void start( rs2_frame_callback_sptr callback ) override;
        void stop() override;

        std::string get_depth_mapping_params() const override;
        void set_depth_mapping_params( const std::string & params_json_str ) const override;

    protected:
        d500_perception * _perception;
        std::shared_ptr< stream_interface > _object_detection_stream;
        std::shared_ptr< stream_interface > _pose_stream;
        std::shared_ptr< stream_interface > _custom_nn_stream;
    };
}
