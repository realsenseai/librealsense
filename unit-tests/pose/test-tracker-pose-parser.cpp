// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:add-file ../../src/ds/d500/tracker-pose-parser.cpp
//#cmake:dependencies rsutils

#include "../catch.h"
#include <src/ds/d500/tracker-pose-parser.h>
#include <rsutils/number/crc32.h>

#include <cmath>
#include <cstring>
#include <vector>

using namespace librealsense;
using namespace librealsense::pose_tracker;
using Catch::Approx;


// Golden reports encoded by the standard protobuf runtime from the TrackerPose v1 schema (plus future fields and
// enum values 99, unknown to v1), see golden-pose-reports.py. ROS axes on the wire.
// full
static const std::vector< uint8_t > GOLDEN_FULL = {
    0x04, 0x01, 0xa4, 0x80, 0x07, 0x00, 0x00, 0x00, 0xc8, 0xe4, 0x7b, 0xd4, 0x08, 0x94, 0xb4, 0xe4,
    0xf4, 0xcb, 0x03, 0x10, 0x03, 0x18, 0x04, 0x28, 0x01, 0x30, 0x02, 0x3a, 0x0f, 0x0d, 0x00, 0x00,
    0x80, 0x3f, 0x15, 0x00, 0x00, 0x00, 0x40, 0x1d, 0x00, 0x00, 0x40, 0x40, 0x42, 0x0a, 0x1d, 0xf3,
    0x04, 0x35, 0x3f, 0x25, 0xf3, 0x04, 0x35, 0x3f, 0x4a, 0x0f, 0x0d, 0x00, 0x00, 0x00, 0x3f, 0x15,
    0x00, 0x00, 0x80, 0xbe, 0x1d, 0x00, 0x00, 0x00, 0x3e, 0x52, 0x0f, 0x0d, 0xcd, 0xcc, 0xcc, 0x3d,
    0x15, 0xcd, 0xcc, 0x4c, 0x3e, 0x1d, 0x9a, 0x99, 0x99, 0xbe, 0x5a, 0x54, 0x0a, 0xd7, 0x23, 0x3c,
    0x0a, 0xd7, 0xa3, 0x3c, 0x8f, 0xc2, 0xf5, 0x3c, 0x0a, 0xd7, 0x23, 0x3d, 0xcd, 0xcc, 0x4c, 0x3d,
    0x8f, 0xc2, 0x75, 0x3d, 0x29, 0x5c, 0x8f, 0x3d, 0x0a, 0xd7, 0xa3, 0x3d, 0xec, 0x51, 0xb8, 0x3d,
    0xcd, 0xcc, 0xcc, 0x3d, 0xae, 0x47, 0xe1, 0x3d, 0x8f, 0xc2, 0xf5, 0x3d, 0xb8, 0x1e, 0x05, 0x3e,
    0x29, 0x5c, 0x0f, 0x3e, 0x9a, 0x99, 0x19, 0x3e, 0x0a, 0xd7, 0x23, 0x3e, 0x7b, 0x14, 0x2e, 0x3e,
    0xec, 0x51, 0x38, 0x3e, 0x5c, 0x8f, 0x42, 0x3e, 0xcd, 0xcc, 0x4c, 0x3e, 0x3d, 0x0a, 0x57, 0x3e,
};  // 176 B, padded with zeros to 224 B
static constexpr size_t GOLDEN_FULL_SIZE = 224;
// state_only
static const std::vector< uint8_t > GOLDEN_STATE_ONLY = {
    0x04, 0x01, 0x0e, 0x80, 0x00, 0x00, 0x00, 0x00, 0xba, 0xb6, 0xcc, 0x14, 0x08, 0xe8, 0x07, 0x10,
    0x02, 0x18, 0x01, 0x42, 0x05, 0x25, 0x00, 0x00, 0x80, 0x3f,
};  // 26 B, padded with zeros to 224 B
static constexpr size_t GOLDEN_STATE_ONLY_SIZE = 224;
// negzero_max
static const std::vector< uint8_t > GOLDEN_NEGZERO_MAX = {
    0x04, 0x01, 0x25, 0x80, 0xff, 0xff, 0xff, 0xff, 0x31, 0x71, 0xad, 0x3e, 0x08, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01, 0x10, 0x04, 0x18, 0x02, 0x20, 0x02, 0x30, 0xff, 0xff,
    0xff, 0xff, 0x0f, 0x3a, 0x05, 0x1d, 0x00, 0x00, 0x80, 0x40, 0x42, 0x05, 0x25, 0x00, 0x00, 0x80,
    0x3f,
};  // 49 B, padded with zeros to 224 B
static constexpr size_t GOLDEN_NEGZERO_MAX_SIZE = 224;
// future_fields
static const std::vector< uint8_t > GOLDEN_FUTURE_FIELDS = {
    0x04, 0x01, 0x47, 0x80, 0x05, 0x00, 0x00, 0x00, 0x18, 0x5a, 0x48, 0x1c, 0x08, 0x2a, 0x10, 0x63,
    0x18, 0x63, 0x20, 0x63, 0x3a, 0x05, 0x0d, 0x00, 0x00, 0x80, 0x3f, 0x42, 0x05, 0x25, 0x00, 0x00,
    0x80, 0x3f, 0x60, 0x80, 0x80, 0x80, 0x80, 0x80, 0x20, 0x69, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x72, 0x0f, 0x0d, 0x00, 0x00, 0x80, 0x3f, 0x15, 0x00, 0x00, 0x00, 0x40, 0x1d, 0x00,
    0x00, 0x40, 0x40, 0x7d, 0x09, 0x00, 0x00, 0x00, 0xc2, 0x3e, 0x08, 0x00, 0x00, 0x80, 0x3f, 0x00,
    0x00, 0x00, 0x40,
};  // 83 B, padded with zeros to 224 B
static constexpr size_t GOLDEN_FUTURE_FIELDS_SIZE = 224;
// long_no_crc
static const std::vector< uint8_t > GOLDEN_LONG_NO_CRC = {
    0x04, 0x01, 0x0d, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x05, 0x10, 0x01,
    0x18, 0x01, 0x42, 0x05, 0x25, 0x00, 0x00, 0x80, 0x3f,
};  // 25 B, padded with zeros to 300 B
static constexpr size_t GOLDEN_LONG_NO_CRC_SIZE = 300;


