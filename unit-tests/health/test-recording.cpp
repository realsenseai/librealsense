// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include "../catch.h"
#include "health-test-reports.h"

#include <src/api.h>
#include <src/context.h>
#include <src/fw-logs/fw-logs-parser.h>
#include <src/health/health-monitor.h>
#include <src/software-device.h>
#include <src/software-device-info.h>
#include <librealsense2/rs.hpp>
#include <librealsense2/hpp/rs_internal.hpp>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

using namespace librealsense;
using namespace librealsense::health;
using std::chrono::milliseconds;
using std::chrono::steady_clock;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;
constexpr auto TEMPERATURES = RS2_HEALTH_CHANNEL_TEMPERATURES;
constexpr int WIDTH = 16, HEIGHT = 8;
constexpr float SLOW = 0.2f;  // so that what is done in the middle of the playback is not too late on a busy machine


class fake_transport : public health_transport
{
public:
    void open( callbacks c ) override { _callbacks = std::move( c ); }
    void close() noexcept override { _callbacks = {}; }
    void enable( rs2_health_channel, unsigned, fw_log_severity ) override {}
    void disable( rs2_health_channel ) override {}

    void send( report_builder const & builder )
    {
        auto const raw = builder.build();
        _callbacks.on_report( raw.data(), raw.size() );
    }

private:
    callbacks _callbacks;
};


class camera_with_health : public software_device, public extendable_interface
{
public:
    explicit camera_with_health( std::shared_ptr< const device_info > const & info )
        : software_device( info )
    {
        auto t = std::make_unique< fake_transport >();
        transport = t.get();
        _monitor = std::make_shared< health_monitor >( std::move( t ), []( int code ) { return "a \"name\"; of=" + std::to_string( code ); } );
    }

    bool extend_to( rs2_extension type, void ** ext ) override
    {
        if( type != RS2_EXTENSION_HEALTH_MONITOR )
            return false;
        *ext = static_cast< health_monitor_interface * >( _monitor.get() );
        return true;
    }

    fake_transport * transport;

private:
    std::shared_ptr< health_monitor > _monitor;
};


struct received
{
    std::vector< uint8_t > data;
    unsigned sequence, report_time, lost_items, lost_reports;
    double timestamp;
    std::vector< std::string > errors;
    std::vector< std::vector< uint8_t > > logs;

    explicit received( rs2::health_report const & r )
        : data( r.get_data(), r.get_data() + r.get_data_size() )
        , sequence( r.get_sequence_number() )
        , report_time( r.get_report_time() )
        , lost_items( r.get_lost_items() )
        , lost_reports( r.get_lost_reports() )
        , timestamp( r.get_timestamp() )
    {
        for( auto && e : r.get_errors() )
            errors.push_back( std::to_string( e.code ) + " " + e.description + " " + std::to_string( e.timestamp ) );
        for( auto && l : r.get_logs() )
            logs.push_back( l.data() );
    }

    bool operator==( received const & o ) const
    {
        return data == o.data && sequence == o.sequence && report_time == o.report_time && lost_items == o.lost_items
            && lost_reports == o.lost_reports && timestamp == o.timestamp && errors == o.errors && logs == o.logs;
    }
};


// Keeps what the callback gets
class collector
{
public:
    void listen_to( rs2::health_monitor const & health )
    {
        health.set_callback(
            [state = _state]( rs2::health_report report )
            {
                std::lock_guard< std::mutex > lock( state->mutex );
                state->reports.emplace_back( report );
            } );
    }

    std::vector< received > get() const
    {
        std::lock_guard< std::mutex > lock( _state->mutex );
        return _state->reports;
    }

    void set( std::vector< received > const & reports ) const
    {
        std::lock_guard< std::mutex > lock( _state->mutex );
        _state->reports = reports;
    }

    std::vector< unsigned > sequences() const
    {
        std::vector< unsigned > result;
        for( auto const & r : get() )
            result.push_back( r.sequence );
        return result;
    }

    bool wait_for( size_t count ) const
    {
        return ::wait_for( [&] { return get().size() >= count; } );
    }

private:
    struct state
    {
        std::mutex mutex;
        std::vector< received > reports;
    };
    std::shared_ptr< state > _state = std::make_shared< state >();
};


