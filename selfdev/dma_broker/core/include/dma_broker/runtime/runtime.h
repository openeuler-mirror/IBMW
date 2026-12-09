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

#ifndef DMA_BROKER_RUNTIME_RUNTIME_HPP
#define DMA_BROKER_RUNTIME_RUNTIME_HPP

#include "dma_broker/constants.h"
#include "dma_broker/mepoo/payload_pool_kind.h"
#include "dma_broker/mepoo/payload_pool_descriptor.h"
#include "dma_broker/runtime/registration_types.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

namespace dma_broker {
class IpcConnection;
class PayloadPoolMappingManager;
class Publisher;
class Subscriber;

struct RegistrationResult {
    bool hasError{false};
    uint32_t id{0U};
    uint32_t runtimeId{INVALID_RUNTIME_ID};
    uint32_t nodeId{INVALID_NODE_ID};
    uint32_t publisherId{INVALID_PUBLISHER_ID};
    uint32_t subscriberId{0U};
    uint32_t topicId{0U};
    uint32_t publisherSlot{INVALID_PUBLISHER_SLOT};
    uint32_t subscriberSlot{INVALID_SUBSCRIBER_SLOT};
    uint32_t clientId{INVALID_CLIENT_ID};
    uint32_t clientSlot{INVALID_CLIENT_SLOT};
    uint32_t serverId{INVALID_SERVER_ID};
    uint32_t serverSlot{INVALID_SERVER_SLOT};
    uint32_t serviceId{INVALID_SERVICE_ID};
    PayloadPoolKind allocationKind{PayloadPoolKind::GENERAL};
    uint32_t maxPayloadSize{0U};
    uint32_t poolId{INVALID_POOL_ID};
    PayloadMemoryDomain payloadMemoryDomain{PayloadMemoryDomain::CPU_SHM};
    PayloadMemorySharingMethod sharingMethod{PayloadMemorySharingMethod::POSIX_SHM};
    uint32_t deviceId{INVALID_DEVICE_ID};
    uint32_t poolDescriptorVersion{0U};
    std::array<uint8_t, ENDPOINT_GID_LENGTH> endpointGid{};
    std::string shmName;
    std::string rosType;
    std::string error;
};

class Runtime {
public:
    static Runtime InitRuntime(std::string appName, std::string socketPath = DEFAULT_SOCKET_PATH) noexcept;

    // Destructor closes the keepalive socket if one was opened, which the
    // broker runtime monitor observes as POLLHUP and uses to reclaim any chunks
    // the dying process still held. Declared (not defaulted) in the header
    // because IpcConnection is forward-declared above; the body lives in
    // the cpp, where the full type is visible.
    ~Runtime() noexcept;

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;
    Runtime(Runtime&&) noexcept;
    Runtime& operator=(Runtime&&) noexcept;

    bool RegisterRuntime(std::string& error) noexcept;
    RegistrationResult RegisterNode(NodeRegistrationRequest request) noexcept;
    bool UnregisterNode(uint32_t nodeId, std::string& error) noexcept;

    // Registers and (on success) opens the keepalive connection. Non-const
    // because it mutates the Runtime's internal connection state.
    RegistrationResult RegisterPublisher(const std::string& topic) noexcept;
    RegistrationResult RegisterSubscriber(const std::string& topic) noexcept;
    RegistrationResult RegisterPublisher(PublisherRegistrationRequest request) noexcept;
    RegistrationResult RegisterSubscriber(SubscriberRegistrationRequest request) noexcept;
    RegistrationResult GetTopicConfig(const std::string& topic) noexcept;
    RegistrationResult RegisterClient(ClientRegistrationRequest request) noexcept;
    RegistrationResult RegisterServer(ServerRegistrationRequest request) noexcept;
    bool UnregisterPublisher(uint32_t publisherId, std::string& error) noexcept;
    bool UnregisterSubscriber(uint32_t subscriberId, std::string& error) noexcept;
    bool UnregisterClient(uint32_t clientId, std::string& error) noexcept;
    bool UnregisterServer(uint32_t serverId, std::string& error) noexcept;
    PayloadPoolAccess GetPayloadPoolAccess(uint32_t poolId, int32_t processId = 0) noexcept;
    bool AuthorizeDevicePublisher(uint32_t publisherId, uint64_t localAddress, uint64_t bytes, uint32_t& kernelPoolId,
                                  std::string& error) noexcept;
    bool RevokeDevicePublisher(uint32_t publisherId, std::string& error) noexcept;

    const std::string& GetAppName() const noexcept;
    uint32_t GetRuntimeId() const noexcept;

private:
    friend class Publisher;
    friend class Subscriber;

    Runtime(std::string appName, std::string socketPath) noexcept;

    std::shared_ptr<PayloadPoolMappingManager> GetPayloadPoolMappingManager() noexcept;

    static uint32_t ParseUintField(const std::string& response, const std::string& field) noexcept;
    static uint64_t ParseUint64Field(const std::string& response, const std::string& field) noexcept;
    static std::string ParseStringField(const std::string& response, const std::string& field) noexcept;
    static bool DecodeHex(const std::string& encoded, std::string& decoded) noexcept;
    static void ParsePoolFields(const std::string& response, RegistrationResult& result) noexcept;
    static PayloadPoolAccess DecodePoolAccess(const std::string& response, uint32_t poolId) noexcept;
    static void ParseGidField(const std::string& response, const std::string& field,
                              std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid) noexcept;
    bool EnsureRegisteredRuntime(std::string& error) noexcept;

    std::string appName_;
    std::string socketPath_;
    uint32_t runtimeId_{INVALID_RUNTIME_ID};
    std::unique_ptr<IpcConnection> runtimeKeepalive_;
    std::shared_ptr<PayloadPoolMappingManager> payloadPoolMappingManager_;
    std::mutex mutex_;
};

} // namespace dma_broker

#endif // DMA_BROKER_RUNTIME_RUNTIME_HPP
