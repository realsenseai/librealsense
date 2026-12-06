// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "pose-renderer.h"
#include "rendering.h"

#include <cmath>


namespace rs2
{
    namespace
    {
        constexpr int TILE_SIZE = 1024;                  // pixels of the 2D tile texture
        constexpr float TRAJECTORY_STEP = 0.005f;        // m of 3D movement between trajectory points
        constexpr size_t TRAJECTORY_MAX_POINTS = 100000;  // the oldest half is dropped beyond it
        constexpr float FRUSTUM_DEPTH = 0.25f;           // m from the camera to the frustum rectangle
    }


    pose_renderer::camera_shape pose_renderer::get_camera_shape( const device & dev )
    {
        camera_shape shape;
        try
        {
            for( auto && sensor : dev.query_sensors() )
            {
                if( ! sensor.is< depth_sensor >() )
                    continue;
                stream_profile depth;
                for( auto && p : sensor.get_active_streams() )
                    if( p.stream_type() == RS2_STREAM_DEPTH && p.is< video_stream_profile >() )
                        depth = p;
                for( auto && p : sensor.get_stream_profiles() )
                    if( ! depth && p.is_default() && p.stream_type() == RS2_STREAM_DEPTH && p.is< video_stream_profile >() )
                        depth = p;
                if( ! depth )
                    break;
                auto const intr = depth.as< video_stream_profile >().get_intrinsics();
                if( intr.fx > 0.f && intr.fy > 0.f )
                {
                    shape.tan_half_w = intr.width / ( 2.f * intr.fx );
                    shape.tan_half_h = intr.height / ( 2.f * intr.fy );
                }
                break;
            }
        }
        catch( const std::exception & )
        {
            // keep the default field of view
        }
        return shape;
    }


    rs2_vector pose_renderer::to_yaw_pitch_roll( const rs2_quaternion & q )
    {
        // Camera axes (x right, y down, z forward): yaw about y (nose right), pitch about x (nose up), roll about z
        // (right side down)
        float const r02 = 2 * ( q.x * q.z + q.w * q.y );
        float const r10 = 2 * ( q.x * q.y + q.w * q.z ), r11 = 1 - 2 * ( q.x * q.x + q.z * q.z );
        float const r12 = 2 * ( q.y * q.z - q.w * q.x ), r22 = 1 - 2 * ( q.x * q.x + q.y * q.y );
        return { std::atan2( r02, r22 ) * RAD_TO_DEG,
                 std::asin( std::max( -1.f, std::min( 1.f, -r12 ) ) ) * RAD_TO_DEG,
                 std::atan2( r10, r11 ) * RAD_TO_DEG };
    }


    void pose_renderer::upload( const pose_frame & pose )
    {
        // State-only frames (tracker not RUNNING) carry an identity pose; the trajectory restarts with the tracker
        auto const state = pose.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_STATE );
        auto const reset_count = pose.get_frame_metadata( RS2_FRAME_METADATA_TRACKER_RESET_COUNT );
        if( pose.get_frame_number() < _last_number || reset_count != _last_reset_count )
            _trajectory.clear();  // new session (the sequence restarts) or tracker reset
        _last_number = pose.get_frame_number();
        _last_reset_count = reset_count;

        rs2_pose const p = pose.get_pose_data();
        _last_pose = p;
        _running = state == RS2_TRACKER_STATE_RUNNING;
        if( _running
            && ( _trajectory.empty()
                 || std::sqrt( std::pow( p.translation.x - _trajectory.back().x, 2.f )
                               + std::pow( p.translation.y - _trajectory.back().y, 2.f )
                               + std::pow( p.translation.z - _trajectory.back().z, 2.f ) ) > TRAJECTORY_STEP ) )
        {
            if( _trajectory.size() >= TRAJECTORY_MAX_POINTS )
                _trajectory.erase( _trajectory.begin(), _trajectory.begin() + TRAJECTORY_MAX_POINTS / 2 );
            _trajectory.push_back( p.translation );
        }

        // The 2D tile shows the orientation only, drawn like the IMU tile: the reference sphere stays, the camera axes
        // turn with the pose
        glMatrixMode( GL_PROJECTION );
        glPushMatrix();
        glMatrixMode( GL_MODELVIEW );
        glPushMatrix();
        glViewport( 0, 0, TILE_SIZE, TILE_SIZE );
        glClearColor( 0, 0, 0, 1 );
        glClear( GL_COLOR_BUFFER_BIT );

        texture_buffer::set_orientation_tile_projection();
        glMatrixMode( GL_MODELVIEW );
        glLoadIdentity();
        texture_buffer::draw_reference_circles();
        float rotation[16];
        matrix4( p.rotation ).to_column_major( rotation );  // the identity until the tracker runs
        glMultMatrixf( rotation );
        texture_buffer::draw_axes();

        glCopyTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, TILE_SIZE, TILE_SIZE, 0 );
        glMatrixMode( GL_MODELVIEW );
        glPopMatrix();
        glMatrixMode( GL_PROJECTION );
        glPopMatrix();
    }


    bool pose_renderer::get_pose_matrix( float ( &out )[16] ) const
    {
        if( ! _running )
            return false;
        ( matrix4( _last_pose.translation ) * matrix4( _last_pose.rotation ) ).to_column_major( out );
        return true;
    }


    void pose_renderer::set_camera_shape( camera_shape shape )
    {
        _camera_shape = shape;
        _has_camera_shape = true;
    }


    // A wireframe camera: the apex is the camera, the rectangle is ahead of it along +z at the camera's field of view,
    // so the view direction shows
    void pose_renderer::draw_camera_frustum( float depth ) const
    {
        float const w = depth * _camera_shape.tan_half_w, h = depth * _camera_shape.tan_half_h;
        float const corners[4][2] = { { -w, -h }, { w, -h }, { w, h }, { -w, h } };
        glLineWidth( 2 );
        glColor3f( 0.85f, 0.85f, 0.85f );
        glBegin( GL_LINES );
        for( int i = 0; i < 4; ++i )
        {
            auto const & a = corners[i];
            auto const & b = corners[( i + 1 ) % 4];
            glVertex3f( 0.f, 0.f, 0.f );
            glVertex3f( a[0], a[1], depth );
            glVertex3f( a[0], a[1], depth );
            glVertex3f( b[0], b[1], depth );
        }
        glEnd();
    }


    void pose_renderer::draw_trajectory() const
    {
        glLineWidth( 2 );
        glColor3f( 1.f, 1.f, 0.f );
        glBegin( GL_LINE_STRIP );
        for( auto const & t : _trajectory )
            glVertex3f( t.x, t.y, t.z );
        glEnd();
    }


    void pose_renderer::draw_3d( bool frustum ) const
    {
        glDisable( GL_TEXTURE_2D );
        glPushMatrix();
        // The pose origin is the depth sensor origin at the tracker start, where the point cloud is drawn from
        texture_buffer::draw_axes( 0.5f, 1.f );  // origin: thin
        draw_trajectory();
        float current[16];
        if( get_pose_matrix( current ) )
        {
            glMultMatrixf( current );
            texture_buffer::draw_axes( 0.5f, 6.f );  // current position: thick
            if( frustum )
                draw_camera_frustum( FRUSTUM_DEPTH );
        }
        glPopMatrix();
    }
}