report_builder temperatures( uint8_t sequence )
{
    return report_builder( TEMPERATURES, sequence, 4294900000u + sequence * 10000u ).temperatures( 40, 41, 42 );
}


// A camera, a recording of it, and what the application got meanwhile
struct fixture
{
    std::string file;
    rs2::context ctx;
    std::shared_ptr< camera_with_health > camera;
    std::shared_ptr< rs2_device > camera_handle;
    std::shared_ptr< rs2_sensor > sensor;
    std::shared_ptr< rs2_stream_profile > profile;
    collector live;
    int frame_number = 0;

    fixture()
    {
        auto info = std::make_shared< software_device_info >( context::make( rsutils::json::object() ) );
        camera = std::make_shared< camera_with_health >( info );
        info->set_device( camera );
        camera->register_info( RS2_CAMERA_INFO_NAME, "fake camera" );
        camera_handle.reset( new rs2_device{ camera } );
        rs2_error * e = nullptr;
        sensor.reset( rs2_software_device_add_sensor( camera_handle.get(), "Stereo Module", &e ), rs2_delete_sensor );
        rs2::error::handle( e );
        rs2_video_stream const stream{ RS2_STREAM_DEPTH, 0, 0, WIDTH, HEIGHT, 30, 2, RS2_FORMAT_Z16,
                                       { WIDTH, HEIGHT, 8, 4, 16, 16, RS2_DISTORTION_NONE, {} } };
        profile.reset( rs2_software_sensor_add_video_stream( sensor.get(), stream, &e ), []( rs2_stream_profile * ) {} );
        rs2::error::handle( e );
    }

    ~fixture() { std::remove( file.c_str() ); }

    rs2::device device() const { return rs2::device( camera_handle ); }

    std::unique_ptr< rs2::recorder > record( bool compressed = true )
    {
        // The SDK is built to write one of the formats
        try
        {
            file = "health-recording.db3";
            return std::make_unique< rs2::recorder >( file, device(), compressed );
        }
        catch( rs2::error const & )
        {
            file = "health-recording.bag";
            return std::make_unique< rs2::recorder >( file, device(), compressed );
        }
    }

    void send_frame()
    {
        rs2_error * e = nullptr;
        rs2_software_sensor_on_video_frame( sensor.get(),
                                            { new uint8_t[WIDTH * HEIGHT * 2](), []( void * p ) { delete[] static_cast< uint8_t * >( p ); },
                                              WIDTH * 2, 2, rs2_time_t( frame_number * 33 ), RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK,
                                              frame_number, profile.get(), 0.001f },
                                            &e );
        rs2::error::handle( e );
        ++frame_number;
    }

    void send_many( int reports )
    {
        for( int i = 0; i < reports; ++i )
        {
            camera->transport->send( temperatures( uint8_t( i ) ) );
            if( i % 100 == 99 )
                REQUIRE( live.wait_for( i + 1 ) );  // the queue of the monitor is limited
        }
    }

    // One frame each 20 ms, and after each one the reports that the caller sends
    void stream( rs2::device recorder, int frames, std::function< void( int ) > after_frame )
    {
        auto recorded_sensor = recorder.query_sensors()[0];
        recorded_sensor.open( recorded_sensor.get_stream_profiles()[0] );
        recorded_sensor.start( []( rs2::frame ) {} );
        for( int i = 0; i < frames; ++i )
        {
            send_frame();
            after_frame( i );
            std::this_thread::sleep_for( milliseconds( 20 ) );
        }
        recorded_sensor.stop();
        recorded_sensor.close();
    }

    // The file and what the application got meanwhile, to record once for all the tests that need the same
    struct kept_recording
    {
        std::string file, content;
        std::vector< received > reports;
    };

    void record_once( kept_recording & kept, std::function< void() > const & make )
    {
        if( kept.content.empty() )
        {
            make();
            std::ifstream in( file, std::ios::binary );
            kept = { file, { std::istreambuf_iterator< char >( in ), {} }, live.get() };
            REQUIRE_FALSE( kept.content.empty() );
            return;
        }
        file = kept.file;
        std::ofstream( file, std::ios::binary ) << kept.content;
        live.set( kept.reports );
    }

