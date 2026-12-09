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

#include "dma_broker/runtime/runtime.h"

#include "dma_broker/internal/ipc/ipc_client.h"
#include "dma_broker/internal/ipc/registration_serialization.h"
#include "dma_broker/internal/memory/payload_pool_mapping_manager.h"

#include <cstdlib>
#include <iostream>
#include <mutex>
#include <iomanip>
#include <sstream>
#include <utility>
#include <unistd.h>

namespace dma_broker {
namespace {
uint64_t NormalizedRpcQueueCapacity(uint64_t requestedCapacity) noexcept
{
    if (requestedCapacity == 0U) {
        return 1U;
    }
    return requestedCapacity > RPC_QUEUE_CAPACITY ? RPC_QUEUE_CAPACITY : requestedCapacity;
}

const char* PoolSharingMethodField(const std::string& response) noexcept
{
    if (response.find("sharing_method=") != std::string::npos) {
        return "sharing_method=";
    }
    if (response.find("storage_kind=") != std::string::npos) {
        return "storage_kind=";
    }
    return "backend_kind=";
}

const char* PayloadMemoryDomainField(const std::string& response) noexcept
{
    return response.find("payload_memory_domain=") != std::string::npos ? "payload_memory_domain=" : "memory_domain=";
}
} // namespace

Runtime Runtime::InitRuntime(std::string appName, std::string socketPath) noexcept
{
    if (socketPath == DEFAULT_SOCKET_PATH) {
        const char* envSocketPath = std::getenv("DMA_BROKER_SOCKET_PATH");
        if (envSocketPath && *envSocketPath != '\0') {
            socketPath = envSocketPath;
        }
    }
    return Runtime{std::move(appName), std::move(socketPath)};
}

Runtime::Runtime(std::string appName, std::string socketPath) noexcept
    : appName_(std::move(appName)), socketPath_(std::move(socketPath))
{
    try {
        payloadPoolMappingManager_ = std::make_shared<PayloadPoolMappingManager>();
    } catch (...) {
        payloadPoolMappingManager_.reset();
    }
}

Runtime::~Runtime() noexcept = default;

Runtime::Runtime(Runtime&& other) noexcept
{
    std::lock_guard<std::mutex> lock(other.mutex_);
    appName_ = std::move(other.appName_);
    socketPath_ = std::move(other.socketPath_);
    runtimeId_ = other.runtimeId_;
    runtimeKeepalive_ = std::move(other.runtimeKeepalive_);
    payloadPoolMappingManager_ = std::move(other.payloadPoolMappingManager_);
    other.runtimeId_ = INVALID_RUNTIME_ID;
}

Runtime& Runtime::operator=(Runtime&& other) noexcept
{
    if (this == &other) {
        return *this;
    }
    std::scoped_lock lock(mutex_, other.mutex_);
    appName_ = std::move(other.appName_);
    socketPath_ = std::move(other.socketPath_);
    runtimeId_ = other.runtimeId_;
    runtimeKeepalive_ = std::move(other.runtimeKeepalive_);
    payloadPoolMappingManager_ = std::move(other.payloadPoolMappingManager_);
    other.runtimeId_ = INVALID_RUNTIME_ID;
    return *this;
}

bool Runtime::RegisterRuntime(std::string& error) noexcept
{
    return EnsureRegisteredRuntime(error);
}

RegistrationResult Runtime::RegisterNode(NodeRegistrationRequest request) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    request.runtimeId = runtimeId_;
    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_NODE " + SerializeNodeRegistrationRequest(request), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.nodeId = ParseUintField(response, "node_id=");
    result.id = result.nodeId;
    result.shmName = ParseStringField(response, "shm=");
    if (result.nodeId == 0U || result.nodeId == INVALID_NODE_ID) {
        result.hasError = true;
        result.error = "CREATE_NODE response missing node_id";
    }
    return result;
}

bool Runtime::UnregisterNode(uint32_t nodeId, std::string& error) noexcept
{
    if (nodeId == 0U || nodeId == INVALID_NODE_ID) {
        error = "invalid node id";
        return false;
    }
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        error = runtimeError;
        return false;
    }
    IpcClient ipc{socketPath_};
    const auto response =
        ipc.Request("DESTROY_NODE " + std::to_string(runtimeId_) + " " + std::to_string(nodeId), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }
    return true;
}

