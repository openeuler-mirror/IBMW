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

#include "dma_broker/internal/mepoo/memory_manager.h"
#include "dma_broker/internal/roudi/ports/port_registry.h"
#include "dma_broker/popo/client.h"
#include "dma_broker/popo/server.h"
#include "dma_broker/popo/wait_set.h"
#include "test_helpers.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace {
using namespace dma_broker;

BrokerConfig RpcConfig()
{
    BrokerConfig config;
    PoolSpec pool{};
    pool.name = "rpc_general";
    pool.kind = PayloadPoolKind::GENERAL;
    pool.kindSet = true;
    pool.chunkSize = 1024U;
    pool.chunkCount = 16U;
    config.pools.push_back(pool);
    return config;
}

ClientRegistrationRequest ClientRequest(uint32_t runtimeId, uint32_t nodeId)
{
    ClientRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service =
        MakeRpcServiceDescription("example_interfaces/srv/AddTwoInts", "/calculator/add", InterfaceSource::RMW_DMA);
    request.options.responseQueueCapacity = 4U;
    return request;
}

ServerRegistrationRequest ServerRequest(uint32_t runtimeId, uint32_t nodeId)
{
    ServerRegistrationRequest request{};
    request.runtimeId = runtimeId;
    request.nodeId = nodeId;
    request.service =
        MakeRpcServiceDescription("example_interfaces/srv/AddTwoInts", "/calculator/add", InterfaceSource::RMW_DMA);
    request.options.requestQueueCapacity = 4U;
    return request;
}

RegistrationResult RegisterClient(PortRegistry& ports, const std::string& shmName,
                                  const ClientRegistrationRequest& request)
{
    RegistrationResult result{};
    uint8_t gid[ENDPOINT_GID_LENGTH]{};
    EXPECT_TRUE(ports.RegisterClient(request, 9U, result.clientId, result.clientSlot, result.serviceId, gid));
    result.id = result.clientId;
    result.runtimeId = request.runtimeId;
    result.nodeId = request.nodeId;
    result.shmName = shmName;
    std::copy(std::begin(gid), std::end(gid), result.endpointGid.begin());
    return result;
}

RegistrationResult RegisterServer(PortRegistry& ports, const std::string& shmName,
                                  const ServerRegistrationRequest& request)
{
    RegistrationResult result{};
    uint8_t gid[ENDPOINT_GID_LENGTH]{};
    EXPECT_TRUE(ports.RegisterServer(request, 9U, result.serverId, result.serverSlot, result.serviceId, gid));
    result.id = result.serverId;
    result.runtimeId = request.runtimeId;
    result.nodeId = request.nodeId;
    result.shmName = shmName;
    std::copy(std::begin(gid), std::end(gid), result.endpointGid.begin());
    return result;
}

void CheckRequestResponseRoundtrip(Client& client, const RegistrationResult& clientRegistration, Server& server,
                                   const RegistrationResult& serverRegistration, WaitSet& waitSet,
                                   const std::array<uint8_t, 8U>& requestPayload)
{
    ASSERT_EQ(client.SendRequest(requestPayload.data(), requestPayload.size(), 77), RpcSendError::OK);
    WaitNotification notifications[2]{};
    ASSERT_EQ(waitSet.Wait(100U, notifications, 2U), 1U);
    EXPECT_EQ(notifications[0].kind, WaitNotificationKind::SERVER_HAS_REQUEST);
    EXPECT_EQ(notifications[0].index, 2U);
    EXPECT_EQ(notifications[0].serverId, serverRegistration.serverId);

    const auto request = server.TryTakeRequest();
    ASSERT_EQ(request.error, SubscriberTakeError::OK);
    ASSERT_EQ(request.payloadSize, requestPayload.size());
    EXPECT_EQ(std::memcmp(request.payload, requestPayload.data(), requestPayload.size()), 0);
    EXPECT_EQ(request.requestId.sequenceId, 77);
    EXPECT_TRUE(std::equal(request.requestId.clientGid.begin(), request.requestId.clientGid.end(),
                           clientRegistration.endpointGid.begin()));

    const std::array<uint8_t, 4U> responsePayload{{9U, 10U, 11U, 12U}};
    ASSERT_EQ(server.SendResponse(request.requestId, responsePayload.data(), responsePayload.size()), RpcSendError::OK);
    EXPECT_TRUE(server.ReleaseRequest(request.ref));

    ASSERT_EQ(waitSet.Wait(100U, notifications, 2U), 1U);
    EXPECT_EQ(notifications[0].kind, WaitNotificationKind::CLIENT_HAS_RESPONSE);
    EXPECT_EQ(notifications[0].index, 5U);
    EXPECT_EQ(notifications[0].clientId, clientRegistration.clientId);

    const auto response = client.TryTakeResponse();
    ASSERT_EQ(response.error, SubscriberTakeError::OK);
    ASSERT_EQ(response.payloadSize, responsePayload.size());
    EXPECT_EQ(std::memcmp(response.payload, responsePayload.data(), responsePayload.size()), 0);
    EXPECT_EQ(response.requestId.sequenceId, 77);
    EXPECT_TRUE(client.ReleaseResponse(response.ref));
    EXPECT_FALSE(client.HasResponse());
    EXPECT_FALSE(server.HasRequest());
}

TEST(PopoRpcTest, MatchesLateServerAndRoutesRequestResponseThroughWaitSet)
{
    const auto shmName = test::UniqueShmName("dma_broker_rpc_roundtrip");
    MemoryManager memory{shmName, RpcConfig()};
    ASSERT_TRUE(memory.IsValid()) << memory.Error();
    PortRegistry ports{memory};

    constexpr uint32_t runtimeId = 41U;
    const auto clientRegistration = RegisterClient(ports, shmName, ClientRequest(runtimeId, 101U));
    Client client{clientRegistration};
    ASSERT_TRUE(client.IsValid()) << client.Error();
    EXPECT_FALSE(client.IsServerAvailable());

    const std::array<uint8_t, 8U> requestPayload{{1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U}};
    EXPECT_EQ(client.SendRequest(requestPayload.data(), requestPayload.size(), 77), RpcSendError::NOT_CONNECTED);

    const auto serverRegistration = RegisterServer(ports, shmName, ServerRequest(runtimeId, 102U));
    Server server{serverRegistration};
    ASSERT_TRUE(server.IsValid()) << server.Error();
    EXPECT_TRUE(client.IsServerAvailable());

    WaitSet waitSet{shmName, runtimeId};
    ASSERT_TRUE(waitSet.IsValid()) << waitSet.Error();
    ASSERT_TRUE(waitSet.AttachServer(serverRegistration.serverId, 2U));
    ASSERT_TRUE(waitSet.AttachClient(clientRegistration.clientId, 5U));

    ASSERT_NO_FATAL_FAILURE(
        CheckRequestResponseRoundtrip(client, clientRegistration, server, serverRegistration, waitSet, requestPayload));

    waitSet.DetachAll();
    uint32_t freedChunks = 0U;
    EXPECT_TRUE(ports.UnregisterClient(runtimeId, clientRegistration.clientId, freedChunks));
    EXPECT_TRUE(ports.UnregisterServer(runtimeId, serverRegistration.serverId, freedChunks));
    EXPECT_EQ(memory.State()->mepoo.payloadPoolStates[0].usedChunks.load(std::memory_order_relaxed), 0U);
    test::CleanupShm(shmName);
}

} // namespace