    void record_temperatures()
    {
        static kept_recording kept;
        record_once( kept, [this] { make_temperatures_recording(); } );
    }

    void record_reports_after_the_last_frame()
    {
        static kept_recording kept;
        record_once( kept, [this] { make_recording_with_reports_after_the_last_frame(); } );
    }

    // 20 frames, with a temperatures report after each
    void make_temperatures_recording( bool compressed = true )
    {
        auto recorder = record( compressed );
        rs2::health_monitor health( *recorder );
        live.listen_to( health );
        health.start( TEMPERATURES );
        stream( *recorder, 20, [&]( int i ) { camera->transport->send( temperatures( uint8_t( i ) ) ); } );
        REQUIRE( live.wait_for( 20 ) );
        health.stop( TEMPERATURES );
    }

    // 3 frames, and then 8 temperatures reports
    void make_recording_with_reports_after_the_last_frame()
    {
        auto recorder = record();
        rs2::health_monitor health( device() );
        live.listen_to( health );
        health.start( TEMPERATURES );
        stream( *recorder, 3, []( int ) {} );
        for( uint8_t i = 0; i < 8; ++i )
        {
            std::this_thread::sleep_for( milliseconds( 50 ) );
            camera->transport->send( temperatures( i ) );
        }
        REQUIRE( live.wait_for( 8 ) );
    }
};


struct player
{
    rs2::playback device;
    rs2::health_monitor health;
    rs2::sensor sensor;
    milliseconds callback_time{ 0 };
    std::shared_ptr< std::atomic< int > > frames = std::make_shared< std::atomic< int > >( 0 );
    std::shared_ptr< std::atomic< int > > times_stopped = std::make_shared< std::atomic< int > >( 0 );
    collector played;

    player( rs2::context & ctx, std::string const & file, bool real_time = false )
        : device( ctx.load_device( file ) )
        , health( device )
    {
        device.set_real_time( real_time );
        device.set_status_changed_callback(
            [times_stopped = times_stopped]( rs2_playback_status status )
            {
                if( status == RS2_PLAYBACK_STATUS_STOPPED )
                    ++*times_stopped;
            } );
        if( health )
            played.listen_to( health );
    }

    void start()
    {
        sensor = device.query_sensors()[0];
        sensor.open( sensor.get_stream_profiles()[0] );
        sensor.start(
            [frames = frames, time = callback_time]( rs2::frame )
            {
                ++*frames;
                std::this_thread::sleep_for( time );
            } );
    }

    void stop()
    {
        int const before = *times_stopped;
        sensor.stop();
        sensor.close();
        wait_for_stop( before );
    }

    // Not by the status: a short file may be over before it is seen playing
    void wait_for_stop( int before ) const
    {
        REQUIRE( wait_for( [&] { return *times_stopped > before; }, std::chrono::seconds( 15 ) ) );
    }

    void wait_for_status( rs2_playback_status status )
    {
        REQUIRE( wait_for( [&] { return device.current_status() == status; }, std::chrono::seconds( 10 ) ) );
    }

    void play_slowly()
    {
        device.set_real_time( true );
        device.set_playback_speed( SLOW );
    }

    void play_to_end()
    {
        int const before = *times_stopped;
        start();
        wait_for_stop( before );
    }
};


}  // namespace


