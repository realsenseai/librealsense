// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include "../catch.h"
#include "health-test-reports.h"
#include "health-fake-hid.h"

#include <librealsense2/rs.hpp>
#include <src/api.h>
#include <src/context.h>
#include <src/environment.h>
#include <src/health/health-sensor.h>
#include <src/pipeline/aggregator.h>
#include <src/software-device.h>
#include <src/software-device-info.h>
#include <src/software-sensor.h>
#include <src/stream.h>
#include <rsutils/json.h>
#include <rsutils/os/special-folder.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <vector>

using namespace librealsense::health;
using std::chrono::milliseconds;


namespace {


constexpr auto ERRORS = RS2_HEALTH_CHANNEL_ERRORS;
constexpr auto LOGS = RS2_HEALTH_CHANNEL_LOGS;
constexpr auto TEMPERATURES = RS2_HEALTH_CHANNEL_TEMPERATURES;

constexpr int WIDTH = 16, HEIGHT = 8;


// A depth sensor that the test feeds, and a health sensor over a fake link
class test_device : public librealsense::software_device
{
public:
    std::shared_ptr< fake_hid > hid = std::make_shared< fake_hid >();
    librealsense::software_sensor * depth;
    std::shared_ptr< librealsense::stream_profile_interface > depth_profile;
    std::shared_ptr< librealsense::health_sensor > health;

    explicit test_device( std::shared_ptr< librealsense::software_device_info > const & info )
        : software_device( info )
    {
        depth = &add_software_sensor( "Stereo Module" );
        rs2_video_stream stream{ RS2_STREAM_DEPTH, 0, 1, WIDTH, HEIGHT, 30, 2, RS2_FORMAT_Z16, {} };
        depth_profile = depth->add_video_stream( stream, true );
        register_extrinsic( *depth_profile );

        health = std::make_shared< librealsense::health_sensor >( this,
                                                                 std::make_unique< hid_health_transport >( hid ),
                                                                 monitor_timing{ milliseconds( 10 ), milliseconds( 20 ) } );
        for( auto & s : health->get_streams() )
        {
            librealsense::environment::get_instance().get_extrinsics_graph().register_same_extrinsics( *depth_profile, *s );
            register_extrinsic( *s );
        }
        add_sensor( health );
    }
    ~test_device() override { health->shutdown(); }

    void send_depth( int number )
    {
        rs2_software_video_frame frame{};
        frame.pixels = new uint8_t[WIDTH * HEIGHT * 2]();
        frame.deleter = []( void * p ) { delete[] static_cast< uint8_t * >( p ); };
        frame.stride = WIDTH * 2;
        frame.bpp = 2;
        frame.timestamp = number * 33.;
        frame.domain = RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK;
        frame.frame_number = number;
        frame.depth_units = 0.001f;
        rs2_stream_profile profile{ depth_profile.get(), depth_profile };
        frame.profile = &profile;
        depth->on_video_frame( frame );
    }
};


struct health_data
{
    int channel;
    std::vector< uint8_t > bytes;
    unsigned long long number;
    double timestamp;
    rs2_timestamp_domain domain;
    rs2_metadata_type counter, time_us, lost_reports;
    unsigned lost_items;

    explicit health_data( rs2::health_frame const & f )
        : channel( f.get_channel() )
        , bytes( static_cast< const uint8_t * >( f.get_data() ), static_cast< const uint8_t * >( f.get_data() ) + f.get_data_size() )
        , number( f.get_frame_number() )
        , timestamp( f.get_timestamp() )
        , domain( f.get_frame_timestamp_domain() )
        , counter( f.get_frame_metadata( RS2_FRAME_METADATA_FRAME_COUNTER ) )
        , time_us( f.get_frame_metadata( RS2_FRAME_METADATA_FRAME_TIMESTAMP ) )
        , lost_reports( f.get_frame_metadata( RS2_FRAME_METADATA_HEALTH_LOST_REPORTS ) )
        , lost_items( f.get_lost_items() )
    {
    }

