// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

//#cmake:dependencies realsense2 rsutils

#include <unit-tests/catch.h>

#include <src/ds/d500/mapping-pcl-check.h>
#include <src/metadata-parser.h>
#include <rsutils/number/crc32.h>

#include <cstring>
#include <memory>
#include <vector>

using namespace librealsense;

namespace {

constexpr uint32_t W = 4;
constexpr uint32_t H = 3;

pcl_expected expected_xyz()
{
    pcl_expected e;
    e.width = W;
    e.height = H;
    e.profile_id = 0x0001;
    e.point_stride = 12;
    e.point_format = 0;
    return e;
}

std::vector< uint8_t > make_payload()
{
    std::vector< uint8_t > p( W * H * 12 );
    for( size_t i = 0; i < p.size(); ++i )
        p[i] = static_cast< uint8_t >( i * 7 + 3 );
    return p;
}

uint32_t bit( md_point_cloud_attributes a )
{
    return static_cast< uint32_t >( a );
}

uint32_t bit( md_occupancy_attributes a )
{
    return static_cast< uint32_t >( a );
}

// Metadata as current FW sends it (version 0x00020001, counters, timestamp, CRC), optionally
// extended with the 0x00020002 fields.
md_point_cloud make_md( std::vector< uint8_t > const & payload, bool extended )
{
    md_point_cloud m;
    std::memset( &m, 0, sizeof( m ) );
    m.header.md_type_id = md_type::META_DATA_INTEL_POINT_CLOUD_ID;
    m.header.md_size = sizeof( m );
    m.version = extended ? 0x00020002 : 0x00020001;
    m.flags = bit( md_point_cloud_attributes::frame_counter_attribute )
            | bit( md_point_cloud_attributes::depth_frame_counter_attribute )
            | bit( md_point_cloud_attributes::frame_timestamp_attribute )
            | bit( md_point_cloud_attributes::payload_crc32_attribute );
    m.payload_crc32 = rsutils::number::calc_crc32( payload.data(), payload.size() );
    if( extended )
    {
        m.flags |= bit( md_point_cloud_attributes::number_of_3d_vertices_attribute )
                 | bit( md_point_cloud_attributes::profile_id_attribute )
                 | bit( md_point_cloud_attributes::stream_generation_attribute )
                 | bit( md_point_cloud_attributes::point_stride_attribute )
                 | bit( md_point_cloud_attributes::point_format_attribute );
        m.number_of_3d_vertices = W * H;
        m.profile_id = 0x0001;
        m.stream_generation = 7;
        m.point_stride = 12;
        m.point_format = 0;
    }
    return m;
}

pcl_frame_check check( std::vector< uint8_t > const & payload, md_point_cloud const * m, pcl_session & s )
{
    return check_pcl_frame( payload.data(),
                            payload.size(),
                            reinterpret_cast< const uint8_t * >( m ),
                            m ? sizeof( *m ) : 0,
                            expected_xyz(),
                            s );
}

}  // namespace


TEST_CASE( "pcl frame check: payload size" )
{
    pcl_session s;
    auto payload = make_payload();
    CHECK( check( payload, nullptr, s ) == pcl_frame_check::ok );  // no metadata: size only

    payload.pop_back();
    CHECK( check( payload, nullptr, s ) == pcl_frame_check::size_mismatch );
}

TEST_CASE( "pcl frame check: current FW metadata" )
{
    pcl_session s;
    auto payload = make_payload();
    auto m = make_md( payload, false );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );

    payload[5] ^= 0x01;
    CHECK( check( payload, &m, s ) == pcl_frame_check::crc_mismatch );

    m.flags &= ~bit( md_point_cloud_attributes::payload_crc32_attribute );  // no CRC bit: not checked
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );
}