TEST_CASE_METHOD( fixture, "Recorded health reports are played back as they were", "[health]" )
{
    bool const health_first = GENERATE( true, false );
    CAPTURE( health_first );

    // Channels are started before or after the recorder is created, on the camera itself, as the Viewer does
    rs2::health_monitor health( device() );
    auto start = [&]
    {
        live.listen_to( health );
        for( auto channel : { ERRORS, LOGS, TEMPERATURES } )
            health.start( channel );
    };
    std::unique_ptr< rs2::recorder > recorder;
    if( health_first )
    {
        start();
        recorder = record();
    }
    else
    {
        recorder = record();
        start();
    }
    CHECK( rs2::health_monitor( *recorder ) );

    auto & transport = *camera->transport;
    // Before any frame, which may take long to come
    transport.send( temperatures( 0 ) );
    REQUIRE( live.wait_for( 1 ) );
    std::this_thread::sleep_for( std::chrono::seconds( 1 ) );
    auto const stream_start = steady_clock::now();
    stream( *recorder, 10,
            [&]( int i )
            {
                transport.send( temperatures( uint8_t( i < 5 ? i + 1 : i + 3 ) ) );  // two are lost, and the time wraps
                if( i == 2 )
                    transport.send( report_builder( ERRORS, 0, 2000000 ).error( 12, 1000000 ).error( 150, 1500000 ).lost( 3 ) );
                if( i == 3 )
                    transport.send( report_builder( ERRORS, 1, 2100000 ).lost( 2 ) );  // without data
                if( i == 4 )
                    transport.send( report_builder( LOGS, 255, 2200000 ).log( 0, 0 ).log( 10, 0x11 ) );
                if( i == 6 )
                    transport.send( report_builder( ERRORS, 2, 2300000 ).error( 12, 2250000 ) );
            } );
    auto const stream_time = steady_clock::now() - stream_start;
    REQUIRE( live.wait_for( 14 ) );
    recorder.reset();
    transport.send( temperatures( 100 ) );  // after the recording
    REQUIRE( live.wait_for( 15 ) );

    auto expected = live.get();
    expected.pop_back();
    CHECK( std::any_of( expected.begin(), expected.end(), []( received const & r ) { return r.lost_reports == 2; } ) );
    CHECK( std::any_of( expected.begin(), expected.end(), []( received const & r ) { return r.lost_items == 2; } ) );

    player p( ctx, file );
    REQUIRE( p.health );
    for( auto channel : { ERRORS, LOGS, TEMPERATURES } )
        p.health.start( channel, 60000 );  // the period of the recording counts
    p.play_to_end();
    CHECK( *p.frames == 10 );
    CHECK( p.played.get() == expected );
    CHECK( p.device.get_duration() < stream_time + milliseconds( 500 ) );  // the second before the first frame is not in the file
}


TEST_CASE_METHOD( fixture, "FW logs of a D400 can be parsed, also from a recording", "[health]" )
{
    auto recorder = record();
    rs2::health_monitor health( device() );
    live.listen_to( health );
    health.start( LOGS );
    report_builder builder( LOGS );
    builder.header.version = REPORT_VERSION;
    builder.d400_log( 5, 42 ).d400_log( 6, 0 );
    stream( *recorder, 3, [&]( int i ) { if( i == 1 ) camera->transport->send( builder ); } );
    REQUIRE( live.wait_for( 1 ) );
    recorder.reset();

    player p( ctx, file );
    REQUIRE( p.health );
    p.health.start( LOGS );
    p.play_to_end();
    REQUIRE( p.played.get() == live.get() );

    auto parser = std::make_shared< fw_logs::fw_logs_parser >(
        R"(<Format><Event id="5" numberOfArguments="1" format="Five {0}"/><Event id="6" numberOfArguments="0" format="Six"/></Format>)" );
    auto const logs = p.played.get()[0].logs;
    REQUIRE( logs.size() == 2 );
    fw_logs::fw_logs_binary_data const first{ logs[0] }, second{ logs[1] };
    auto const parsed = parser->parse_fw_log( &first );
    CHECK( parsed.message == "Five 42" );
    CHECK( parsed.severity == RS2_LOG_SEVERITY_ERROR );
    CHECK( parsed.timestamp == 123456 );
    CHECK( parser->parse_fw_log( &second ).message == "Six" );
}


TEST_CASE_METHOD( fixture, "Recording without health reports", "[health]" )
{
    auto recorder = record();
    stream( *recorder, 3, []( int ) {} );
    recorder.reset();
    player p( ctx, file );
    CHECK_FALSE( p.health );
    p.play_to_end();
    CHECK( *p.frames == 3 );
}