static std::vector< uint8_t > padded( std::vector< uint8_t > bytes, size_t size )
{
    bytes.resize( size, 0 );
    return bytes;
}

static parse_status parse( std::vector< uint8_t > const & report, tracker_pose & pose )
{
    return parse_pose_report( report.data(), report.size(), pose );
}

// Rotation matrix of a unit quaternion (x, y, z, w)
static void quat_to_matrix( float4 const & q, double r[3][3] )
{
    double x = q.x, y = q.y, z = q.z, w = q.w;
    r[0][0] = 1 - 2 * ( y * y + z * z ); r[0][1] = 2 * ( x * y - z * w ); r[0][2] = 2 * ( x * z + y * w );
    r[1][0] = 2 * ( x * y + z * w ); r[1][1] = 1 - 2 * ( x * x + z * z ); r[1][2] = 2 * ( y * z - x * w );
    r[2][0] = 2 * ( x * z - y * w ); r[2][1] = 2 * ( y * z + x * w ); r[2][2] = 1 - 2 * ( x * x + y * y );
}

// ROS -> camera axes, written as a plain matrix: x_cam = -y, y_cam = -z, z_cam = x
static const double M[3][3] = { { 0, -1, 0 }, { 0, 0, -1 }, { 1, 0, 0 } };


