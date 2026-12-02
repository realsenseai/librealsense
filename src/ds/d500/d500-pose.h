// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "d500-device.h"
#include "tracker-pose-parser.h"
#include <src/sensor.h>
#include <src/platform/hid-raw-device.h>

#include <condition_variable>
#include <mutex>


namespace librealsense
{
    class d500_pose_sensor;

    // Pose of the on-device tracker over USB: a pose reader on the vendor HID collection, and the stream rules of
    // the firmware's tracker mode. No sensor is created when the device has no such collection or no tracker.
    // Inherit it after the bases that create the other sensors, so their opens can be checked.
    class d500_pose : public virtual d500_device
    {
    public:
        d500_pose( std::shared_ptr< const d500_info > const & );

        bool is_pose_opened() const;
        void add_pose_stream_if_present( std::vector< std::shared_ptr< stream_interface > > & streams ) const;

    protected:
        // Null when the device has no pose. The Perception sensor serves it; the sensor is added to the device only
        // when there is no Perception sensor to carry it.
        std::shared_ptr< d500_pose_sensor > const & get_pose_sensor() const { return _pose_sensor; }

        std::shared_ptr< stream_interface > _pose_stream;

    private:
        friend class d500_pose_sensor;

        // An open color or depth sensor, closed while tracker mode turns on or off
        struct paused_sensor
        {
            synthetic_sensor * sensor;
            stream_profiles profiles;
            rs2_frame_callback_sptr callback;  // null when it was open but not streaming
        };
        std::vector< paused_sensor > pause_other_streams( bool pose_starting );
        static void resume( std::vector< paused_sensor > const & paused );

        void check_tracker_profiles( const stream_profiles & profiles ) const;
        void check_other_open( const stream_profiles & requests ) const;

        std::shared_ptr< d500_pose_sensor > _pose_sensor;
    };


    class d500_pose_sensor : public sensor_base
    {
    public:
        static constexpr int POSE_FPS = 200;

        d500_pose_sensor( d500_pose * owner, std::shared_ptr< platform::hid_raw_device > hid );
        ~d500_pose_sensor() override;

        stream_profiles init_stream_profiles() override;
        stream_profiles const & get_raw_stream_profiles() const override { return _raw_profiles; }
        void open( const stream_profiles & requests ) override;
        void close() override;
        void start( rs2_frame_callback_sptr callback ) override;
        void stop() override;

        // Writes the tracker-mode power state of the pose feature report; false if the device refuses it
        bool set_tracker_mode( bool on );
        bool is_tracker_mode_on();

    private:
        void on_report( const uint8_t * data, size_t size );
        void publish( const pose_tracker::tracker_pose & pose );
        void close_hid() noexcept;

        d500_pose * _owner;
        std::shared_ptr< platform::hid_raw_device > _hid;
        stream_profiles _raw_profiles;
        std::shared_ptr< stream_profile_interface > _active_profile;

        // Reader thread state
        pose_tracker::sequence_tracker _sequence;
        std::mutex _first_report_mutex;
        std::condition_variable _first_report_cv;
        bool _got_report = false;
        bool _logged_errors[int( pose_tracker::parse_status::bad_message ) + 1] = {};
        uint64_t _bad_reports = 0;
    };
}