TEST_CASE_METHOD( fixture, "A recorded health report that can't be read is skipped", "[health]" )
{
    make_temperatures_recording( false );  // so that the text of the reports is in the file
    {
        std::fstream recording( file, std::ios::in | std::ios::out | std::ios::binary );
        std::string const content{ std::istreambuf_iterator< char >( recording ), {} };
        auto position = content.find( "\"time_us\"" );
        REQUIRE( position != std::string::npos );
        auto const time = content.substr( position, content.find( '}', position ) - position );
        // A .db3 file may also hold old copies of a report
        for( ; position != std::string::npos; position = content.find( time, position + 1 ) )
        {
            recording.clear();
            recording.seekp( position + 1 );
            recording.put( 'x' );
        }
    }

    player p( ctx, file );
    REQUIRE( p.health );
    p.health.start( TEMPERATURES );
    p.play_to_end();
    CHECK( *p.frames == 20 );
    CHECK( p.played.get().size() == 19 );
}


TEST_CASE_METHOD( fixture, "Many health reports before the first frame", "[health]" )
{
    // The recording doesn't wait for the frame, so what comes before it counts in the time of the file
    int const reports = 1100;
    auto recorder = record();
    rs2::health_monitor health( device() );
    live.listen_to( health );
    health.start( TEMPERATURES );
    send_many( reports );
    std::this_thread::sleep_for( milliseconds( 600 ) );
    stream( *recorder, 3, []( int ) {} );
    recorder.reset();

    player p( ctx, file );
    REQUIRE( p.health );
    CHECK( p.device.get_duration() > milliseconds( 600 ) );
    p.health.start( TEMPERATURES );
    p.play_to_end();
    CHECK( *p.frames == 3 );
    CHECK( p.played.get() == live.get() );
}


TEST_CASE_METHOD( fixture, "Many health reports after a first frame that a pause dropped", "[health]" )
{
    // They are written before the next frame, so a report from after the limit keeps its time
    int const reports = 1000;
    auto recorder = record();
    rs2::health_monitor health( device() );
    live.listen_to( health );
    health.start( TEMPERATURES );
    recorder->pause();
    stream( *recorder, 1, []( int ) {} );
    recorder->resume();
    send_many( reports );
    std::this_thread::sleep_for( milliseconds( 600 ) );
    camera->transport->send( temperatures( uint8_t( reports ) ) );
    REQUIRE( live.wait_for( reports + 1 ) );
    stream( *recorder, 1, []( int ) {} );
    recorder.reset();

    player p( ctx, file, true );
    REQUIRE( p.health );
    p.health.start( TEMPERATURES );
    p.start();
    REQUIRE( p.played.wait_for( reports ) );
    auto const start = steady_clock::now();
    REQUIRE( p.played.wait_for( reports + 1 ) );
    CHECK( steady_clock::now() - start > milliseconds( 300 ) );  // of the 600
    p.wait_for_stop( 0 );
    CHECK( *p.frames == 1 );
    CHECK( p.played.get() == live.get() );
}


