// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:dependencies realsense2 rsutils

#include <unit-tests/catch.h>

#include <src/ds/d500/segmentation-mask.h>
#include <librealsense2/h/rs_sensor.h>
#include <rsutils/number/crc32.h>

#include <cstring>
#include <string>
#include <vector>

using namespace librealsense;

namespace {

constexpr uint32_t W = 8;
constexpr uint32_t H = 4;
constexpr uint16_t RGB_MASK_30 = 0x0301;

segmentation_expected expected_mask()
{
    segmentation_expected e;
    e.width = W;
    e.height = H;
    e.profile_id = RGB_MASK_30;
    return e;
}

std::vector< uint8_t > make_mask()
{
    std::vector< uint8_t > p( W * H );
    for( size_t i = 0; i < p.size(); ++i )
        p[i] = uint8_t( i % 2 );  // background / floor
    return p;
}

uint32_t bit( md_point_cloud_attributes a )
{
    return static_cast< uint32_t >( a );
}

// Mask metadata as the internal FW build sends it: shared layout revision 0x00020005, no point fields
md_point_cloud make_md( std::vector< uint8_t > const & payload, uint16_t generation = 3 )
{
    md_point_cloud m;
    std::memset( &m, 0, sizeof( m ) );
    m.header.md_type_id = md_type::META_DATA_INTEL_POINT_CLOUD_ID;
    m.header.md_size = sizeof( m );
    m.version = 0x00020005;
    m.flags = bit( md_point_cloud_attributes::frame_counter_attribute )
            | bit( md_point_cloud_attributes::profile_id_attribute )
            | bit( md_point_cloud_attributes::stream_generation_attribute )
            | bit( md_point_cloud_attributes::color_frame_counter_attribute )
            | bit( md_point_cloud_attributes::segmentation_mode_attribute )
            | bit( md_point_cloud_attributes::segmentation_classes_attribute )
            | bit( md_point_cloud_attributes::payload_crc32_attribute );
    m.profile_id = RGB_MASK_30;
    m.stream_generation = generation;
    m.segmentation_mode = RS2_SEGMENTATION_MODE_HIGH_SPEED;
    m.segmentation_classes = RS2_SEGMENTATION_CLASS_FLOOR;
    m.payload_crc32 = rsutils::number::calc_crc32( payload.data(), payload.size() );
    return m;
}

pcl_frame_check check( std::vector< uint8_t > const & payload, md_point_cloud const * m, pcl_session & session )
{
    return check_segmentation_frame( payload.data(), payload.size(), reinterpret_cast< const uint8_t * >( m ),
                                     m ? sizeof( *m ) : 0, expected_mask(), session );
}

}  // namespace

TEST_CASE( "segmentation mask: valid frame passes", "[segmentation]" )
{
    auto payload = make_mask();
    auto m = make_md( payload );
    pcl_session session;
    CHECK( check( payload, &m, session ) == pcl_frame_check::ok );
    CHECK( session.generation == 3 );
    CHECK_FALSE( session.unknown_metadata_layout );
}

TEST_CASE( "segmentation mask: no metadata checks the size only", "[segmentation]" )
{
    auto payload = make_mask();
    pcl_session session;
    CHECK( check( payload, nullptr, session ) == pcl_frame_check::ok );
    payload.pop_back();
    CHECK( check( payload, nullptr, session ) == pcl_frame_check::size_mismatch );
}

TEST_CASE( "segmentation mask: drops", "[segmentation]" )
{
    auto payload = make_mask();
    pcl_session session;

    SECTION( "payload is not width x height" )
    {
        auto bigger = payload;
        bigger.push_back( 0 );
        auto m = make_md( bigger );
        CHECK( check( bigger, &m, session ) == pcl_frame_check::size_mismatch );
    }
    SECTION( "another profile is committed" )
    {
        auto m = make_md( payload );
        m.profile_id = 0x0201;  // LPCL on the same tuple: STREAM_SELECT not applied
        CHECK( check( payload, &m, session ) == pcl_frame_check::profile_mismatch );
    }
    SECTION( "CRC differs" )
    {
        auto m = make_md( payload );
        payload[0] ^= 1;
        CHECK( check( payload, &m, session ) == pcl_frame_check::crc_mismatch );
    }
    SECTION( "another metadata block" )
    {
        auto m = make_md( payload );
        m.header.md_type_id = md_type::META_DATA_INTEL_OCCUPANCY_ID;
        CHECK( check( payload, &m, session ) == pcl_frame_check::abi_mismatch );
    }
    SECTION( "metadata too short" )
    {
        auto m = make_md( payload );
        CHECK( check_segmentation_frame( payload.data(), payload.size(), reinterpret_cast< const uint8_t * >( &m ),
                                         sizeof( m ) - 1, expected_mask(), session )
               == pcl_frame_check::abi_mismatch );
    }
}

TEST_CASE( "segmentation mask: point fields are not checked", "[segmentation]" )
{
    auto payload = make_mask();
    auto m = make_md( payload );
    m.flags |= bit( md_point_cloud_attributes::point_stride_attribute )
             | bit( md_point_cloud_attributes::number_of_3d_vertices_attribute );
    m.point_stride = 12;
    m.number_of_3d_vertices = 1;
    pcl_session session;
    CHECK( check( payload, &m, session ) == pcl_frame_check::ok );
}

