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

#ifndef DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_FANOUT_TARGET_SNAPSHOT_HPP
#define DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_FANOUT_TARGET_SNAPSHOT_HPP

#include "dma_broker/constants.h"

#include <cstdint>

namespace dma_broker {

struct SubscriberPortData;

struct FanoutTargetSnapshot {
    uint32_t count{0U};
    SubscriberPortData* ports[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t slots[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t subscriberIds[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
    uint32_t subscriberGenerations[MAX_SUBSCRIBERS_PER_PUBLISHER]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_PORTS_MATCHING_FANOUT_TARGET_SNAPSHOT_HPP
