// License: Apache 2.0. See LICENSE file in root directory.
// Copyright(c) 2026 RealSense, Inc. All Rights Reserved.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <vector>

namespace rs2
{
    namespace assistant
    {
        // Owns the background request threads, so they can be aborted and waited for before the viewer exits:
        // a thread still inside libcurl when main() returns crashes in OpenSSL's exit-time cleanup.
        // Used from the UI thread only.
        class request_workers
        {
        public:
            // Pass to each curl_wrapper the workers use, so shutdown() aborts their transfers.
            const std::atomic<bool>* abort_flag() const { return &_aborting; }

            void start(std::function<void()> work)
            {
                _workers.erase(std::remove_if(_workers.begin(), _workers.end(), [](const std::future<void>& f) {
                    return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }), _workers.end());
                _workers.push_back(std::async(std::launch::async, std::move(work)));
            }

            void shutdown()
            {
                _aborting = true;
                for (auto& w : _workers)
                    w.wait();
                _workers.clear();
            }

        private:
            std::atomic<bool> _aborting{ false };
            std::vector<std::future<void>> _workers;
        };
    }
}
