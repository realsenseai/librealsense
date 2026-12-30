// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.
#pragma once

#include "processing-block-interface.h"

#include <rsutils/json-fwd.h>
#include <string>


namespace librealsense {


// A post-processing block that playback cannot recreate from its name alone, e.g. because it uses calibration of
// streams that are not in the recording. Its settings are recorded next to its name, and given to
// pp_block_factory::create_pp_block() on playback.
//
class pp_block_with_settings
{
public:
    virtual ~pp_block_with_settings() = default;

    // Null when there is nothing to record
    virtual rsutils::json get_settings() const = 0;
};


// The settings of the blocks that have any, as a JSON object by block name; empty if none does
std::string get_recorded_pp_settings( processing_blocks const & );

// The settings of one block out of the above; null if it has none
rsutils::json find_recorded_pp_settings( std::string const & recorded, std::string const & block_name );


}  // namespace librealsense
