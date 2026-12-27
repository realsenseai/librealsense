// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake: static!

#include <unit-tests/catch.h>

#include <src/ds/d500/pose-transport.h>
#include <src/ds/d500/tracker-pose-parser.h>
#include <rsutils/number/crc32.h>

#include <stdexcept>
#include <string>
#include <vector>

using namespace librealsense;
using namespace librealsense::pose_tracker;

namespace {

size_t mux_frame_size()
{
    return mux_pose_transport::STREAM.frame.payload_size;
}

// A state-only report: timestamp 5 us, state RUNNING
std::vector< uint8_t > make_report( uint32_t sequence, size_t size )
{
    std::vector< uint8_t > const message = { F_TIMESTAMP_US << 3, 5, F_STATE << 3, RS2_TRACKER_STATE_RUNNING };
    uint32_t const crc = rsutils::number::calc_crc32( message.data(), message.size() );
    std::vector< uint8_t > report( size );
    report[0] = POSE_REPORT_ID;
    report[POSE_VERSION_OFFSET] = POSE_FORMAT_VERSION;
    report[POSE_LENGTH_OFFSET] = uint8_t( message.size() );
    report[POSE_LENGTH_OFFSET + 1] = POSE_CRC_VALID >> 8;
    for( int i = 0; i < 4; ++i )
    {
        report[POSE_SEQUENCE_OFFSET + i] = uint8_t( sequence >> ( 8 * i ) );
        report[POSE_CRC_OFFSET + i] = uint8_t( crc >> ( 8 * i ) );
    }
    std::copy( message.begin(), message.end(), report.begin() + POSE_HEADER_SIZE );
    return report;
}

platform::stream_profile frame_profile( uint32_t fps )
{
    auto const & frame = mux_pose_transport::STREAM.frame;
    return { frame.width, frame.height, fps, frame.format };
}

// Records the calls, and can refuse the stream
class fake_stream : public platform::uvc_device
{
public:
    std::vector< std::string > calls;
    platform::frame_callback callback;
    std::vector< platform::stream_profile > profiles = { frame_profile( 90 ), frame_profile( 30 ) };
    platform::stream_profile committed{};
    bool refuse = false;
    platform::power_state power = platform::D3;

    void probe_and_commit( platform::stream_profile p, platform::frame_callback cb, int ) override
    {
        calls.push_back( "commit" );
        committed = p;
        callback = cb;
    }
    void stream_on( std::function< void( const notification & ) > ) override
    {
        calls.push_back( "stream on" );
        if( refuse )
            throw std::runtime_error( "refused" );
    }
    void start_callbacks() override { calls.push_back( "callbacks on" ); }
    void stop_callbacks() override { calls.push_back( "callbacks off" ); }
    void close( platform::stream_profile ) override { calls.push_back( "close" ); }
    void set_power_state( platform::power_state s ) override
    {
        calls.push_back( s == platform::D0 ? "D0" : "D3" );
        power = s;
    }
    platform::power_state get_power_state() const override { return power; }
    void init_xu( const platform::extension_unit & ) override {}
    bool set_xu( const platform::extension_unit &, uint8_t, const uint8_t *, int ) override { return false; }
    bool get_xu( const platform::extension_unit &, uint8_t, uint8_t *, int ) const override { return false; }
    platform::control_range get_xu_range( const platform::extension_unit &, uint8_t, int ) const override { return {}; }
    bool get_pu( rs2_option, int32_t & ) const override { return false; }
    bool set_pu( rs2_option, int32_t ) override { return false; }
    platform::control_range get_pu_range( rs2_option ) const override { return {}; }
    std::vector< platform::stream_profile > get_profiles() const override
    {
        return power == platform::D0 ? profiles : std::vector< platform::stream_profile >();
    }
    void lock() const override {}
    void unlock() const override {}
    std::string get_device_location() const override { return "ir-node"; }
    platform::usb_spec get_usb_specification() const override { return platform::usb_undefined; }
    bool is_platform_jetson() const override { return false; }
};

using strings = std::vector< std::string >;

}  // namespace


TEST_CASE( "pose report padded to a mux frame" )
{
    auto report = make_report( 7, mux_frame_size() );
    tracker_pose pose;
    REQUIRE( parse_pose_report( report.data(), report.size(), pose ) == parse_status::ok );
    CHECK( pose.sequence == 7 );
    CHECK( pose.timestamp_us == 5 );
    CHECK( pose.state == RS2_TRACKER_STATE_RUNNING );

    // The padding is not a part of the message
    report.back() = 0xFF;
    CHECK( parse_pose_report( report.data(), report.size(), pose ) == parse_status::ok );
    report[POSE_HEADER_SIZE + 1] ^= 1;
    CHECK( parse_pose_report( report.data(), report.size(), pose ) == parse_status::bad_crc );
    CHECK( parse_pose_report( report.data(), POSE_HEADER_SIZE + 1, pose ) == parse_status::too_short );
}


TEST_CASE( "mux stream descriptor" )
{
    auto const & stream = mux_pose_transport::STREAM;
    CHECK_FALSE( stream.metadata.native_required );  // the camera sends the pose without a metadata block
    CHECK( stream.frame.payload_size == stream.frame.width * stream.frame.height );
}


TEST_CASE( "mux transport start and stop" )
{
    auto stream = std::make_shared< fake_stream >();
    mux_pose_transport transport( stream );
    CHECK( transport.is_carried() );
    CHECK( stream->power == platform::D3 );
    stream->calls.clear();

    size_t received = 0;
    transport.start( [&]( const uint8_t * data, size_t size )
                     {
                         CHECK( data[0] == POSE_REPORT_ID );
                         received = size;
                     } );
    CHECK( stream->calls == strings{ "D0", "commit", "callbacks on", "stream on" } );
    CHECK( stream->committed.fps == 90 );

    auto const report = make_report( 0, mux_frame_size() );
    platform::frame_object frame{};
    frame.pixels = report.data();
    frame.frame_size = report.size();
    bool released = false;
    stream->callback( stream->committed, frame, [&] { released = true; } );
    CHECK( received == report.size() );
    CHECK( released );

    stream->calls.clear();
    transport.stop();
    CHECK( stream->calls == strings{ "callbacks off", "close", "D3" } );
}


TEST_CASE( "mux transport refused" )
{
    auto stream = std::make_shared< fake_stream >();
    stream->refuse = true;
    mux_pose_transport transport( stream );
    CHECK_THROWS( transport.start( []( const uint8_t *, size_t ) {} ) );
    CHECK( stream->calls == strings{ "D0", "commit", "callbacks on", "stream on", "callbacks off", "close", "D3" } );

    stream->profiles.clear();
    CHECK_FALSE( transport.is_carried() );
    CHECK_THROWS( transport.start( []( const uint8_t *, size_t ) {} ) );
    CHECK( stream->power == platform::D3 );
}
