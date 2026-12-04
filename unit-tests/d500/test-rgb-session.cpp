// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:static!

#include <unit-tests/catch.h>
#include <src/ds/d500/d500-rgb-session.h>
#include <src/ds/d500/d500-private.h>
#include <src/platform/uvc-device-info.h>

using namespace librealsense;

namespace
{
class fake_sensor : public sensor_base
{
public:
    fake_sensor() : sensor_base( "Session fixture", nullptr ) {}
    stream_profiles init_stream_profiles() override { return {}; }
    stream_profiles const & get_raw_stream_profiles() const override { return _raw; }
    void open( stream_profiles const & ) override { _is_opened = true; }
    void start( rs2_frame_callback_sptr ) override { _is_streaming = true; }
    void stop() override { _is_streaming = false; }
    void close() override { _is_opened = false; }
private:
    stream_profiles _raw;
};

class fake_source : public option
{
public:
    float value = 0.f;
    bool fail = false;
    void set( float input ) override
    {
        if( fail ) throw invalid_value_exception( "Injected SET failure" );
        value = input;
    }
    float query() const override { return value; }
    option_range get_range() const override { return { 0.f, 1.f, 1.f, 0.f }; }
    bool is_enabled() const override { return true; }
    const char * get_description() const override { return "Session source fixture"; }
    void enable_recording( std::function< void( option const & ) > ) override {}
};

void open( std::shared_ptr< d500_rgb_session > const & session, fake_sensor & sensor )
{
    auto admission = session->acquire( sensor, true );
    sensor.open( {} );
    try { session->verify_after_open(); }
    catch( ... ) { sensor.close(); throw; }
}
void close( std::shared_ptr< d500_rgb_session > const & session, fake_sensor & sensor )
{
    auto admission = session->acquire( sensor, false );
    sensor.close();
}
}

TEST_CASE( "Perception preconfiguration spans open, stopped and final close", "[d500][software]" )
{
    auto session = std::make_shared< d500_rgb_session >();
    auto raw = std::make_shared< fake_source >();
    session->set_source( raw );
    d500_preconfiguration_option source( raw, session, true, false );
    fake_sensor middle, perception;

    auto first = session->acquire( middle, true );
    CHECK_THROWS_AS( source.set( 1.f ), wrong_api_call_sequence_exception );
    middle.open( {} );
    first.reset();
    open( session, perception );
    middle.stop();
    CHECK( source.is_read_only() );
    CHECK_THROWS_AS( source.set( 1.f ), wrong_api_call_sequence_exception );
    close( session, middle );
    CHECK_THROWS_AS( source.set( 1.f ), wrong_api_call_sequence_exception );
    close( session, perception );
    CHECK_FALSE( source.is_read_only() );
    CHECK_NOTHROW( source.set( 1.f ) );
    CHECK( raw->value == 1.f );
}

TEST_CASE( "Failed opens release reservations and a cross-client source drift rejects start", "[d500][software]" )
{
    auto session = std::make_shared< d500_rgb_session >();
    auto raw = std::make_shared< fake_source >();
    session->set_source( raw );
    d500_preconfiguration_option source( raw, session, true, false );
    fake_sensor sensor;
    { auto failed_open = session->acquire( sensor, true ); }
    CHECK_NOTHROW( source.set( 0.f ) );
    open( session, sensor );
    raw->value = 1.f;  // another client changes the XU before the first FW STREAMON
    CHECK_THROWS_AS( session->acquire( sensor, true ), wrong_api_call_sequence_exception );
    close( session, sensor );
    CHECK_NOTHROW( open( session, sensor ) );
    close( session, sensor );
    raw->fail = true;
    CHECK_THROWS_AS( source.set( 0.f ), invalid_value_exception );
    raw->fail = false;
    CHECK_NOTHROW( source.set( 0.f ) );
}

TEST_CASE( "A source change between admission and UVC COMMIT fails open", "[d500][software]" )
{
    auto session = std::make_shared< d500_rgb_session >();
    auto raw = std::make_shared< fake_source >();
    session->set_source( raw );
    fake_sensor sensor;
    auto admission = session->acquire( sensor, true );
    raw->value = 1.f;  // A different process writes before this sensor commits.
    sensor.open( {} );
    CHECK_THROWS_AS( session->verify_after_open(), wrong_api_call_sequence_exception );
    sensor.close();
    admission.reset();
    CHECK_NOTHROW( open( session, sensor ) );
    close( session, sensor );
}

TEST_CASE( "Pending Prototype configuration blocks admissions and failed writes remain conservative", "[d500][software]" )
{
    auto session = std::make_shared< d500_rgb_session >();
    fake_sensor sensor;
    session->configure( [] {}, true, 2.f, 0.f );
    CHECK_THROWS_AS( session->acquire( sensor, true ), wrong_api_call_sequence_exception );
    CHECK_THROWS_AS( session->configure( [] {}, false, 1.f, 0.f ), wrong_api_call_sequence_exception );
    session->configure( [] {}, true, 0.f, 0.f );
    CHECK_NOTHROW( open( session, sensor ) );
    close( session, sensor );
    CHECK_THROWS_AS( session->configure( [] { throw invalid_value_exception( "Uncertain write" ); }, true, 2.f, 0.f ),
                     invalid_value_exception );
    CHECK_THROWS_AS( session->acquire( sensor, true ), wrong_api_call_sequence_exception );
}

TEST_CASE( "Trio factory topology ignores duplicate pins and accepts CDC interface shifts", "[d500][software]" )
{
    for( uint16_t left : { 14, 16, 18 } )
    {
        std::vector< platform::uvc_device_info > infos;
        for( uint16_t mi : { uint16_t( 0 ), uint16_t( 3 ), uint16_t( 9 ), uint16_t( 11 ), left, uint16_t( left + 2 ) } )
        {
            platform::uvc_device_info info{};
            info.pid = ds::D585_3RGB_PROTO_PID;
            info.mi = mi;
            info.usb_conn_spec = platform::usb3_type;
            infos.push_back( info );
            infos.push_back( info );
        }
        auto roles = ds::trio_rgb_control_interfaces( infos );
        CHECK( roles.first == left );
        CHECK( roles.second == left + 2 );
        infos.back().is_mipi = true;
        CHECK_THROWS_AS( ds::trio_rgb_control_interfaces( infos ), invalid_value_exception );
        infos.back().is_mipi = false;
        infos.erase( infos.begin() + 2, infos.begin() + 4 );
        CHECK_THROWS_AS( ds::trio_rgb_control_interfaces( infos ), invalid_value_exception );
    }
}
