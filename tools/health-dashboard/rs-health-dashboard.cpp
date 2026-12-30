// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "dashboard.h"
#include "health-history.h"
#include "terminal.h"

#include <librealsense2/rs.hpp>
#include <librealsense2/hpp/rs_internal.hpp>

#include <common/cli.h>

#include <atomic>
#include <csignal>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

using std::chrono::milliseconds;
using std::chrono::seconds;
using std::chrono::steady_clock;
using std::chrono::system_clock;


namespace {


volatile std::sig_atomic_t stop_requested = 0;


void request_stop( int )
{
    stop_requested = 1;
}


struct options
{
    std::string serial;
    std::string recording;
    std::string logs_xml;
    unsigned period_ms;
    rs2_log_severity log_severity;
};


rs2_log_severity to_severity( std::string const & name )
{
    if( name == "info" ) return RS2_LOG_SEVERITY_INFO;
    if( name == "warning" ) return RS2_LOG_SEVERITY_WARN;
    if( name == "error" ) return RS2_LOG_SEVERITY_ERROR;
    if( name == "fatal" ) return RS2_LOG_SEVERITY_FATAL;
    if( name == "none" ) return RS2_LOG_SEVERITY_NONE;
    throw std::invalid_argument( "Unknown log severity '" + name + "': use info, warning, error, fatal or none" );
}


std::string read_file( std::string const & path )
{
    std::ifstream file( path, std::ios::binary );
    if( ! file )
        throw std::runtime_error( "Failed to read " + path );
    return { std::istreambuf_iterator< char >( file ), std::istreambuf_iterator< char >() };
}


std::string read_logs_xml( std::string const & path )
{
    auto const xml = read_file( path );
    if( xml.find( "<Format" ) == std::string::npos )
        throw std::runtime_error( path + " is not a HW Logger Events XML file: it has no <Format> element"
                                  + ( xml.find( "<Commands" ) == std::string::npos ? "" : ". It is a commands file, for rs-terminal" ) );
    return xml;
}


std::string info_of( rs2::device const & dev, rs2_camera_info info )
{
    return dev.supports( info ) ? dev.get_info( info ) : "";
}


struct arrived_report
{
    rs2::health_report report;
    system_clock::time_point arrival;
};


// Filled on an SDK thread, read by the main one
class report_queue
{
public:
    void push( rs2::health_report const & report )
    {
        std::lock_guard< std::mutex > lock( _mutex );
        _reports.push_back( { report, system_clock::now() } );
    }

    std::vector< arrived_report > take_all()
    {
        std::vector< arrived_report > reports;
        std::lock_guard< std::mutex > lock( _mutex );
        reports.swap( _reports );
        return reports;
    }

private:
    std::mutex _mutex;
    std::vector< arrived_report > _reports;
};


// The health monitor of one device or recording, from start to stop
class health_session
{
public:
    health_session( rs2::health_monitor const & monitor, options const & opts )
        : _monitor( monitor )
        , _logger( monitor )
        , _reports( std::make_shared< report_queue >() )
        , _is_playing( std::make_shared< std::atomic< bool > >( true ) )
    {
        if( _logger && ! opts.logs_xml.empty() )
            _can_parse_logs = _logger.init_parser( opts.logs_xml );

        auto const reports = _reports;
        _monitor.set_callback( [reports]( rs2::health_report report ) { reports->push( report ); } );

        if( auto playback = _monitor.as< rs2::playback >() )
            play( playback, opts );
        else
            start_channels( opts );
    }

    ~health_session()
    {
        // After a disconnection these fail, and there is nothing left to stop
        try
        {
            if( _played_sensor )
            {
                _played_sensor.stop();
                _played_sensor.close();
            }
        }
        catch( rs2::error const & )
        {
        }
        for( auto const & channel : _channels )
        {
            try
            {
                _monitor.stop( channel.id );
            }
            catch( rs2::error const & )
            {
            }
        }
    }

