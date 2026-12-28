// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2015 RealSense, Inc. All Rights Reserved.
#pragma once

#include <src/proc/synthetic-stream.h>
#include <rsutils/concurrency/concurrency.h>
#include <vector>
#include <memory>
#include <map>
#include <deque>
#include <mutex>
#include <atomic>


namespace librealsense
{
    class synthetic_source_interface;
    class frame_holder;

    namespace pipeline
    {
        class aggregator : public processing_block
        {
            std::mutex _mutex;
            std::map<int /*stream_id*/, frame_holder> _last_set;
            std::unique_ptr<single_consumer_frame_queue<frame_holder>> _queue;
            static constexpr size_t MAX_HEALTH_FRAMES = 8;
            std::deque<frame_holder> _health_frames;  // not in a frameset yet
            bool _has_health = false;
            std::vector<int> _streams_to_aggregate_ids;
            std::vector<int> _streams_to_sync_ids;
            std::atomic<bool> _accepting;
            bool _has_output_callback = false;
            void handle_frame(frame_holder frame, synthetic_source_interface* source);
            void handle_health_frame(frame_holder frame, synthetic_source_interface* source);
            void enqueue_frameset(std::vector<frame_holder> frames, synthetic_source_interface* source);
        public:
            aggregator(const std::vector<int>& streams_to_aggregate, const std::vector<int>& streams_to_sync);
            void set_output_callback(rs2_frame_callback_sptr callback) override;
            bool dequeue(frame_holder* item, unsigned int timeout_ms);
            bool try_dequeue(frame_holder* item);
            void start();
            void stop();
        };
    }
}
