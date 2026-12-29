// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#include "frame-stride.h"
#include <cstring>

namespace librealsense
{
    namespace
    {
        // Formats whose rows are a whole number of bytes and whose pixels are laid out linearly.
        bool can_repack_rows( rs2_format format )
        {
            switch( format )
            {
            case RS2_FORMAT_Z16:
            case RS2_FORMAT_DISPARITY16:
            case RS2_FORMAT_DISPARITY32:
            case RS2_FORMAT_DISTANCE:
            case RS2_FORMAT_Y8:
            case RS2_FORMAT_Y16:
            case RS2_FORMAT_RGB8:
            case RS2_FORMAT_BGR8:
            case RS2_FORMAT_RGBA8:
            case RS2_FORMAT_BGRA8:
            case RS2_FORMAT_YUYV:
            case RS2_FORMAT_UYVY:
            case RS2_FORMAT_RAW8:
            case RS2_FORMAT_RAW16:
                return true;
            default:
                return false;
            }
        }

        void copy_rows( const rs2::video_frame & vf, uint8_t * dst )
        {
            const int width = vf.get_width();
            const int height = vf.get_height();
            const int bpp = vf.get_bytes_per_pixel();
            const size_t row_bytes = static_cast<size_t>( width ) * bpp;
            const int stride = vf.get_stride_in_bytes();
            const auto src = static_cast<const uint8_t*>(vf.get_data());
            if( stride <= static_cast<int>( row_bytes ) )
            {
                std::memmove( dst, src, row_bytes * height );
                return;
            }
            for( int y = 0; y < height; ++y )
                std::memcpy( dst + static_cast<size_t>( y ) * row_bytes, src + static_cast<size_t>( y ) * stride, row_bytes );
        }
    }

    void copy_packed_rows( const rs2::frame & f, void * dst )
    {
        auto vf = f.as<rs2::video_frame>();
        if( ! vf || ! dst || vf.get_width() <= 0 || vf.get_height() <= 0 || vf.get_bytes_per_pixel() <= 0 )
            return;

        copy_rows( vf, static_cast<uint8_t*>(dst) );
    }

    rs2::frame repack_padded_frame( const rs2::frame_source & source, const rs2::frame & f )
    {
        auto vf = f.as<rs2::video_frame>();
        if( ! vf || vf.get_width() <= 0 || vf.get_height() <= 0 || vf.get_bytes_per_pixel() <= 0 )
            return f;

        if( ! can_repack_rows( vf.get_profile().format() ) )
            return f;

        const int width = vf.get_width();
        const int height = vf.get_height();
        const int bpp = vf.get_bytes_per_pixel();
        const int row_bytes = width * bpp;
        const int stride = vf.get_stride_in_bytes();
        if( stride <= row_bytes )
            return f;

        const auto frame_type = f.is<rs2::disparity_frame>() ? RS2_EXTENSION_DISPARITY_FRAME
                             : f.is<rs2::depth_frame>() ? RS2_EXTENSION_DEPTH_FRAME
                             : RS2_EXTENSION_VIDEO_FRAME;
        auto packed = source.allocate_video_frame( vf.get_profile(), f, bpp, width, height, row_bytes, frame_type );
        copy_rows( vf, static_cast<uint8_t*>(const_cast<void*>(packed.get_data())) );
        return packed;
    }
}
