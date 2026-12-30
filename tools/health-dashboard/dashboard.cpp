// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "dashboard.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>


namespace {


constexpr size_t MAX_WIDTH = 120;
constexpr size_t MIN_WIDTH = 50;
constexpr size_t MIN_HEIGHT = 16;
constexpr size_t NAME_WIDTH = 14;
constexpr size_t BAR_WIDTH = 20;


std::string repeat( const char * text, size_t count )
{
    std::string result;
    while( count-- )
        result += text;
    return result;
}


std::string count_of( unsigned count, std::string const & what )
{
    return std::to_string( count ) + " " + what + ( count == 1 ? "" : "s" );
}


class box
{
public:
    explicit box( size_t width )
        : _width( width )
    {
    }

    void top( std::string const & title ) { border( "╭", title, "╮" ); }
    void section( std::string const & title ) { border( "├", title, "┤" ); }
    void bottom() { border( "╰", "", "╯" ); }

    void line( styled_text const & text )
    {
        lines.push_back( styled_text().add( "│ ", style::DIM ).render( 2 ) + text.render( inner_width() )
                         + styled_text().add( " │", style::DIM ).render( 2 ) );
    }

    void line( styled_text left, styled_text const & right )
    {
        if( left.width() + right.width() < inner_width() )
            line( left.pad_to( inner_width() - right.width() ).add( right ) );
        else
            line( left );
    }

    size_t inner_width() const { return _width - 4; }

    std::vector< std::string > lines;

private:
    void border( const char * left, std::string const & title, const char * right )
    {
        styled_text text;
        text.add( left, style::DIM ).add( "─", style::DIM );
        if( ! title.empty() )
            text.add( " " + title + " ", style::BOLD );
        text.add( repeat( "─", _width - 1 - text.width() ), style::DIM ).add( right, style::DIM );
        lines.push_back( text.render( _width ) );
    }

