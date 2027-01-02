// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2022 RealSense, Inc. All Rights Reserved.

#pragma once

#include "synthetic-stream.h"
#include "option.h"
#include "image.h"

namespace librealsense
{
    class y12i_to_y16y16_mipi : public interleaved_functional_processing_block
    {
    public:
        y12i_to_y16y16_mipi(int left_idx = 1, int right_idx = 2);

    protected:
        y12i_to_y16y16_mipi(const char* name, int left_idx, int right_idx);
        void process_function( uint8_t * const dest[], const uint8_t * source, int width, int height, int actual_size, int input_size) override;
    };

    // Intel's IPU7 stores the 3 bytes of each pixel in reverse order
    class y12i_to_y16y16_ipu7 : public y12i_to_y16y16_mipi
    {
    public:
        y12i_to_y16y16_ipu7(int left_idx = 1, int right_idx = 2);

    protected:
        void process_function( uint8_t * const dest[], const uint8_t * source, int width, int height, int actual_size, int input_size) override;
    };
}
