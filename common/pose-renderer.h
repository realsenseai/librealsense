// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>

#include <vector>


namespace rs2
{
    // On-device tracker pose (D585): keeps the pose and its trajectory, draws the orientation in the 2D tile and the
    // trajectory and the current pose in the 3D view
    class pose_renderer
    {
    public:
        // The camera's field of view, as the tangents of its half angles
        struct camera_shape
        {
            float tan_half_w = 0.6f;
            float tan_half_h = 0.4f;
        };

        // From the streaming depth profile, or the depth sensor's default profile when depth isn't streaming
        static camera_shape get_camera_shape( const device & dev );

        // Yaw, pitch and roll in degrees, in the order of a head or a vehicle, from the pose rotation
        static rs2_vector to_yaw_pitch_roll( const rs2_quaternion & q );

        // Keeps the pose and extends the trajectory, then draws the orientation into the current texture's frame
        void upload( const pose_frame & pose );

        // The camera's pose in the pose world as a column-major matrix; false until the tracker runs
        bool get_pose_matrix( float ( &out )[16] ) const;

        bool has_camera_shape() const { return _has_camera_shape; }
        void set_camera_shape( camera_shape shape );

        // Trajectory and current pose; the modelview matrix already holds the view
        void draw_3d( bool frustum ) const;

    private:
        void draw_camera_frustum( float depth ) const;
        void draw_trajectory() const;

        std::vector< rs2_vector > _trajectory;
        unsigned long long _last_number = 0;
        rs2_metadata_type _last_reset_count = 0;
        rs2_pose _last_pose = {};
        bool _running = false;
        camera_shape _camera_shape;
        bool _has_camera_shape = false;
    };
}