TEST_CASE( "pcl frame check: metadata ABI" )
{
    pcl_session s;
    auto payload = make_payload();

    auto m = make_md( payload, false );
    m.header.md_type_id = md_type::META_DATA_INTEL_OCCUPANCY_ID;
    CHECK( check( payload, &m, s ) == pcl_frame_check::abi_mismatch );

    m = make_md( payload, false );
    m.version = 0x00030000;  // unknown layout: metadata ignored, size checked only
    m.payload_crc32 ^= 1;    // not read either
    CHECK( ! s.unknown_metadata_layout );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );
    CHECK( s.unknown_metadata_layout );

    m = make_md( payload, false );
    m.version = 0x0002FFFF;  // any revision of layout 0x0002
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );

    m = make_md( payload, false );
    CHECK( check_pcl_frame( payload.data(), payload.size(), reinterpret_cast< const uint8_t * >( &m ), 100,
                            expected_xyz(), s )
           == pcl_frame_check::abi_mismatch );  // truncated block
}

TEST_CASE( "pcl frame check: extended fields" )
{
    pcl_session s;
    auto payload = make_payload();
    auto m = make_md( payload, true );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );

    auto bad = m;
    bad.number_of_3d_vertices = W * H - 1;
    CHECK( check( payload, &bad, s ) == pcl_frame_check::vertex_count_mismatch );

    bad = m;
    bad.point_format = 1;
    CHECK( check( payload, &bad, s ) == pcl_frame_check::format_mismatch );

    bad = m;
    bad.point_stride = 16;
    CHECK( check( payload, &bad, s ) == pcl_frame_check::format_mismatch );

    bad = m;
    bad.profile_id = 0x0002;
    CHECK( check( payload, &bad, s ) == pcl_frame_check::profile_mismatch );

    bad = m;
    bad.profile_id = 0x0002;
    bad.flags &= ~bit( md_point_cloud_attributes::profile_id_attribute );  // bit clear: not checked
    CHECK( check( payload, &bad, s ) == pcl_frame_check::ok );
}

TEST_CASE( "pcl frame check: segmentation mask" )
{
    // A mask shares the point-cloud metadata block, but has one byte per pixel and no point fields
    pcl_expected e;
    e.width = W;
    e.height = H;
    e.profile_id = 0x0302;
    e.point_stride = 1;
    e.points = false;

    pcl_session s;
    std::vector< uint8_t > payload( W * H, 1 );
    auto m = make_md( payload, true );  // its point count, stride and format are of a point cloud: not checked
    m.number_of_3d_vertices = 1;
    m.point_format = 1;
    m.profile_id = 0x0302;
    auto check_mask = [&]( std::vector< uint8_t > const & p, md_point_cloud const & md )
    {
        return check_pcl_frame( p.data(), p.size(), reinterpret_cast< const uint8_t * >( &md ), sizeof( md ), e, s );
    };
    CHECK( check_mask( payload, m ) == pcl_frame_check::ok );

    auto bad = m;
    bad.profile_id = 0x0102;  // Labeled PCL at the same resolution and rate
    CHECK( check_mask( payload, bad ) == pcl_frame_check::profile_mismatch );

    bad = m;
    bad.payload_crc32 ^= 1;
    CHECK( check_mask( payload, bad ) == pcl_frame_check::crc_mismatch );

    payload.push_back( 0 );
    CHECK( check_mask( payload, m ) == pcl_frame_check::size_mismatch );
}

TEST_CASE( "pcl frame check: stream generation" )
{
    pcl_session s;
    auto payload = make_payload();
    auto m = make_md( payload, true );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );

    // FW restarted the stream inside the session (e.g. host Depth opened): adopt the new generation
    m.stream_generation = 8;
    CHECK( s.restarts == 0 );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );
    CHECK( s.restarts == 1 );
    CHECK( s.generation == 8 );
    CHECK( check( payload, &m, s ) == pcl_frame_check::ok );
    CHECK( s.restarts == 1 );
}

