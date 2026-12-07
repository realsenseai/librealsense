// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/proc/synthetic-stream.h>

#include <atomic>
#include <memory>

namespace librealsense {

class time_diff_keeper;
class global_time_option;
class notifications_processor;

// Passes on only the Custom NN frames that parse, so tensors can be trusted downstream. Each is stamped with the
// capture time of the Color frame the network ran on, converted as Color's is, so the two match by timestamp.
class custom_nn_validator : public processing_block
{
public:
    custom_nn_validator( std::weak_ptr< time_diff_keeper > tf_keeper,
                         std::shared_ptr< global_time_option > global_time,
                         std::weak_ptr< notifications_processor > notifications );

private:
    std::atomic_bool _load_failed_logged{ false };
    std::atomic_bool _dsp_fault_reported{ false };
};

}  // namespace librealsense
