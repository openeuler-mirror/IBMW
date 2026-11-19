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

#include "engine/topic_io/runtime_tap_stream.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <unordered_set>

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <endian.h>

#include "gtest/gtest.h"
#include "engine/transport/transport_bus.h"
#include "engine/transport/transport_driver_tools.h"
#include "engine/runtime_graph/runtime_protocol.h"
#include "engine/runtime_graph/runtime_directory.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::runtime::core::topic_io {
namespace {

using namespace std::chrono_literals;

class DirectPublishTap final : public PublishTapCapability {
public:
    uint64_t Register(Callback value) override
    {
        callback = std::move(value);
        return 1;
    }
    bool Unregister(uint64_t) override
    {
        callback = {};
        return true;
    }
    Callback callback;
};

TopicAdvertisement BytesAdvertisement()
{
    TopicAdvertisement advertisement;
    advertisement.runtime_id = "runtime";
    advertisement.publisher_id = "module-7";
    advertisement.topic = {.topic = "/bytes", .msg_type = "test:Bytes", .serialization_type = "cdr"};
    return advertisement;
}

ibmw::extension::MessageView BytesView(
    const std::string& topic, ibmw::transport::Context& context, std::unordered_set<std::string> formats,
    std::function<std::shared_ptr<ibmw::util::BufferArrayView>(std::string_view)> acquire)
{
    return {.topic = topic,
            .msg_type = "test:Bytes",
            .module_name = "module",
            .endpoint_index = 7,
            .context = ibmw::transport::ContextRef(context),
            .available_serialization_types = std::move(formats),
            .acquire_serialized = std::move(acquire)};
}

void ConnectStream(int fd, const std::string& streamSocket)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    ASSERT_LT(streamSocket.size(), sizeof(address.sun_path));
    std::copy_n(streamSocket.c_str(), streamSocket.size() + 1, address.sun_path);
    ASSERT_EQ(::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
}

// Reads one stream frame and returns its payload bytes in payload.
void ReadFramePayload(int fd, std::string& payload)
{
    runtime_graph::RuntimeStreamHeader header{};
    ASSERT_EQ(::recv(fd, &header, sizeof(header), MSG_WAITALL), sizeof(header));
    const size_t metadataSize = ntohl(header.json_size);
    const size_t payloadSize = be64toh(header.payload_size);
    ASSERT_LT(metadataSize + payloadSize, 65536u);
    std::string bytes(metadataSize + payloadSize, '\0');
    ASSERT_EQ(::recv(fd, bytes.data(), bytes.size(), MSG_WAITALL), static_cast<ssize_t>(bytes.size()));
    payload = bytes.substr(metadataSize);
}

TEST(RuntimeTapStreamTest, SharesOwnedFormatsAndRemovesPublisherIndexEntries)
{
    std::string directory = (std::filesystem::temp_directory_path() / "ibmw-tap-formats-XXXXXX").string();
    ASSERT_NE(::mkdtemp(directory.data()), nullptr);
    DirectPublishTap tap;
    RuntimeTapServer server(tap, "runtime", directory);
    server.Start();
    TopicAdvertisement advertisement = BytesAdvertisement();
    std::vector<TapSessionDescriptor> sessions;
    for (int i = 0; i < 3; ++i) {
        sessions.push_back(server.StartSession(advertisement));
    }
    advertisement.topic.serialization_type = "json";
    sessions.push_back(server.StartSession(advertisement));
    const auto stopped = server.StartSession(advertisement);
    ASSERT_TRUE(server.StopSession(stopped.session_id));
    advertisement.publisher_id = "module-8";
    advertisement.topic.serialization_type = "unrelated";
    const auto unrelated = server.StartSession(advertisement);
    std::string cdr = "cdr-owned";
    std::string json = "json-owned";
    std::map<std::string, unsigned> acquired;
    ibmw::transport::Context context;
    auto view = BytesView("/bytes", context, {"cdr", "json"}, [&acquired, &cdr, &json](std::string_view format) {
        ++acquired[std::string(format)];
        auto& bytes = format == "cdr" ? cdr : json;
        return std::make_shared<ibmw::util::BufferArrayView>(bytes.data(), bytes.size());
    });
    tap.callback(view);
    EXPECT_EQ(acquired, (std::map<std::string, unsigned>{{"cdr", 1}, {"json", 1}}));
    cdr.assign(cdr.size(), 'x');
    json.assign(json.size(), 'x');
    // Readers connect after the borrowed storage has changed.
    for (size_t i = 0; i < sessions.size(); ++i) {
        runtime_graph::RuntimeFileDescriptor fd(::socket(AF_UNIX, SOCK_STREAM, 0));
        ASSERT_GE(fd.Get(), 0);
        runtime_graph::ConfigureRuntimeSocket(fd.Get());
        ASSERT_NO_FATAL_FAILURE(ConnectStream(fd.Get(), sessions[i].stream_socket));
        std::string payload;
        ASSERT_NO_FATAL_FAILURE(ReadFramePayload(fd.Get(), payload));
        EXPECT_EQ(payload, i < 3 ? "cdr-owned" : "json-owned");
    }
    for (const auto& session : sessions) {
        EXPECT_TRUE(server.StopSession(session.session_id));
    }
    EXPECT_TRUE(server.StopSession(unrelated.session_id));
    EXPECT_FALSE(tap.callback);
    server.Shutdown();
    std::filesystem::remove_all(directory);
}

// COMM-034: publishes are pre-filtered by topic. The filter must never hide
// a topic that still has a session, including after other sessions stop and
// with more topics than filter bits.
TEST(RuntimeTapStreamTest, TopicFilterKeepsEveryOpenSessionVisible)
{
    std::string directory = (std::filesystem::temp_directory_path() / "ibmw-tap-filter-XXXXXX").string();
    ASSERT_NE(::mkdtemp(directory.data()), nullptr);
    DirectPublishTap tap;
    RuntimeTapServer server(tap, "runtime", directory);
    server.Start();
    TopicAdvertisement advertisement = BytesAdvertisement();
    constexpr int kTopics = 600;
    std::vector<std::string> sessionIds;
    for (int i = 0; i < kTopics; ++i) {
        advertisement.topic.topic = "/t" + std::to_string(i);
        sessionIds.push_back(server.StartSession(advertisement).session_id);
    }

    std::string bytes = "payload";
    unsigned acquired = 0;
    ibmw::transport::Context context;
    const auto publish = [&acquired, &context, &tap, &bytes](const std::string& topic) {
        const unsigned before = acquired;
        auto view = BytesView(topic, context, {"cdr"}, [&acquired, &bytes](std::string_view) {
            ++acquired;
            return std::make_shared<ibmw::util::BufferArrayView>(bytes.data(), bytes.size());
        });
        tap.callback(view);
        return acquired != before;
    };

    for (int i = 0; i < kTopics; ++i) {
        EXPECT_TRUE(publish("/t" + std::to_string(i))) << i;
    }
    // Stop every even topic: the odd ones stay visible.
    for (int i = 0; i < kTopics; i += 2) {
        ASSERT_TRUE(server.StopSession(sessionIds[i]));
    }
    for (int i = 0; i < kTopics; ++i) {
        EXPECT_EQ(publish("/t" + std::to_string(i)), i % 2 == 1) << i;
    }
    for (int i = 1; i < kTopics; i += 2) {
        ASSERT_TRUE(server.StopSession(sessionIds[i]));
    }
    EXPECT_FALSE(tap.callback);

    // A new session after the filter was emptied is visible again.
    advertisement.topic.topic = "/again";
    const auto again = server.StartSession(advertisement);
    EXPECT_TRUE(publish("/again"));
    EXPECT_FALSE(publish("/t1"));
    server.Shutdown();
    std::filesystem::remove_all(directory);
}

class TestPublishTap final : public PublishTapCapability {
public:
    explicit TestPublishTap(ibmw::runtime::core::transport::TransportBus& transportBus) : transport_bus_(transportBus)
    {}