TEST_CASE_METHOD( fixture, "Recording of health reports only", "[health]" )
{
    {
        auto recorder = record();
        rs2::health_monitor health( *recorder );
        live.listen_to( health );
        health.start( TEMPERATURES );
        for( uint8_t i = 0; i < 5; ++i )
        {
            camera->transport->send( temperatures( i ) );
            std::this_thread::sleep_for( milliseconds( 60 ) );
        }
        REQUIRE( live.wait_for( 5 ) );
        health.stop( TEMPERATURES );
    }

    // No sensor can start the playback, so the channel does
    player p( ctx, file, true );
    REQUIRE( p.health );
    for( int round = 1; round <= 2; ++round )
    {
        auto const start = steady_clock::now();
        p.health.start( TEMPERATURES );
        REQUIRE( p.played.wait_for( 5 * round ) );
        CHECK( steady_clock::now() - start > milliseconds( 200 ) );
        p.wait_for_stop( round - 1 );
        CHECK( p.health.get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_PAUSED );
    }
    auto expected = live.get();
    auto const once = expected;
    expected.insert( expected.end(), once.begin(), once.end() );
    CHECK( p.played.get() == expected );

    // Pause and go on
    p.play_slowly();
    p.health.start( TEMPERATURES );
    REQUIRE( p.played.wait_for( 12 ) );
    p.device.pause();
    auto const paused_at = p.played.get().size();
    std::this_thread::sleep_for( milliseconds( 150 ) );
    CHECK( p.played.get().size() == paused_at );
    p.device.resume();
    REQUIRE( p.played.wait_for( 15 ) );
    p.wait_for_stop( 2 );
    CHECK( p.played.get().size() == 15 );

    // Seek while it is paused
    p.health.start( TEMPERATURES );
    REQUIRE( p.played.wait_for( 16 ) );
    p.device.pause();
    auto const before_seek = p.played.get().size();
    p.device.seek( milliseconds( 150 ) );
    p.device.resume();
    p.wait_for_stop( 3 );
    auto sequences = p.played.sequences();
    sequences.erase( sequences.begin(), sequences.begin() + before_seek );
    CHECK( ( sequences == std::vector< unsigned >{ 3, 4 } || sequences == std::vector< unsigned >{ 2, 3, 4 } ) );

    // The place of the seek is forgotten in the next run
    p.health.start( TEMPERATURES );
    p.device.pause();
    auto const before_run = p.played.get().size();
    p.device.resume();
    p.wait_for_stop( 4 );
    CHECK( p.played.get().size() >= 5 + before_run - 1 );

    // The last channel that stops, stops it
    p.health.start( TEMPERATURES );
    p.health.stop( TEMPERATURES );
    p.wait_for_stop( 5 );
}


TEST_CASE_METHOD( fixture, "Several channels of a recording without streams", "[health]" )
{
    {
        auto recorder = record();
        rs2::health_monitor health( *recorder );
        live.listen_to( health );
        health.start( TEMPERATURES );
        health.start( ERRORS );
        for( uint8_t i = 0; i < 5; ++i )
        {
            camera->transport->send( temperatures( i ) );
            camera->transport->send( report_builder( ERRORS, i, i * 1000 ).error( 12, 0 ) );
        }
        REQUIRE( live.wait_for( 10 ) );
    }
    player p( ctx, file );
    int const before = *p.times_stopped;
    p.device.pause();
    p.health.start( TEMPERATURES );
    p.health.start( ERRORS );
    p.device.resume();
    p.wait_for_stop( before );
    CHECK( p.played.get() == live.get() );
}


TEST_CASE_METHOD( fixture, "Health reports after the last frame", "[health]" )
{
    record_reports_after_the_last_frame();
    player p( ctx, file );

    SECTION( "no one waits for the reports of a channel that is off" )
    {
        p.device.set_real_time( true );
        p.device.set_playback_speed( 0.1f );  // 4 s for the reports
        auto const start = steady_clock::now();
        p.play_to_end();
        CHECK( steady_clock::now() - start < milliseconds( 2500 ) );
        CHECK( *p.frames == 3 );
    }
    SECTION( "pause" )
    {
        p.health.start( TEMPERATURES );
        p.play_slowly();
        p.start();
        REQUIRE( p.played.wait_for( 4 ) );
        p.device.pause();
        auto const count = p.played.get().size();
        auto const position = p.device.get_position();
        p.device.resume();
        CHECK( p.played.wait_for( count + 1 ) );
        CHECK( p.device.get_position() >= position );
        p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
        CHECK( p.played.get() == live.get() );
    }
}


TEST_CASE_METHOD( fixture, "Health reports after the last frame, with a seek or a pause before the start", "[health]" )
{
    record_reports_after_the_last_frame();
    player p( ctx, file );

    SECTION( "seek before the start" )
    {
        p.health.start( TEMPERATURES );
        p.device.seek( milliseconds( 0 ) );
        p.play_to_end();
        CHECK( *p.frames == 3 );
        CHECK( p.played.get() == live.get() );
    }
    SECTION( "pause and resume before the start" )
    {
        p.health.start( TEMPERATURES );
        p.device.pause();
        p.device.resume();
        p.play_to_end();
        CHECK( *p.frames == 3 );
        CHECK( p.played.get() == live.get() );
    }
}