RegistrationResult Runtime::GetTopicConfig(const std::string& topic) noexcept
{
    RegistrationResult result;
    if (topic.empty() || topic.size() >= TOPIC_NAME_LENGTH - 1 || topic.find_first_of(" \t\r\n") != std::string::npos) {
        result.hasError = true;
        result.error = "invalid topic";
        return result;
    }
    if (!EnsureRegisteredRuntime(result.error)) {
        result.hasError = true;
        return result;
    }
    IpcClient ipc{socketPath_};
    const auto response = ipc.Request("GET_TOPIC_CONFIG " + std::to_string(runtimeId_) + " " + topic, result.error);
    if (!result.error.empty() || response.rfind("OK ", 0U) != 0U) {
        result.hasError = true;
        if (result.error.empty()) {
            result.error = response;
        }
        return result;
    }
    result.runtimeId = runtimeId_;
    result.topicId = ParseUintField(response, "topic_id=");
    result.rosType = ParseStringField(response, "ros_type=");
    ParsePoolFields(response, result);
    return result;
}

RegistrationResult Runtime::RegisterPublisher(const std::string& topic) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }

    IpcClient ipc{socketPath_};
    std::string error;
    const auto response =
        ipc.Request("CREATE_PUBLISHER " + std::to_string(runtimeId_) + " " + topic + " " + appName_, error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }

    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.publisherId = ParseUintField(response, "publisher_id=");
    result.publisherSlot = ParseUintField(response, "publisher_slot=");
    result.id = ParseUintField(response, "topic_id=");
    result.allocationKind = static_cast<PayloadPoolKind>(ParseUintField(response, "allocation_kind="));
    result.maxPayloadSize = ParseUintField(response, "max_payload_size=");
    result.shmName = ParseStringField(response, "shm=");
    ParsePoolFields(response, result);

    return result;
}

RegistrationResult Runtime::RegisterSubscriber(const std::string& topic) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }

    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_SUBSCRIBER " + std::to_string(runtimeId_) + " " + topic, error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }

    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.id = ParseUintField(response, "subscriber_id=");
    result.subscriberId = result.id;
    result.subscriberSlot = ParseUintField(response, "subscriber_slot=");
    result.topicId = ParseUintField(response, "topic_id=");
    result.shmName = ParseStringField(response, "shm=");
    ParsePoolFields(response, result);
    return result;
}

RegistrationResult Runtime::RegisterPublisher(PublisherRegistrationRequest request) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    request.runtimeId = runtimeId_;
    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_PUBLISHER_V2 " + SerializePublisherRegistrationRequest(request), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.nodeId = request.nodeId;
    result.publisherId = ParseUintField(response, "publisher_id=");
    result.publisherSlot = ParseUintField(response, "publisher_slot=");
    result.topicId = ParseUintField(response, "topic_id=");
    result.id = result.topicId;
    result.allocationKind = static_cast<PayloadPoolKind>(ParseUintField(response, "allocation_kind="));
    result.maxPayloadSize = ParseUintField(response, "max_payload_size=");
    result.shmName = ParseStringField(response, "shm=");
    ParseGidField(response, "gid=", result.endpointGid);
    ParsePoolFields(response, result);
    return result;
}

RegistrationResult Runtime::RegisterSubscriber(SubscriberRegistrationRequest request) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    request.runtimeId = runtimeId_;
    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_SUBSCRIBER_V2 " + SerializeSubscriberRegistrationRequest(request), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.nodeId = request.nodeId;
    result.subscriberId = ParseUintField(response, "subscriber_id=");
    result.id = result.subscriberId;
    result.subscriberSlot = ParseUintField(response, "subscriber_slot=");
    result.topicId = ParseUintField(response, "topic_id=");
    result.shmName = ParseStringField(response, "shm=");
    ParseGidField(response, "gid=", result.endpointGid);
    ParsePoolFields(response, result);
    return result;
}

RegistrationResult Runtime::RegisterClient(ClientRegistrationRequest request) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    request.runtimeId = runtimeId_;
    request.options.responseQueueCapacity = NormalizedRpcQueueCapacity(request.options.responseQueueCapacity);
    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_CLIENT " + SerializeClientRegistrationRequest(request), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.nodeId = request.nodeId;
    result.clientId = ParseUintField(response, "client_id=");
    result.clientSlot = ParseUintField(response, "client_slot=");
    result.serviceId = ParseUintField(response, "service_id=");
    result.id = result.clientId;
    result.shmName = ParseStringField(response, "shm=");
    ParseGidField(response, "gid=", result.endpointGid);
    if (result.clientId == INVALID_CLIENT_ID || result.clientId == 0U || result.clientSlot == INVALID_CLIENT_SLOT ||
        result.serviceId == INVALID_SERVICE_ID) {
        result.hasError = true;
        result.error = "CREATE_CLIENT response missing registration fields";
    }
    return result;
}

