/* License: Apache 2.0. See LICENSE file in root directory.
Copyright(c) 2020 RealSense, Inc. All Rights Reserved. */


#pragma once

#include "synthetic-stream.h"
#include "option.h"

namespace librealsense
{
    class sequence_id_filter : public generic_processing_block
    {
    public:
        sequence_id_filter();

    protected:
        bool should_process(const rs2::frame& frame) override;
        rs2::frame process_frame(const rs2::frame_source& source, const rs2::frame& f) override;
        // Selects frames by metadata and returns original frames unchanged.
        bool needs_packed_input() const override { return false; }

    private:
        bool is_selected_id(int stream_index) const;

        float _selected_stream_id;
        // key is pair of sequence id and unique id
        std::map<std::pair<int, int>, rs2::frame> _last_frames;
    };
    MAP_EXTENSION(RS2_EXTENSION_SEQUENCE_ID_FILTER, librealsense::sequence_id_filter);
}
