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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_USER_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_USER_HPP

#include "dma_broker/internal/popo/building_blocks/chunk_sender.h"

#include <cstdint>

namespace dma_broker {

struct PublisherPortData;

// Publisher-side port facade. This mirrors the iceoryx split: the port user
// exposes loan/cancel/publish semantics while ChunkSender owns the data path.
class PublisherPortUser {
public:
    PublisherPortUser(ChunkSender& sender, PublisherPortData* port, uint32_t publisherSlot, uint32_t runtimeId,
                      uint32_t publisherId, uint32_t topicId) noexcept;

    PublisherLoanResult LoanChunk(const ChunkSettings& settings) noexcept;
    bool CancelLoan(ChunkHeader& chunk) noexcept;
    bool PublishChunk(ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept;
    bool IsValid() const noexcept;

private:
    ChunkSender& sender_;
    PublisherPortData* port_{nullptr};
    uint32_t publisherSlot_{INVALID_PUBLISHER_SLOT};
    uint32_t runtimeId_{INVALID_RUNTIME_ID};
    uint32_t publisherId_{INVALID_PUBLISHER_ID};
    uint32_t topicId_{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_PUBLISHER_PORT_USER_HPP
