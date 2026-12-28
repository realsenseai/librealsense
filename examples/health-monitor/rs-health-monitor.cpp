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

static void print( rs2::health_frame const & frame )
{
    for( auto && error : frame.get_errors() )
        std::cout << "Error " << error.code << ": " << error.description << std::endl;
    for( auto temperature : TEMPERATURES )
    {
        float celsius;
        if( frame.get_temperature( temperature, celsius ) )
            std::cout << rs2_health_temperature_to_string( temperature ) << " temperature: " << celsius << " C" << std::endl;
    }
    if( frame.get_lost_items() || frame.get_lost_reports() )
        std::cout << "Lost: " << frame.get_lost_items() << " items by the camera, " << frame.get_lost_reports()
                  << " reports on the way" << std::endl;
}

static void save( rs2::health_frame const & frame, std::ostream & csv, std::ostream & raw )
{
    for( auto && error : frame.get_errors() )
        csv << error.timestamp << ",error," << error.code << ",\"" << error.description << "\"\n";
    for( auto temperature : TEMPERATURES )
    {
        float celsius;
        if( frame.get_temperature( temperature, celsius ) )
            csv << frame.get_timestamp() << ",temperature," << celsius << ","
                << rs2_health_temperature_to_string( temperature ) << "\n";
    }
    csv.flush();
    raw.write( static_cast< const char * >( frame.get_data() ), frame.get_data_size() );
    raw.flush();
}

int main( int argc, char * argv[] ) try
{
    rs2::rum::set_app_name( "rs-health-monitor" );

    // Before the sensor, so they outlive its callback
    std::ofstream csv, raw;

    rs2::context ctx;
    rs2::device dev;
    rs2::health_sensor health = rs2::sensor();
    for( auto && d : ctx.query_devices() )
        for( auto && sensor : d.query_sensors() )
            if( ! health && sensor.is< rs2::health_sensor >() )
            {
                dev = d;
                health = sensor;
            }
    if( ! health )
    {
        std::cerr << "No device with a health monitor is connected" << std::endl;
        return EXIT_FAILURE;
    }
    std::string const camera = std::string( dev.get_info( RS2_CAMERA_INFO_NAME ) ) + ", serial number "
                             + dev.get_info( RS2_CAMERA_INFO_SERIAL_NUMBER ) + ", FW "
                             + dev.get_info( RS2_CAMERA_INFO_FIRMWARE_VERSION );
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
            << "camera_time_ms,type,value,name\n";
    }

    health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, 5000 );  // ms
    health.open( { health.get_profile( RS2_HEALTH_CHANNEL_ERRORS ), health.get_profile( RS2_HEALTH_CHANNEL_TEMPERATURES ) } );
    // Called on an SDK thread
    health.start(
        [&]( rs2::frame frame )
        {
            print( frame );
            if( saving )
                save( frame, csv, raw );
        } );

    std::cout << "Press Enter to stop" << std::endl;
    std::cin.get();

    health.stop();
    health.close();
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
