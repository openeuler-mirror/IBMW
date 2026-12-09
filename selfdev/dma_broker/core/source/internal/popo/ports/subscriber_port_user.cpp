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

#include "dma_broker/internal/popo/ports/subscriber_port_user.h"

namespace dma_broker {

SubscriberPortUser::SubscriberPortUser(ChunkReceiver& receiver, SubscriberPortData* port,
                                       uint32_t subscriberId) noexcept
    : receiver_(receiver), port_(port), subscriberId_(subscriberId)
{}

SubscriberTakeResult SubscriberPortUser::TryGet() noexcept
{
    return port_ ? receiver_.TryGet(*port_, subscriberId_)
                 : SubscriberTakeResult{SubscriberTakeError::NOT_REGISTERED, {}};
}

bool SubscriberPortUser::Release(const ChunkRef& ref) noexcept
{
    return port_ && receiver_.Release(*port_, subscriberId_, ref);
}

bool SubscriberPortUser::Release(const void* payload) noexcept
{
    return port_ && receiver_.Release(*port_, subscriberId_, payload);
}

bool SubscriberPortUser::HasData() noexcept
{
    return port_ && receiver_.HasData(*port_, subscriberId_);
}

bool SubscriberPortUser::IsValid() const noexcept
{
    return port_ != nullptr && subscriberId_ != 0U;
}

} // namespace dma_broker
