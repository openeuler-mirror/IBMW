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

#include "dma_broker/internal/popo/ports/publisher_port_user.h"

namespace dma_broker {

PublisherPortUser::PublisherPortUser(ChunkSender& sender, PublisherPortData* port, uint32_t publisherSlot,
                                     uint32_t runtimeId, uint32_t publisherId, uint32_t topicId) noexcept
    : sender_(sender),
      port_(port),
      publisherSlot_(publisherSlot),
      runtimeId_(runtimeId),
      publisherId_(publisherId),
      topicId_(topicId)
{}

PublisherLoanResult PublisherPortUser::LoanChunk(const ChunkSettings& settings) noexcept
{
    return port_ ? sender_.LoanChunk(*port_, publisherSlot_, topicId_, runtimeId_, publisherId_, settings)
                 : PublisherLoanResult{PublisherLoanError::POOL_NOT_FOUND, nullptr};
}

bool PublisherPortUser::CancelLoan(ChunkHeader& chunk) noexcept
{
    return port_ && sender_.CancelLoan(*port_, publisherSlot_, publisherId_, chunk);
}

bool PublisherPortUser::PublishChunk(ChunkHeader& chunk, uint32_t payloadSize, uint64_t sequence) noexcept
{
    return port_ && sender_.PublishChunk(*port_, publisherSlot_, publisherId_, chunk, payloadSize, sequence);
}

bool PublisherPortUser::IsValid() const noexcept
{
    return port_ != nullptr && publisherSlot_ != INVALID_PUBLISHER_SLOT && publisherSlot_ < MAX_PUBLISHERS &&
           runtimeId_ != INVALID_RUNTIME_ID && publisherId_ != INVALID_PUBLISHER_ID && publisherId_ != 0U &&
           topicId_ != 0U;
}

} // namespace dma_broker
