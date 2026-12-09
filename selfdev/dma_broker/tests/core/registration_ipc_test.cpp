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

#include "dma_broker/internal/ipc/ipc_client.h"
#include "dma_broker/popo/subscriber.h"
#include "dma_broker/roudi/introspection_types.h"
#include "dma_broker/runtime/runtime.h"
#include "registration_test_helpers.h"

#include <gtest/gtest.h>

#include <sys/mman.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

namespace dma_broker {
namespace {

using namespace std::chrono_literals;

std::string UniqueToken()
{
    static std::atomic<uint32_t> counter{0U};
    return std::to_string(::getpid()) + "_" + std::to_string(counter.fetch_add(1U, std::memory_order_relaxed));
}

uint32_t ResponseField(const std::string& response, const std::string& field)
{
    const auto position = response.find(field);
    if (position == std::string::npos) {
        return UINT32_MAX;
    }
    return static_cast<uint32_t>(std::strtoul(response.c_str() + position + field.size(), nullptr, 10));
}

bool HasNonZeroGid(const std::array<uint8_t, ENDPOINT_GID_LENGTH>& gid)
{
    return std::any_of(gid.begin(), gid.end(), [](uint8_t value) { return value != 0U; });
}

template <typename Predicate>
bool WaitUntil(Predicate&& predicate, std::chrono::milliseconds timeout = 3s)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return predicate();
}

template <typename Snapshot, typename Predicate>
bool TakeSnapshot(Subscriber& subscriber, Snapshot& snapshot, Predicate&& predicate)
{
    return WaitUntil([&subscriber, &snapshot, &predicate]() {
        const auto take = subscriber.Take();
        if (take.error != SubscriberTakeError::OK) {
            return false;
        }
        const auto* header = subscriber.Header(take.ref);
        const auto* payload = subscriber.Payload(take.ref);
        bool matches = false;
        if (header && payload && header->payloadSize == sizeof(Snapshot)) {
            std::memcpy(&snapshot, payload, sizeof(Snapshot));
            matches = predicate(snapshot);
        }
        EXPECT_TRUE(subscriber.Release(take.ref));
        return matches;
    });
}

class BrokerRegistrationIpcTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        const auto token = UniqueToken();
        mSocketPath = "/tmp/dma_broker_registration_" + token + ".sock";
        mShmName = "/dma_broker_registration_" + token;
        mConfigPath = "/tmp/dma_broker_registration_" + token + ".toml";
        mLogPath = "/tmp/dma_broker_registration_" + token + ".log";

        const auto introspectionPayloadSize =
            std::max(sizeof(ProcessIntrospectionFieldTopic), sizeof(PortIntrospectionFieldTopic));
        std::ofstream config{mConfigPath};
        ASSERT_TRUE(config) << "cannot create " << mConfigPath;
        config << "[broker]\n"
               << "allow_larger_pool_fallback = false\n"
               << "default_max_held_per_subscriber = 8\n\n"
               << "[[pools]]\n"
               << "name = \"introspection\"\n"
               << "kind = \"general\"\n"
               << "chunk_size = " << introspectionPayloadSize << "\n"
               << "chunk_count = 8\n"
               << "[[pools]]\nname = \"typed_pool\"\nkind = \"specialized\"\n"
               << "chunk_size = 4096\nchunk_count = 4\n"
               << "[[topics]]\nname = \"configured/type\"\npool = \"typed_pool\"\n"
               << "ros_type = \"test_msgs/msg/Record\"\n";
        config.close();

        mBrokerPid = ::fork();
        ASSERT_GE(mBrokerPid, 0) << "fork failed";
        if (mBrokerPid == 0) {
            const int logFd = ::open(mLogPath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
            if (logFd >= 0) {
                (void)::dup2(logFd, STDOUT_FILENO);
                (void)::dup2(logFd, STDERR_FILENO);
                ::close(logFd);
            }
            ::execl(DMA_BROKER_TEST_DAEMON_PATH, DMA_BROKER_TEST_DAEMON_PATH, "--socket", mSocketPath.c_str(), "--shm",
                    mShmName.c_str(), "--config", mConfigPath.c_str(), static_cast<char*>(nullptr));
            _exit(127);
        }

        ASSERT_TRUE(WaitUntil([this]() {
            int status = 0;
            if (::waitpid(mBrokerPid, &status, WNOHANG) == mBrokerPid) {
                mBrokerPid = -1;
                return false;
            }
            std::string error;
            const auto response = IpcClient{mSocketPath}.Request("STATUS", error);
            return error.empty() && response.rfind("OK", 0U) == 0U;
        })) << "broker did not become ready:\n"
            << BrokerLog();
    }

