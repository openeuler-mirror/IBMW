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

#ifndef DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_SENDER_HPP
#define DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_SENDER_HPP

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/popo/building_blocks/chunk_distributor.h"

#include <cstdint>

namespace dma_broker {

struct PublisherPortData;

// Publisher data-path helper. It mirrors the small, iceoryx-like ChunkSender
// role: loan chunks, publish ChunkRefs to pre-matched subscriber queues, and
// release cancelled loans.
class ChunkSender {
public:
    explicit ChunkSender(MemoryManager& memory) noexcept;

    PublisherLoanResult LoanChunk(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t topicId,
                                  uint32_t runtimeId, uint32_t publisherId, const ChunkSettings& settings) noexcept;
    bool CancelLoan(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t publisherId,
                    ChunkHeader& chunk) noexcept;
    bool PublishChunk(PublisherPortData& publisher, uint32_t publisherSlot, uint32_t publisherId, ChunkHeader& chunk,
                      uint32_t payloadSize, uint64_t sequence) noexcept;
    uint32_t ReclaimPublisherLoansLocked(PublisherPortData& publisher, uint32_t runtimeId) noexcept;
    uint32_t ReclaimOrphanPublisherLoans(uint32_t runtimeId) noexcept;

    static void ClearPublisherLoansLocked(PublisherPortData& publisher) noexcept;

private:
    static ChunkRef PrepareChunkForFanout(ChunkHeader& chunk, ChunkManagement& management, uint32_t payloadSize,
                                          uint64_t sequence, uint64_t publishNs, uint64_t fanoutBeginNs) noexcept;

    MemoryManager& memory_;
    ChunkDistributor distributor_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_BUILDING_BLOCKS_CHUNK_SENDER_HPP
