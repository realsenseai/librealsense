// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <librealsense2/h/rs_types.h>     // rs2_intrinsics
#include <librealsense2/h/rs_sensor.h>    // rs2_extrinsics
#include <cstdint>
#include <vector>

// Pure-C++ stereo rectification for the D401/D405 dual-RGB pair. No OpenCV dependency (so it can
// live in an SDK processing block): the remap tables are built with RealSense's own projection
// model (rs2_project_point_to_pixel, which handles the distortion models of the color imagers:
// RS2_DISTORTION_BROWN_CONRADY from the depth coefficients table, RS2_DISTORTION_INVERSE_BROWN_CONRADY
// from the RGB table), and the per-frame work is a bilinear remap.
//
// Pipeline per eye: for each output (rectified, pinhole) pixel -> back-project to a ray -> apply
// the rectifying rotation -> project through the source intrinsics (with distortion) -> source
// pixel. The table is built once; remap_rgb8() runs per frame.

namespace librealsense {
namespace rect {

// Precomputed source-pixel lookup for one eye.
struct remap_table
{
    int w = 0, h = 0;                 // output (rectified) size
    std::vector< float > sx, sy;      // per output pixel, the source pixel to sample (bilinear)
};

// The rectified (output) pinhole camera, shared by both eyes: no distortion, pixels.
struct pinhole
{
    float fx, fy, ppx, ppy;
};

// Rectifying rotations + the output camera for a stereo pair: the firmware's per-eye rotations
// (compute_with_rotations), or Bouguet from the left->right extrinsics (compute). R_left/R_right are
// 3x3 row-major (orig -> rectified).
struct rectification
{
    float R_left[9];
    float R_right[9];
    pinhole out;        // the rectified camera both eyes are remapped into, at out_w x out_h
    remap_table left;
    remap_table right;
};

// Compute the full rectification for an output size out_w x out_h. `inL`/`inR` are the (already
// resolution-correct) source intrinsics for left/right; `lr` is the left->right extrinsics.
// `out_k` is the output camera, e.g. the firmware's rectified (IR) intrinsics at this resolution, so
// the result lines up with depth; when null, fx = fy = inL.fx and the principal point is the center.
rectification compute( const rs2_intrinsics & inL,
                       const rs2_intrinsics & inR,
                       const rs2_extrinsics & lr,
                       int out_w, int out_h,
                       const pinhole * out_k = nullptr );

// The same with each eye's rectifying rotation given (3x3 row-major, orig -> rectified), e.g. the
// firmware's: each imager's rotation to the IR's rectified frame, from the coefficients table. Both eyes
// then land in the frame the ASIC rectifies the IR into, by construction.
rectification compute_with_rotations( const rs2_intrinsics & inL,
                                      const rs2_intrinsics & inR,
                                      const float R_left[9],
                                      const float R_right[9],
                                      int out_w, int out_h,
                                      const pinhole * out_k = nullptr );

// Build one eye's table directly (used internally / for undistort-only with R = identity).
remap_table build_table( const rs2_intrinsics & src, const float R[9], const pinhole & out, int out_w, int out_h );

// Bilinear remap of an interleaved RGB8 source into dst (out=t.w x t.h, 3 bytes/px, tight).
void remap_rgb8( const uint8_t * src, int src_w, int src_h, int src_stride,
                 const remap_table & t, uint8_t * dst );

}  // namespace rect
}  // namespace librealsense