    bool operator==( health_data const & o ) const
    {
        return channel == o.channel && bytes == o.bytes && number == o.number && std::abs( timestamp - o.timestamp ) < 1e-3
            && domain == o.domain && counter == o.counter && time_us == o.time_us && lost_reports == o.lost_reports
            && lost_items == o.lost_items;
    }
};


struct collector
{
    std::mutex mutex;
    std::vector< health_data > frames;

    void operator()( rs2::frame f )
    {
        std::lock_guard< std::mutex > lock( mutex );
        frames.emplace_back( f.as< rs2::health_frame >() );
    }
    size_t count()
    {
        std::lock_guard< std::mutex > lock( mutex );
        return frames.size();
    }
    bool wait( size_t n ) { return wait_for( [&] { return count() >= n; } ); }
    std::vector< health_data > of( int channel )
    {
        std::lock_guard< std::mutex > lock( mutex );
        std::vector< health_data > result;
        for( auto & f : frames )
            if( f.channel == channel )
                result.push_back( f );
        return result;
    }
};


rs2::health_sensor find_health( rs2::device const & dev )
{
    for( auto && s : dev.query_sensors() )
        if( s.is< rs2::health_sensor >() )
            return s;
    return rs2::sensor();
}


struct fixture
{
    std::shared_ptr< librealsense::software_device_info > info
        = std::make_shared< librealsense::software_device_info >( librealsense::context::make( rsutils::json::object( { { "dds", false } } ) ) );
    std::shared_ptr< test_device > internal = std::make_shared< test_device >( info );
    std::shared_ptr< fake_hid > hid = internal->hid;
    rs2::device dev{ std::shared_ptr< rs2_device >( new rs2_device{ internal }, rs2_delete_device ) };
    rs2::health_sensor health = find_health( dev );
    collector received;

    fixture() { info->set_device( internal ); }
    std::function< void( rs2::frame ) > callback() { return [this]( rs2::frame f ) { received( f ); }; }
};


struct temp_file
{
    std::string const path;
    explicit temp_file( std::string const & name )
        : path( rsutils::os::get_special_folder( rsutils::os::special_folder::temp_folder ) + name )
    {
        std::remove( path.c_str() );
    }
    ~temp_file() { std::remove( path.c_str() ); }
};


report_builder temperatures( uint8_t sequence )
{
    return report_builder( TEMPERATURES, sequence, 1000000 + sequence * 1000 ).temperatures( 40, 41, 42 );
}
report_builder error( uint8_t sequence )
{
    return report_builder( ERRORS, sequence, 2000000 + sequence * 1000 ).error( 12, 1900000 );
}


}  // namespace


TEST_CASE_METHOD( fixture, "Health sensor profiles and options", "[health]" )
{
    REQUIRE( health );
    CHECK( std::string( health.get_info( RS2_CAMERA_INFO_NAME ) ) == "Health Monitor" );
    auto const profiles = health.get_stream_profiles();
    REQUIRE( profiles.size() == RS2_HEALTH_CHANNEL_COUNT );
    for( auto & p : profiles )
    {
        CHECK( p.stream_type() == RS2_STREAM_HEALTH );
        CHECK( p.format() == RS2_FORMAT_HEALTH_REPORT );
        CHECK_FALSE( p.is_default() );
        CHECK_NOTHROW( p.get_extrinsics_to( dev.query_sensors()[0].get_stream_profiles()[0] ) );
    }
    CHECK( health.get_profile( TEMPERATURES ).stream_index() == TEMPERATURES );

    CHECK( health.get_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD ) == 1000 );
    health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, 200 );
    CHECK( hid->writes == 0 );  // sent when the stream starts
    for( float bad : { 0.f, 50.f, 150.f, 3600100.f } )
        CHECK_THROWS( health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, bad ) );

    health.open( health.get_profile( TEMPERATURES ) );
    CHECK( hid->writes == 0 );
    health.start( callback() );
    CHECK( hid->control( TEMPERATURES ).period_ms == 200 );
    health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, 60000 );
    CHECK( hid->control( TEMPERATURES ).period_ms == 60000 );
    CHECK( hid->control( ERRORS ).enable == 0 );

    hid->refuse = true;
    CHECK_THROWS( health.set_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD, 300 ) );
    CHECK( health.get_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD ) == 60000 );
    hid->refuse = false;

    CHECK( health.get_option( RS2_OPTION_HEALTH_LOG_SEVERITY ) == RS2_LOG_SEVERITY_WARN );
    health.set_option( RS2_OPTION_HEALTH_LOG_SEVERITY, RS2_LOG_SEVERITY_ERROR );
    CHECK_THROWS( health.set_option( RS2_OPTION_HEALTH_LOG_SEVERITY, RS2_LOG_SEVERITY_DEBUG ) );
    health.open( health.get_profile( LOGS ) );
    CHECK( hid->control( LOGS ).log_severity == FW_LOG_ERROR );
    health.stop();
    health.close();
    CHECK_FALSE( hid->is_open() );
}


