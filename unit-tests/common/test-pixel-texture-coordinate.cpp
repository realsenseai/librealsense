// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <unit-tests/catch.h>
#include <common/pixel-texture-coordinate.h>
#include <librealsense2/hpp/rs_internal.hpp>
#include <librealsense2/hpp/rs_export.hpp>

#include <cstdio>
#include <fstream>
#include <string>
#include <vector>


// The Viewer gives each point of a device cloud (e.g. XYZRGB) the texture coordinate of its own pixel, then exports it
TEST_CASE( "pixel-texture-coordinate/each exported point has the color of its pixel", "[pixel-texture-coordinate]" )
{
    const int W = 8, H = 4;  // not square, so a width / height swap shows
    std::vector< uint8_t > rgb;
    for( int i = 0; i < W * H; ++i )
        rgb.insert( rgb.end(), { uint8_t( i % W * 30 ), uint8_t( i / W * 60 ), uint8_t( 255 - i ) } );

    rs2::software_device dev;
    auto sensor = dev.add_sensor( "Color" );
    rs2_intrinsics intrinsics = { W, H, W / 2.f, H / 2.f, float( W ), float( W ), RS2_DISTORTION_NONE, {} };
    auto profile = sensor.add_video_stream( { RS2_STREAM_COLOR, 0, 0, W, H, 30, 3, RS2_FORMAT_RGB8, intrinsics } );
    rs2::frame_queue queue;
    sensor.open( profile );
    sensor.start( queue );
    sensor.on_video_frame( { rgb.data(), []( void * ) {}, W * 3, 3, 0, RS2_TIMESTAMP_DOMAIN_SYSTEM_TIME, 1, profile } );
    auto color = queue.wait_for_frame();

    rs2::filter make_cloud( [&]( rs2::frame f, rs2::frame_source & source )
    {
        auto points = source.allocate_points( profile.clone( RS2_STREAM_DEPTH, 0, RS2_FORMAT_XYZ32F ), f ).as< rs2::points >();
        auto vertices = const_cast< rs2::vertex * >( points.get_vertices() );
        auto uv = const_cast< rs2::texture_coordinate * >( points.get_texture_coordinates() );
        for( int i = 0; i < W * H; ++i )
        {
            vertices[i] = { float( i ), 0.f, 1.f };
            uv[i] = rs2::pixel_texture_coordinate( i, W, H );
        }
        source.frame_ready( source.allocate_composite_frame( { f, points } ) );
    } );

    const std::string path = "test-pixel-texture-coordinate.ply";
    rs2::save_to_ply exporter( path );
    exporter.set_option( rs2::save_to_ply::OPTION_PLY_MESH, 0.f );
    exporter.set_option( rs2::save_to_ply::OPTION_PLY_BINARY, 0.f );
    exporter.process( make_cloud.process( color ) );

    {
        std::ifstream ply( path );
        std::string line;
        while( std::getline( ply, line ) && line != "end_header" )
            ;
        for( int i = 0; i < W * H; ++i )
        {
            CAPTURE( i );
            float x, y, z;
            int r, g, b;
            REQUIRE( ply >> x >> y >> z >> r >> g >> b );
            CHECK( x == float( i ) );
            CHECK( r == rgb[i * 3] );
            CHECK( g == rgb[i * 3 + 1] );
            CHECK( b == rgb[i * 3 + 2] );
        }
    }
    std::remove( path.c_str() );
}
