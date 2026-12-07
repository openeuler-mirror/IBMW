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

#ifndef DMA_BROKER_INTERNAL_IPC_REGISTRATION_SERIALIZATION_HPP
#define DMA_BROKER_INTERNAL_IPC_REGISTRATION_SERIALIZATION_HPP

#include "dma_broker/runtime/registration_types.h"

#include <istream>
#include <string>

namespace dma_broker {

std::string SerializeNodeRegistrationRequest(const NodeRegistrationRequest& request);
std::string SerializePublisherRegistrationRequest(const PublisherRegistrationRequest& request);
std::string SerializeSubscriberRegistrationRequest(const SubscriberRegistrationRequest& request);
std::string SerializeClientRegistrationRequest(const ClientRegistrationRequest& request);
std::string SerializeServerRegistrationRequest(const ServerRegistrationRequest& request);

bool DeserializeNodeRegistrationRequest(std::istream& input, NodeRegistrationRequest& request) noexcept;
bool DeserializePublisherRegistrationRequest(std::istream& input, PublisherRegistrationRequest& request) noexcept;
bool DeserializeSubscriberRegistrationRequest(std::istream& input, SubscriberRegistrationRequest& request) noexcept;
bool DeserializeClientRegistrationRequest(std::istream& input, ClientRegistrationRequest& request) noexcept;
bool DeserializeServerRegistrationRequest(std::istream& input, ServerRegistrationRequest& request) noexcept;

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_IPC_REGISTRATION_SERIALIZATION_HPP