TEST_CASE_METHOD( fixture, "Health channels open and close while others run", "[health]" )
{
    health.open( health.get_profile( TEMPERATURES ) );
    CHECK_THROWS( health.open( health.get_profile( TEMPERATURES ) ) );
    health.start( callback() );
    hid->send( temperatures( 0 ) );
    hid->send( error( 0 ) );  // not open
    CHECK( received.wait( 1 ) );

    health.open( health.get_profile( ERRORS ) );
    CHECK( hid->control( ERRORS ).enable == 1 );
    CHECK( health.get_active_streams().size() == 2 );
    hid->send( error( 0 ) );
    hid->send( temperatures( 1 ) );
    CHECK( received.wait( 3 ) );

    health.close( { health.get_profile( TEMPERATURES ) } );
    CHECK( hid->control( TEMPERATURES ).enable == 0 );
    CHECK( hid->control( ERRORS ).enable == 1 );
    hid->send( temperatures( 2 ) );
    hid->send( error( 1 ) );
    CHECK( received.wait( 4 ) );
    CHECK( received.of( TEMPERATURES ).size() == 2 );
    CHECK( received.of( ERRORS ).size() == 2 );

    hid->refuse = true;
    CHECK_THROWS( health.open( health.get_profile( LOGS ) ) );
    CHECK( health.get_active_streams().size() == 1 );
    hid->refuse = false;

    // The last one stops the sensor
    CHECK_THROWS( health.close( { health.get_profile( TEMPERATURES ) } ) );
    health.close( { health.get_profile( ERRORS ) } );
    CHECK_FALSE( hid->is_open() );
    CHECK_THROWS( health.stop() );
    health.open( health.get_profile( ERRORS ) );
    health.start( callback() );
    health.stop();
    health.close();
}


