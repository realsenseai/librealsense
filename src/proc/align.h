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
    // The index of the other-image pixel a depth pixel takes (its rectangle's bottom-right pixel), or -1 when the
    // rectangle is not wholly inside the other image, so that depth pixels it only partly covers stay empty
    inline int other_pixel_index( const int2 & top_left, const int2 & bottom_right, int width, int height )
    {
        if( top_left.x < 0 || top_left.y < 0 || bottom_right.x >= width || bottom_right.y >= height
            || bottom_right.x < top_left.x || bottom_right.y < top_left.y )
            return -1;
        return bottom_right.y * width + bottom_right.x;
    }

    // Depth pixels to project and move at a time, so that the projected corners stay in the CPU cache.
    // A multiple of 8, the number of pixels projected per SIMD iteration
    constexpr int ALIGN_BLOCK_SIZE = 4096;

    // One corner of each depth pixel in a block: its normalized coordinates on the depth camera, and its pixel on the other image
    struct depth_pixel_corners
    {
        const float * x;
        const float * y;
        const int2 * other_pixels;
    };

    // Writes each depth pixel of a block over its whole footprint on the other image, keeping the nearest depth where they overlap
    void move_depth_to_other( int count, const uint16_t * z_pixels, float depth_scale,
        uint16_t * dest, const rs2_intrinsics & to, const rs2_extrinsics & from_to_other,
        const depth_pixel_corners & top_left, const depth_pixel_corners & bottom_right );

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
