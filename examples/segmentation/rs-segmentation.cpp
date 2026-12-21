// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include <librealsense2/rs.hpp> // Include RealSense Cross Platform API
#include "example.hpp"          // Include short list of convenience functions for rendering
#include <common/cli.h>

#include <array>

// Segmentation Example streams color and the RGB segmentation mask of a D585,
// and draws the labels of the mask, colored, on top of the color image

static const float ALPHA = 0.5f;  // opacity of the labels over color

// RGBA color of each rs2_segmentation_label; NONE stays transparent
static const std::array< std::array< uint8_t, 4 >, RS2_SEGMENTATION_LABEL_COUNT > LABEL_COLORS = { {
    { 0, 0, 0, 0 },        // NONE
    { 0, 255, 0, 255 },    // FLOOR
    { 255, 0, 0, 255 },    // PERSON
    { 0, 0, 255, 255 },    // FORKLIFT
} };

// Names the classes of RS2_SEGMENTATION_CLASS_* flags: flag bit n is label n + 1
std::string class_names( int flags )
{
    std::string names;
    for( int label = RS2_SEGMENTATION_LABEL_FLOOR; label < RS2_SEGMENTATION_LABEL_COUNT; ++label )
        if( flags & ( 1 << ( label - 1 ) ) )
            names += std::string( names.empty() ? "" : ", " ) + rs2_segmentation_label_to_string( rs2_segmentation_label( label ) );
    return names;
}

// Colors the labels and uploads them to an OpenGL texture
void upload_mask( GLuint texture, const rs2::video_frame & mask, std::vector< uint8_t > & rgba )
{
    auto labels = static_cast< const uint8_t * >( mask.get_data() );
    size_t const count = mask.get_width() * mask.get_height();
    rgba.resize( count * 4 );
    for( size_t i = 0; i < count; ++i )
    {
        auto const & color = LABEL_COLORS[labels[i] < LABEL_COLORS.size() ? labels[i] : 0];
        std::copy( color.begin(), color.end(), &rgba[i * 4] );
    }
    glBindTexture( GL_TEXTURE_2D, texture );
    glTexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, mask.get_width(), mask.get_height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data() );
    // Scale the mask to the window with nearest neighbor, so no label is blended into another
    glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
    glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
    glBindTexture( GL_TEXTURE_2D, 0 );
}

// Draws a texture over the whole of r, at the given opacity
void draw_texture( GLuint texture, const rect & r, float alpha )
{
    set_viewport( r );
    glEnable( GL_BLEND );
    glBlendFunc( GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA );
    glBindTexture( GL_TEXTURE_2D, texture );
    glColor4f( 1.f, 1.f, 1.f, alpha );
    glEnable( GL_TEXTURE_2D );
    glBegin( GL_QUADS );
    glTexCoord2f( 0, 0 ); glVertex2f( 0, 0 );
    glTexCoord2f( 0, 1 ); glVertex2f( 0, r.h );
    glTexCoord2f( 1, 1 ); glVertex2f( r.w, r.h );
    glTexCoord2f( 1, 0 ); glVertex2f( r.w, 0 );
    glEnd();
    glDisable( GL_TEXTURE_2D );
    glBindTexture( GL_TEXTURE_2D, 0 );
    glColor4f( 1.f, 1.f, 1.f, 1.f );
    glDisable( GL_BLEND );
}

int main( int argc, char * argv[] ) try
{
    rs2::rum::set_app_name( "rs-segmentation" );
    rs2::cli::flag floor_arg( "floor", "Segment the floor (the default when no class is given)" );
    rs2::cli::flag person_arg( "person", "Segment people" );
    auto settings = rs2::cli( "rs-segmentation example" ).arg( floor_arg ).arg( person_arg ).process( argc, argv );
    int classes = ( floor_arg.getValue() ? RS2_SEGMENTATION_CLASS_FLOOR : 0 ) | ( person_arg.getValue() ? RS2_SEGMENTATION_CLASS_PERSON : 0 );
    if( ! classes )
        classes = RS2_SEGMENTATION_CLASS_FLOOR;

    rs2::context ctx( settings.dump() );
    std::string serial;
    if( ! device_with_streams( ctx, { RS2_STREAM_COLOR, RS2_STREAM_SEGMENTATION }, serial ) )
        return EXIT_SUCCESS;

    rs2::pipeline pipe( ctx );
    rs2::config cfg;
    cfg.enable_device( serial );
    // The camera runs the mask next to color at 640x360 only
    cfg.enable_stream( RS2_STREAM_COLOR, 640, 360, RS2_FORMAT_RGB8, 30 );
    cfg.enable_stream( RS2_STREAM_SEGMENTATION, RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, RS2_FORMAT_Y8, 30 );

    // The segmentation options are locked while the mask streams: set them first, on the Perception sensor
    for( auto && sensor : cfg.resolve( pipe ).get_device().query_sensors() )
    {
        if( ! sensor.supports( RS2_OPTION_SEGMENTATION_CLASS ) )
            continue;
        sensor.set_option( RS2_OPTION_SEGMENTATION_MODE, RS2_SEGMENTATION_MODE_HIGH_SPEED );
        // The range maximum holds every class the camera supports
        int const supported = int( sensor.get_option_range( RS2_OPTION_SEGMENTATION_CLASS ).max );
        if( classes & ~supported )
            throw std::runtime_error( "This camera segments: " + class_names( supported ) + ". Not supported: " + class_names( classes & ~supported ) );
        sensor.set_option( RS2_OPTION_SEGMENTATION_CLASS, float( classes ) );
    }
    pipe.start( cfg );

    window app( 1280, 720, "RealSense Segmentation Example" );
    texture color_image;
    GLuint mask_texture = 0;
    glGenTextures( 1, &mask_texture );
    std::vector< uint8_t > rgba;

    // Color and the mask come from different sensors and do not always arrive in the same frameset: keep the last of each
    rs2::video_frame color( rs2::frame{} ), mask( rs2::frame{} );
    while( app )
    {
        rs2::frameset frames = pipe.wait_for_frames();
        if( auto f = frames.get_color_frame() )
            color = f;
        if( auto f = frames.first_or_default( RS2_STREAM_SEGMENTATION ) )
        {
            mask = f;
            upload_mask( mask_texture, mask, rgba );
        }
        if( ! color )
            continue;

        // The RGB mask covers the whole color image: draw it on the same rectangle
        rect r = rect{ 0, 0, app.width(), app.height() }.adjust_ratio( { float( color.get_width() ), float( color.get_height() ) } );
        color_image.render( color, r );
        if( mask )
            draw_texture( mask_texture, r, ALPHA );
    }
    glDeleteTextures( 1, &mask_texture );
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
