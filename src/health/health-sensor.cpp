// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "health-sensor.h"

#include <src/core/enum-helpers.h>
#include <src/core/time-service.h>
#include <src/metadata-parser.h>
#include <src/option.h>
#include <src/stream.h>
#include <rsutils/string/from.h>

#include <algorithm>
#include <cstring>


namespace librealsense {


class health_sensor::period_option : public option_base
{
public:
    period_option( health_sensor & sensor, rs2_health_channel channel )
        : option_base( { float( health::PERIOD_MIN_MS ), float( health::PERIOD_MAX_MS ), float( health::PERIOD_STEP_MS ),
                         float( DEFAULT_PERIOD_MS ) } )
        , _sensor( sensor )
        , _channel( channel )
        , _description( rsutils::string::from() << "Milliseconds between the reports of health channel " << get_string( channel ) )
    {
    }

    void set( float value ) override
    {
        if( ! is_valid( value ) )
            throw invalid_value_exception( rsutils::string::from() << value << " ms is not a valid health period" );
        _sensor.set_period( _channel, unsigned( value ) );
        _recording_function( *this );
    }

    float query() const override
    {
        auto lock = _sensor._monitor.lock();
        return float( _sensor._periods_ms[_channel] );
    }

    bool is_enabled() const override { return true; }
    const char * get_description() const override { return _description.c_str(); }

private:
    health_sensor & _sensor;
    rs2_health_channel const _channel;
    std::string const _description;
};


class health_sensor::log_severity_option : public option_base
{
public:
    explicit log_severity_option( health_sensor & sensor )
        : option_base( { RS2_LOG_SEVERITY_INFO, RS2_LOG_SEVERITY_NONE, 1, RS2_LOG_SEVERITY_WARN } )
        , _sensor( sensor )
    {
    }

    void set( float value ) override
    {
        if( ! is_valid( value ) )
            throw invalid_value_exception( rsutils::string::from() << value << " is not a valid health log severity" );
        _sensor._monitor.set_log_severity( rs2_log_severity( int( value ) ) );
        _recording_function( *this );
    }