TEST_CASE_METHOD( fixture, "Health frame content and metadata", "[health]" )
{
    std::vector< rs2::health_error > errors;
    std::vector< std::vector< uint8_t > > logs;
    float soc = 0, imu = -1;
    std::atomic< int > count{ 0 };
    health.open( health.get_stream_profiles() );
    health.start(
        [&]( rs2::frame f )
        {
            received( f );
            auto const frame = f.as< rs2::health_frame >();
            for( auto && e : frame.get_errors() )
                errors.push_back( e );
            for( auto && l : frame.get_logs() )
                logs.push_back( l.data() );
            frame.get_temperature( RS2_HEALTH_TEMPERATURE_SOC, soc );
            frame.get_temperature( RS2_HEALTH_TEMPERATURE_IMU, imu );
            ++count;
        } );
    auto const raw = report_builder( ERRORS, 255, 4000000000u ).error( 12, 3999000000u ).lost( 3 ).build();
    hid->send( report_builder( ERRORS, 255, 4000000000u ).error( 12, 3999000000u ).lost( 3 ) );
    hid->send( report_builder( ERRORS, 2, 4000001000u ) );  // without data, after a wrap and two lost reports
    hid->send( report_builder( LOGS ).log( 4, 0x11 ) );
    hid->send( report_builder( TEMPERATURES ).temperatures( 55, 1, 2, false ) );
    REQUIRE( wait_for( [&] { return count == 4; } ) );
    health.stop();
    health.close();

    auto const got = received.of( ERRORS );
    REQUIRE( got.size() == 2 );
    CHECK( got[0].bytes == std::vector< uint8_t >( raw.begin(), raw.end() ) );
    CHECK( got[0].counter == 255 );
    CHECK( got[0].time_us == 4000000000u );
    CHECK( got[0].timestamp == 4000000. );
    CHECK( got[0].domain == RS2_TIMESTAMP_DOMAIN_HARDWARE_CLOCK );
    CHECK( got[0].lost_items == 3 );
    CHECK( got[1].counter == 2 );
    CHECK( got[1].number == 258 );
    CHECK( got[1].lost_reports == 2 );

    REQUIRE( errors.size() == 1 );
    CHECK( errors[0].code == 12 );
    CHECK_FALSE( errors[0].description.empty() );
    CHECK( errors[0].timestamp == 3999000. );
    REQUIRE( logs.size() == 1 );
    CHECK( logs[0].back() == 0x11 );
    CHECK( soc == 55 );
    CHECK( imu == -1 );
}


TEST_CASE_METHOD( fixture, "Health options are read while a callback runs", "[health]" )
{
    std::atomic< bool > in_callback{ false }, leave{ false };
    health.open( health.get_profile( TEMPERATURES ) );
    health.start(
        [&]( rs2::frame )
        {
            in_callback = true;
            wait_for( [&] { return leave.load(); } );
        } );
    hid->send( temperatures( 0 ) );
    REQUIRE( wait_for( [&] { return in_callback.load(); } ) );
    std::atomic< bool > done{ false };
    std::thread reader(
        [&]
        {
            health.get_option( RS2_OPTION_HEALTH_TEMPERATURES_PERIOD );
            health.get_option( RS2_OPTION_HEALTH_LOG_SEVERITY );
            done = true;
        } );
    bool const read_in_time = wait_for( [&] { return done.load(); } );
    leave = true;
    reader.join();
    CHECK( read_in_time );
    health.stop();
    health.close();
}