    health_session( health_session const & ) = delete;
    health_session & operator=( health_session const & ) = delete;

    rs2::device const & device() const { return _monitor; }
    bool has_ended() const { return ! *_is_playing; }
    std::vector< arrived_report > take_reports() { return _reports->take_all(); }

    std::vector< channel_status > const & update_channels()
    {
        for( auto & channel : _channels )
            if( channel.failure.empty() )
                channel.state = _monitor.get_state( channel.id );
        return _channels;
    }

    bool can_parse_logs() const { return _can_parse_logs; }

    std::string read_log( rs2::firmware_log_message const & log )
    {
        if( _can_parse_logs )
        {
            try
            {
                auto parsed = _logger.create_parsed_message();
                if( _logger.parse_log( log, parsed ) )
                {
                    auto const module = parsed.module_name();
                    return "[" + parsed.thread_name() + "] " + ( module.empty() || module == "Unknown" ? "" : "[" + module + "] " )
                         + parsed.message();
                }
            }
            catch( rs2::error const & )
            {
                // The XML does not have this log: its bytes are better than nothing
            }
        }
        std::ostringstream hex;
        hex << std::hex << std::setfill( '0' );
        for( auto byte : log.data() )
            hex << std::setw( 2 ) << int( byte ) << ' ';
        return hex.str();
    }

private:
    // A camera may not have all the channels: the others are still useful
    void start_channels( options const & opts )
    {
        bool any_started = false;
        for( auto id : { RS2_HEALTH_CHANNEL_ERRORS, RS2_HEALTH_CHANNEL_LOGS, RS2_HEALTH_CHANNEL_TEMPERATURES } )
        {
            channel_status channel{ id, RS2_HEALTH_CHANNEL_STATE_OFF, "" };
            try
            {
                if( id == RS2_HEALTH_CHANNEL_LOGS )
                {
                    if( opts.log_severity == RS2_LOG_SEVERITY_NONE )
                        continue;
                    _monitor.set_log_severity( opts.log_severity );
                }
                _monitor.start( id, opts.period_ms );
                any_started = true;
            }
            catch( rs2::error const & e )
            {
                channel.failure = e.what();
            }
            _channels.push_back( channel );
        }
        if( ! any_started )
            throw std::runtime_error( "The camera did not start its health reports: " + _channels.front().failure );
    }

    void play( rs2::playback & playback, options const & opts )
    {
        auto const is_playing = _is_playing;
        playback.set_status_changed_callback(
            [is_playing]( rs2_playback_status status )
            {
                if( status == RS2_PLAYBACK_STATUS_STOPPED )
                    *is_playing = false;
            } );

        for( auto && sensor : playback.query_sensors() )
        {
            auto const profiles = sensor.get_stream_profiles();
            if( profiles.empty() )
                continue;
            // The reports come while a sensor streams
            start_channels( opts );
            sensor.open( profiles );
            sensor.start( []( rs2::frame ) {} );
            _played_sensor = sensor;
            return;
        }
        // With no streams the first channel plays the file, and the others would miss its beginning
        playback.pause();
        start_channels( opts );
        playback.resume();
    }

