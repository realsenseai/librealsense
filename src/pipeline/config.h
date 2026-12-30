// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2015 RealSense, Inc. All Rights Reserved.

#pragma once

#include <map>
#include <utility>

#include "resolver.h"

namespace librealsense
{
    namespace pipeline
    {
        class profile;
        class pipeline;

        class config
        {
        public:
            config();
            void enable_stream(rs2_stream stream, int index, uint32_t width, uint32_t height, rs2_format format, uint32_t framerate);
            void enable_all_stream();
            void enable_device(const std::string& serial);
            void enable_device_from_file(const std::string& file, bool repeat_playback);
            void enable_record_to_file(const std::string& file);
            void disable_stream(rs2_stream stream, int index = -1);
            void disable_all_streams();
            std::shared_ptr<profile> resolve(std::shared_ptr<pipeline> pipe, const std::chrono::milliseconds& timeout = std::chrono::milliseconds(0));
            bool can_resolve(std::shared_ptr<pipeline> pipe);
            bool get_repeat_playback();
            void set_wire_format( rs2_stream stream, int index, rs2_format wire_format );
            void set_as_intent( bool as_intent ) { _as_intent = as_intent; }
            bool get_as_intent() const { return _as_intent; }

            //Non top level API
            std::shared_ptr<profile> get_cached_resolved_profile();

            config(const config& other)
            {
                std::lock_guard< std::mutex > lock( other._mtx ); // So other configuration won't change while reading (streams enabled/disabled)
                _device_request = other._device_request;
                _stream_requests = other._stream_requests;
                _wire_formats = other._wire_formats;
                _enable_all_streams = other._enable_all_streams;
                _resolved_profile = nullptr;
                _playback_loop = other._playback_loop;
                _as_intent = other._as_intent;
            }
        private:
            struct device_request
            {
                std::string serial;
                std::string filename;
                std::string record_output;
            };
            std::shared_ptr<device_interface> get_or_add_playback_device(std::shared_ptr<context> ctx, const std::string& file);
            std::shared_ptr<device_interface> resolve_device_requests(std::shared_ptr<pipeline> pipe, const std::chrono::milliseconds& timeout);
            stream_profiles get_default_configuration(std::shared_ptr<device_interface> dev);
            std::shared_ptr<profile> resolve(std::shared_ptr<device_interface> dev);
            util::config filter_stream_requests(const stream_profiles& profiles) const;

            device_request _device_request;
            std::map<std::pair<rs2_stream, int>, stream_profile> _stream_requests;
            std::map< util::config::index_type, rs2_format > _wire_formats;
            mutable std::mutex _mtx;
            bool _enable_all_streams = false;
            std::shared_ptr<profile> _resolved_profile;
            bool _playback_loop = false;
            bool _as_intent = false;
            std::vector<std::pair<rs2_stream, int>> _streams_to_disable;
        };
    }
}
