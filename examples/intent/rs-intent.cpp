// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// Declares a Global Intent on an intent capable device: its default Depth and Color streams, with the emitter at its
// current value. Then streams them, shows an undeclared stream being refused, and runs a pipeline under an Intent.
// doc/intent.md describes the JSON.

#include <librealsense2/rs.hpp>

#include <atomic>
#include <chrono>
#include <iostream>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

// An Intent stream entry for a profile, in the SDK names the Intent takes
static std::string stream_entry( const rs2::video_stream_profile & p )
{
    std::ostringstream entry;
    entry << "{ \"stream\": \"" << rs2_stream_to_string( p.stream_type() ) << "\", \"index\": " << p.stream_index()
          << ", \"output_format\": \"" << rs2_format_to_string( p.format() ) << "\", \"width\": " << p.width()
          << ", \"height\": " << p.height() << ", \"fps\": " << p.fps() << " }";
    return entry.str();
}

int main( int /*argc*/, char * /*argv*/[] ) try
{
    rs2::rum::set_app_name( "rs-intent" );
    rs2::context ctx;
    rs2::intent_device dev;
    for( auto && d : ctx.query_devices() )
        if( d.is< rs2::intent_device >() )
        {
            dev = d.as< rs2::intent_device >();
            break;
        }
    if( ! dev )
    {
        std::cerr << "No intent capable device is connected" << std::endl;
        return EXIT_FAILURE;
    }
    std::cout << dev.get_info( RS2_CAMERA_INFO_NAME ) << ", current Intent (with none set, the bound controls at their "
              << "current values):\n" << dev.get_intent() << "\n\n";

    // The default Depth and Color profiles, with the sensor serving them. Every stream not listed is disabled.
    std::vector< std::pair< rs2::sensor, std::vector< rs2::stream_profile > > > declared;
    std::set< rs2_stream > taken;
    for( auto && sensor : dev.query_sensors() )
    {
        std::vector< rs2::stream_profile > profiles;
        for( auto && p : sensor.get_stream_profiles() )
            if( p.is_default() && ( p.stream_type() == RS2_STREAM_DEPTH || p.stream_type() == RS2_STREAM_COLOR )
                && taken.insert( p.stream_type() ).second )
                profiles.push_back( p );
        if( ! profiles.empty() )
            declared.emplace_back( sensor, profiles );
    }

    std::ostringstream intent;
    intent << "{ \"sensors\": [";
    for( size_t i = 0; i < declared.size(); ++i )
    {
        rs2::sensor & sensor = declared[i].first;
        intent << ( i ? ",\n" : "\n" ) << "  { \"sensor\": \"" << sensor.get_info( RS2_CAMERA_INFO_NAME ) << "\",\n    \"streams\": [";
        for( size_t k = 0; k < declared[i].second.size(); ++k )
            intent << ( k ? ", " : " " ) << stream_entry( declared[i].second[k].as< rs2::video_stream_profile >() );
        intent << " ]";
        // A bound control is declared with the value it has when streams start: the Intent does not change it
        if( sensor.is< rs2::depth_sensor >() && sensor.supports( RS2_OPTION_EMITTER_ON_OFF ) )
            intent << ",\n    \"controls\": [ { \"option\": \"" << rs2_option_to_string( RS2_OPTION_EMITTER_ON_OFF )
                   << "\", \"value\": " << sensor.get_option( RS2_OPTION_EMITTER_ON_OFF ) << " } ]";
        intent << " }";
    }
    intent << " ] }";
    std::cout << "Declaring:\n" << intent.str() << "\n\n";

    dev.validate_intent( intent.str() );  // optional: set_intent() runs the same checks
    dev.set_intent( intent.str() );
    std::cout << "Intent set, as the device returns it:\n" << dev.get_intent() << "\n\n";

    std::atomic< int > frames( 0 );
    for( auto & d : declared )
    {
        d.first.open( d.second );
        d.first.start( [&]( rs2::frame ) { ++frames; } );
    }
    std::this_thread::sleep_for( std::chrono::seconds( 2 ) );
    for( auto & d : declared )
    {
        d.first.stop();
        d.first.close();
    }
    std::cout << "Streamed " << frames << " frames of the declared streams\n";

    // A stream the Intent does not declare is refused
    rs2::depth_sensor depth = dev.first< rs2::depth_sensor >();
    for( auto && p : depth.get_stream_profiles() )
        if( p.stream_type() == RS2_STREAM_INFRARED )
        {
            try
            {
                depth.open( p );
                depth.close();
            }
            catch( const rs2::error & e )
            {
                std::cout << "Opening " << p.stream_name() << ": " << e.what() << "\n";
            }
            break;
        }
    dev.clear_intent();

    // A pipeline can declare the streams it resolved: start() sets the Intent and stop() clears it
    rs2::config cfg;
    cfg.enable_device( dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) );
    cfg.enable_stream( RS2_STREAM_DEPTH );
    cfg.set_as_intent( true );
    rs2::pipeline pipe( ctx );
    pipe.start( cfg );
    for( int i = 0; i < 30; ++i )
        pipe.wait_for_frames();
    pipe.stop();
    std::cout << "Pipeline streamed 30 framesets under its own Intent; Intent set now: " << std::boolalpha
              << dev.is_intent_set() << std::endl;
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