    void TearDown() override
    {
        if (mBrokerPid > 0) {
            std::string error;
            (void)IpcClient{mSocketPath}.Request("SHUTDOWN", error);
            if (!WaitUntil(
                    [this]() {
                        int status = 0;
                        return ::waitpid(mBrokerPid, &status, WNOHANG) == mBrokerPid;
                    },
                    4s)) {
                (void)::kill(mBrokerPid, SIGTERM);
                (void)::waitpid(mBrokerPid, nullptr, 0);
            }
            mBrokerPid = -1;
        }
        (void)::unlink(mSocketPath.c_str());
        (void)::unlink(mConfigPath.c_str());
        (void)::unlink(mLogPath.c_str());
        (void)::shm_unlink(mShmName.c_str());
    }

    std::string Request(const std::string& command)
    {
        std::string error;
        const auto response = IpcClient{mSocketPath}.Request(command, error);
        EXPECT_TRUE(error.empty()) << error;
        return response;
    }

    std::string Status() { return Request("STATUS"); }

    std::string BrokerLog() const
    {
        std::ifstream input{mLogPath};
        std::ostringstream output;
        output << input.rdbuf();
        return output.str();
    }

    pid_t mBrokerPid{-1};
    std::string mSocketPath;
    std::string mShmName;
    std::string mConfigPath;
    std::string mLogPath;
};

TEST_F(BrokerRegistrationIpcTest, DeviceAuthorizationRejectsUnsupportedBackendWithoutDeadlock)
{
    auto runtime = Runtime::InitRuntime("device-authorization", mSocketPath);
    uint32_t kernelPoolId = INVALID_POOL_ID;
    std::string error;
    const auto begin = std::chrono::steady_clock::now();
    EXPECT_FALSE(runtime.AuthorizeDevicePublisher(1U, 4096U, 4096U, kernelPoolId, error));
    EXPECT_FALSE(error.empty());
    error.clear();
    EXPECT_FALSE(runtime.RevokeDevicePublisher(1U, error));
    EXPECT_FALSE(error.empty());
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 3s);
}

TEST_F(BrokerRegistrationIpcTest, ConfiguredTopicTypeQueryAndMatching)
{
    auto runtime = Runtime::InitRuntime("configured-type-test", mSocketPath);
    const auto info = runtime.GetTopicConfig("configured/type");
    ASSERT_FALSE(info.hasError) << info.error;
    EXPECT_EQ(info.rosType, "test_msgs/msg/Record");
    EXPECT_NE(info.poolId, INVALID_POOL_ID);
    EXPECT_EQ(runtime.GetTopicConfig("/configured/type").topicId, info.topicId);
    EXPECT_TRUE(runtime.GetTopicConfig("unconfigured").hasError);
    EXPECT_TRUE(runtime.GetTopicConfig("bad topic").hasError);
    const auto node = runtime.RegisterNode(registration_test::MakeNodeRequest(0U));
    ASSERT_FALSE(node.hasError) << node.error;
    EXPECT_TRUE(runtime
                    .RegisterPublisher(registration_test::MakePublisherRequest(0U, node.nodeId, "test_msgs/msg/Wrong",
                                                                               "/configured/type"))
                    .hasError);
    EXPECT_TRUE(runtime
                    .RegisterSubscriber(registration_test::MakeSubscriberRequest(0U, node.nodeId, "test_msgs/msg/Wrong",
                                                                                 "/configured/type"))
                    .hasError);
    const auto pub = runtime.RegisterPublisher(
        registration_test::MakePublisherRequest(0U, node.nodeId, info.rosType, "/configured/type"));
    ASSERT_FALSE(pub.hasError) << pub.error;
    const auto sub = runtime.RegisterSubscriber(
        registration_test::MakeSubscriberRequest(0U, node.nodeId, info.rosType, "/configured/type"));
    ASSERT_FALSE(sub.hasError) << sub.error;
    EXPECT_EQ(pub.topicId, sub.topicId);
    std::string error;
    EXPECT_TRUE(runtime.UnregisterSubscriber(sub.subscriberId, error));
    EXPECT_TRUE(runtime.UnregisterPublisher(pub.publisherId, error));
    EXPECT_TRUE(runtime.UnregisterNode(node.nodeId, error));
}