TEST_CASE_METHOD( fixture, "Health record and playback", "[health]" )
{
    bool const compress = GENERATE( false, true );
    temp_file const file( "lrs-test-health.db3" );
    std::vector< std::string > descriptions;
    {
        rs2::recorder recorder( file.path, dev, compress );
        auto recorded = find_health( recorder );
        REQUIRE( recorded );
        auto depth = recorder.query_sensors()[0];
        depth.open( depth.get_stream_profiles()[0] );
        depth.start( []( rs2::frame ) {} );
        recorded.set_option( RS2_OPTION_HEALTH_ERRORS_PERIOD, 700 );
        recorded.open( { recorded.get_profile( TEMPERATURES ), recorded.get_profile( LOGS ) } );
        recorded.start(
            [&]( rs2::frame f )
            {
                received( f );
                for( auto && e : f.as< rs2::health_frame >().get_errors() )
                    descriptions.push_back( e.description );
            } );
        size_t sent = 0;
        // The numbers wrap, and one report is lost
        for( int i = 250; i < 260; ++i )
        {
            internal->send_depth( i );
            if( i == 253 )
                recorded.open( recorded.get_profile( ERRORS ) );  // while the others run
            hid->send( temperatures( uint8_t( i ) ) );
            ++sent;
            if( i >= 253 && i != 256 )
            {
                hid->send( error( uint8_t( i ) ) );
                ++sent;
            }
            REQUIRE( received.wait( sent ) );
            std::this_thread::sleep_for( milliseconds( 5 ) );
        }
        hid->send( report_builder( LOGS ).log( 4, 0x11 ).lost( 2 ) );
        REQUIRE( received.wait( ++sent ) );
        recorded.stop();
        recorded.close();
        depth.stop();
        depth.close();
    }

    rs2::context ctx( "{\"dds\":false}" );
    collector played;
    std::vector< std::string > played_descriptions;

    SECTION( "sensor" )
    {
        auto playback = ctx.load_device( file.path );
        playback.set_real_time( false );
        auto sensor = find_health( playback );
        REQUIRE( sensor );
        CHECK( sensor.get_stream_profiles().size() == 3 );  // the channels that had reports
        CHECK( sensor.get_option( RS2_OPTION_HEALTH_ERRORS_PERIOD ) == 700 );
        CHECK_THROWS( sensor.get_profile( RS2_HEALTH_CHANNEL_METRICS ) );
        CHECK( playback.is< rs2::firmware_logger >() );
        CHECK_NOTHROW( sensor.get_profile( ERRORS ).get_extrinsics_to( playback.query_sensors()[0].get_stream_profiles()[0] ) );

        sensor.open( sensor.get_stream_profiles() );
        std::atomic< bool > stopped{ false };
        playback.set_status_changed_callback( [&]( rs2_playback_status s ) { stopped = s == RS2_PLAYBACK_STATUS_STOPPED; } );
        sensor.start(
            [&]( rs2::frame f )
            {
                played( f );
                for( auto && e : f.as< rs2::health_frame >().get_errors() )
                    played_descriptions.push_back( e.description );
            } );
        REQUIRE( wait_for( [&] { return stopped.load(); } ) );
        for( auto channel : { ERRORS, LOGS, TEMPERATURES } )
        {
            CAPTURE( channel, compress );
            CHECK( played.of( channel ) == received.of( channel ) );
        }
        CHECK( played.count() == received.count() );
        CHECK_FALSE( descriptions.empty() );
        CHECK( played_descriptions == descriptions );
        sensor.close();
    }
    SECTION( "real time, with a slow callback" )
    {
        auto playback = ctx.load_device( file.path );
        auto sensor = find_health( playback );
        sensor.open( sensor.get_profile( TEMPERATURES ) );
        sensor.start(
            [&]( rs2::frame f )
            {
                std::this_thread::sleep_for( milliseconds( 15 ) );  // the reports are 5 ms apart
                played( f );
            } );
        CHECK( played.wait( received.of( TEMPERATURES ).size() ) );
        sensor.stop();
        sensor.close();
        CHECK( played.of( TEMPERATURES ) == received.of( TEMPERATURES ) );
    }
    SECTION( "some of the channels" )
    {
        auto playback = ctx.load_device( file.path );
        auto sensor = find_health( playback );
        sensor.open( sensor.get_profile( ERRORS ) );
        sensor.open( sensor.get_profile( LOGS ) );
        CHECK( sensor.get_active_streams().size() == 2 );
        sensor.close( { sensor.get_profile( LOGS ) } );
        CHECK( sensor.get_active_streams().size() == 1 );
        playback.set_real_time( false );
        sensor.start( [&]( rs2::frame f ) { played( f ); } );
        CHECK( played.wait( received.of( ERRORS ).size() ) );
        sensor.close( { sensor.get_profile( ERRORS ) } );
        CHECK( played.of( ERRORS ) == received.of( ERRORS ) );
        CHECK( played.of( LOGS ).empty() );
    }
    SECTION( "pipeline" )
    {
        rs2::config cfg;
        cfg.enable_device_from_file( file.path, false );
        rs2::pipeline pipe( ctx );
        auto profile = pipe.start( cfg );
        profile.get_device().as< rs2::playback >().set_real_time( false );
        int depth_frames = 0;
        rs2::frameset set;
        while( pipe.try_wait_for_frames( &set, 1000 ) )
            for( auto && f : set )
                if( f.is< rs2::health_frame >() )
                    played( f );
                else
                    ++depth_frames;
        CHECK( depth_frames > 0 );
        // Each once and in order. Playback starts with the first sensor, so the others may miss its first frames, and what
        // comes after the last depth frame has no frameset to come with.
        for( auto channel : { ERRORS, TEMPERATURES } )
        {
            auto const all = received.of( channel );
            auto const got = played.of( channel );
            CHECK( got.size() >= all.size() / 2 );
            CHECK( std::search( all.begin(), all.end(), got.begin(), got.end() ) != all.end() );
        }
    }
}


