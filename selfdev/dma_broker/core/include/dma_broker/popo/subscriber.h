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

#ifndef DMA_BROKER_POPO_SUBSCRIBER_HPP
#define DMA_BROKER_POPO_SUBSCRIBER_HPP

#include "dma_broker/mepoo/chunk_header.h"
#include "dma_broker/popo/subscriber_take_result.h"
#include "dma_broker/runtime/runtime.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace dma_broker {

// Public subscriber facade. External applications should use this instead of
// including internal/popo/ports/* or internal/mepoo/* directly.
class Subscriber {
public:
    explicit Subscriber(const RegistrationResult& registration) noexcept;
    Subscriber(Runtime& runtime, const RegistrationResult& registration) noexcept;
    ~Subscriber() noexcept;

    Subscriber(const Subscriber&) = delete;
    Subscriber& operator=(const Subscriber&) = delete;
    Subscriber(Subscriber&&) noexcept;
    Subscriber& operator=(Subscriber&&) noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    // iceoryx-like non-blocking take: attempts to pop one queued chunk and
    // returns TIMEOUT when no chunk is currently available. TryTake()/Take() and
    // Release() for one Subscriber must be serialized by the caller. Different
    // Subscriber instances can be consumed concurrently.
    SubscriberTakeResult TryTake() noexcept;
    SubscriberTakeResult Take() noexcept;
    bool Read(void* destination, size_t destinationCapacity, const SubscriberTakeResult& take,
              std::string& error) noexcept;
    bool Release(const ChunkRef& ref) noexcept;
    // Accepts only the exact process-local address returned in SubscriberTakeResult.
    // CPU SHM and imported NPU HBM addresses both resolve back to ChunkRef.
    bool Release(const void* payload) noexcept;
    bool HasData() noexcept;

    const uint8_t* Payload(const ChunkRef& ref) const noexcept;
    // Raw DMA slots can contain gaps. Only contiguous payloads are ROS object views.
    bool IsPayloadContiguous(const ChunkRef& ref) const noexcept;
    const ChunkHeader* Header(const ChunkRef& ref) const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_SUBSCRIBER_HPP