TEST_CASE( "full pose" )
{
    tracker_pose pose;
    auto const report = padded( GOLDEN_FULL, GOLDEN_FULL_SIZE );
    REQUIRE( parse( report, pose ) == parse_status::ok );
    CHECK( pose.sequence == 7 );
    CHECK( pose.timestamp_us == 123456789012ull );
    CHECK( pose.state == RS2_TRACKER_STATE_RUNNING );
    CHECK( pose.confidence == tracker_confidence::high );
    CHECK( pose.error == RS2_TRACKER_ERROR_NONE );
    CHECK( pose.covariance_valid );
    CHECK( pose.reset_count == 2 );
    CHECK( to_rs2_confidence( pose.confidence ) == 3 );

    // Camera axes
    CHECK( pose.translation.x == -2.f );
    CHECK( pose.translation.y == -3.f );
    CHECK( pose.translation.z == 1.f );
    CHECK( pose.velocity.x == 0.25f );
    CHECK( pose.velocity.y == -0.125f );
    CHECK( pose.velocity.z == 0.5f );
    CHECK( pose.angular_velocity.x == Approx( -0.2f ) );
    CHECK( pose.angular_velocity.y == Approx( 0.3f ) );
    CHECK( pose.angular_velocity.z == Approx( 0.1f ) );

    // A yaw to the left (+z ROS, up) is a turn around camera -y (y is down)
    CHECK( pose.rotation.x == 0.f );
    CHECK( pose.rotation.y == Approx( -0.70710678f ) );
    CHECK( pose.rotation.z == 0.f );
    CHECK( pose.rotation.w == Approx( 0.70710678f ) );

    // R' = M R M^T against the quaternion conversion
    float4 const ros_q = { 0.f, 0.f, 0.70710678f, 0.70710678f };
    double r[3][3], rc[3][3], expected[3][3] = {};
    quat_to_matrix( ros_q, r );
    quat_to_matrix( pose.rotation, rc );
    for( int i = 0; i < 3; ++i )
        for( int j = 0; j < 3; ++j )
            for( int a = 0; a < 3; ++a )
                for( int b = 0; b < 3; ++b )
                    expected[i][j] += M[i][a] * r[a][b] * M[j][b];
    for( int i = 0; i < 3; ++i )
        for( int j = 0; j < 3; ++j )
            CHECK( rc[i][j] == Approx( expected[i][j] ).margin( 1e-6 ) );

    // C' = J C J^T, J = diag(M, M), on the full 6x6 matrix
    double c[6][6], j6[6][6] = {};
    for( int i = 0, k = 0; i < 6; ++i )
        for( int jj = i; jj < 6; ++jj, ++k )
            c[i][jj] = c[jj][i] = 0.01 * ( k + 1 );
    for( int i = 0; i < 3; ++i )
        for( int jj = 0; jj < 3; ++jj )
            j6[i][jj] = j6[i + 3][jj + 3] = M[i][jj];
    for( int i = 0, k = 0; i < 6; ++i )
        for( int jj = i; jj < 6; ++jj, ++k )
        {
            double v = 0;
            for( int a = 0; a < 6; ++a )
                for( int b = 0; b < 6; ++b )
                    v += j6[i][a] * c[a][b] * j6[jj][b];
            CHECK( pose.pose_covariance[k] == Approx( v ) );
        }
}


TEST_CASE( "state-only report" )
{
    tracker_pose pose;
    REQUIRE( parse( padded( GOLDEN_STATE_ONLY, GOLDEN_STATE_ONLY_SIZE ), pose ) == parse_status::ok );
    CHECK( pose.sequence == 0 );
    CHECK( pose.timestamp_us == 1000 );
    CHECK( pose.state == RS2_TRACKER_STATE_DYNAMIC_INITIALIZATION );
    CHECK( pose.confidence == tracker_confidence::none );
    CHECK( to_rs2_confidence( pose.confidence ) == 0 );
    CHECK( pose.error == RS2_TRACKER_ERROR_NONE );
    CHECK_FALSE( pose.covariance_valid );
    CHECK( pose.translation.x == 0.f );
    CHECK( pose.rotation.w == 1.f );
    CHECK( pose.rotation.x == 0.f );
    for( float v : pose.pose_covariance )
        CHECK( v == 0.f );
}


TEST_CASE( "field limits and omitted zero fields" )
{
    tracker_pose pose;
    REQUIRE( parse( padded( GOLDEN_NEGZERO_MAX, GOLDEN_NEGZERO_MAX_SIZE ), pose ) == parse_status::ok );
    CHECK( pose.sequence == 0xFFFFFFFFu );
    CHECK( pose.timestamp_us == ~uint64_t( 0 ) );
    CHECK( pose.reset_count == 0xFFFFFFFFu );
    CHECK( pose.state == RS2_TRACKER_STATE_INERTIAL_ONLY );
    CHECK( pose.confidence == tracker_confidence::low );
    CHECK( pose.error == RS2_TRACKER_ERROR_SPEED );
    CHECK( pose.translation.y == -4.f );  // ROS z = 4
    CHECK( pose.translation.z == 0.f );
}


TEST_CASE( "negative zero is decoded" )
{
    // translation { x: -0.0 }: protobuf sends -0.0 since its bits are not zero
    std::vector< uint8_t > const msg = { 0x3a, 0x05, 0x0d, 0x00, 0x00, 0x00, 0x80 };
    tracker_pose pose;
    REQUIRE( decode_pose_message( msg.data(), msg.size(), pose ) );
    CHECK( pose.translation.x == 0.f );
    CHECK( std::signbit( pose.translation.x ) );
    CHECK( pose.rotation.w == 1.f );  // rotation not sent: identity, not the zero quaternion
}


TEST_CASE( "future fields and enum values" )
{
    tracker_pose pose;
    REQUIRE( parse( padded( GOLDEN_FUTURE_FIELDS, GOLDEN_FUTURE_FIELDS_SIZE ), pose ) == parse_status::ok );
    CHECK( pose.timestamp_us == 42 );
    CHECK( pose.state == RS2_TRACKER_STATE_UNSPECIFIED );
    CHECK( pose.confidence == tracker_confidence::unspecified );
    CHECK( pose.error == RS2_TRACKER_ERROR_OTHER );
    CHECK( pose.translation.z == 1.f );  // ROS x = 1
    CHECK( pose.translation.x == 0.f );
}