TEST_CASE( "pcl metadata parsers: 0x00020002 fields" )
{
    md_point_cloud m;
    std::memset( &m, 0, sizeof( m ) );
    m.header.md_type_id = md_type::META_DATA_INTEL_POINT_CLOUD_ID;
    m.header.md_size = sizeof( m );
    m.version = 0x00020002;
    m.color_frame_counter = 1000;
    m.color_sync_delta_us = -1234;
    m.segmentation_mode = 1;
    m.segmentation_classes = 0x05;
    m.occlusion_removal = 1;

    // Same offset and parsers as d500_depth_mapping::register_point_cloud_metadata()
    auto const offset = metadata_raw_mode_offset + offsetof( md_mapping_mode, intel_point_cloud );
    struct entry
    {
        std::shared_ptr< md_attribute_parser_base > parser;
        rs2_metadata_type expected;
    };
    std::vector< entry > entries = {
        { make_attribute_parser( &md_point_cloud::color_frame_counter, md_point_cloud_attributes::color_frame_counter_attribute, offset ), 1000 },
        { make_attribute_parser( &md_point_cloud::color_sync_delta_us, md_point_cloud_attributes::color_sync_delta_attribute, offset ), -1234 },
        { make_attribute_parser( &md_point_cloud::segmentation_mode, md_point_cloud_attributes::segmentation_mode_attribute, offset ), 1 },
        { make_attribute_parser( &md_point_cloud::segmentation_classes, md_point_cloud_attributes::segmentation_classes_attribute, offset ), 5 },
        { make_attribute_parser( &md_point_cloud::occlusion_removal, md_point_cloud_attributes::occlusion_removal_attribute, offset ), 1 } };

    librealsense::frame f;
    REQUIRE( f.additional_data.metadata_blob.size() >= offset + sizeof( m ) );

    SECTION( "bits set: values reported, the delta sign-extended" )
    {
        m.flags = bit( md_point_cloud_attributes::color_frame_counter_attribute )
                | bit( md_point_cloud_attributes::color_sync_delta_attribute )
                | bit( md_point_cloud_attributes::segmentation_mode_attribute )
                | bit( md_point_cloud_attributes::segmentation_classes_attribute )
                | bit( md_point_cloud_attributes::occlusion_removal_attribute );
        std::memcpy( f.additional_data.metadata_blob.data() + offset, &m, sizeof( m ) );
        for( auto const & e : entries )
        {
            rs2_metadata_type value = 0;
            REQUIRE( e.parser->find( f, &value ) );
            CHECK( value == e.expected );
        }
    }

    SECTION( "bits clear: not supported" )
    {
        m.flags = 0;
        std::memcpy( f.additional_data.metadata_blob.data() + offset, &m, sizeof( m ) );
        for( auto const & e : entries )
            CHECK_FALSE( e.parser->find( f, nullptr ) );
    }
}

