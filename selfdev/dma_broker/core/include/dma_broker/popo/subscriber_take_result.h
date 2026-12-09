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

#ifndef DMA_BROKER_POPO_SUBSCRIBER_TAKE_RESULT_HPP
#define DMA_BROKER_POPO_SUBSCRIBER_TAKE_RESULT_HPP

#include "dma_broker/mepoo/chunk_ref.h"
#include "dma_broker/mepoo/payload_memory_info.h"

namespace dma_broker {

// Outcome of Subscriber::take. TIMEOUT is normal back-pressure; the other
// non-OK values usually need application-level handling or logging.
enum class SubscriberTakeError { OK = 0, NOT_REGISTERED, TIMEOUT, TOO_MANY_CHUNKS_HELD, MALFORMED_DATA };

struct SubscriberTakeResult {
    SubscriberTakeError error{SubscriberTakeError::OK};
    ChunkRef ref{};
    PayloadMemoryInfo payload{};
    uint64_t publishTaiNs{0U};
};

} // namespace dma_broker

#endif // DMA_BROKER_POPO_SUBSCRIBER_TAKE_RESULT_HPP