    rs2::health_monitor _monitor;
    rs2::firmware_logger _logger;
    rs2::sensor _played_sensor;
    std::vector< channel_status > _channels;
    std::shared_ptr< report_queue > _reports;
    std::shared_ptr< std::atomic< bool > > _is_playing;
    bool _can_parse_logs = false;
};


// Empty when there is none
rs2::health_monitor find_camera( rs2::context const & ctx, std::string const & serial )
{
    for( auto && dev : ctx.query_devices() )
    {
        if( ! serial.empty() && info_of( dev, RS2_CAMERA_INFO_SERIAL_NUMBER ) != serial )
            continue;
        rs2::health_monitor monitor( dev );
        if( monitor )
            return monitor;
    }
    return {};
}


std::string describe_missing_camera( rs2::context const & ctx, std::string const & serial )
{
    std::string text = serial.empty() ? "No camera with a health monitor is connected." : "No camera " + serial + " with a health monitor is connected.";
    auto const devices = ctx.query_devices();
    if( devices.size() )
        text += " Connected:";
    for( auto && dev : devices )
        text += "\n    " + info_of( dev, RS2_CAMERA_INFO_NAME ) + ", serial number " + info_of( dev, RS2_CAMERA_INFO_SERIAL_NUMBER )
              + ", FW " + info_of( dev, RS2_CAMERA_INFO_FIRMWARE_VERSION )
              + ( rs2::health_monitor( dev ) ? "" : " (no health monitor in this camera or its FW)" );
    return text;
}


class health_tool
{
public:
    health_tool( rs2::context & ctx, options const & opts, bool plain )
        : _ctx( ctx )
        , _hub( ctx )
        , _opts( opts )
        , _is_recording( ! opts.recording.empty() )
    {
        rs2::health_monitor monitor;
        if( _is_recording )
        {
            monitor = rs2::health_monitor( _ctx.load_device( opts.recording ) );
            if( ! monitor )
                throw std::runtime_error( opts.recording + " has no health reports" );
        }
        else
        {
            monitor = find_camera( _ctx, opts.serial );
            if( ! monitor )
                throw std::runtime_error( describe_missing_camera( _ctx, opts.serial ) );
        }
        connect( monitor );
        bool const is_xml_unused = ! opts.logs_xml.empty() && ! _session->can_parse_logs();
        // Last: an error until here is printed on the normal screen
        if( ! plain )
            _terminal.reset( new terminal );
        else
            std::cout << _camera.name << "  " << _camera.details << std::endl;
        if( is_xml_unused )
            note( std::string( _is_recording ? "A recording" : "This camera" ) + " can't use the XML file: FW logs are shown as raw bytes",
                  RS2_LOG_SEVERITY_WARN );
    }

    // Until the user stops it, or `limit` if it is not zero
    void run( seconds limit )
    {
        constexpr milliseconds SCREEN_PERIOD( 200 );
        auto next_draw = steady_clock::now();
        while( ! stop_requested && ! ( limit.count() && running() >= limit ) )
        {
            check_connection();
            read_reports();
            if( _terminal )
            {
                char const key = _terminal->read_key();
                if( key == 'q' || key == 'Q' || key == 3 )  // 3 is Ctrl+C
                    break;
                bool const clear = key == 'c' || key == 'C';
                if( clear )
                    _history.clear_events();
                if( clear || steady_clock::now() >= next_draw )
                {
                    _terminal->draw( draw_dashboard( _camera, _history, running(), _terminal->size() ) );
                    next_draw = steady_clock::now() + SCREEN_PERIOD;
                }
            }
            else if( _camera.link == camera_status::connection::RECORDING_ENDED )
                break;
            std::this_thread::sleep_for( milliseconds( 20 ) );
        }
        auto const duration = running();
        _session.reset();
        _terminal.reset();
        print_summary( duration );
    }

private:
    seconds running() const { return std::chrono::duration_cast< seconds >( ( _end ? *_end : steady_clock::now() ) - _start ); }

    void connect( rs2::health_monitor const & monitor )
    {
        _session.reset( new health_session( monitor, _opts ) );
        _camera.name = info_of( monitor, RS2_CAMERA_INFO_NAME );
        _camera.serial = info_of( monitor, RS2_CAMERA_INFO_SERIAL_NUMBER );
        auto const firmware = info_of( monitor, RS2_CAMERA_INFO_FIRMWARE_VERSION );
        _camera.details = _is_recording ? "recording" : info_of( monitor, RS2_CAMERA_INFO_CONNECTION_TYPE );
        if( ! firmware.empty() )
            _camera.details = "FW " + firmware + "   " + _camera.details;
        if( ! _camera.serial.empty() )
            _camera.details = "S/N " + _camera.serial + "   " + _camera.details;
        _camera.link = _is_recording ? camera_status::connection::RECORDING : camera_status::connection::CONNECTED;
        _camera.channels = _session->update_channels();
    }

