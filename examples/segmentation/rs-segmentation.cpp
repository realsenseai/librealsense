// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <librealsense2/rs.hpp> // Include RealSense Cross Platform API
#include "example.hpp"          // Include short list of convenience functions for rendering
#include <common/cli.h>

#include <array>
#include <chrono>

// Segmentation Example streams color and the RGB segmentation mask of a D585,
// and draws the labels of the mask, colored, on top of the color image

static const float ALPHA = 0.5f;  // opacity of the labels over color
static const std::chrono::seconds MASK_TIMEOUT( 1 );  // hide a mask that stopped updating

// RGBA color of each mask pixel value: 0 is no class and stays transparent, the others are rs2_segmentation_class + 1
static const std::array< std::array< uint8_t, 4 >, RS2_SEGMENTATION_CLASS_COUNT + 1 > LABEL_COLORS = { {
    { 0, 0, 0, 0 },        // no class
    { 0, 255, 0, 255 },    // FLOOR
    { 255, 0, 0, 255 },    // PERSON
    { 0, 0, 255, 255 },    // FORKLIFT
} };

// Names the classes of a RS2_OPTION_SEGMENTATION_CLASS mask
std::string class_names( int mask )
{
    std::string names;
    for( int c = 0; c < RS2_SEGMENTATION_CLASS_COUNT; ++c )
        if( mask & ( 1 << c ) )
            names += std::string( names.empty() ? "" : ", " ) + rs2_segmentation_class_to_string( rs2_segmentation_class( c ) );
    return names;
}

// Colors the labels and uploads them to a texture
void upload_mask( texture & image, const rs2::video_frame & mask, std::vector< uint8_t > & rgba )
{
    auto labels = static_cast< const uint8_t * >( mask.get_data() );
    size_t const count = mask.get_width() * mask.get_height();
    rgba.resize( count * 4 );
    for( size_t i = 0; i < count; ++i )
    {
        auto const & color = LABEL_COLORS[labels[i] < LABEL_COLORS.size() ? labels[i] : 0];
        std::copy( color.begin(), color.end(), &rgba[i * 4] );
    }
    image.upload( rgba.data(), mask.get_width(), mask.get_height() );
}

int main( int argc, char * argv[] ) try
{
    rs2::rum::set_app_name( "rs-segmentation" );
    rs2::cli::flag floor_arg( "floor", "Segment the floor (the default when no class is given)" );
    rs2::cli::flag person_arg( "person", "Segment people" );
    auto settings = rs2::cli( "rs-segmentation example" ).arg( floor_arg ).arg( person_arg ).process( argc, argv );
    int classes = ( floor_arg.getValue() << RS2_SEGMENTATION_CLASS_FLOOR ) | ( person_arg.getValue() << RS2_SEGMENTATION_CLASS_PERSON );
    if( ! classes )
        classes = 1 << RS2_SEGMENTATION_CLASS_FLOOR;

    rs2::context ctx( settings.dump() );
    std::string serial;
    if( ! device_with_streams( ctx, { RS2_STREAM_COLOR, RS2_STREAM_SEGMENTATION }, serial ) )
        return EXIT_SUCCESS;

    rs2::pipeline pipe( ctx );
    rs2::config cfg;
    cfg.enable_device( serial );
    // The camera runs the mask next to color at 640x360 only
    cfg.enable_stream( RS2_STREAM_COLOR, 640, 360, RS2_FORMAT_RGB8, 15 );
    cfg.enable_stream( RS2_STREAM_SEGMENTATION, 640, 360, RS2_FORMAT_Y8, 15 );

    // The class option is locked while the mask streams: set it first, on the Perception sensor
    for( auto && sensor : cfg.resolve( pipe ).get_device().query_sensors() )
    {
        if( ! sensor.supports( RS2_OPTION_SEGMENTATION_CLASS ) )
            continue;
        // The range maximum holds every class the camera supports
        int const supported = int( sensor.get_option_range( RS2_OPTION_SEGMENTATION_CLASS ).max );
        if( classes & ~supported )
            throw std::runtime_error( "This camera segments: " + class_names( supported ) + ". Not supported: " + class_names( classes & ~supported ) );
        sensor.set_option( RS2_OPTION_SEGMENTATION_CLASS, float( classes ) );
    }
    pipe.start( cfg );

    window app( 1280, 720, "RealSense Segmentation Example" );
    texture color_image, mask_image;
    std::vector< uint8_t > rgba;
    unsigned long long mask_number = 0;
    std::chrono::steady_clock::time_point mask_time;

    while( app )
    {
        rs2::frameset frames;
        if( ! pipe.try_wait_for_frames( &frames, 10000 ) )
            throw std::runtime_error( "No frames from the camera for 10 seconds" );
        auto color = frames.get_color_frame();
        rs2::video_frame mask = frames.first( RS2_STREAM_SEGMENTATION );

        // Every frameset has both streams, but repeats the last mask when no new one arrived
        auto const now = std::chrono::steady_clock::now();
        if( mask.get_frame_number() != mask_number )
        {
            mask_number = mask.get_frame_number();
            mask_time = now;
            upload_mask( mask_image, mask, rgba );
        }

        // The mask covers the whole color image: draw it on the same rectangle
        rect r = rect{ 0, 0, app.width(), app.height() }.adjust_ratio( { float( color.get_width() ), float( color.get_height() ) } );
        color_image.render( color, r );
        glEnable( GL_BLEND );
        glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
        if( now - mask_time < MASK_TIMEOUT )
            mask_image.show( r, ALPHA );
        glColor4f( 1.f, 1.f, 1.f, 1.f );
        glDisable( GL_BLEND );
    }
    return EXIT_SUCCESS;
}
catch( const rs2::error & e )
{
    std::cerr << "RealSense error calling " << e.get_failed_function() << "(" << e.get_failed_args() << "):\n    " << e.what() << std::endl;
    return EXIT_FAILURE;
}
catch( const std::exception & e )
{
    std::cerr << e.what() << std::endl;
    return EXIT_FAILURE;
}
