// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// Prints the pose of the on-device tracker (D585 over USB). The firmware runs color and depth for the tracker
// itself, so enabling only the pose is enough; other streams must be color/depth 848x480@30.
// Velocities are in the body (camera) frame; acceleration and mapper confidence are not provided.

#include <librealsense2/rs.hpp>

#include <cmath>
#include <cstdio>
#include <iostream>

int main( int argc, char * argv[] ) try
{
    rs2::config cfg;
    cfg.enable_stream( RS2_STREAM_POSE, RS2_FORMAT_6DOF );
    rs2::pipeline pipe;
    pipe.start( cfg );

    for( int i = 0; i < 2000; ++i )  // ~10 s at 200 Hz
    {
        auto frames = pipe.wait_for_frames();
        auto pf = frames.first_or_default( RS2_STREAM_POSE ).as< rs2::pose_frame >();
        if( ! pf )
            continue;
        auto state = rs2_tracker_state( pf.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_STATE ) );
        auto error = rs2_tracker_error( pf.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_ERROR ) );
        if( i % 20 )  // print at 10 Hz
            continue;
        if( state != RS2_TRACKER_STATE_RUNNING )
        {
            // Until RUNNING, frames still arrive at 200 Hz with an identity pose
            std::printf( "#%llu %s %s\n", pf.get_frame_number(), rs2_tracker_state_to_string( state ),
                         rs2_tracker_error_to_string( error ) );
            continue;
        }
        rs2_pose p = pf.get_pose_data();
        rs2_pose_covariance c = pf.get_pose_covariance();
        // Camera axes: x right, y down, z forward; the world starts at the first pose, gravity along +y
        std::printf( "#%llu t=(%.3f, %.3f, %.3f) m  q=(%.3f, %.3f, %.3f, %.3f)  confidence=%u  sigma_t=%.3f m %s\n",
                     pf.get_frame_number(), p.translation.x, p.translation.y, p.translation.z, p.rotation.x,
                     p.rotation.y, p.rotation.z, p.rotation.w, p.tracker_confidence,
                     c.valid ? std::sqrt( c.pose[0] + c.pose[6] + c.pose[11] ) : 0.f,
                     error != RS2_TRACKER_ERROR_NONE ? rs2_tracker_error_to_string( error ) : "" );
    }
    return EXIT_SUCCESS;
}
catch( const rs2::error & e )
{
    std::cerr << "RealSense error calling " << e.get_failed_function() << "(" << e.get_failed_args() << "):\n    "
              << e.what() << std::endl;
    return EXIT_FAILURE;
}
catch( const std::exception & e )
{
    std::cerr << e.what() << std::endl;
    return EXIT_FAILURE;
}
