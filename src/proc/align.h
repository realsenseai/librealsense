// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2017 RealSense, Inc. All Rights Reserved.
#pragma once

#include "synthetic-stream.h"
#include "calibration-change-tracker.h"

#include <src/basics.h>
#include <src/float3.h>
#include <map>
#include <utility>


namespace librealsense
{
    // Aligning another image to depth: the pixel of the other image that a depth pixel takes, given the corners of its
    // rectangle there. It is the bottom-right pixel, as in the generic and CUDA paths, or -1 when the rectangle is not
    // fully inside the image. When only the top-left corners were mapped, pass them as both corners.
    inline int other_pixel_index( const int2 & top_left, const int2 & bottom_right, int width, int height )
    {
        if( top_left.x < 0 || top_left.y < 0 || bottom_right.x >= width || bottom_right.y >= height
            || bottom_right.x < top_left.x || bottom_right.y < top_left.y )
            return -1;
        return bottom_right.y * width + bottom_right.x;
    }

    class LRS_EXTENSION_API align : public generic_processing_block
    {
    public:
        align(rs2_stream to_stream);
        static std::shared_ptr<align> create_align(rs2_stream align_to);

    protected:
        align(rs2_stream to_stream, const char* name)
            : generic_processing_block(name),
              _to_stream_type(to_stream), _depth_scale(0)
        {}

        bool should_process(const rs2::frame& frame) override;
        rs2::frame process_frame(const rs2::frame_source& source, const rs2::frame& f) override;

        virtual void reset_cache(rs2_stream from, rs2_stream to) {}

        virtual void align_z_to_other(rs2::video_frame& aligned, 
                                      const rs2::video_frame& depth, 
                                      const rs2::video_stream_profile& other_profile, 
                                      float z_scale);

        virtual void align_other_to_z(rs2::video_frame& aligned, 
                                      const rs2::video_frame& depth, 
                                      const rs2::video_frame& other, 
                                      float z_scale);

        virtual rs2_extension select_extension(const rs2::frame& input);

        std::shared_ptr<rs2::video_stream_profile> create_aligned_profile(
            rs2::video_stream_profile& original_profile,
            rs2::video_stream_profile& to_profile);

        rs2_stream _to_stream_type;
        std::map<std::pair<stream_profile_interface*, stream_profile_interface*>, std::shared_ptr<rs2::video_stream_profile>> _align_stream_unique_ids;
        calibration_change_tracker _calibration;
        rs2::stream_profile _source_stream_profile;
        std::shared_ptr<stream_profile_interface> _depth_profile;
        float _depth_scale;

    private:
        rs2::video_frame allocate_aligned_frame(const rs2::frame_source& source, const rs2::video_frame& from, const rs2::video_frame& to);
        void align_frames(rs2::video_frame& aligned, const rs2::video_frame& from, const rs2::video_frame& to);
    };
}
