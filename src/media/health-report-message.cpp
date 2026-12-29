// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-report-message.h"

#include <src/core/enum-helpers.h>
#include <src/librealsense-exception.h>
#include <rsutils/json.h>
#include <rsutils/string/from.h>
#include <rsutils/string/hexarray.h>
#include <rsutils/string/slice.h>

#include <algorithm>
#include <cmath>


namespace librealsense {


using rsutils::json;
using rsutils::string::hexarray;


namespace {


constexpr char const * HEALTH_FOLDER = "/health/";


}  // namespace


std::string health_report_to_message( health::health_report const & report )
{
    json j;
    j["data"] = hexarray::to_string( { report.data.begin(), report.data.end() } );
    j["time_us"] = std::llround( report.timestamp * 1000 );
    j["lost_items"] = report.lost_items;
    j["lost_reports"] = report.lost_reports;
    for( auto const & error : report.errors )
        j["errors"][std::to_string( error.code )] = error.description;  // the names depend on the camera
    return j.dump();
}


health::health_report health_report_from_message( std::string const & message )
{
    try
    {
        auto const j = json::parse( message );
        auto const hex = j.at( "data" ).get< std::string >();
        auto const bytes = hexarray::from_string( rsutils::string::slice( hex ) ).detach();
        health::raw_report data;
        if( bytes.size() != data.size() )
            throw invalid_value_exception( rsutils::string::from() << bytes.size() << " bytes" );
        std::copy( bytes.begin(), bytes.end(), data.begin() );

        auto const names = j.find( "errors" );
        auto report = health::make_report( data,
                                           j.at( "time_us" ).get< int64_t >(),
                                           [&]( int code )
                                           {
                                               auto const key = std::to_string( code );
                                               return names != j.end() && names->contains( key ) ? names->at( key ).get< std::string >()
                                                                                                 : "Error " + key;
                                           } );
        report.lost_items = j.at( "lost_items" ).get< unsigned >();
        report.lost_reports = j.at( "lost_reports" ).get< unsigned >();
        return report;
    }
    catch( std::exception const & e )
    {
        throw invalid_value_exception( rsutils::string::from() << "bad health report in the file: " << e.what() );
    }
}


std::string health_topic( uint32_t device_index, rs2_health_channel channel )
{
    return rsutils::string::from() << "/device_" << device_index << HEALTH_FOLDER << get_string( channel );
}


bool is_health_topic( std::string const & topic )
{
    return topic.find( HEALTH_FOLDER ) != std::string::npos;
}


std::set< rs2_health_channel > find_health_channels( uint32_t device_index,
                                                     std::function< bool( std::string const & topic ) > const & has_topic )
{
    std::set< rs2_health_channel > channels;
    for( int i = 0; i < RS2_HEALTH_CHANNEL_COUNT; ++i )
        if( has_topic( health_topic( device_index, rs2_health_channel( i ) ) ) )
            channels.insert( rs2_health_channel( i ) );
    return channels;
}


}  // namespace librealsense