TEST_CASE( "og and lpcl metadata parsers: segmentation fields share one key" )
{
    // Same chain as the sensor builds: OG registers first, the point cloud block (PCL and LPCL) second.
    // Both blocks use bits 21 / 22 for mode / classes, so only the frame's md_type tells them apart.
    // They overlay one union (md_mapping_mode), so each frame holds one block; LPCL shares the PCL block.
    auto const og_offset = metadata_raw_mode_offset + offsetof( md_mapping_mode, intel_occupancy );
    auto const pcl_offset = metadata_raw_mode_offset + offsetof( md_mapping_mode, intel_point_cloud );
    md_layout_selecting_parser mode(
        make_attribute_parser( &md_occupancy::segmentation_mode, md_occupancy_attributes::segmentation_mode_attribute, og_offset ),
        make_attribute_parser( &md_point_cloud::segmentation_mode, md_point_cloud_attributes::segmentation_mode_attribute, pcl_offset ) );
    md_layout_selecting_parser classes(
        make_attribute_parser( &md_occupancy::segmentation_classes, md_occupancy_attributes::segmentation_classes_attribute, og_offset ),
        make_attribute_parser( &md_point_cloud::segmentation_classes, md_point_cloud_attributes::segmentation_classes_attribute, pcl_offset ) );

    md_occupancy og;
    std::memset( &og, 0, sizeof( og ) );
    og.header.md_type_id = md_type::META_DATA_INTEL_OCCUPANCY_ID;
    og.header.md_size = sizeof( og );
    og.version = 0x00020002;
    og.segmentation_mode = 1;
    og.segmentation_classes = 0x0A;

    md_point_cloud pcl;
    std::memset( &pcl, 0, sizeof( pcl ) );
    pcl.header.md_type_id = md_type::META_DATA_INTEL_POINT_CLOUD_ID;
    pcl.header.md_size = sizeof( pcl );
    pcl.version = 0x00020002;
    pcl.segmentation_mode = 2;  // FW sends 0 or 1: 2 only tells this block from the OG one
    pcl.segmentation_classes = 0x05;

    librealsense::frame f;
    REQUIRE( f.additional_data.metadata_blob.size() >= og_offset + sizeof( og ) );
    REQUIRE( f.additional_data.metadata_blob.size() >= pcl_offset + sizeof( pcl ) );
    auto const flags_set = bit( md_occupancy_attributes::segmentation_mode_attribute )
                         | bit( md_occupancy_attributes::segmentation_classes_attribute );
    REQUIRE( flags_set == ( bit( md_point_cloud_attributes::segmentation_mode_attribute )
                          | bit( md_point_cloud_attributes::segmentation_classes_attribute ) ) );
    rs2_metadata_type value = 0;

    SECTION( "OG frame: reports the OG values" )
    {
        og.flags = flags_set;
        std::memcpy( f.additional_data.metadata_blob.data() + og_offset, &og, sizeof( og ) );
        REQUIRE( mode.find( f, &value ) );
        CHECK( value == 1 );
        REQUIRE( classes.find( f, &value ) );
        CHECK( value == 0x0A );
    }

    SECTION( "LPCL / PCL frame (same md_point_cloud block): reports the point cloud values" )
    {
        pcl.flags = flags_set;
        std::memcpy( f.additional_data.metadata_blob.data() + pcl_offset, &pcl, sizeof( pcl ) );
        REQUIRE( mode.find( f, &value ) );
        CHECK( value == 2 );
        REQUIRE( classes.find( f, &value ) );
        CHECK( value == 0x05 );
    }

    SECTION( "bits clear: not supported, whichever block the frame holds" )
    {
        std::memcpy( f.additional_data.metadata_blob.data() + og_offset, &og, sizeof( og ) );
        CHECK_FALSE( mode.find( f, &value ) );
        CHECK_FALSE( classes.find( f, &value ) );
        std::memcpy( f.additional_data.metadata_blob.data() + pcl_offset, &pcl, sizeof( pcl ) );
        CHECK_FALSE( mode.find( f, &value ) );
        CHECK_FALSE( classes.find( f, &value ) );
    }
}

