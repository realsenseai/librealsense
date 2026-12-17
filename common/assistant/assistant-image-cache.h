// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include "assistant-sse-event.h"
#include "assistant-workers.h"
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>

namespace rs2 { namespace assistant_detail { struct decoded_image; } }

namespace rs2
{
    class texture_buffer;

    namespace assistant
    {
        enum class image_load_state { loading, loaded, failed };

        struct cached_image
        {
            image_load_state state = image_load_state::loading;
            std::vector<std::unique_ptr<texture_buffer>> frame_textures; // one per GIF frame, size 1 if static
            std::vector<int> frame_delays_ms; // parallel to frame_textures, ms; empty entries mean 0
            int width = 0, height = 0;
        };

        // Fetches and decodes images (including animated GIFs) by URL, caching the result so a
        // repeated URL isn't re-fetched. Fetch+decode runs on a background thread; texture upload
        // happens back on the UI thread via `invoke`, since GL calls aren't thread-safe.
        class assistant_image_cache
        {
        public:
            ~assistant_image_cache() { shutdown(); }

            // Returns the cache entry for `url`, creating it (and kicking off a background fetch)
            // the first time it's seen. Never null - check ->state before using the textures.
            cached_image* get_or_load(const std::string& url, invoke_fn invoke);

            // Aborts every in-flight fetch and waits for its thread. Call before the viewer exits.
            void shutdown() { _workers.shutdown(); }

        private:
            void fetch(const std::string& url, invoke_fn invoke);

            // Applies a finished fetch to the cache entry - always via invoke(), so _entries is
            // only ever mutated from the UI thread.
            void apply_fetch_result(const std::string& url, invoke_fn invoke, assistant_detail::decoded_image decoded);

            std::unordered_map<std::string, cached_image> _entries;
            request_workers _workers;
        };
    }
}
