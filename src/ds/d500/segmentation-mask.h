// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "mapping-pcl-check.h"
#include <librealsense2/h/rs_types.h>
#include <librealsense2/h/rs_option.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>

namespace librealsense
{
// D5xx EP12 segmentation masks: Y8, one rs2_segmentation_label per pixel, no in-band header; identity and integrity
// in the point-cloud metadata block (md_point_cloud), shared by PCL, LPCL and the masks.

struct segmentation_profile
{
    rs2_segmentation_output output;
    uint32_t width, height, fps;
    uint16_t profile_id;
};

// The FW lists no mask profiles, so the SDK keeps them; the depth mask (0x04NN) is added once FW defines it
const segmentation_profile segmentation_profiles[] = { { RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, 30, 0x0301 },
                                                       { RS2_SEGMENTATION_OUTPUT_RGB_MASK, 640, 360, 15, 0x0302 } };

inline const segmentation_profile * find_segmentation_profile( int index, uint32_t width, uint32_t height, uint32_t fps )
{
    auto const it = std::find_if( std::begin( segmentation_profiles ), std::end( segmentation_profiles ),
                                  [&]( const segmentation_profile & p ) {
                                      return int( p.output ) == index && p.width == width && p.height == height
                                          && p.fps == fps;
                                  } );
    return it == std::end( segmentation_profiles ) ? nullptr : it;
}

// STREAM_SELECT (Mapping XU 0x01) values: several streams share a UVC tuple (GREY 640x360 is LPCL or the RGB mask)
constexpr uint8_t MAPPING_STREAM_RGB_MASK = 4;
constexpr uint8_t MAPPING_STREAM_DEPTH_MASK = 5;

inline uint8_t segmentation_stream_select( rs2_segmentation_output output )
{
    return output == RS2_SEGMENTATION_OUTPUT_DEPTH_MASK ? MAPPING_STREAM_DEPTH_MASK : MAPPING_STREAM_RGB_MASK;
}

// The STREAM_SELECT maximum is the newest stream the FW knows; the depth mask also needs the RGB-D model (Mode 2)
inline bool is_segmentation_output_supported( rs2_segmentation_output output, int stream_select_max, int mode_max )
{
    if( stream_select_max < segmentation_stream_select( output ) )
        return false;
    return output != RS2_SEGMENTATION_OUTPUT_DEPTH_MASK || mode_max >= RS2_SEGMENTATION_MODE_HIGH_ACCURACY;
}

// A RS2_OPTION_SEGMENTATION_CLASS value: at least one class, and only classes in `supported` (the FW GET_RES bits)
inline bool is_valid_segmentation_class( float value, uint8_t supported )
{
    if( value < 1.f || value > 255.f || value != std::floor( value ) )
        return false;
    return ( uint8_t( value ) & ~supported ) == 0;
}

struct segmentation_expected
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t profile_id = 0;  // 0 when the profile is not in the table: not checked
};

// As check_pcl_frame(), without the point fields: payload size, metadata ABI, CRC, profile, generation.
// `md` / `md_size`: the metadata block after the UVC header, or nullptr / 0 when the frame has none.
inline pcl_frame_check check_segmentation_frame( const uint8_t * payload,
                                                 size_t payload_size,
                                                 const uint8_t * md,
                                                 size_t md_size,
                                                 const segmentation_expected & expected,
                                                 pcl_session & session )
{
    if( payload_size != size_t( expected.width ) * expected.height )
        return pcl_frame_check::size_mismatch;

    if( ! md || md_size == 0 )
        return pcl_frame_check::ok;

    if( md_size < sizeof( md_point_cloud ) )
        return pcl_frame_check::abi_mismatch;

    md_point_cloud m;
    std::memcpy( &m, md, sizeof( m ) );
    if( m.header.md_type_id != md_type::META_DATA_INTEL_POINT_CLOUD_ID || m.header.md_size < sizeof( m ) )
        return pcl_frame_check::abi_mismatch;

    if( ( m.version >> 16 ) != pcl_metadata_layout )
    {
        session.unknown_metadata_layout = true;
        return pcl_frame_check::ok;
    }

    if( pcl_has( m.flags, md_point_cloud_attributes::payload_crc32_attribute )
        && rsutils::number::calc_crc32( payload, payload_size ) != m.payload_crc32 )
        return pcl_frame_check::crc_mismatch;

    if( expected.profile_id && pcl_has( m.flags, md_point_cloud_attributes::profile_id_attribute )
        && m.profile_id != expected.profile_id )
        return pcl_frame_check::profile_mismatch;

    if( pcl_has( m.flags, md_point_cloud_attributes::stream_generation_attribute ) )
        track_pcl_generation( m.stream_generation, session );

    return pcl_frame_check::ok;
}

}  // namespace librealsense
