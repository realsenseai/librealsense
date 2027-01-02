// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2024 RealSense, Inc. All Rights Reserved.

#include "labeled-points.h"
#include "core/video.h"
#include "core/video-frame.h"
#include "core/frame-holder.h"
#include "librealsense-exception.h"
#include <rsutils/string/from.h>

namespace librealsense {

static constexpr size_t LOW_RES_WIDTH = 320;
static constexpr size_t LOW_RES_HEIGHT = 180;

static constexpr size_t HIGH_RES_WIDTH = 640;
static constexpr size_t HIGH_RES_HEIGHT = 360;

// bytes per pixel = 1 vertex + 1 label
static constexpr size_t BYTES_PER_PIXEL = 3 * sizeof(float) + sizeof(uint8_t);

static constexpr size_t LOW_RES_BUFFER_SIZE = LOW_RES_WIDTH * LOW_RES_HEIGHT * BYTES_PER_PIXEL;   // 320 x 180 x 13
static constexpr size_t HIGH_RES_BUFFER_SIZE = HIGH_RES_WIDTH * HIGH_RES_HEIGHT * BYTES_PER_PIXEL; // 640 x 360 x 13

namespace {

// The geometry is carried only by the buffer size: XYZ of every point, then a label byte each
struct lpcl_layout
{
    size_t vertex_count = 0;
    unsigned int width = 0;
    unsigned int height = 0;
    bool valid = false;
};

lpcl_layout resolve_layout( size_t size )
{
    lpcl_layout out;
    switch( size )
    {
    case LOW_RES_BUFFER_SIZE:
        out.width = LOW_RES_WIDTH;
        out.height = LOW_RES_HEIGHT;
        break;
    case HIGH_RES_BUFFER_SIZE:
        out.width = HIGH_RES_WIDTH;
        out.height = HIGH_RES_HEIGHT;
        break;
    default:
        return out;  // invalid
    }
    out.vertex_count = size / BYTES_PER_PIXEL;
    out.valid = true;
    return out;
}

// Through the frame accessors: `data` is empty when the pixels live in an external (zero-copy) buffer
lpcl_layout require_layout( const frame & f )
{
    const size_t size = f.get_frame_data_size();
    auto out = resolve_layout( size );
    if( ! out.valid )
        throw wrong_api_call_sequence_exception( rsutils::string::from()
                                                << "unsupported buffer size of " << size
                                                << " received for labeled point cloud" );
    return out;
}

}  // namespace

size_t labeled_points::get_vertex_count() const
{
    return require_layout( *this ).vertex_count;
}

float3* labeled_points::get_vertices()
{
    require_layout( *this );
    return (float3 *)get_frame_data();
}

const uint8_t* labeled_points::get_labels() const
{
    const auto l = require_layout( *this );
    return get_frame_data() + 3 * sizeof(float) * l.vertex_count;
}

unsigned int labeled_points::get_width() const
{
    return require_layout( *this ).width;
}

unsigned int labeled_points::get_height() const
{
    return require_layout( *this ).height;
}

size_t labeled_points::get_bpp() const
{
    return BYTES_PER_PIXEL * 8;
}
} // namespace librealsense