TEST_CASE( "File without health", "[health]" )
{
    temp_file const file( "lrs-test-no-health.db3" );
    {
        rs2::software_device dev;
        auto sensor = dev.add_sensor( "Stereo Module" );
        sensor.add_video_stream( { RS2_STREAM_DEPTH, 0, 1, WIDTH, HEIGHT, 30, 2, RS2_FORMAT_Z16, {} }, true );
        rs2::recorder recorder( file.path, dev );
    }
    auto playback = rs2::context( "{\"dds\":false}" ).load_device( file.path );
    CHECK_FALSE( find_health( playback ) );
    CHECK_FALSE( playback.is< rs2::firmware_logger >() );
}


TEST_CASE_METHOD( fixture, "Health frames in the framesets of a pipeline", "[health]" )
{
    using librealsense::frame_holder;
    int const depth_id = internal->depth_profile->get_unique_id();
    bool const has_depth = GENERATE( true, false );
    librealsense::pipeline::aggregator aggregator( has_depth ? std::vector< int >{ depth_id } : std::vector< int >{}, {} );

    auto invoke = [&]( rs2::frame f )
    {
        rs2_frame_add_ref( f.get(), nullptr );  // the holder's
        aggregator.invoke( frame_holder( (librealsense::frame_interface *)f.get() ) );
    };
    // The health counters in the next frameset; -1 when there is none
    auto next = [&]
    {
        std::vector< int > counters;
        frame_holder set;
        if( ! aggregator.try_dequeue( &set ) )
            return std::vector< int >{ -1 };
        rs2_frame * raw = (rs2_frame *)set.frame;
        set.frame = nullptr;
        for( auto && f : rs2::frameset( rs2::frame( raw ) ) )
            if( f.is< rs2::health_frame >() )
                counters.push_back( int( f.get_frame_metadata( RS2_FRAME_METADATA_FRAME_COUNTER ) ) );
        return counters;
    };
    health.open( health.get_profile( TEMPERATURES ) );
    std::atomic< int > handled{ 0 };
    health.start( [&]( rs2::frame f ) { invoke( std::move( f ) ); ++handled; } );
    auto send_health = [&]( int sequence )
    {
        int const before = handled;
        hid->send( temperatures( uint8_t( sequence ) ) );
        REQUIRE( wait_for( [&] { return handled > before; } ) );
    };
    auto depth = dev.query_sensors()[0];
    depth.open( depth.get_stream_profiles()[0] );
    depth.start( [&]( rs2::frame f ) { invoke( std::move( f ) ); } );

    if( has_depth )
    {
        internal->send_depth( 1 );
        CHECK( next() == std::vector< int >{} );  // does not wait for health
        send_health( 0 );
        CHECK( next() == std::vector< int >{ -1 } );
        internal->send_depth( 2 );
        CHECK( next() == std::vector< int >{ 0 } );
        internal->send_depth( 3 );
        CHECK( next() == std::vector< int >{} );  // once
        send_health( 1 );
        internal->send_depth( 4 );  // replaced before it is read
        send_health( 2 );
        internal->send_depth( 5 );
        CHECK( next() == std::vector< int >{ 1, 2 } );
        for( int i = 3; i < 23; ++i )
            send_health( i );
        internal->send_depth( 6 );
        CHECK( next() == std::vector< int >{ 15, 16, 17, 18, 19, 20, 21, 22 } );  // the last ones
    }
    else
    {
        send_health( 0 );
        CHECK( next() == std::vector< int >{ 0 } );
        send_health( 1 );
        send_health( 2 );
        CHECK( next() == std::vector< int >{ 1, 2 } );
    }
    health.stop();
    health.close();
    depth.stop();
    depth.close();
    aggregator.stop();
}
