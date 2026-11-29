// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2021 RealSense, Inc. All Rights Reserved.
#pragma once

#include "frame.h"
#include "core/extension.h"
#include "float3.h"

#include <string>

namespace librealsense {

class frame_holder;

class points : public frame
{
public:
    float3 * get_vertices();
    void export_to_ply( const std::string & fname, const frame_holder & texture );
    size_t get_vertex_count() const;
    float2 * get_texture_coordinates();
    // A device XYZRGB cloud is the same frame object, exposed as colored points instead of points
    bool is_colored() const;
    const rs2_colored_vertex * get_colored_vertices() const;

private:
    bool is_device_cloud() const;

};
MAP_EXTENSION( RS2_EXTENSION_POINTS, librealsense::points );

}  // namespace librealsense