    float query() const override { return float( _sensor._monitor.get_log_severity() ); }
    bool is_enabled() const override { return true; }
    const char * get_description() const override { return "Lowest severity of the FW logs in the health reports"; }
    const char * get_value_description( float value ) const override { return get_string( rs2_log_severity( int( value ) ) ); }

private:
    health_sensor & _sensor;
};


health_sensor::health_sensor( device * owner, std::unique_ptr< health::health_transport > transport, health::monitor_timing timing )
    : sensor_base( SENSOR_NAME, owner )
    , _monitor( std::move( transport ), [this]( health::health_report const & report ) { on_report( report ); }, timing )
{
    for( auto key : { RS2_FRAME_METADATA_FRAME_COUNTER, RS2_FRAME_METADATA_FRAME_TIMESTAMP, RS2_FRAME_METADATA_HEALTH_LOST_REPORTS } )
        register_metadata( key, std::make_shared< md_array_parser >( key ) );

    constexpr rs2_option PERIOD_OPTIONS[] = { RS2_OPTION_HEALTH_ERRORS_PERIOD,
                                              RS2_OPTION_HEALTH_LOGS_PERIOD,
                                              RS2_OPTION_HEALTH_TEMPERATURES_PERIOD,
                                              RS2_OPTION_HEALTH_METRICS_PERIOD };
    static_assert( sizeof( PERIOD_OPTIONS ) / sizeof( *PERIOD_OPTIONS ) == health::CHANNEL_COUNT, "a period for each health channel" );
    for( int i = 0; i < int( health::CHANNEL_COUNT ); ++i )
    {
        _streams.push_back( std::make_shared< stream >( RS2_STREAM_HEALTH, i ) );
        _periods_ms[i] = DEFAULT_PERIOD_MS;
        register_option( PERIOD_OPTIONS[i], std::make_shared< period_option >( *this, rs2_health_channel( i ) ) );
    }
    register_option( RS2_OPTION_HEALTH_LOG_SEVERITY, std::make_shared< log_severity_option >( *this ) );
}


health_sensor::~health_sensor()
{
    shutdown();
}


stream_profiles health_sensor::init_stream_profiles()
{
    stream_profiles profiles;
    for( auto & s : _streams )
    {
        // No FPS: the period is an option, and a new error doesn't wait for it
        auto profile = std::make_shared< perception_stream_profile >();
        profile->set_stream_type( RS2_STREAM_HEALTH );
        profile->set_stream_index( s->get_stream_index() );
        profile->set_format( RS2_FORMAT_HEALTH_REPORT );
        profile->set_framerate( 0 );
        assign_stream( s, profile );
        profiles.push_back( profile );
    }
    return profiles;
}


static stream_profiles::iterator find_channel( stream_profiles & profiles, stream_interface const & stream )
{
    return std::find_if( profiles.begin(), profiles.end(), [&]( std::shared_ptr< stream_profile_interface > const & p )
                         { return p->get_stream_index() == stream.get_stream_index(); } );
}


void health_sensor::open( const stream_profiles & requests )
{
    auto lock = _monitor.lock();
    auto active = get_active_streams();
    for( auto & request : requests )
    {
        if( request->get_stream_type() != RS2_STREAM_HEALTH )
            throw invalid_value_exception( "The health sensor has health streams only" );
        if( find_channel( active, *request ) != active.end() )
            throw wrong_api_call_sequence_exception( rsutils::string::from() << request << " is already open" );
        active.push_back( request );
    }
    // Before the channels start, because a report may come at once
    auto const before = get_active_streams();
    set_active_streams( active );
    if( _is_streaming )
    {
        try
        {
            start_channels( requests );
        }
        catch( ... )
        {
            set_active_streams( before );
            throw;
        }
    }
    _is_opened = true;
}


void health_sensor::close()
{
    auto lock = _monitor.lock();
    if( _is_streaming )
        throw wrong_api_call_sequence_exception( "close() failed: health sensor is streaming" );
    if( ! _is_opened )
        throw wrong_api_call_sequence_exception( "close() failed: health sensor was not opened" );
    _is_opened = false;
    set_active_streams( {} );
}


void health_sensor::close_streams( const stream_profiles & profiles )
{
    auto lock = _monitor.lock();
    auto remaining = get_active_streams();
    for( auto & profile : profiles )
    {
        auto it = find_channel( remaining, *profile );
        if( it == remaining.end() )
            throw invalid_value_exception( rsutils::string::from() << profile << " is not open" );
        remaining.erase( it );
    }
    if( remaining.empty() )
    {
        if( _is_streaming )
            stop();
        return close();
    }
    if( _is_streaming )
        for( auto & profile : profiles )
            _monitor.stop( rs2_health_channel( profile->get_stream_index() ) );
    set_active_streams( remaining );
}


void health_sensor::start_channels( const stream_profiles & profiles )
{
    size_t started = 0;
    try
    {
        for( ; started < profiles.size(); ++started )
        {
            auto const channel = rs2_health_channel( profiles[started]->get_stream_index() );
            _unpublished[channel] = 0;
            _monitor.start( channel, _periods_ms[channel] );
        }
    }
    catch( ... )
    {
        while( started )
            _monitor.stop( rs2_health_channel( profiles[--started]->get_stream_index() ) );
        throw;
    }
}


void health_sensor::start( rs2_frame_callback_sptr callback )
{
    auto lock = _monitor.lock();
    if( _is_streaming )
        throw wrong_api_call_sequence_exception( "start(...) failed: health sensor is already streaming" );
    if( ! _is_opened )
        throw wrong_api_call_sequence_exception( "start(...) failed: health sensor was not opened" );
    _source.init( _metadata_parsers );
    _source.set_sensor( shared_from_this() );
    _source.set_callback( callback );
    raise_on_before_streaming_changes( true );
    _is_streaming = true;
    try
    {
        start_channels( get_active_streams() );
    }
    catch( ... )
    {
        _is_streaming = false;
        raise_on_before_streaming_changes( false );
        _source.flush();
        _source.reset();
        throw;
    }
}


void health_sensor::stop()
{
    auto lock = _monitor.lock();
    if( ! _is_streaming )
        throw wrong_api_call_sequence_exception( "stop() failed: health sensor is not streaming" );
    for( auto & profile : get_active_streams() )
        _monitor.stop( rs2_health_channel( profile->get_stream_index() ) );
    _is_streaming = false;
    raise_on_before_streaming_changes( false );
    _source.flush();
    _source.reset();
}


void health_sensor::set_period( rs2_health_channel channel, unsigned period_ms )
{
    auto lock = _monitor.lock();
    auto active = get_active_streams();
    if( _is_streaming && find_channel( active, *_streams[channel] ) != active.end() )
        _monitor.start( channel, period_ms );
    _periods_ms[channel] = period_ms;
}


// The monitor's lock is held
void health_sensor::on_report( health::health_report const & report )
{
    auto active = get_active_streams();
    auto const profile = find_channel( active, *_streams[report.channel] );
    if( ! _is_streaming || profile == active.end() )
        return;

    health::report_parser const parser( report.data );
    unsigned & unpublished = _unpublished[report.channel];
    metadata_array md = {};
    md[RS2_FRAME_METADATA_FRAME_COUNTER] = { true, parser.header().sequence };
    md[RS2_FRAME_METADATA_FRAME_TIMESTAMP] = { true, parser.header().time_us };
    md[RS2_FRAME_METADATA_HEALTH_LOST_REPORTS] = { true, report.lost_reports + unpublished };

    frame_additional_data data( md );
    data.timestamp = report.timestamp;
    data.timestamp_domain = RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK;
    data.frame_number = report.number;
    data.system_time = data.backend_timestamp = time_service::get_time();

    frame_holder frame = _source.alloc_frame( { RS2_STREAM_HEALTH, report.channel, RS2_EXTENSION_HEALTH_FRAME },
                                              report.data.size(),
                                              std::move( data ),
                                              true );
    if( ! frame )
    {
        LOG_DEBUG( "Health frame " << report.number << " dropped: no frame available" );
        unpublished += report.lost_reports + 1;
        return;
    }
    unpublished = 0;
    std::memcpy( const_cast< uint8_t * >( frame->get_frame_data() ), report.data.data(), report.data.size() );
    frame->set_stream( *profile );
    _source.invoke_callback( std::move( frame ) );
}


}  // namespace librealsense
