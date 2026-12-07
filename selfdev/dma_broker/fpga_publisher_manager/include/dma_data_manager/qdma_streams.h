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
#include "dma_data_manager/stream_config.h"
#include <memory>
#include <string>

namespace dma_data_manager {
class QdmaStreams {
public:
    QdmaStreams(const std::string& brokerSocket, const std::vector<StreamConfig>& streams);
    ~QdmaStreams();
    void Start();
    void Stop();
    void Close();
    std::string Status() const;
    bool Running() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace dma_data_manager
