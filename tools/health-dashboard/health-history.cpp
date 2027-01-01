// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-history.h"

#include <algorithm>

using std::chrono::system_clock;


namespace {


constexpr size_t MAX_EVENTS = 1000;
constexpr size_t MAX_SAMPLES = 500;


// Text from the camera must not move the cursor or change colors
std::string printable( std::string text )
{
    std::replace_if( text.begin(), text.end(), []( char c ) { return c < ' ' || c > '~'; }, ' ' );
    text.erase( text.find_last_not_of( ' ' ) + 1 );
    return text;
}


}  // namespace


std::vector< health_event > health_history::add( rs2::health_report const & report, system_clock::time_point arrival,
                                                 log_reader const & read_log )
{
    std::vector< health_event > events;
    double const report_time = report.get_timestamp();

    for( auto const & error : report.get_errors() )
    {
        auto const age = std::chrono::duration< double, std::milli >( report_time - error.timestamp );
        std::string const text = std::to_string( error.code ) + ": " + printable( error.description );
        events.push_back( { health_event::source::CAMERA_ERROR, RS2_LOG_SEVERITY_ERROR, text,
                            arrival - std::chrono::duration_cast< system_clock::duration >( age ), error.timestamp, 1 } );
        ++_errors[text];
        ++_errors_since_clear;
    }
    for( auto const & log : report.get_logs() )
        events.push_back( { health_event::source::FW_LOG, log.get_severity(), printable( read_log( log ) ), arrival, report_time, 1 } );

    bool has_temperature = false;
    for( int i = 0; i < RS2_HEALTH_TEMPERATURE_COUNT; ++i )
    {
        auto const which = rs2_health_temperature( i );
        float celsius;
        if( ! report.get_temperature( which, celsius ) )
            continue;
        has_temperature = true;
        auto & history = _temperatures.insert( { which, { celsius, celsius, celsius, {} } } ).first->second;
        history.last = celsius;
        history.min = std::min( history.min, celsius );
        history.max = std::max( history.max, celsius );
        history.samples.push_back( celsius );
        if( history.samples.size() > MAX_SAMPLES )
            history.samples.pop_front();
    }

    auto & channel = _channels[report.get_channel()];
    channel.items += unsigned( events.size() ) + has_temperature;
    channel.lost_items += report.get_lost_items();
    channel.lost_reports += report.get_lost_reports();

    for( auto const & event : events )
        add_event( event );
    return events;
}


health_event health_history::add_note( std::string const & text, rs2_log_severity severity )
{
    health_event const event{ health_event::source::TOOL, severity, printable( text ), system_clock::now(), 0, 1 };
    add_event( event );
    return event;
}


void health_history::add_event( health_event const & event )
{
    if( ! _events.empty() )
    {
        auto & last = _events.back();
        if( last.from == event.from && last.severity == event.severity && last.text == event.text )
        {
            ++last.repeats;
            last.time = event.time;
            last.camera_time = event.camera_time;
            return;
        }
    }
    _events.push_back( event );
    if( _events.size() > MAX_EVENTS )
        _events.pop_front();
}


void health_history::clear_events()
{
    _events.clear();
    _errors_since_clear = 0;
}