    void check_connection()
    {
        using connection = camera_status::connection;
        if( _camera.link == connection::DISCONNECTED )
        {
            if( steady_clock::now() >= _next_search )
                reconnect();
            return;
        }
        if( _camera.link == connection::RECORDING_ENDED )
            return;
        if( _is_recording && _session->has_ended() )
        {
            read_reports();
            _camera.link = connection::RECORDING_ENDED;
            mark_channels_off();
            _end.reset( new steady_clock::time_point( steady_clock::now() ) );
            note( "End of the recording", RS2_LOG_SEVERITY_INFO );
            return;
        }
        if( _is_recording || _hub.is_connected( _session->device() ) )
        {
            try
            {
                auto const previous = _camera.channels;
                _camera.channels = _session->update_channels();
                print_state_changes( previous );
                return;
            }
            catch( rs2::error const & )
            {
                if( _is_recording || _hub.is_connected( _session->device() ) )
                    throw;
            }
        }
        read_reports();
        _session.reset();
        _camera.link = connection::DISCONNECTED;
        mark_channels_off();
        note( "The camera was disconnected", RS2_LOG_SEVERITY_ERROR );
    }

    void mark_channels_off()
    {
        for( auto & channel : _camera.channels )
            channel.state = RS2_HEALTH_CHANNEL_STATE_OFF;
    }

    void reconnect()
    {
        _next_search = steady_clock::now() + seconds( 1 );
        try
        {
            auto const monitor = find_camera( _ctx, _camera.serial );
            if( ! monitor )
                return;
            connect( monitor );
            note( "The camera is connected again", RS2_LOG_SEVERITY_INFO );
        }
        catch( std::exception const & )
        {
            // It may not be ready yet: the next search tries again
        }
    }

    void read_reports()
    {
        if( ! _session )
            return;
        for( auto const & arrived : _session->take_reports() )
        {
            auto const events = _history.add( arrived.report, arrived.arrival,
                                              [this]( rs2::firmware_log_message const & log ) { return _session->read_log( log ); } );
            if( _terminal )
                continue;
            for( auto const & event : events )
                print( event );
            print_temperatures( arrived );
        }
    }

    void note( std::string const & text, rs2_log_severity severity )
    {
        auto const event = _history.add_note( text, severity );
        if( ! _terminal )
            print( event );
    }

    void print( health_event const & event ) const
    {
        std::cout << to_time_text( event, _is_recording ) << "  " << to_text( event ) << std::endl;
    }

    void print_temperatures( arrived_report const & arrived ) const
    {
        std::string text;
        for( int i = 0; i < RS2_HEALTH_TEMPERATURE_COUNT; ++i )
        {
            float celsius;
            if( arrived.report.get_temperature( rs2_health_temperature( i ), celsius ) )
                text += "  " + name_of( rs2_health_temperature( i ) ) + " "
                      + std::to_string( int( celsius ) ) + " C";
        }
        if( text.empty() )
            return;
        health_event event{};
        event.time = arrived.arrival;
        event.camera_time = arrived.report.get_timestamp();
        std::cout << to_time_text( event, _is_recording ) << "  temperature" << text << std::endl;
    }

    void print_state_changes( std::vector< channel_status > const & previous ) const
    {
        if( _terminal )
            return;
        for( size_t i = 0; i < previous.size(); ++i )
            if( previous[i].state != _camera.channels[i].state )
                std::cout << "Channel " << rs2_health_channel_to_string( previous[i].id ) << " is now "
                          << rs2_health_channel_state_to_string( _camera.channels[i].state ) << std::endl;
    }

