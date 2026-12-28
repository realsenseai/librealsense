// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "d500-device.h"
#include "pose-transport.h"
#include "tracker-pose-parser.h"
#include <src/global_timestamp_reader.h>
#include <src/sensor.h>
#include <src/uvc-sensor.h>

#include <condition_variable>
#include <mutex>


namespace librealsense
{
    class d500_pose_sensor;

    // Pose of the on-device tracker. No reader is created when the device has no tracker or no transport for its pose.
    class d500_pose : public virtual d500_device
    {
    public:
        d500_pose( std::shared_ptr< const d500_info > const & );

        void add_pose_stream_if_present( std::vector< std::shared_ptr< stream_interface > > & streams ) const;

    protected:
        // Null when the device has no pose
        std::shared_ptr< d500_pose_sensor > const & get_pose_sensor() const { return _pose_sensor; }

        std::shared_ptr< stream_interface > _pose_stream;

    private:
        friend class d500_pose_sensor;

        // Null when the camera has no pose on the transport
        std::shared_ptr< pose_transport > create_hid_transport( platform::uvc_device_info const & );
        std::shared_ptr< pose_transport > create_mux_transport();

        std::shared_ptr< d500_pose_sensor > _pose_sensor;
    };


    class d500_pose_sensor : public raw_sensor_base
    {
    public:
        static constexpr int POSE_FPS = 200;

        d500_pose_sensor( d500_pose * owner, std::shared_ptr< pose_transport > transport );
        ~d500_pose_sensor() override;

        stream_profiles init_stream_profiles() override;
        void open( const stream_profiles & requests ) override;
        void close() override;
        void start( rs2_frame_callback_sptr callback ) override;
        void stop() override;

        // Pose timestamps follow this option, like the frames of the sensor that serves the pose
        void use_global_time( std::shared_ptr< time_diff_keeper > keeper, std::shared_ptr< global_time_option > enabled );

    private:
        void on_report( const uint8_t * data, size_t size );
        void publish( const pose_tracker::tracker_pose & pose );

        d500_pose * _owner;
        std::shared_ptr< pose_transport > _transport;
        std::shared_ptr< stream_profile_interface > _active_profile;
        std::unique_ptr< global_timestamp_reader > _global_time;   // null: hardware clock only

        // Reader thread state
        pose_tracker::sequence_tracker _sequence;
        std::mutex _first_report_mutex;
        std::condition_variable _first_report_cv;
        std::mutex _publish_mutex;   // no frame is published once stop() has changed the streaming state
        bool _got_report = false;
        bool _logged_errors[int( pose_tracker::parse_status::bad_message ) + 1] = {};
        uint64_t _bad_reports = 0;
    };


    // A UVC raw sensor and the pose reader as one raw sensor, so a single synthetic sensor serves both. Each part
    // opens, starts and closes with its own streams; a part opened while the other streams starts at once.
    class uvc_and_pose_sensor : public raw_sensor_base
    {
    public:
        uvc_and_pose_sensor( std::shared_ptr< uvc_sensor > uvc, std::shared_ptr< d500_pose_sensor > pose, device * owner );

        stream_profiles init_stream_profiles() override;
        void open( const stream_profiles & requests ) override;
        void close() override;
        void close_streams( const stream_profiles & profiles ) override;
        void start( rs2_frame_callback_sptr callback ) override;
        void stop() override;

        void register_metadata( rs2_frame_metadata_value metadata,
                                std::shared_ptr< md_attribute_parser_base > metadata_parser ) const override;
        void register_notifications_callback( rs2_notifications_callback_sptr callback ) override;
        void register_on_open( on_open callback ) override { _uvc->register_on_open( callback ); }
        void prepare_for_bulk_operation() override { _uvc->prepare_for_bulk_operation(); }
        void finished_bulk_operation() override { _uvc->finished_bulk_operation(); }

    private:
        void join( raw_sensor_base & part, const stream_profiles & requests );
        void update_active_streams();

        std::shared_ptr< uvc_sensor > _uvc;
        std::shared_ptr< d500_pose_sensor > _pose;
        rs2_frame_callback_sptr _callback;
    };
}
