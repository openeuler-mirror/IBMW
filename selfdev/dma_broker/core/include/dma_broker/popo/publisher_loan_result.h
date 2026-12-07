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

#ifndef DMA_BROKER_POPO_PUBLISHER_LOAN_RESULT_HPP
#define DMA_BROKER_POPO_PUBLISHER_LOAN_RESULT_HPP

#include "dma_broker/mepoo/chunk_header.h"
#include "dma_broker/mepoo/payload_memory_info.h"

namespace dma_broker {

// Outcome of Publisher::LoanChunk. Kept public because an application needs
// to distinguish permanent config errors from temporary pool exhaustion.
enum class PublisherLoanError { OK = 0, POOL_NOT_FOUND, TOPIC_NOT_FOUND, PAYLOAD_TOO_LARGE, OUT_OF_CHUNKS };

struct PublisherLoanResult {
    PublisherLoanError error{PublisherLoanError::OK};
    ChunkHeader* chunk{nullptr};
    PayloadMemoryInfo payload{};
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_PUBLISHER_LOAN_RESULT_HPP
