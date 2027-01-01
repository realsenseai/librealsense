// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "synthetic-stream.h"      // stream_filter_processing_block
#include "stereo-rectify.h"        // rect::rectification
#include <src/core/pp-block-factory.h>     // pp_block_with_settings
#include <librealsense2/hpp/rs_frame.hpp>
#include <memory>
#include <mutex>
#include <vector>

namespace librealsense {

class sensor_interface;

// The firmware's IR rectification, which the filter applies to the color eyes. Recorded with the filter, because raw
// dual-RGB cannot stream together with the IR, so a recording has no IR streams to take it from.
struct fw_rectification
{
    struct output_camera
    {
        int width, height;
        rect::pinhole k;
    };
    std::vector< output_camera > krect;   // the rectified IR camera at each IR resolution
    bool has_rotations = false;
    float R_left[9] = {};    // row-major, imager -> rectified
    float R_right[9] = {};

    rect::pinhole const * find_krect( int width, int height ) const;   // null if the IR has no such resolution
};

// D401/D405 dual-RGB rectification, a recommended post-processing filter (on by default, toggleable in the
// viewer's Post-Processing): remaps both color eyes the way the firmware rectifies the IR (see
// read_fw_rectification in the .cpp). Pure C++ (no OpenCV) via the stereo-rectify module.
class LRS_EXTENSION_API dual_rgb_rectify_filter
    : public stream_filter_processing_block
    , public pp_block_with_settings
{
public:
    explicit dual_rgb_rectify_filter( std::weak_ptr< sensor_interface const > sensor );   // live: from the camera
    explicit dual_rgb_rectify_filter( rsutils::json const & settings );                   // playback: as recorded
    ~dual_rgb_rectify_filter() override;

    rsutils::json get_settings() const override;

protected:
    rs2::frame process_frame( const rs2::frame_source & source, const rs2::frame & f ) override;
    // Reads and writes padded rows using each frame's stride.
    bool needs_packed_input() const override { return false; }

private:
    void ensure_maps();
    void free_device_maps();               // release the uploaded CUDA remap tables (no-op w/o CUDA)
    fw_rectification get_fw_rectification() const;

    std::weak_ptr< sensor_interface const > _sensor;   // live only
    fw_rectification _recorded;                        // playback only; empty in files that do not have it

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
