// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2023-2024 RealSense, Inc. All Rights Reserved.

#pragma once

#include <include/librealsense2/h/rs_types.h>
#include <include/librealsense2/h/rs_option.h>
#include <common/float3.h>
#include <vector>

namespace rs2
{
    class labeled_point_cloud_utilities
    {
    public:
        static std::map<rs2_point_cloud_label, float3> get_label_to_color3f();
        // Default segmentation mask color of a class; white for one the SDK doesn't know
        static float3 get_segmentation_class_color3f( rs2_segmentation_class segmentation_class );
        // The class of a segmentation mask pixel other than 0 (no class)
        static rs2_segmentation_class get_segmentation_pixel_class( int pixel ) { return rs2_segmentation_class( pixel - 1 ); }
        // The classes whose flags are set in a RS2_OPTION_SEGMENTATION_CLASS value
        static std::vector< rs2_segmentation_class > get_segmentation_classes( int class_flags );

        // FW LPCL output (D500OgLpclAlgo.cpp): invalid points are written as 404.0F on every axis
        static constexpr float invalid_value = 404.f;
        // Depth saturated at 65535 mm, in meters
        static constexpr float saturated_depth = 65.5f;
    };
    
}
