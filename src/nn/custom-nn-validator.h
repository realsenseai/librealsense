// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/proc/synthetic-stream.h>

#include <atomic>
#include <functional>
#include <memory>

namespace librealsense {

class time_diff_keeper;
class global_time_option;
class notifications_processor;
namespace nn {
struct model_description;
}

// Describes the Custom NN frames and passes on only those that parse, so tensors can be trusted downstream. Each is
// stamped with the capture time of the Color frame the network ran on, converted as Color's is, so the two match by
// timestamp.
class custom_nn_validator : public processing_block
{
public:
    // describe: the latest description read of the installed model, or null; describe_tensors checks its generation
    using describe_fn = std::function< std::shared_ptr< const nn::model_description >( uint32_t generation ) >;

    custom_nn_validator( describe_fn describe,
                         std::weak_ptr< time_diff_keeper > tf_keeper,
                         std::shared_ptr< global_time_option > global_time,
                         std::weak_ptr< notifications_processor > notifications );

private:
    std::atomic_bool _load_failed_logged{ false };
    std::atomic_bool _dsp_fault_reported{ false };
};

}  // namespace librealsense