RegistrationResult Runtime::RegisterServer(ServerRegistrationRequest request) noexcept
{
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        RegistrationResult result;
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    request.runtimeId = runtimeId_;
    request.options.requestQueueCapacity = NormalizedRpcQueueCapacity(request.options.requestQueueCapacity);
    IpcClient ipc{socketPath_};
    std::string error;
    const auto response = ipc.Request("CREATE_SERVER " + SerializeServerRegistrationRequest(request), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        RegistrationResult result;
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    RegistrationResult result;
    result.runtimeId = runtimeId_;
    result.nodeId = request.nodeId;
    result.serverId = ParseUintField(response, "server_id=");
    result.serverSlot = ParseUintField(response, "server_slot=");
    result.serviceId = ParseUintField(response, "service_id=");
    result.id = result.serverId;
    result.shmName = ParseStringField(response, "shm=");
    ParseGidField(response, "gid=", result.endpointGid);
    if (result.serverId == INVALID_SERVER_ID || result.serverId == 0U || result.serverSlot == INVALID_SERVER_SLOT ||
        result.serviceId == INVALID_SERVICE_ID) {
        result.hasError = true;
        result.error = "CREATE_SERVER response missing registration fields";
    }
    return result;
}

bool Runtime::UnregisterPublisher(uint32_t publisherId, std::string& error) noexcept
{
    if (publisherId == 0U || publisherId == INVALID_PUBLISHER_ID) {
        error = "invalid publisher id";
        return false;
    }

    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        error = runtimeError;
        return false;
    }

    IpcClient ipc{socketPath_};
    const auto response =
        ipc.Request("DESTROY_PUBLISHER " + std::to_string(runtimeId_) + " " + std::to_string(publisherId), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }
    return true;
}

bool Runtime::UnregisterSubscriber(uint32_t subscriberId, std::string& error) noexcept
{
    if (subscriberId == 0U) {
        error = "invalid subscriber id";
        return false;
    }

    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        error = runtimeError;
        return false;
    }

    IpcClient ipc{socketPath_};
    const auto response =
        ipc.Request("DESTROY_SUBSCRIBER " + std::to_string(runtimeId_) + " " + std::to_string(subscriberId), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }
    return true;
}

bool Runtime::UnregisterClient(uint32_t clientId, std::string& error) noexcept
{
    if (clientId == 0U || clientId == INVALID_CLIENT_ID) {
        error = "invalid client id";
        return false;
    }
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        error = runtimeError;
        return false;
    }
    IpcClient ipc{socketPath_};
    const auto response =
        ipc.Request("DESTROY_CLIENT " + std::to_string(runtimeId_) + " " + std::to_string(clientId), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }
    return true;
}

bool Runtime::UnregisterServer(uint32_t serverId, std::string& error) noexcept
{
    if (serverId == 0U || serverId == INVALID_SERVER_ID) {
        error = "invalid server id";
        return false;
    }
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        error = runtimeError;
        return false;
    }
    IpcClient ipc{socketPath_};
    const auto response =
        ipc.Request("DESTROY_SERVER " + std::to_string(runtimeId_) + " " + std::to_string(serverId), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }
    return true;
}

bool Runtime::AuthorizeDevicePublisher(uint32_t publisherId, uint64_t localAddress, uint64_t bytes,
                                       uint32_t& kernelPoolId, std::string& error) noexcept
{
    if (!EnsureRegisteredRuntime(error)) {
        return false;
    }
    const auto response =
        IpcClient(socketPath_)
            .Request("AUTHORIZE_DEVICE_PUBLISHER " + std::to_string(runtimeId_) + " " + std::to_string(publisherId) +
                         " " + std::to_string(localAddress) + " " + std::to_string(bytes),
                     error);
    if (response.rfind("OK ", 0) != 0) {
        error = response.empty() ? error : response;
        return false;
    }
    kernelPoolId = ParseUintField(response, "kernel_pool_id=");
    return true;
}

