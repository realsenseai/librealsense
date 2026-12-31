// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/rs.hpp>

namespace rs2
{
    // Texture coordinate of pixel i in a w x h image: pixel / size, as rs2::pointcloud gives and save_to_ply reads.
    // The renderer adds the half texel OpenGL needs
    inline texture_coordinate pixel_texture_coordinate( size_t i, int w, int h )
    {
        return { float( i % w ) / w, float( i / w ) / h };
    }
}
