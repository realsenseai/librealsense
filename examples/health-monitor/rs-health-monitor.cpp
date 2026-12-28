// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

// Prints the errors and the temperatures that the camera sends on its own, until Enter is pressed. No stream is opened.
// With a file name, also saves them: rs-health-monitor health  writes health.csv, to read, and health.bin, the reports as
// the camera sent them.

#include <librealsense2/rs.hpp>

#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <string>

static const rs2_health_temperature TEMPERATURES[]
    = { RS2_HEALTH_TEMPERATURE_SOC, RS2_HEALTH_TEMPERATURE_PROJECTOR, RS2_HEALTH_TEMPERATURE_IMU };

static void print( rs2::health_report const & report )
{
    std::cout << rs2_health_channel_to_string( report.get_channel() ) << " report " << report.get_sequence_number() << " at "
              << report.get_report_time() << " us" << std::endl;
    for( auto && error : report.get_errors() )
        std::cout << "Error " << error.code << ": " << error.description << std::endl;
    for( auto temperature : TEMPERATURES )
    {
        float celsius;
        if( report.get_temperature( temperature, celsius ) )
            std::cout << rs2_health_temperature_to_string( temperature ) << " temperature: " << celsius << " C" << std::endl;
    }
    if( report.get_lost_items() || report.get_lost_reports() )
        std::cout << "Lost: " << report.get_lost_items() << " items by the camera, " << report.get_lost_reports()
                  << " reports on the way" << std::endl;
}

static void save( rs2::health_report const & report, std::ostream & csv, std::ostream & raw )
{
    auto const sequence_and_time = std::to_string( report.get_sequence_number() ) + "," + std::to_string( report.get_report_time() );
    for( auto && error : report.get_errors() )
        csv << error.timestamp << "," << sequence_and_time << ",error," << error.code << ",\"" << error.description << "\"\n";
    for( auto temperature : TEMPERATURES )
    {
        float celsius;
        if( report.get_temperature( temperature, celsius ) )
            csv << report.get_timestamp() << "," << sequence_and_time << ",temperature," << celsius << ","
                << rs2_health_temperature_to_string( temperature ) << "\n";
    }
    csv.flush();
    raw.write( reinterpret_cast< const char * >( report.get_data() ), report.get_data_size() );
    raw.flush();
}

int main( int argc, char * argv[] ) try
{
    rs2::rum::set_app_name( "rs-health-monitor" );

    // Before the device, so they outlive its callback
    std::ofstream csv, raw;

    rs2::context ctx;
    rs2::health_monitor health;
    for( auto && dev : ctx.query_devices() )
    {
        health = rs2::health_monitor( dev );
        if( health )
            break;
    }
    if( ! health )
    {
        std::cerr << "No device with a health monitor is connected" << std::endl;
        return EXIT_FAILURE;
    }
    std::string const camera = std::string( health.get_info( RS2_CAMERA_INFO_NAME ) ) + ", serial number "
                             + health.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) + ", FW "
                             + health.get_info( RS2_CAMERA_INFO_FIRMWARE_VERSION );
    std::cout << camera << std::endl;

    bool const saving = argc > 1;
    if( saving )
    {
        std::string const name = argv[1];
        csv.open( name + ".csv" );
        raw.open( name + ".bin", std::ios::binary );
        if( ! csv || ! raw )
        {
            std::cerr << "Failed to write to " << name << ".csv and " << name << ".bin" << std::endl;
            return EXIT_FAILURE;
        }
        // The reports carry neither the camera nor a date: their times are ms on the camera's clock
        csv << std::fixed << "# " << camera << ", started at Unix time " << std::time( nullptr ) << "\n"
            << "camera_time_ms,report_sequence,report_time_us,type,value,name\n";
    }

    // Called on an SDK thread
    health.set_callback(
        [&]( rs2::health_report report )
        {
            print( report );
            if( saving )
                save( report, csv, raw );
        } );
    health.start( RS2_HEALTH_CHANNEL_ERRORS );
    health.start( RS2_HEALTH_CHANNEL_TEMPERATURES, 5000 );  // every 5 seconds

    std::cout << "Press Enter to stop" << std::endl;
    std::cin.get();

    health.stop( RS2_HEALTH_CHANNEL_TEMPERATURES );
    health.stop( RS2_HEALTH_CHANNEL_ERRORS );
    return EXIT_SUCCESS;
}
catch( const rs2::error & e )
{
    std::cerr << "RealSense error calling " << e.get_failed_function() << "(" << e.get_failed_args() << "):\n    " << e.what()
              << std::endl;
    return EXIT_FAILURE;
}
catch( const std::exception & e )
{
    std::cerr << e.what() << std::endl;
    return EXIT_FAILURE;
}