bool Runtime::RevokeDevicePublisher(uint32_t publisherId, std::string& error) noexcept
{
    if (!EnsureRegisteredRuntime(error)) {
        return false;
    }
    const auto response =
        IpcClient(socketPath_)
            .Request("REVOKE_DEVICE_PUBLISHER " + std::to_string(runtimeId_) + " " + std::to_string(publisherId),
                     error);
    if (response.rfind("OK", 0) != 0) {
        error = response.empty() ? error : response;
        return false;
    }
    return true;
}

PayloadPoolAccess Runtime::DecodePoolAccess(const std::string& response, uint32_t poolId) noexcept
{
    PayloadPoolAccess result{};
    auto& descriptor = result.descriptor;
    descriptor.descriptorVersion = ParseUintField(response, "descriptor_version=");
    descriptor.descriptorId = ParseUintField(response, "descriptor_id=");
    descriptor.poolId = ParseUintField(response, "pool_id=");
    descriptor.payloadMemoryDomain =
        static_cast<PayloadMemoryDomain>(ParseUintField(response, PayloadMemoryDomainField(response)));
    // Accept both historical field names during rolling upgrades.
    const auto sharingMethodField = PoolSharingMethodField(response);
    descriptor.sharingMethod = static_cast<PayloadMemorySharingMethod>(ParseUintField(response, sharingMethodField));
    descriptor.deviceId = ParseUintField(response, "device_id=");
    descriptor.chunkCount = ParseUintField(response, "chunk_count=");
    descriptor.alignment = ParseUintField(response, "alignment=");
    descriptor.payloadStrideBytes = ParseUint64Field(response, "payload_stride_bytes=");
    descriptor.payloadCapacity = ParseUint64Field(response, "payload_capacity=");
    descriptor.poolSizeBytes = ParseUint64Field(response, "pool_size_bytes=");
    auto encodedToken = ParseStringField(response, "access_token_hex=");
    if (encodedToken.empty()) {
        encodedToken = ParseStringField(response, "import_key_hex=");
    }
    if (!DecodeHex(encodedToken, result.accessToken)) {
        result.hasError = true;
        result.error = "GET_PAYLOAD_POOL_ACCESS response has malformed access token";
        return result;
    }
    const bool validSharingMethod = descriptor.payloadMemoryDomain == PayloadMemoryDomain::CPU_SHM
                                        ? descriptor.sharingMethod == PayloadMemorySharingMethod::POSIX_SHM &&
                                              descriptor.deviceId == INVALID_DEVICE_ID
                                        : descriptor.payloadMemoryDomain == PayloadMemoryDomain::NPU_HBM &&
                                              descriptor.sharingMethod != PayloadMemorySharingMethod::NONE &&
                                              descriptor.sharingMethod != PayloadMemorySharingMethod::POSIX_SHM &&
                                              descriptor.deviceId != INVALID_DEVICE_ID;
    if (descriptor.descriptorVersion != PAYLOAD_POOL_DESCRIPTOR_VERSION ||
        descriptor.descriptorId == INVALID_PAYLOAD_POOL_DESCRIPTOR_ID || descriptor.poolId != poolId ||
        !validSharingMethod || descriptor.chunkCount == 0U ||
        descriptor.payloadStrideBytes < descriptor.payloadCapacity || result.accessToken.empty()) {
        result.hasError = true;
        result.error = "GET_PAYLOAD_POOL_ACCESS response has invalid descriptor fields";
    }
    return result;
}

PayloadPoolAccess Runtime::GetPayloadPoolAccess(uint32_t poolId, int32_t processId) noexcept
{
    PayloadPoolAccess result{};
    std::string runtimeError;
    if (!EnsureRegisteredRuntime(runtimeError)) {
        result.hasError = true;
        result.error = runtimeError;
        return result;
    }
    if (poolId == INVALID_POOL_ID) {
        result.hasError = true;
        result.error = "invalid payload pool id";
        return result;
    }

    IpcClient ipc{socketPath_};
    std::string error;
    const auto requestSuffix =
        std::to_string(runtimeId_) + " " + std::to_string(poolId) + " " + std::to_string(processId);
    auto response = ipc.Request("GET_PAYLOAD_POOL_ACCESS " + requestSuffix, error);
    if (error.empty() && response.rfind("ERR unknown command", 0U) == 0U) {
        response = ipc.Request("GET_EXTERNAL_POOL " + requestSuffix, error);
    }
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        result.hasError = true;
        result.error = error.empty() ? response : error;
        return result;
    }
    return DecodePoolAccess(response, poolId);
}

const std::string& Runtime::GetAppName() const noexcept
{
    return appName_;
}

