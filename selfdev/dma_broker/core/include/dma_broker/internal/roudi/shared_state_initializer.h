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

#ifndef DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_INITIALIZER_HPP
#define DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_INITIALIZER_HPP

#include "dma_broker/internal/roudi/shared_state.h"
#include "dma_broker/roudi/roudi_config.h"

namespace dma_broker {

// RouDi-side initialization for cross-process state that is not owned by
// the mepoo allocator itself. MemoryManager still creates the single shm
// segment today, but topic/subscriber setup lives here so the mepoo code can
// continue shrinking toward chunk-only responsibilities.
void InitializeSharedStateSyncPrimitives(SharedState& state) noexcept;
void InitializePopoStateFromConfig(SharedState& state, const BrokerConfig& cfg) noexcept;

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_ROUDI_SHARED_STATE_INITIALIZER_HPP
