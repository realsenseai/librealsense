// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2015 RealSense, Inc. All Rights Reserved.

#include <algorithm>
#include "stream.h"
#include "aggregator.h"
#include <src/composite-frame.h>
#include <src/core/frame-processor-callback.h>

namespace librealsense
{
    namespace pipeline
    {
        aggregator::aggregator(const std::vector<int>& streams_to_aggregate, const std::vector<int>& streams_to_sync) :
            processing_block("aggregator"),
            _queue(new single_consumer_frame_queue<frame_holder>(1)),
            _streams_to_aggregate_ids(streams_to_aggregate),
            _streams_to_sync_ids(streams_to_sync),
            _accepting(true)
        {
            set_processing_callback(
                make_frame_processor_callback( [&]( frame_holder && frame, synthetic_source_interface * source )
                                               { handle_frame( std::move( frame ), source ); } ) );
        }

        void aggregator::set_output_callback(rs2_frame_callback_sptr callback)
        {
            std::lock_guard<std::mutex> lock(_mutex);
            processing_block::set_output_callback(callback);
            _has_output_callback = callback != nullptr;
        }

        void aggregator::handle_frame(frame_holder frame, synthetic_source_interface* source)
        {
            if (!_accepting) {
                // If this causes stopping a pipeline with realtime=false playback device to
                // generate high CPU utilization for a significant length of time, adding a
                // short sleep here should mitigate it.
//                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                return;
            }
            std::lock_guard<std::mutex> lock(_mutex);
            auto comp = dynamic_cast<composite_frame*>(frame.frame);
            if (comp)
            {
                for (auto i = 0; i < comp->get_embedded_frames_count(); i++)
                {
                    auto f = comp->get_frame(i);
                    f->acquire();
                    _last_set[f->get_stream()->get_unique_id()] = f;
                }

                // in case not all required streams were aggregated don't publish the frame set
                for (int s : _streams_to_aggregate_ids)
                {
                    if (!_last_set[s])
                        return;
                }

                std::vector<frame_holder> output;
                output.reserve(_last_set.size());
                for (auto&& s : _last_set)
                {
                    // Unsynchronized frames reach the callback individually.
                    if (!_has_output_callback
                        || std::find(_streams_to_sync_ids.begin(), _streams_to_sync_ids.end(), s.first)
                            != _streams_to_sync_ids.end())
                        output.push_back(s.second.clone());
                }

                if (!_has_output_callback)
                {
                    enqueue_frameset(std::move(output), source);
                    return;
                }
                frame_holder result = source->allocate_composite_frame(std::move(output));
                if (!result)
                {
                    LOG_ERROR("Failed to allocate composite frame");
                    return;
                }
                source->frame_ready(std::move(result));
            }
            else if (frame->get_stream()->get_stream_type() == RS2_STREAM_HEALTH)
            {
                handle_health_frame(std::move(frame), source);
            }
            else
            {
                if (_has_output_callback)
                    source->frame_ready(frame.clone());
                _last_set[frame->get_stream()->get_unique_id()] = frame.clone();
                if (!_has_output_callback && _streams_to_sync_ids.empty()
                    && _last_set.size() == _streams_to_aggregate_ids.size())
                {
                    // prepare the output frame set for wait_for_frames/poll_frames calls
                    std::vector<frame_holder> sync_set;
                    for (auto&& s : _last_set)
                        sync_set.push_back(s.second.clone());

                    // for sync pipeline usage - push the aggregated to the output queue
                    enqueue_frameset(std::move(sync_set), source);
                }
            }
        }

        // Unlike the frames of _last_set, each health frame is delivered once
        void aggregator::handle_health_frame(frame_holder frame, synthetic_source_interface* source)
        {
            if (_has_output_callback)
            {
                source->frame_ready(std::move(frame));
                return;
            }
            _has_health = true;
            _health_frames.push_back(std::move(frame));
            if (_health_frames.size() > MAX_HEALTH_FRAMES)
                _health_frames.pop_front();
            // Without other streams there is no frameset to wait for
            if (_streams_to_aggregate_ids.empty())
                enqueue_frameset({}, source);
        }

        void aggregator::enqueue_frameset(std::vector<frame_holder> frames, synthetic_source_interface* source)
        {
            // Take back the health frames of a frameset that this one replaces before the application got it
            frame_holder unread;
            if (_has_health && !(frames.empty() ? _health_frames.back() : frames.front())->is_blocking()
                && _queue->try_dequeue(&unread))
            {
                auto set = dynamic_cast<composite_frame*>(unread.frame);
                for (int i = int(set->get_embedded_frames_count()) - 1; i >= 0; --i)
                {
                    auto f = set->get_frame(i);
                    if (f->get_stream()->get_stream_type() != RS2_STREAM_HEALTH)
                        continue;
                    f->acquire();
                    _health_frames.push_front(frame_holder(f));
                }
            }
            while (_health_frames.size() > MAX_HEALTH_FRAMES)
                _health_frames.pop_front();
            std::move(_health_frames.begin(), _health_frames.end(), std::back_inserter(frames));
            _health_frames.clear();

            frame_holder result = source->allocate_composite_frame(std::move(frames));
            if (!result)
            {
                LOG_ERROR("Failed to allocate composite frame");
                if (unread)
                    _queue->enqueue(std::move(unread));
                return;
            }
            _queue->enqueue(std::move(result));
        }

        bool aggregator::dequeue(frame_holder* item, unsigned int timeout_ms)
        {
            return _queue->dequeue(item, timeout_ms);
        }

        bool aggregator::try_dequeue(frame_holder* item)
        {
            return _queue->try_dequeue(item);
        }

        void aggregator::start()
        {
            _accepting = true;
        }

        void aggregator::stop()
        {
            _accepting = false;
            _queue->stop();
        }
    }
}
