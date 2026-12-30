// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "synthetic-stream.h"      // stream_filter_processing_block
#include "stereo-rectify.h"        // rect::rectification
#include <librealsense2/hpp/rs_frame.hpp>
#include <mutex>
#include <vector>

namespace librealsense {

// D401/D405 dual-RGB rectification, a recommended post-processing filter (on by default, toggleable in the
// viewer's Post-Processing): remaps both color eyes the way the firmware rectifies the IR (see
// find_fw_rectification in the .cpp). Pure C++ (no OpenCV) via the stereo-rectify module.
class LRS_EXTENSION_API dual_rgb_rectify_filter : public stream_filter_processing_block
{
public:
    dual_rgb_rectify_filter();
    ~dual_rgb_rectify_filter() override;

protected:
    rs2::frame process_frame( const rs2::frame_source & source, const rs2::frame & f ) override;
    // Reads and writes padded rows using each frame's stride.
    bool needs_packed_input() const override { return false; }

private:
    void ensure_maps( const rs2::frame & f );   // f: any frame of the pair, to find its sensor's IR calibration
    void free_device_maps();               // release the uploaded CUDA remap tables (no-op w/o CUDA)

    rs2::video_stream_profile _p0, _p1;   // captured per-eye color profiles (for calibration)
    // Output profiles carrying the *rectified* pinhole intrinsics (indexed by eye, 0=left/1=right).
    // The rectified image no longer matches the source calibration, so deprojection / pointcloud /
    // align must see the rectified camera (_rc.out: the IR Krect at this resolution) and no distortion.
    rs2::stream_profile       _tgt_p[2];
    bool                      _ready = false;
    int                       _maps_w = 0; // output geometry the current maps were built for; a frame
    int                       _maps_h = 0; // at a different size invalidates and rebuilds them
    rect::rectification       _rc;
    std::vector< uint8_t >    _tmp;        // scratch for the rectified image

    // CUDA: the remap tables uploaded to the device once (indexed by eye, 0=left/1=right). Plain
    // void* so the header stays CUDA-free; populated/used/freed only under RS2_USE_CUDA.
    void * _dmap_sx[2] = { nullptr, nullptr };
    void * _dmap_sy[2] = { nullptr, nullptr };

    // The filter accumulates both eyes' profiles (_p0/_p1) in one instance and is invoked from both
    // color pins' backend threads, so process_frame() can run concurrently. Serialize all access to
    // the shared state above (profiles, _ready, maps, _rc, _tmp, device pointers) and guard the
    // destructor's free_device_maps() so it can't race an in-flight process_frame().
    std::mutex _mutex;
};

}  // namespace librealsense