uint32_t Runtime::GetRuntimeId() const noexcept
{
    return runtimeId_;
}

std::shared_ptr<PayloadPoolMappingManager> Runtime::GetPayloadPoolMappingManager() noexcept
{
    return payloadPoolMappingManager_;
}

uint32_t Runtime::ParseUintField(const std::string& response, const std::string& field) noexcept
{
    const auto pos = response.find(field);
    if (pos == std::string::npos) {
        return 0U;
    }
    return static_cast<uint32_t>(std::strtoul(response.c_str() + pos + field.size(), nullptr, 10));
}

uint64_t Runtime::ParseUint64Field(const std::string& response, const std::string& field) noexcept
{
    const auto pos = response.find(field);
    if (pos == std::string::npos) {
        return 0U;
    }
    return static_cast<uint64_t>(std::strtoull(response.c_str() + pos + field.size(), nullptr, 10));
}

std::string Runtime::ParseStringField(const std::string& response, const std::string& field) noexcept
{
    const auto pos = response.find(field);
    if (pos == std::string::npos) {
        return {};
    }

    const auto begin = pos + field.size();
    const auto end = response.find_first_of(" \n\r\t", begin);
    return response.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
}

bool Runtime::DecodeHex(const std::string& encoded, std::string& decoded) noexcept
{
    decoded.clear();
    if (encoded.empty() || encoded.size() % 2U != 0U) {
        return false;
    }
    decoded.reserve(encoded.size() / 2U);
    for (size_t i = 0U; i < encoded.size(); i += 2U) {
        const auto byte = encoded.substr(i, 2U);
        char* end = nullptr;
        const auto value = std::strtoul(byte.c_str(), &end, 16);
        if (!end || *end != '\0' || value > 0xFFU) {
            decoded.clear();
            return false;
        }
        decoded.push_back(static_cast<char>(value));
    }
    return true;
}

void Runtime::ParsePoolFields(const std::string& response, RegistrationResult& result) noexcept
{
    result.poolId = ParseUintField(response, "pool_id=");
    result.payloadMemoryDomain =
        static_cast<PayloadMemoryDomain>(ParseUintField(response, PayloadMemoryDomainField(response)));
    // Accept both historical field names during rolling upgrades.
    const auto sharingMethodField = PoolSharingMethodField(response);
    result.sharingMethod = static_cast<PayloadMemorySharingMethod>(ParseUintField(response, sharingMethodField));
    result.deviceId = ParseUintField(response, "device_id=");
    result.poolDescriptorVersion = ParseUintField(response, "pool_descriptor_version=");
}

void Runtime::ParseGidField(const std::string& response, const std::string& field,
                            std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid) noexcept
{
    gid.fill(0U);
    const auto encoded = ParseStringField(response, field);
    if (encoded.size() != ENDPOINT_GID_LENGTH * 2U) {
        return;
    }
    for (size_t i = 0U; i < gid.size(); ++i) {
        const auto byte = encoded.substr(i * 2U, 2U);
        char* end = nullptr;
        const auto value = std::strtoul(byte.c_str(), &end, 16);
        if (!end || *end != '\0' || value > 0xFFU) {
            gid.fill(0U);
            return;
        }
        gid[i] = static_cast<uint8_t>(value);
    }
}

bool Runtime::EnsureRegisteredRuntime(std::string& error) noexcept
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (runtimeId_ != INVALID_RUNTIME_ID && runtimeId_ != 0U && runtimeKeepalive_ && runtimeKeepalive_->IsOpen()) {
        return true;
    }

    IpcClient ipc{socketPath_};
    const auto response = ipc.Request("REGISTER_RUNTIME " + appName_ + " " + std::to_string(::getpid()), error);
    if (!error.empty() || response.rfind("OK", 0U) != 0U) {
        error = error.empty() ? response : error;
        return false;
    }

    const uint32_t runtimeId = ParseUintField(response, "runtime_id=");
    if (runtimeId == INVALID_RUNTIME_ID || runtimeId == 0U) {
        error = "REGISTER_RUNTIME response missing runtime_id";
        return false;
    }

    auto conn =
        std::make_unique<IpcConnection>(socketPath_, "KEEPALIVE runtime " + std::to_string(runtimeId) + " " + appName_);
    if (!conn->IsOpen()) {
        error = "failed to open runtime keepalive: " + conn->Error();
        return false;
    }

    runtimeId_ = runtimeId;
    runtimeKeepalive_ = std::move(conn);
    return true;
}

} // namespace dma_broker
