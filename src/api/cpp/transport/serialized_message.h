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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "cpp/transport/message_identity.h"
#include "cpp/transport/topic_descriptor.h"
#include "cpp/util/buffer.h"

namespace ibmw::transport {

struct SerializedMessage {
    TopicDescriptor topic;
    MessageIdentity identity;
    uint64_t publish_timestamp = 0;
    uint64_t receive_timestamp = 0;
    std::string source_driver;
    std::shared_ptr<ibmw::util::BufferArrayView> payload;

    size_t PayloadSize() const noexcept { return payload ? payload->BufferSize() : 0; }
};

using SerializedMessageCallback = std::function<void(SerializedMessage&& message)>;

inline std::shared_ptr<ibmw::util::BufferArrayView> CopySerializedPayload(const ibmw::util::BufferArrayView& payload)
{
    auto bytes = std::make_shared<std::vector<uint8_t>>(payload.BufferSize());
    uint8_t* output = bytes->data();
    for (size_t index = 0; index < payload.Size(); ++index) {
        const auto& buffer = payload.Data()[index];
        if (buffer.len == 0) {
            continue;
        }
        std::copy_n(static_cast<const uint8_t*>(buffer.data), buffer.len, output);
        output += buffer.len;
    }

    auto* view = new ibmw::util::BufferArrayView(bytes->data(), bytes->size());
    return std::shared_ptr<ibmw::util::BufferArrayView>(
        view, [bytes](const ibmw::util::BufferArrayView* ownedView) { delete ownedView; });
}

} // namespace ibmw::transport
