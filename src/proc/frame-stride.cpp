// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "frame-stride.h"
#include <src/core/disparity-frame.h>
#include <src/core/depth-frame.h>
#include <cstring>

namespace librealsense
{
    rs2::frame repack_padded_frame( const rs2::frame_source & source, const rs2::frame & f )
    {
        auto vf = f.as<rs2::video_frame>();
        if( ! vf )
            return f;

        const int width = vf.get_width();
        const int height = vf.get_height();
        const int bpp = vf.get_bytes_per_pixel();
        const int row_bytes = width * bpp;
        const int stride = vf.get_stride_in_bytes();
        if( stride == row_bytes )
            return f;

        const auto frame_type = f.is<rs2::disparity_frame>() ? RS2_EXTENSION_DISPARITY_FRAME
                             : f.is<rs2::depth_frame>() ? RS2_EXTENSION_DEPTH_FRAME
                             : RS2_EXTENSION_VIDEO_FRAME;
        auto packed = source.allocate_video_frame( vf.get_profile(), f, bpp, width, height, row_bytes, frame_type );
        const auto src = static_cast<const uint8_t*>(vf.get_data());
        auto dst = static_cast<uint8_t*>(const_cast<void*>(packed.get_data()));
        for( int y = 0; y < height; ++y )
            std::memcpy( dst + static_cast<size_t>( y ) * row_bytes, src + static_cast<size_t>( y ) * stride, row_bytes );
        return packed;
    }
}