TEST_F(BrokerRegistrationIpcTest, TypedEndpointLifecycleReturnsDistinctGids)
{
    auto runtime = Runtime::InitRuntime("typed-lifecycle", mSocketPath);
    const auto node =
        runtime.RegisterNode(registration_test::MakeNodeRequest(0U, "camera_node", "/sensorhub", 7U, 42U));
    ASSERT_FALSE(node.hasError) << node.error;
    ASSERT_NE(node.nodeId, INVALID_NODE_ID);

    const auto publisher = runtime.RegisterPublisher(registration_test::MakePublisherRequest(0U, node.nodeId));
    ASSERT_FALSE(publisher.hasError) << publisher.error;
    const auto subscriber = runtime.RegisterSubscriber(registration_test::MakeSubscriberRequest(0U, node.nodeId));
    ASSERT_FALSE(subscriber.hasError) << subscriber.error;

    EXPECT_EQ(publisher.topicId, subscriber.topicId);
    EXPECT_TRUE(HasNonZeroGid(publisher.endpointGid));
    EXPECT_TRUE(HasNonZeroGid(subscriber.endpointGid));
    EXPECT_NE(publisher.endpointGid, subscriber.endpointGid);

    const auto activeStatus = Status();
    EXPECT_EQ(ResponseField(activeStatus, "publishers="), 3U);
    EXPECT_EQ(ResponseField(activeStatus, "subscribers="), 1U);

    std::string error;
    EXPECT_FALSE(runtime.UnregisterNode(node.nodeId, error));
    EXPECT_NE(error.find("node still owns endpoints"), std::string::npos);

    error.clear();
    EXPECT_TRUE(runtime.UnregisterSubscriber(subscriber.subscriberId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterPublisher(publisher.publisherId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterNode(node.nodeId, error)) << error;

    const auto cleanStatus = Status();
    EXPECT_EQ(ResponseField(cleanStatus, "publishers="), 2U);
    EXPECT_EQ(ResponseField(cleanStatus, "subscribers="), 0U);
}

TEST_F(BrokerRegistrationIpcTest, TypedRpcEndpointLifecycleMatchesAndCleansUp)
{
    auto runtime = Runtime::InitRuntime("typed-rpc-lifecycle", mSocketPath);
    const auto node =
        runtime.RegisterNode(registration_test::MakeNodeRequest(0U, "calculator_node", "/services", 7U, 84U));
    ASSERT_FALSE(node.hasError) << node.error;

    const auto client = runtime.RegisterClient(registration_test::MakeClientRequest(0U, node.nodeId));
    ASSERT_FALSE(client.hasError) << client.error;
    const auto server = runtime.RegisterServer(registration_test::MakeServerRequest(0U, node.nodeId));
    ASSERT_FALSE(server.hasError) << server.error;

    EXPECT_EQ(client.serviceId, server.serviceId);
    EXPECT_NE(client.clientId, INVALID_CLIENT_ID);
    EXPECT_NE(server.serverId, INVALID_SERVER_ID);
    EXPECT_TRUE(HasNonZeroGid(client.endpointGid));
    EXPECT_TRUE(HasNonZeroGid(server.endpointGid));
    EXPECT_NE(client.endpointGid, server.endpointGid);
    EXPECT_EQ(client.endpointGid[5], static_cast<uint8_t>(EndpointKind::CLIENT));
    EXPECT_EQ(server.endpointGid[5], static_cast<uint8_t>(EndpointKind::SERVICE));

    const auto activeStatus = Status();
    EXPECT_EQ(ResponseField(activeStatus, "clients="), 1U);
    EXPECT_EQ(ResponseField(activeStatus, "servers="), 1U);

    std::string error;
    EXPECT_FALSE(runtime.UnregisterNode(node.nodeId, error));
    EXPECT_NE(error.find("node still owns endpoints"), std::string::npos);
    error.clear();
    EXPECT_TRUE(runtime.UnregisterClient(client.clientId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterServer(server.serverId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterNode(node.nodeId, error)) << error;

    const auto cleanStatus = Status();
    EXPECT_EQ(ResponseField(cleanStatus, "clients="), 0U);
    EXPECT_EQ(ResponseField(cleanStatus, "servers="), 0U);
}

TEST_F(BrokerRegistrationIpcTest, RuntimeClampsRpcQueueDepthToBrokerCapacity)
{
    auto runtime = Runtime::InitRuntime("rpc-queue-clamp", mSocketPath);
    const auto node = runtime.RegisterNode(registration_test::MakeNodeRequest(0U, "rpc_queue_node", "/services"));
    ASSERT_FALSE(node.hasError) << node.error;

    auto clientRequest = registration_test::MakeClientRequest(0U, node.nodeId);
    clientRequest.options.responseQueueCapacity = RPC_QUEUE_CAPACITY + 1U;
    const auto client = runtime.RegisterClient(clientRequest);
    ASSERT_FALSE(client.hasError) << client.error;

    auto serverRequest = registration_test::MakeServerRequest(0U, node.nodeId);
    serverRequest.options.requestQueueCapacity = 1000U;
    const auto server = runtime.RegisterServer(serverRequest);
    ASSERT_FALSE(server.hasError) << server.error;

    std::string error;
    EXPECT_TRUE(runtime.UnregisterClient(client.clientId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterServer(server.serverId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterNode(node.nodeId, error)) << error;
}

TEST_F(BrokerRegistrationIpcTest, RejectsForeignNodeAndRollsBackInvalidOptions)
{
    auto owner = Runtime::InitRuntime("node-owner", mSocketPath);
    const auto node = owner.RegisterNode(registration_test::MakeNodeRequest(0U, "owner"));
    ASSERT_FALSE(node.hasError) << node.error;

    auto foreign = Runtime::InitRuntime("foreign-runtime", mSocketPath);
    const auto before = Status();
    const auto foreignPublisher = foreign.RegisterPublisher(registration_test::MakePublisherRequest(0U, node.nodeId));
    EXPECT_TRUE(foreignPublisher.hasError);
    EXPECT_NE(foreignPublisher.error.find("runtime or node not registered"), std::string::npos);
    EXPECT_EQ(ResponseField(Status(), "publishers="), ResponseField(before, "publishers="));

    auto invalidPublisherRequest = registration_test::MakePublisherRequest(0U, node.nodeId);
    invalidPublisherRequest.options.historyCapacity = 1U;
    const auto invalidPublisher = owner.RegisterPublisher(invalidPublisherRequest);
    EXPECT_TRUE(invalidPublisher.hasError);
    EXPECT_NE(invalidPublisher.error.find("record publisher introspection failed"), std::string::npos);
    EXPECT_EQ(ResponseField(Status(), "publishers="), ResponseField(before, "publishers="));

    auto invalidSubscriberRequest = registration_test::MakeSubscriberRequest(0U, node.nodeId);
    invalidSubscriberRequest.options.queueCapacity = 0U;
    const auto invalidSubscriber = owner.RegisterSubscriber(invalidSubscriberRequest);
    EXPECT_TRUE(invalidSubscriber.hasError);
    EXPECT_NE(invalidSubscriber.error.find("record subscriber introspection failed"), std::string::npos);
    EXPECT_EQ(ResponseField(Status(), "subscribers="), ResponseField(before, "subscribers="));

    std::string error;
    EXPECT_TRUE(owner.UnregisterNode(node.nodeId, error)) << error;
}

TEST_F(BrokerRegistrationIpcTest, RejectsTypeConflictWithoutLeakingSubscriberPort)
{
    auto publisherRuntime = Runtime::InitRuntime("publisher-runtime", mSocketPath);
    auto subscriberRuntime = Runtime::InitRuntime("subscriber-runtime", mSocketPath);
    const auto publisherNode =
        publisherRuntime.RegisterNode(registration_test::MakeNodeRequest(0U, "publisher_node", "/", 17U));
    const auto subscriberNode =
        subscriberRuntime.RegisterNode(registration_test::MakeNodeRequest(0U, "subscriber_node", "/", 17U));
    ASSERT_FALSE(publisherNode.hasError) << publisherNode.error;
    ASSERT_FALSE(subscriberNode.hasError) << subscriberNode.error;

    auto publisherRequest = registration_test::MakePublisherRequest(
        0U, publisherNode.nodeId, "dma_broker_msgs/msg/Nv12Frame1280x800", "/same_topic");
    registration_test::SetClassHash(publisherRequest.service, 100U);
    const auto publisher = publisherRuntime.RegisterPublisher(publisherRequest);
    ASSERT_FALSE(publisher.hasError) << publisher.error;

    const auto subscribersBefore = ResponseField(Status(), "subscribers=");
    auto subscriberRequest = registration_test::MakeSubscriberRequest(
        0U, subscriberNode.nodeId, "dma_broker_msgs/msg/DepthFrame1280x720", "/same_topic");
    registration_test::SetClassHash(subscriberRequest.service, 200U);
    const auto subscriber = subscriberRuntime.RegisterSubscriber(subscriberRequest);
    EXPECT_TRUE(subscriber.hasError);
    EXPECT_NE(subscriber.error.find("incompatible subscriber service"), std::string::npos);
    EXPECT_EQ(ResponseField(Status(), "subscribers="), subscribersBefore);

    std::string error;
    EXPECT_TRUE(publisherRuntime.UnregisterPublisher(publisher.publisherId, error)) << error;
    error.clear();
    EXPECT_TRUE(publisherRuntime.UnregisterNode(publisherNode.nodeId, error)) << error;
    error.clear();
    EXPECT_TRUE(subscriberRuntime.UnregisterNode(subscriberNode.nodeId, error)) << error;
}

TEST_F(BrokerRegistrationIpcTest, LateJoinersReceiveCurrentProcessAndPortSnapshots)
{
    auto runtime = Runtime::InitRuntime("snapshot-runtime", mSocketPath);
    const auto node = runtime.RegisterNode(registration_test::MakeNodeRequest(0U, "snapshot_node", "/snapshot", 23U));
    ASSERT_FALSE(node.hasError) << node.error;
    const auto publisher = runtime.RegisterPublisher(
        registration_test::MakePublisherRequest(0U, node.nodeId, "dma_broker_msgs/msg/MotorFrame16", "/master"));
    ASSERT_FALSE(publisher.hasError) << publisher.error;

    const auto processRegistration = runtime.RegisterSubscriber(PROCESS_INTROSPECTION_TOPIC);
    ASSERT_FALSE(processRegistration.hasError) << processRegistration.error;
    auto processSubscriber = std::make_unique<Subscriber>(processRegistration);
    ASSERT_TRUE(processSubscriber->IsValid()) << processSubscriber->Error();
    ProcessIntrospectionFieldTopic processSnapshot{};
    ASSERT_TRUE(TakeSnapshot(*processSubscriber, processSnapshot, [&node](const auto& snapshot) {
        for (uint32_t index = 0U; index < snapshot.nodeCount; ++index) {
            if (snapshot.nodes[index].nodeId == node.nodeId) {
                return FixedString(snapshot.nodes[index].nodeName) == "snapshot_node" &&
                       FixedString(snapshot.nodes[index].nodeNamespace) == "/snapshot";
            }
        }
        return false;
    }));

    const auto portRegistration = runtime.RegisterSubscriber(PORT_INTROSPECTION_TOPIC);
    ASSERT_FALSE(portRegistration.hasError) << portRegistration.error;
    auto portSubscriber = std::make_unique<Subscriber>(portRegistration);
    ASSERT_TRUE(portSubscriber->IsValid()) << portSubscriber->Error();
    PortIntrospectionFieldTopic portSnapshot{};
    ASSERT_TRUE(TakeSnapshot(*portSubscriber, portSnapshot, [&publisher](const auto& snapshot) {
        for (uint32_t index = 0U; index < snapshot.publisherCount; ++index) {
            const auto& endpoint = snapshot.publishers[index];
            if (endpoint.publisherId == publisher.publisherId) {
                return FixedString(endpoint.common.service.service) == "dma_broker_msgs/msg/MotorFrame16" &&
                       FixedString(endpoint.common.service.instance) == "/master" &&
                       std::equal(std::begin(endpoint.common.endpointGid), std::end(endpoint.common.endpointGid),
                                  publisher.endpointGid.begin());
            }
        }
        return false;
    }));

    processSubscriber.reset();
    portSubscriber.reset();
    std::string error;
    EXPECT_TRUE(runtime.UnregisterSubscriber(processRegistration.subscriberId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterSubscriber(portRegistration.subscriberId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterPublisher(publisher.publisherId, error)) << error;
    error.clear();
    EXPECT_TRUE(runtime.UnregisterNode(node.nodeId, error)) << error;
}

} // namespace
} // namespace dma_broker