TEST_CASE( "og and point cloud metadata parsers: color frame and sync delta" )
{
    // Same chains and order as the sensor builds: the first parser that finds its bit set wins
    auto const og_offset = metadata_raw_mode_offset + offsetof( md_mapping_mode, intel_occupancy );
    auto const pcl_offset = metadata_raw_mode_offset + offsetof( md_mapping_mode, intel_point_cloud );
    md_layout_selecting_parser counter(
        make_attribute_parser( &md_occupancy::color_frame_counter, md_occupancy_attributes::color_frame_counter_attribute, og_offset ),
        make_attribute_parser( &md_point_cloud::color_frame_counter, md_point_cloud_attributes::color_frame_counter_attribute, pcl_offset ) );
    md_layout_selecting_parser delta(
        std::make_shared< md_layout_selecting_parser >(
            make_attribute_parser( &md_occupancy::color_sync_delta32_us, md_occupancy_attributes::color_sync_delta32_attribute, og_offset ),
            make_attribute_parser( &md_point_cloud::color_sync_delta32_us, md_point_cloud_attributes::color_sync_delta32_attribute, pcl_offset ) ),
        make_attribute_parser( &md_point_cloud::color_sync_delta_us, md_point_cloud_attributes::color_sync_delta_attribute, pcl_offset ) );

    md_point_cloud pcl;
    std::memset( &pcl, 0, sizeof( pcl ) );
    pcl.header.md_type_id = md_type::META_DATA_INTEL_POINT_CLOUD_ID;
    pcl.header.md_size = sizeof( pcl );
    pcl.version = 0x00020005;
    pcl.color_sync_delta_us = -32767;    // saturated
    pcl.color_sync_delta32_us = -33333;  // 2C at 15 fps: beyond int16

    md_occupancy og;
    std::memset( &og, 0, sizeof( og ) );
    og.header.md_type_id = md_type::META_DATA_INTEL_OCCUPANCY_ID;
    og.header.md_size = sizeof( og );
    og.version = 0x00020005;
    og.color_frame_counter = 3000000000u;  // beyond int32
    og.color_sync_delta32_us = -33333;

    librealsense::frame f;
    REQUIRE( f.additional_data.metadata_blob.size() >= og_offset + sizeof( og ) );
    REQUIRE( f.additional_data.metadata_blob.size() >= pcl_offset + sizeof( pcl ) );
    auto set_pcl = [&]( uint32_t flags )
    {
        pcl.flags = flags;
        std::memcpy( f.additional_data.metadata_blob.data() + pcl_offset, &pcl, sizeof( pcl ) );
    };
    auto set_og = [&]( uint32_t flags )
    {
        og.flags = flags;
        std::memcpy( f.additional_data.metadata_blob.data() + og_offset, &og, sizeof( og ) );
    };
    auto const delta16 = bit( md_point_cloud_attributes::color_sync_delta_attribute );
    auto const delta32 = bit( md_point_cloud_attributes::color_sync_delta32_attribute );
    rs2_metadata_type value = 0;

    SECTION( "point cloud, only the 16-bit delta (older FW)" )
    {
        set_pcl( delta16 );
        REQUIRE( delta.find( f, &value ) );
        CHECK( value == -32767 );
    }

    SECTION( "point cloud, only the 32-bit delta (LPCL)" )
    {
        set_pcl( delta32 );
        REQUIRE( delta.find( f, &value ) );
        CHECK( value == -33333 );
    }

    SECTION( "point cloud, both (XYZRGB): the 32-bit delta wins" )
    {
        set_pcl( delta16 | delta32 );
        REQUIRE( delta.find( f, &value ) );
        CHECK( value == -33333 );
    }

    SECTION( "point cloud, neither: not supported" )
    {
        set_pcl( ~( delta16 | delta32 ) );
        CHECK_FALSE( delta.find( f, &value ) );
    }

    SECTION( "OG, bits set: both values reported" )
    {
        set_og( bit( md_occupancy_attributes::color_frame_counter_attribute )
                | bit( md_occupancy_attributes::color_sync_delta32_attribute ) );
        REQUIRE( counter.find( f, &value ) );
        CHECK( value == 3000000000 );
        REQUIRE( delta.find( f, &value ) );
        CHECK( value == -33333 );
    }

    SECTION( "OG, bits clear: not supported" )
    {
        // Every other bit set, including those of the point cloud counter and 16-bit delta (19 and 20)
        set_og( ~( bit( md_occupancy_attributes::color_frame_counter_attribute )
                   | bit( md_occupancy_attributes::color_sync_delta32_attribute ) ) );
        CHECK_FALSE( counter.find( f, &value ) );
        CHECK_FALSE( delta.find( f, &value ) );
    }
}
