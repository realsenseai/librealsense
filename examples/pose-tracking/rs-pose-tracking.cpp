// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// Prints the pose of the on-device tracker (D585 over USB or GMSL). The firmware runs color and depth for the tracker
// itself, so enabling only the pose is enough.
// Velocities are in the body (camera) frame; acceleration and mapper confidence are not provided.
// The pose timestamp is in the domain of the color and depth timestamps (global time by default), for matching.

#include <librealsense2/rs.hpp>
#include "example-utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>

constexpr int PRINT_HZ = 10;
// Translation variances: the diagonal of the first 3x3 block of the 6x6 covariance, stored as its upper triangle row by row
constexpr int COV_TX = 0, COV_TY = 6, COV_TZ = 11;

int main( int argc, char * argv[] ) try
{
    rs2::context ctx;
    std::string serial;
    if( ! device_with_streams( ctx, { RS2_STREAM_POSE }, serial ) )
        return EXIT_SUCCESS;

    rs2::config cfg;
    if( ! serial.empty() )
        cfg.enable_device( serial );
    cfg.enable_stream( RS2_STREAM_POSE, RS2_FORMAT_6DOF );
    rs2::pipeline pipe( ctx );
    pipe.start( cfg );

    long long reset_count = -1;   // none seen yet
    while( true )  // until the user stops it
    {
        auto frames = pipe.wait_for_frames();
        auto pf = frames.first_or_default( RS2_STREAM_POSE ).as< rs2::pose_frame >();
        if( ! pf )
            continue;
        auto state = rs2_tracker_state( pf.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_STATE ) );
        auto error = rs2_tracker_error( pf.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_ERROR ) );
        // The tracker restarted (e.g. when Object Detection or Occupancy opened): poses are in a new world frame
        auto resets = pf.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_RESET_COUNT );
        if( reset_count >= 0 && resets != reset_count )
            std::printf( "#%llu tracker reset: the world frame starts again\n", pf.get_frame_number() );
        reset_count = resets;
        if( pf.get_frame_number() % std::max( 1, pf.get_profile().fps() / PRINT_HZ ) )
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
        std::printf( "#%llu t=(%.3f, %.3f, %.3f) m  q=(%.3f, %.3f, %.3f, %.3f)  confidence=%s  sigma_t=%.3f m %s\n",
                     pf.get_frame_number(), p.translation.x, p.translation.y, p.translation.z, p.rotation.x,
                     p.rotation.y, p.rotation.z, p.rotation.w, rs2_tracker_confidence_to_string( rs2_tracker_confidence( p.tracker_confidence ) ),
                     c.valid ? std::sqrt( c.pose[COV_TX] + c.pose[COV_TY] + c.pose[COV_TZ] ) : 0.f,
                     error != RS2_TRACKER_ERROR_NONE ? rs2_tracker_error_to_string( error ) : "" );
    }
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
