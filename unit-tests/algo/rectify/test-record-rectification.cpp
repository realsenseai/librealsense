// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

// The D401/D405 dual-RGB rectification filter needs the firmware's IR rectification, which a raw dual-RGB recording has
// no streams to take from: it is recorded with the filter, and playback must get the same one back.

#include "../algo-common.h"
#include <src/context.h>
#include <src/core/pp-block-settings.h>
#include <src/core/recommended-processing-blocks-interface.h>
#include <src/media/ros_factory.h>
#include <src/option.h>
#include <src/proc/dual-rgb-rectify-filter.h>

#include <rsutils/json.h>
#include <cstdio>

using namespace librealsense;
using device_serializer::nanoseconds;

namespace {

std::shared_ptr< processing_block_interface > decimation()
{
    return context::make( "{\"dds\":false}" )->create_pp_block( "Decimation Filter", {} );
}

rsutils::json settings_of( processing_blocks const & blocks )
{
    for( auto & b : blocks )
        if( auto with_settings = std::dynamic_pointer_cast< pp_block_with_settings >( b ) )
            return with_settings->get_settings();
    return {};
}

// Writes a device with one sensor that recommends these filters, and returns the filters read back from the file
processing_blocks record_and_read( processing_blocks const & blocks )
{
    // The build records either .db3 or .bag, and refuses the other
    std::string file = "record-rectification.db3";
    std::shared_ptr< device_serializer::writer > writer;
    try
    {
        std::remove( file.c_str() );
        writer = create_writer_for_file( file, false );
    }
    catch( invalid_value_exception const & )
    {
        file = "record-rectification.bag";
        std::remove( file.c_str() );
        writer = create_writer_for_file( file, false );
    }
    {
        auto device_info = std::make_shared< info_container >();
        device_info->register_info( RS2_CAMERA_INFO_NAME, "D401" );
        auto sensor_info = std::make_shared< info_container >();
        sensor_info->register_info( RS2_CAMERA_INFO_NAME, "Stereo Module" );
        auto options = std::make_shared< options_container >();
        options->register_option( RS2_OPTION_GAIN, std::make_shared< const_value_option >( "gain", 16.f ) );
        device_serializer::snapshot_collection device, sensor;
        device[RS2_EXTENSION_INFO] = device_info;
        sensor[RS2_EXTENSION_INFO] = sensor_info;
        sensor[RS2_EXTENSION_OPTIONS] = options;
        sensor[RS2_EXTENSION_RECOMMENDED_FILTERS] = std::make_shared< recommended_proccesing_blocks_snapshot >( blocks );
        writer->write_device_description( { device, { { 0, sensor } }, {} } );
        writer.reset();
    }
    processing_blocks read;
    {
        auto reader = create_reader_for_file( file, context::make( "{\"dds\":false}" ) );
        auto description = reader->query_device_description( nanoseconds( 0 ) );
        auto snapshot = description.get_sensors_snapshots().at( 0 ).get_sensor_extensions_snapshots().find(
            RS2_EXTENSION_RECOMMENDED_FILTERS );
        read = As< recommended_proccesing_blocks_interface >( snapshot )->get_recommended_processing_blocks();
    }
    std::remove( file.c_str() );
    return read;
}

void check_recording( processing_blocks const & blocks, rsutils::json const & expected )
{
    auto read = record_and_read( blocks );
    REQUIRE( read.size() == blocks.size() );
    for( size_t i = 0; i < blocks.size(); ++i )
        CHECK( read[i]->get_info( RS2_CAMERA_INFO_NAME ) == blocks[i]->get_info( RS2_CAMERA_INFO_NAME ) );
    CHECK( settings_of( read ) == expected );
}

}  // namespace


TEST_CASE( "The firmware rectification is recorded with the dual-RGB filter" )
{
    // Values that do not survive a trip through a few decimal digits
    auto settings = rsutils::json::object();
    settings["krect"] = rsutils::json::array();
    settings["krect"].push_back( { { "width", 640 }, { "height", 480 }, { "fx", 380.123456f }, { "fy", 380.234567f },
                                   { "ppx", 319.345678f }, { "ppy", 239.456789f } } );
    settings["krect"].push_back( { { "width", 1280 }, { "height", 720 }, { "fx", 652.443665f }, { "fy", 652.443665f },
                                   { "ppx", 639.840515f }, { "ppy", 359.133453f } } );
    settings["left-rotation"] = std::vector< float >{ 0.99996156f, -0.00876543f, 0.f, 0.00876543f, 0.99996156f, 0.f, 0.f, 0.f, 1.f };
    settings["right-rotation"] = std::vector< float >{ 0.99999923f, 0.00123456f, 0.f, -0.00123456f, 0.99999923f, 0.f, 0.f, 0.f, 1.f };

    auto filter = std::make_shared< dual_rgb_rectify_filter >( settings );
    REQUIRE( filter->get_settings() == settings );
    check_recording( { decimation(), filter }, settings );
}


TEST_CASE( "A recording without the firmware rectification still plays back with the filter" )
{
    auto filter = std::make_shared< dual_rgb_rectify_filter >( rsutils::json() );
    CHECK( filter->get_settings().is_null() );
    check_recording( { filter }, {} );

    // Settings that make no sense are ignored, like missing ones
    CHECK( dual_rgb_rectify_filter( rsutils::json::object( { { "krect", 5 } } ) ).get_settings().is_null() );
}


TEST_CASE( "Filters without settings record none" )
{
    CHECK( get_recorded_pp_settings( { decimation() } ).empty() );
    CHECK( find_recorded_pp_settings( "", "RGB Rectification" ).is_null() );
    CHECK( find_recorded_pp_settings( "not json", "RGB Rectification" ).is_null() );
}
