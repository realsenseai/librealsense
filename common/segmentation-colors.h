// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>
#include "float3.h"
#include <array>

namespace rs2
{
    // Segmentation mask color of each class, as the user chose it in the Viewer
    using segmentation_class_colors = std::array< float3, RS2_SEGMENTATION_CLASS_COUNT >;
    segmentation_class_colors const & get_segmentation_colors();
    void load_segmentation_colors();  // from the config file
    void set_segmentation_color( rs2_segmentation_class segmentation_class, const float3 & color );
}