    size_t _width;
};


styled_text overall_badge( camera_status const & camera, health_history const & history )
{
    auto badge = []( std::string const & text, const char * style ) { return styled_text().add( " " + text + " ", style ); };

    if( camera.link == camera_status::connection::DISCONNECTED )
        return badge( "DISCONNECTED", style::RED_BADGE );
    if( auto const errors = history.errors_since_clear() )
        return badge( errors == 1 ? "1 ERROR" : std::to_string( errors ) + " ERRORS", style::RED_BADGE );
    if( camera.link == camera_status::connection::RECORDING_ENDED )
        return badge( "NO ERRORS RECORDED", style::GREEN_BADGE );
    for( auto const & channel : camera.channels )
    {
        if( channel.id != RS2_HEALTH_CHANNEL_ERRORS )
            continue;
        if( channel.state == RS2_HEALTH_CHANNEL_STATE_ACTIVE )
            return badge( "NO ERRORS", style::GREEN_BADGE );
        if( channel.state == RS2_HEALTH_CHANNEL_STATE_SILENT )
            return badge( "NO REPORTS", style::YELLOW_BADGE );
    }
    return badge( "ERRORS NOT MONITORED", style::YELLOW_BADGE );
}


void draw_channel( box & b, channel_status const & channel, channel_history const & history )
{
    const char * color = style::DIM;
    std::string state = "off";
    switch( channel.state )
    {
    case RS2_HEALTH_CHANNEL_STATE_ACTIVE: color = style::GREEN; state = "active"; break;
    case RS2_HEALTH_CHANNEL_STATE_PAUSED: color = style::YELLOW; state = "paused"; break;
    case RS2_HEALTH_CHANNEL_STATE_SILENT: color = style::YELLOW; state = "no reports"; break;
    default: break;
    }
    if( ! channel.failure.empty() )
    {
        color = style::YELLOW;
        state = "not available";
    }

    std::string const name = channel.id == RS2_HEALTH_CHANNEL_LOGS ? "FW logs" : rs2_health_channel_to_string( channel.id );
    const char * const item = channel.id == RS2_HEALTH_CHANNEL_ERRORS ? "error"
                            : channel.id == RS2_HEALTH_CHANNEL_LOGS   ? "log"
                                                                      : "report";
    styled_text text;
    text.add( "● ", color ).add( name ).pad_to( NAME_WIDTH + 2 ).add( state, color ).pad_to( NAME_WIDTH + 17 );
    if( ! channel.failure.empty() )
        text.add( channel.failure, style::DIM );
    else
        text.add( count_of( history.items, item ) );
    if( history.lost_items )
        text.add( "   " + count_of( history.lost_items, item ) + " dropped by the camera", style::YELLOW );
    if( history.lost_reports )
        text.add( "   " + count_of( history.lost_reports, "report" ) + " lost on the way", style::YELLOW );
    b.line( text );
}


// A bar from 0 to 100 degrees, in steps of an eighth of a character
styled_text temperature_bar( float celsius )
{
    static const char * const PARTS[] = { "", "▏", "▎", "▍", "▌", "▋", "▊", "▉" };
    float const ratio = std::min( std::max( celsius / 100, 0.f ), 1.f );
    size_t const eighths = size_t( std::lround( ratio * BAR_WIDTH * 8 ) );
    styled_text bar;
    bar.add( repeat( "█", eighths / 8 ) + PARTS[eighths % 8], style::CYAN );
    return bar.add( repeat( "·", BAR_WIDTH - bar.width() ), style::DIM );
}


// The last samples, one per character
std::string sparkline( std::deque< float > const & samples, size_t width )
{
    static const char * const LEVELS[] = { "▁", "▂", "▃", "▄", "▅", "▆", "▇", "█" };
    constexpr float MIN_RANGE = 8;  // so that a change of one degree looks small
    size_t const count = std::min( samples.size(), width );
    auto const begin = samples.end() - count;
    auto const range = std::minmax_element( begin, samples.end() );
    std::string result;
    for( auto it = begin; it != samples.end(); ++it )
    {
        float const level = ( *it - *range.first ) / std::max( *range.second - *range.first, MIN_RANGE );
        result += LEVELS[std::lround( level * 7 )];
    }
    return result;
}


void draw_temperature( box & b, rs2_health_temperature which, temperature_history const & history )
{
    char value[32], limits[48];
    std::snprintf( value, sizeof( value ), "%4.0f °C  ", history.last );
    std::snprintf( limits, sizeof( limits ), "  min %.0f  max %.0f", history.min, history.max );
    styled_text text;
    text.add( name_of( which ) ).pad_to( NAME_WIDTH );
    text.add( value, style::BOLD ).add( temperature_bar( history.last ) ).add( limits, style::DIM );
    size_t const graph_column = NAME_WIDTH + 51;
    if( graph_column < b.inner_width() )
        text.pad_to( graph_column ).add( sparkline( history.samples, b.inner_width() - text.width() ), style::CYAN );
    b.line( text );
}


std::string label_of( health_event const & event )
{
    if( event.from == health_event::source::CAMERA_ERROR )
        return "ERROR";
    if( event.from == health_event::source::TOOL )
        return "NOTE";
    switch( event.severity )
    {
    case RS2_LOG_SEVERITY_INFO: return "log info";
    case RS2_LOG_SEVERITY_WARN: return "log warning";
    case RS2_LOG_SEVERITY_ERROR: return "log error";
    case RS2_LOG_SEVERITY_FATAL: return "log fatal";
    default: return "log";
    }
}


void draw_event( box & b, health_event const & event, bool is_recording )
{
    const char * const color = event.severity == RS2_LOG_SEVERITY_WARN                                                   ? style::YELLOW
                             : event.severity == RS2_LOG_SEVERITY_ERROR || event.severity == RS2_LOG_SEVERITY_FATAL ? style::RED
                                                                                                                    : style::DIM;
    styled_text text;
    text.add( to_time_text( event, is_recording ), style::DIM ).add( "  " ).add( label_of( event ), color );
    text.pad_to( 24 );
    if( event.repeats > 1 )
        text.add( "×" + std::to_string( event.repeats ) + " ", style::BOLD );
    b.line( text.add( event.text ) );
}


std::string duration_text( std::chrono::seconds duration )
{
    long const s = long( duration.count() );
    char text[32];
    std::snprintf( text, sizeof( text ), "%02ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60 );
    return text;
}


}  // namespace


std::string name_of( rs2_health_temperature temperature )
{
    switch( temperature )
    {
    case RS2_HEALTH_TEMPERATURE_SOC: return "SoC";
    case RS2_HEALTH_TEMPERATURE_IMU: return "IMU";
    default: return rs2_health_temperature_to_string( temperature );
    }
}


std::string to_text( health_event const & event )
{
    return label_of( event ) + "  " + event.text;
}


std::string to_time_text( health_event const & event, bool is_recording )
{
    char text[32];
    if( is_recording && event.from != health_event::source::TOOL )
    {
        std::snprintf( text, sizeof( text ), "%8.1f s", event.camera_time / 1000 );
        return text;
    }
    auto const time = std::chrono::system_clock::to_time_t( event.time );
    std::strftime( text, sizeof( text ), "%H:%M:%S", std::localtime( &time ) );
    return is_recording ? std::string( "  " ) + text : text;
}


std::vector< std::string > draw_dashboard( camera_status const & camera, health_history const & history, std::chrono::seconds running,
                                           terminal::dimensions size )
{
    if( size.columns < MIN_WIDTH || size.rows < MIN_HEIGHT )
        return { styled_text().add( "Make the window larger (q quits)", style::YELLOW ).render( size.columns ) };

    using connection = camera_status::connection;
    bool const is_recording = camera.link == connection::RECORDING || camera.link == connection::RECORDING_ENDED;
    box b( std::min( size.columns, MAX_WIDTH ) );

    b.top( "RealSense Health" );
    b.line( styled_text().add( camera.name, style::BOLD ), overall_badge( camera, history ) );
    b.line( styled_text().add( camera.details, style::DIM ), styled_text().add( duration_text( running ), style::DIM ) );

    b.section( "Channels" );
    for( auto const & channel : camera.channels )
        draw_channel( b, channel, history.channel( channel.id ) );

    b.section( "Temperatures" );
    for( auto const & temperature : history.temperatures() )
        draw_temperature( b, temperature.first, temperature.second );
    if( history.temperatures().empty() )
        b.line( styled_text().add( "None received yet", style::DIM ) );

    b.section( "Events" );
    size_t const last_lines = 2;
    size_t const free_lines = size.rows - b.lines.size() - last_lines;
    auto const & events = history.events();
    size_t const shown = std::min( events.size(), free_lines );
    for( auto it = events.end() - shown; it != events.end(); ++it )
        draw_event( b, *it, is_recording );
    if( ! shown )
        b.line( styled_text().add( "No errors and no FW logs", style::DIM ) );
    while( b.lines.size() < size.rows - last_lines )
        b.line( styled_text() );
    b.bottom();

    b.lines.push_back( styled_text().add( "  q", style::BOLD ).add( " quit   ", style::DIM ).add( "c", style::BOLD )
                           .add( " clear events", style::DIM ).render( std::min( size.columns, MAX_WIDTH ) ) );
    return b.lines;
}