TEST_CASE_METHOD( fixture, "Health reports after the last frame, with a seek while paused", "[health]" )
{
    record_reports_after_the_last_frame();
    player p( ctx, file );

    SECTION( "a report comes at its time after a seek" )
    {
        p.health.start( TEMPERATURES );
        p.play_slowly();
        p.start();
        REQUIRE( p.played.wait_for( 1 ) );
        auto const end = p.device.get_duration();
        p.device.pause();
        auto const count = p.played.get().size();
        p.device.seek( std::chrono::duration_cast< std::chrono::nanoseconds >( end - milliseconds( 40 ) ) );  // 10 ms after a report
        auto const start = steady_clock::now();
        p.device.resume();
        REQUIRE( p.played.wait_for( count + 1 ) );
        CHECK( steady_clock::now() - start > milliseconds( 100 ) );  // of the 200
    }
    SECTION( "seek after the last frame while paused" )
    {
        p.health.start( TEMPERATURES );
        p.play_slowly();
        p.start();
        REQUIRE( p.played.wait_for( 1 ) );
        p.device.pause();
        auto const count = p.played.get().size();
        p.device.seek( milliseconds( 250 ) );
        p.device.resume();
        REQUIRE( p.played.wait_for( count + 1 ) );
        CHECK( p.played.get().size() < count + 4 );  // the rest take their time
        p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
        CHECK( p.played.sequences().back() == 7 );
    }
}


TEST_CASE_METHOD( fixture, "Health reports after the last frame, with a seek while it plays", "[health]" )
{
    record_reports_after_the_last_frame();
    player p( ctx, file );

    SECTION( "pause after a seek while it plays" )
    {
        p.health.start( TEMPERATURES );
        p.play_slowly();
        p.start();
        p.device.seek( milliseconds( 250 ) );
        int const frames = *p.frames;
        p.device.pause();
        p.device.resume();
        p.wait_for_stop( 0 );
        CHECK( *p.frames == frames );
        CHECK( p.played.get().size() < 8 );
        CHECK( p.played.sequences().back() == 7 );
    }
    SECTION( "seek while the application handles a frame" )
    {
        p.callback_time = milliseconds( 200 );
        p.health.start( TEMPERATURES );
        p.play_slowly();
        p.start();
        while( *p.frames == 0 )
            std::this_thread::sleep_for( milliseconds( 1 ) );
        p.device.seek( milliseconds( 250 ) );
        std::this_thread::sleep_for( milliseconds( 700 ) );
        int const frames = *p.frames;
        p.device.pause();
        p.device.resume();
        p.wait_for_stop( 0 );
        CHECK( *p.frames == frames );  // they don't play again
        CHECK( p.played.sequences().back() == 7 );
    }
}


TEST_CASE_METHOD( fixture, "Health reports sent while the recording is paused", "[health]" )
{
    auto recorder = record();
    rs2::health_monitor health( device() );
    live.listen_to( health );
    health.start( TEMPERATURES );
    stream( *recorder, 9,
            [&]( int i )
            {
                if( i == 3 )
                    recorder->pause();
                if( i == 6 )
                    recorder->resume();
                camera->transport->send( temperatures( uint8_t( i ) ) );
                REQUIRE( live.wait_for( i + 1 ) );
            } );
    recorder.reset();

    player p( ctx, file );
    p.health.start( TEMPERATURES );
    p.play_to_end();
    CHECK( p.played.sequences() == std::vector< unsigned >{ 0, 1, 2, 6, 7, 8 } );
}