    void print_summary( seconds duration ) const
    {
        std::cout << "\n" << _camera.name << "  " << _camera.details << "\nMonitored for " << duration.count() << " seconds\n";
        for( auto const & t : _history.temperatures() )
            std::cout << "  " << name_of( t.first ) << " temperature: last " << t.second.last << " C, min "
                      << t.second.min << " C, max " << t.second.max << " C\n";
        for( auto const & channel : _camera.channels )
        {
            const char * const name = rs2_health_channel_to_string( channel.id );
            auto const & history = _history.channel( channel.id );
            if( ! channel.failure.empty() )
                std::cout << "  " << name << " not available: " << channel.failure << "\n";
            if( history.lost_items || history.lost_reports )
                std::cout << "  " << name << " lost: " << history.lost_items << " items dropped by the camera, " << history.lost_reports
                          << " reports on the way\n";
        }
        if( _history.errors().empty() )
            std::cout << "  No errors\n";
        for( auto const & error : _history.errors() )
            std::cout << "  Error " << error.first << "  x" << error.second << "\n";
        std::cout << std::flush;
    }

    rs2::context & _ctx;
    rs2::device_hub _hub;
    options const _opts;
    bool const _is_recording;
    health_history _history;
    camera_status _camera;
    std::unique_ptr< health_session > _session;
    std::unique_ptr< terminal > _terminal;
    steady_clock::time_point const _start = steady_clock::now();
    std::unique_ptr< steady_clock::time_point > _end;
    steady_clock::time_point _next_search;
};


}  // namespace


int main( int argc, char * argv[] ) try
{
    rs2::rum::set_app_name( "rs-health-dashboard" );

    using cli = rs2::cli;
    cli cmd( "librealsense rs-health-dashboard tool: shows the errors, FW logs and temperatures that a camera reports" );
    cli::value< std::string > serial_arg( 's', "serial", "serial-number", "", "Camera to monitor; the first one with a health monitor by default" );
    cli::value< std::string > file_arg( 'f', "file", "path", "", "Show the health reports of a recording instead of a camera's" );
    cli::value< int > period_arg( 'p', "period", "ms", int( rs2::health_monitor::default_period_ms ), "Time between reports. New errors do not wait for it" );
    cli::value< std::string > severity_arg( "log-severity", "info|warning|error|fatal|none", "warning", "Lowest severity of the FW logs" );
    cli::value< std::string > xml_arg( 'l', "xml", "path", "", "HW Logger Events XML file, to show the FW logs as text and not as raw bytes" );
    cli::value< int > time_arg( 't', "time", "seconds", 0, "Stop after this time; 0 to go on until stopped" );
    cli::flag plain_arg( "plain", "Print one line per message and no dashboard. This is what happens when the output is not a terminal" );
    cmd.add( serial_arg );
    cmd.add( file_arg );
    cmd.add( period_arg );
    cmd.add( severity_arg );
    cmd.add( xml_arg );
    cmd.add( time_arg );
    cmd.add( plain_arg );
    cmd.default_log_level( RS2_LOG_SEVERITY_NONE );  // SDK logs would write over the dashboard
    auto const settings = cmd.process( argc, argv );

    if( period_arg.getValue() <= 0 || time_arg.getValue() < 0 )
        throw std::invalid_argument( "The period must be positive, and the time can't be negative" );
    if( ! serial_arg.getValue().empty() && ! file_arg.getValue().empty() )
        throw std::invalid_argument( "Use either --serial or --file" );

    options opts;
    opts.serial = serial_arg.getValue();
    opts.recording = file_arg.getValue();
    opts.logs_xml = xml_arg.getValue().empty() ? "" : read_logs_xml( xml_arg.getValue() );
    opts.period_ms = unsigned( period_arg.getValue() );
    opts.log_severity = to_severity( severity_arg.getValue() );

    std::signal( SIGINT, request_stop );
    std::signal( SIGTERM, request_stop );

    rs2::context ctx( settings.dump() );
    bool const plain = plain_arg.getValue() || cmd.debug_arg.getValue() || ! terminal::is_interactive();
    health_tool( ctx, opts, plain ).run( seconds( time_arg.getValue() ) );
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
