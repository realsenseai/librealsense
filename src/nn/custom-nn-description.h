// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "nn-info.h"

#include <functional>
#include <memory>
#include <mutex>

namespace librealsense {

// The description of the Custom NN model stored on the camera, which names and shapes the tensors of its frames
class custom_nn_description
{
public:
    // read_stored: the camera's NN_INFO for the custom slot; may throw
    explicit custom_nn_description( std::function< nn::stored_model() > read_stored );

    // Reads the stored model's description, when the stream opens
    void read();

    // The description, or null; a frame generation it doesn't describe is logged once
    std::shared_ptr< const nn::model_description > get( uint32_t frame_generation );

private:
    std::function< nn::stored_model() > _read_stored;
    std::mutex _mutex;
    std::shared_ptr< const nn::model_description > _description;
    uint32_t _logged_generation = 0;
};

}  // namespace librealsense