TEST_CASE( "segmentation mask: unknown layout checks the size only", "[segmentation]" )
{
    auto payload = make_mask();
    auto m = make_md( payload );
    m.version = 0x00030000;
    m.profile_id = 0x0201;
    pcl_session session;
    CHECK( check( payload, &m, session ) == pcl_frame_check::ok );
    CHECK( session.unknown_metadata_layout );
}

TEST_CASE( "segmentation mask: a new generation is followed", "[segmentation]" )
{
    auto payload = make_mask();
    pcl_session session;
    auto first = make_md( payload, 3 );
    auto restarted = make_md( payload, 4 );
    CHECK( check( payload, &first, session ) == pcl_frame_check::ok );
    CHECK( check( payload, &restarted, session ) == pcl_frame_check::ok );
    CHECK( session.generation == 4 );
    CHECK( session.restarts == 1 );
}

TEST_CASE( "segmentation profiles: table", "[segmentation]" )
{
    auto p30 = find_segmentation_profile( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, 30 );
    auto p15 = find_segmentation_profile( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, 15 );
    REQUIRE( p30 );
    REQUIRE( p15 );
    CHECK( p30->profile_id == 0x0301 );
    CHECK( p15->profile_id == 0x0302 );
    CHECK_FALSE( find_segmentation_profile( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, 60 ) );
    CHECK_FALSE( find_segmentation_profile( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 320, 256, 30 ) );
    CHECK_FALSE( find_segmentation_profile( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK, 640, 360, 30 ) );
}

TEST_CASE( "segmentation profiles: shown only when FW can select them", "[segmentation]" )
{
    CHECK( segmentation_stream_select( RS2_SEGMENTATION_OUTPUT_RGB_MASK ) == 4 );
    CHECK( segmentation_stream_select( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK ) == 5 );

    // FW without the mask (OG is the newest stream), the default build (no selector 4) and FW without the control
    CHECK_FALSE( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 3, 1 ) );
    CHECK_FALSE( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 0, 0 ) );
    CHECK( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_RGB_MASK, 4, 1 ) );

    // The depth mask also needs Mode 2
    CHECK_FALSE( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK, 4, 2 ) );
    CHECK_FALSE( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK, 5, 1 ) );
    CHECK( is_segmentation_output_supported( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK, 5, 2 ) );
}

TEST_CASE( "segmentation class values", "[segmentation]" )
{
    uint8_t const floor_only = RS2_SEGMENTATION_CLASS_FLOOR;
    uint8_t const floor_person = RS2_SEGMENTATION_CLASS_FLOOR | RS2_SEGMENTATION_CLASS_PERSON;

    CHECK( is_valid_segmentation_class( RS2_SEGMENTATION_CLASS_FLOOR, floor_only ) );
    CHECK_FALSE( is_valid_segmentation_class( RS2_SEGMENTATION_CLASS_PERSON, floor_only ) );
    CHECK_FALSE( is_valid_segmentation_class( 0, floor_only ) );  // FW rejects no class
    CHECK( is_valid_segmentation_class( RS2_SEGMENTATION_CLASS_FLOOR | RS2_SEGMENTATION_CLASS_PERSON, floor_person ) );
    CHECK_FALSE( is_valid_segmentation_class( RS2_SEGMENTATION_CLASS_FORKLIFT, floor_person ) );
    CHECK_FALSE( is_valid_segmentation_class( 1.5f, floor_person ) );
    CHECK_FALSE( is_valid_segmentation_class( 256.f, 0xFF ) );
}

TEST_CASE( "segmentation enums: names", "[segmentation]" )
{
    CHECK( std::string( rs2_stream_to_string( RS2_STREAM_SEGMENTATION ) ) == "Segmentation" );
    CHECK( std::string( rs2_segmentation_output_to_string( RS2_SEGMENTATION_OUTPUT_RGB_MASK ) ) == "Rgb Mask" );
    CHECK( std::string( rs2_segmentation_output_to_string( RS2_SEGMENTATION_OUTPUT_DEPTH_MASK ) ) == "Depth Mask" );
    CHECK( std::string( rs2_segmentation_mode_to_string( RS2_SEGMENTATION_MODE_HIGH_SPEED ) ) == "High Speed" );
    CHECK( std::string( rs2_segmentation_mode_to_string( RS2_SEGMENTATION_MODE_HIGH_ACCURACY ) ) == "High Accuracy" );
    CHECK( std::string( rs2_segmentation_label_to_string( RS2_SEGMENTATION_LABEL_NONE ) ) == "None" );
    CHECK( std::string( rs2_segmentation_label_to_string( RS2_SEGMENTATION_LABEL_FLOOR ) ) == "Floor" );
    CHECK( std::string( rs2_segmentation_label_to_string( RS2_SEGMENTATION_LABEL_PERSON ) ) == "Person" );
    CHECK( std::string( rs2_option_to_string( RS2_OPTION_SEGMENTATION_MODE ) ) == "Segmentation Mode" );
    CHECK( std::string( rs2_option_to_string( RS2_OPTION_SEGMENTATION_CLASS ) ) == "Segmentation Class" );
}
