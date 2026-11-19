/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace ibmw::extensions::record_playback_extension {

class CompressionTaskPool {
public:
    explicit CompressionTaskPool(size_t thread_count);
    ~CompressionTaskPool();

    CompressionTaskPool(const CompressionTaskPool&) = delete;
    CompressionTaskPool& operator=(const CompressionTaskPool&) = delete;

    std::future<std::string> Submit(std::function<std::string()> task);
    void Shutdown();

private:
    void Run();

    std::mutex mutex_;
    std::condition_variable ready_;
    std::deque<std::function<void()>> tasks_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

} // namespace ibmw::extensions::record_playback_extension