TEST_CASE( "longer report and no CRC flag" )
{
    tracker_pose pose;
    auto report = padded( GOLDEN_LONG_NO_CRC, GOLDEN_LONG_NO_CRC_SIZE );
    report[8] = 0xAA;  // not a CRC when bit 15 is clear
    REQUIRE( parse( report, pose ) == parse_status::ok );
    CHECK( pose.sequence == 3 );
    CHECK( pose.state == RS2_TRACKER_STATE_INACTIVE );
}


TEST_CASE( "header checks" )
{
    tracker_pose pose;
    auto good = padded( GOLDEN_FULL, GOLDEN_FULL_SIZE );

    CHECK( parse_pose_report( good.data(), POSE_HEADER_SIZE - 1, pose ) == parse_status::too_short );
    CHECK( parse_pose_report( good.data(), GOLDEN_FULL.size() - 1, pose ) == parse_status::too_short );
    CHECK( parse_pose_report( nullptr, GOLDEN_FULL.size(), pose ) == parse_status::too_short );
    CHECK( parse_pose_report( good.data(), GOLDEN_FULL.size(), pose ) == parse_status::ok );  // no padding

    auto r = good;
    r[0] = 3;
    CHECK( parse( r, pose ) == parse_status::bad_report_id );
    r = good;
    r[1] = 2;
    CHECK( parse( r, pose ) == parse_status::unknown_version );
    r = good;
    r[20] ^= 0x01;
    CHECK( parse( r, pose ) == parse_status::bad_crc );
    r = good;
    r[9] ^= 0x01;
    CHECK( parse( r, pose ) == parse_status::bad_crc );
}


TEST_CASE( "malformed messages" )
{
    tracker_pose pose;
    std::vector< std::vector< uint8_t > > const bad = {
        { 0x08 },                                // varint cut
        { 0x08, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01 },  // varint too long
        { 0x3a, 0x05, 0x0d, 0x00, 0x00 },        // sub-message longer than the data
        { 0x00, 0x01 },                          // field 0
        { 0x0b },                                // group (wire type 3)
        { 0x5a, 0x03, 0x00, 0x00, 0x00 },        // packed floats not a multiple of 4
    };
    for( auto const & msg : bad )
        CHECK_FALSE( decode_pose_message( msg.data(), msg.size(), pose ) );

    // A malformed message with a valid CRC is a bad message, not a bad CRC
    std::vector< uint8_t > report = { 4, 1, 1, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0x08 };
    uint32_t const crc = rsutils::number::calc_crc32( report.data() + POSE_HEADER_SIZE, 1 );
    std::memcpy( report.data() + 8, &crc, 4 );
    CHECK( parse( report, pose ) == parse_status::bad_message );
}


TEST_CASE( "covariance must be complete" )
{
    // covariance_valid = true with only 2 values: not usable
    std::vector< uint8_t > const msg = { 0x28, 0x01, 0x5a, 0x08, 0, 0, 0x80, 0x3f, 0, 0, 0x80, 0x3f };
    tracker_pose pose;
    REQUIRE( decode_pose_message( msg.data(), msg.size(), pose ) );
    CHECK_FALSE( pose.covariance_valid );
    CHECK( pose.pose_covariance[0] == 0.f );

    // Unpacked encoding of the same field is accepted too
    std::vector< uint8_t > unpacked = { 0x28, 0x01 };
    for( int k = 0; k < 21; ++k )
        unpacked.insert( unpacked.end(), { 0x5d, 0, 0, 0x80, 0x3f } );
    REQUIRE( decode_pose_message( unpacked.data(), unpacked.size(), pose ) );
    CHECK( pose.covariance_valid );
    CHECK( pose.pose_covariance[20] == 1.f );
}


TEST_CASE( "sequence gaps" )
{
    sequence_tracker seq;
    CHECK( seq.update( 0 ) == 0 );
    CHECK( seq.update( 1 ) == 0 );
    CHECK( seq.update( 4 ) == 2 );
    CHECK( seq.update( 4 ) == 0 );  // repeated
    CHECK( seq.dropped() == 2 );
    CHECK( seq.update( 0xFFFFFFFFu ) == 0 );  // backwards: a new session, no gap
    CHECK( seq.update( 1 ) == 1 );            // wraps
    CHECK( seq.dropped() == 3 );
    seq.reset();
    CHECK( seq.update( 10 ) == 0 );
    CHECK( seq.dropped() == 0 );
}
