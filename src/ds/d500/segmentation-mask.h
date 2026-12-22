// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <librealsense2/h/rs_types.h>

#include <algorithm>
#include <cstdint>
#include <iterator>

namespace librealsense
{
// D5xx EP12 segmentation masks: Y8, each pixel rs2_segmentation_class + 1 or 0 for no class, no in-band header; checked with
// check_pcl_frame() against the point-cloud metadata block they share with PCL and LPCL.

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

}  // namespace librealsense
