// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "nn-protocol.h"

#include <memory>
#include <string>
#include <vector>

namespace librealsense {
namespace nn {

// One output of a custom network, as its metadata (format custom_nn_v1) describes it
struct output_description
{
    std::string name;
    rs2_nn_dtype dtype;
    std::vector< int > sizes;  // after a leading N, in the order `format` gives
    std::string format;        // e.g. NHWC
    std::vector< int > strides;  // in elements
    uint32_t buffer_size;
    float dequant_scale;  // the raw value divided by it gives the real value
    bool dense;  // strides lay the sizes out with no gaps; otherwise the SDK can't shape the tensor
};

struct model_description
{
    uint32_t generation;  // CRC-32 of the metadata, as in each frame the model makes
    std::string model;
    uint32_t model_id;  // as in each frame: 0 when the metadata has none or it isn't a whole number in range
    std::vector< output_description > outputs;  // by the index the frame's tensors carry
};

// How a frame's tensors are exposed: the output each one is, or null for one exposed raw (flat shape, no name or scale)
struct tensor_descriptions
{
    std::vector< const output_description * > outputs;  // point into the description
    std::vector< std::vector< int > > shapes;
    bool mismatch = false;  // a tensor is exposed raw
};

// A tensor is exposed raw when the description (may be null) is another model's or the frame has none loaded
// (generation 0), or its output isn't dense or differs in dtype or element count
tensor_descriptions describe_tensors( const custom_nn_frame_layout & frame, const model_description * description );

// Throws invalid_value_exception when the metadata isn't custom_nn_v1 or is malformed
std::shared_ptr< const model_description > parse_model_description( const std::string & metadata, uint32_t generation );

// NN_INFO as JSON: present, generation, frame_size, frame_height, and the metadata when present
std::string to_json( const stored_model & stored );

}  // namespace nn
}  // namespace librealsense