TEST_CASE_METHOD( fixture, "Control of the health monitor of a played back file", "[health]" )
{
    record_temperatures();
    player p( ctx, file );
    REQUIRE( p.health );

    CHECK( p.health.get_log_severity() == RS2_LOG_SEVERITY_WARN );
    p.health.set_log_severity( RS2_LOG_SEVERITY_ERROR );
    CHECK( p.health.get_log_severity() == RS2_LOG_SEVERITY_ERROR );
    CHECK_THROWS( p.health.set_log_severity( RS2_LOG_SEVERITY_DEBUG ) );

    CHECK( p.health.get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_OFF );
    p.play_to_end();
    CHECK( p.played.get().empty() );  // no channel was started
    CHECK( *p.frames == 20 );

    p.health.start( TEMPERATURES );
    p.health.start( ERRORS );
    CHECK( p.health.get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_PAUSED );
    CHECK( p.health.get_state( ERRORS ) == RS2_HEALTH_CHANNEL_STATE_SILENT );  // not in the file
    p.play_slowly();
    p.start();
    REQUIRE( p.played.wait_for( 5 ) );
    CHECK( p.health.get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_ACTIVE );
    p.health.stop( TEMPERATURES );
    auto const count = p.played.get().size();
    CHECK( count < 20 );
    std::this_thread::sleep_for( milliseconds( 100 ) );
    CHECK( p.played.get().size() == count );
    p.health.start( TEMPERATURES );  // goes on from where the file is now
    p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
    auto const sequences = p.played.sequences();
    CHECK( sequences.back() == 19 );
    CHECK( sequences.size() < 20 );
}


TEST_CASE_METHOD( fixture, "Health reports come at their time in the playback", "[health]" )
{
    record_temperatures();
    player p( ctx, file );
    p.play_slowly();
    p.health.start( TEMPERATURES );
    std::vector< int > frames_before;  // each report
    std::mutex mutex;
    p.health.set_callback( [&]( rs2::health_report ) { std::lock_guard< std::mutex > lock( mutex ); frames_before.push_back( *p.frames ); } );
    auto const start = steady_clock::now();
    p.play_to_end();
    CHECK( steady_clock::now() - start > milliseconds( 350 ) );
    p.health.set_callback( []( rs2::health_report ) {} );
    REQUIRE( frames_before.size() == 20 );
    for( int i = 0; i < 20; ++i )
        CHECK( std::abs( frames_before[i] - ( i + 1 ) ) <= 2 );
}


TEST_CASE_METHOD( fixture, "Health reports after a pause, a seek and a restart of the playback", "[health]" )
{
    record_temperatures();
    std::vector< unsigned > all;
    for( unsigned i = 0; i < 20; ++i )
        all.push_back( i );

    player p( ctx, file );
    p.play_slowly();
    p.health.start( TEMPERATURES );

    SECTION( "pause" )
    {
        p.start();
        for( size_t count : { 4, 9, 14 } )
        {
            REQUIRE( p.played.wait_for( count ) );
            p.device.pause();
            CHECK( p.health.get_state( TEMPERATURES ) == RS2_HEALTH_CHANNEL_STATE_PAUSED );
            auto const paused_at = p.played.get().size();
            std::this_thread::sleep_for( milliseconds( 60 ) );
            CHECK( p.played.get().size() == paused_at );
            p.device.resume();
        }
        p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
        CHECK( p.played.sequences() == all );  // each one once
    }
    SECTION( "seek back" )
    {
        p.start();
        REQUIRE( p.played.wait_for( 10 ) );
        p.device.seek( milliseconds( 0 ) );
        p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
        auto sequences = p.played.sequences();
        REQUIRE( sequences.size() >= 30 );
        CHECK( std::vector< unsigned >( sequences.end() - 20, sequences.end() ) == all );
    }
    SECTION( "seek forward" )
    {
        p.start();
        REQUIRE( p.played.wait_for( 2 ) );
        p.device.seek( milliseconds( 300 ) );
        p.wait_for_status( RS2_PLAYBACK_STATUS_STOPPED );
        auto const reports = p.played.get();
        CHECK( reports.size() < 18 );
        CHECK( reports.back().sequence == 19 );
        for( auto const & report : reports )
            CHECK( report.lost_reports == 0 );  // skipped, not lost
    }
    SECTION( "restart" )
    {
        p.start();
        REQUIRE( p.played.wait_for( 5 ) );
        p.stop();
        auto const before = p.played.get().size();
        p.play_to_end();
        auto sequences = p.played.sequences();
        CHECK( std::vector< unsigned >( sequences.begin() + before, sequences.end() ) == all );
    }
}
