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
#include <cstdint>
#include <string>
#include <vector>

namespace dma_data_manager {
struct StreamConfig {
    std::string name;
    std::string device;
    std::string topic;
    std::string frameMode;
    std::string payloadLayout{"packet_slots"};
    uint32_t width{}, height{}, validHeight{}, padTop{}, statusOffset{};
    std::vector<uint32_t> blockRows, packetOffsets;
    uint32_t packetCount{};
    std::vector<uint32_t> packetLengths;
    uint32_t queueId{UINT32_MAX};
    uint32_t packetStride{16384};
    uint32_t ringSizeIndex{6};
    uint32_t bufferSizeIndex{15};
    uint32_t completionRingSizeIndex{6};
};
std::vector<StreamConfig> LoadStreamConfig(const std::string& path);
} // namespace dma_data_manager