    uint64_t Register(Callback callback) override
    {
        return transport_bus_.RegisterPublishTap(
            [callback = std::move(callback)](ibmw::runtime::core::transport::MessageFrame& frame) {
                ibmw::extension::MessageView view{
                    .topic = frame.info.topic_name,
                    .msg_type = frame.info.msg_type,
                    .module_name = frame.info.module_name,
                    .endpoint_index = frame.info.index,
                    .context = frame.ctx_ref,
                    .has_typed_message = frame.msg_ptr != nullptr,
                    .available_serialization_types =
                        [&frame] {
                            std::unordered_set<std::string> formats;
                            for (const auto& [format, payload] : frame.serialization_cache) {
                                static_cast<void>(payload);
                                formats.emplace(format);
                            }
                            return formats;
                        }(),
                    .acquire_serialized =
                        [&frame](std::string_view format) {
                            return ibmw::runtime::core::transport::TrySerializeMsgWithCache(frame, format);
                        }};
                callback(view);
            });
    }
    bool Unregister(uint64_t handle) override { return transport_bus_.UnregisterPublishTap(handle); }

private:
    ibmw::runtime::core::transport::TransportBus& transport_bus_;
};

// Publishes 8 frames of 4 MiB on tap_stop_test through the bus.
void PublishLargeFrames(ibmw::runtime::core::transport::TransportBus& transportBus, const std::string& payload)
{
    ibmw::runtime::core::transport::TransportInfo info{.msg_type = "dds:TapStopTest",
                                                       .topic_name = "tap_stop_test",
                                                       .pkg_path = "test",
                                                       .module_name = "publisher",
                                                       .index = 0};
    auto payloadView = std::make_shared<ibmw::util::BufferArrayView>(payload.data(), payload.size());
    for (size_t index = 0; index < 8; ++index) {
        ibmw::transport::Context context;
        ibmw::runtime::core::transport::MessageFrame frame{.info = info,
                                                           .ctx_ref = ibmw::transport::ContextRef(context)};
        frame.serialization_cache.emplace("cdr", payloadView);
        transportBus.Send(std::move(frame));
    }
}

// Stops the session from another thread; if it stays blocked for 2 s, the
// client socket is shut down to release it. Returns whether it timed out.
bool StopSessionUnblocked(RuntimeTapServer& server, const TapSessionDescriptor& session, int clientFd, bool& stopped)
{
    std::promise<bool> stopResult;
    auto stopFuture = stopResult.get_future();
    std::thread stopThread([&stopResult, &server, &session] {
        try {
            stopResult.set_value(server.StopSession(session.session_id));
        } catch (...) {
            stopResult.set_exception(std::current_exception());
        }
    });

    const bool timedOut = stopFuture.wait_for(2s) != std::future_status::ready;
    if (timedOut) {
        ::shutdown(clientFd, SHUT_RDWR);
    }
    const auto cleanupStatus = stopFuture.wait_for(2s);
    EXPECT_EQ(cleanupStatus, std::future_status::ready);
    stopThread.join();

    try {
        stopped = stopFuture.get();
    } catch (const std::exception& error) {
        ADD_FAILURE() << "StopSession failed: " << error.what();
    } catch (...) {
        ADD_FAILURE() << "StopSession failed with an unknown exception";
    }
    return timedOut;
}

TEST(RuntimeTapStreamTest, StopUnblocksAConnectedClientThatDoesNotRead)
{
    const auto socketDirectory =
        std::filesystem::temp_directory_path() / ("ibmw-runtime-tap-test-" + std::to_string(::getpid()));
    std::filesystem::remove_all(socketDirectory);

    ibmw::runtime::core::transport::TransportBus transportBus;
    transportBus.Initialize(YAML::Load(R"(
drivers:
  - type: local
publishers:
  - topic: tap_stop_test
    enable_drivers: [local]
)"));
    transportBus.Start();

    TestPublishTap tap(transportBus);
    RuntimeTapServer server(tap, "tap-stop-runtime", socketDirectory);
    server.Start();
    TopicAdvertisement advertisement;
    advertisement.runtime_id = "tap-stop-runtime";
    advertisement.publisher_id = "publisher-0";
    advertisement.topic.topic = "tap_stop_test";
    advertisement.topic.msg_type = "dds:TapStopTest";
    advertisement.topic.serialization_type = "cdr";
    const auto session = server.StartSession(advertisement);

    const int clientFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    ASSERT_GE(clientFd, 0);
    const int receiveBufferSize = 1024;
    ASSERT_EQ(::setsockopt(clientFd, SOL_SOCKET, SO_RCVBUF, &receiveBufferSize, sizeof(receiveBufferSize)), 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    ASSERT_LT(session.stream_socket.size(), sizeof(address.sun_path));
    std::copy_n(session.stream_socket.c_str(), session.stream_socket.size() + 1, address.sun_path);
    ASSERT_EQ(::connect(clientFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);

    const std::string payload(4 * 1024 * 1024, 'x');
    PublishLargeFrames(transportBus, payload);
    std::this_thread::sleep_for(100ms);

    bool stopped = false;
    const bool timedOut = StopSessionUnblocked(server, session, clientFd, stopped);

    ::close(clientFd);
    server.Shutdown();
    transportBus.Shutdown();
    std::filesystem::remove_all(socketDirectory);

    EXPECT_FALSE(timedOut) << "StopSession remained blocked in socket send";
    EXPECT_TRUE(stopped);
}

TEST(RuntimeTapStreamTest, QueueRespectsByteBudget)
{
    // COMM-009: 20 x 4 MiB frames queued before the reader connects must be
    // capped by the 64 MiB byte budget (16 frames), not only by the count limit.
    std::string directory = (std::filesystem::temp_directory_path() / "ibmw-tap-budget-XXXXXX").string();
    ASSERT_NE(::mkdtemp(directory.data()), nullptr);
    DirectPublishTap tap;
    RuntimeTapServer server(tap, "runtime", directory);
    server.Start();
    const auto session = server.StartSession(BytesAdvertisement());
    std::string bytes(4 * 1024 * 1024, 'p');
    for (int i = 0; i < 20; ++i) {
        ibmw::transport::Context context;
        auto view = BytesView("/bytes", context, {"cdr"}, [&bytes](std::string_view) {
            return std::make_shared<ibmw::util::BufferArrayView>(bytes.data(), bytes.size());
        });
        tap.callback(view);
    }

    runtime_graph::RuntimeFileDescriptor fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    ASSERT_GE(fd.Get(), 0);
    ASSERT_NO_FATAL_FAILURE(ConnectStream(fd.Get(), session.stream_socket));
    timeval timeout{.tv_sec = 1, .tv_usec = 0};
    ASSERT_EQ(::setsockopt(fd.Get(), SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)), 0);
    size_t messages = 0;
    bool sawDropReport = false;
    std::string frame;
    while (true) {
        runtime_graph::RuntimeStreamHeader header{};
        if (::recv(fd.Get(), &header, sizeof(header), MSG_WAITALL) != sizeof(header)) {
            break;
        }
        const size_t metadataSize = ntohl(header.json_size);
        const size_t payloadSize = be64toh(header.payload_size);
        frame.resize(metadataSize + payloadSize);
        ASSERT_EQ(::recv(fd.Get(), frame.data(), frame.size(), MSG_WAITALL), static_cast<ssize_t>(frame.size()));
        if (frame.find("\"dropped\"") < metadataSize) {
            sawDropReport = true;
        } else {
            EXPECT_EQ(payloadSize, bytes.size());
            ++messages;
        }
    }
    EXPECT_EQ(messages, 16u);
    EXPECT_TRUE(sawDropReport);
    EXPECT_TRUE(server.StopSession(session.session_id));
    server.Shutdown();
    std::filesystem::remove_all(directory);
}

} // namespace
} // namespace ibmw::runtime::core::topic_io
