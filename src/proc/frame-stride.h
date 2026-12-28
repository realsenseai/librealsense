// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <librealsense2/hpp/rs_frame.hpp>
#include <librealsense2/hpp/rs_processing.hpp>

namespace librealsense
{
    // Processing blocks read packed rows, so padded inputs are copied once to a packed frame.
    rs2::frame repack_padded_frame( const rs2::frame_source & source, const rs2::frame & f );

    // Copy a video frame's rows into a tightly packed destination of width * height * bpp bytes.
    void copy_packed_rows( const rs2::frame & f, void * dst );
}
