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

#ifndef DMA_BROKER_INTERNAL_POPO_POPO_STATE_HPP
#define DMA_BROKER_INTERNAL_POPO_POPO_STATE_HPP

#include "dma_broker/constants.h"
#include "dma_broker/internal/popo/ports/publisher_port_data.h"
#include "dma_broker/internal/popo/ports/client_port_data.h"
#include "dma_broker/internal/popo/ports/server_port_data.h"
#include "dma_broker/internal/popo/ports/subscriber_port_data.h"
#include "dma_broker/internal/popo/service_data.h"
#include "dma_broker/internal/popo/topic_data.h"
#include "dma_broker/internal/popo/waitset/wait_set_data.h"

#include <cstdint>

namespace dma_broker {

// Shared-memory state owned by the popo layer: configured specialized topics,
// runtime-created general topics, and subscriber-side queues/held lists.
struct PopoState {
    uint32_t nTopics{0U};
    uint32_t nextTopicId{1U};
    uint32_t nextPublisherId{1U};
    uint32_t nextSubscriberId{1U};
    uint32_t nextServiceId{1U};
    uint32_t nextClientId{1U};
    uint32_t nextServerId{1U};
    uint32_t nextWaitsetId{1U};
    uint32_t defaultMaxHeldPerSubscriber{8U};

    TopicData topics[MAX_TOPICS]{};
    PublisherPortData publisherPorts[MAX_PUBLISHERS]{};
    SubscriberPortData subscriberPorts[MAX_SUBSCRIBERS]{};
    ServiceData services[MAX_SERVICES]{};
    ClientPortData clientPorts[MAX_CLIENTS]{};
    ServerPortData serverPorts[MAX_SERVERS]{};
    WaitSetData waitsets[MAX_WAITSETS]{};
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_POPO_POPO_STATE_HPP
