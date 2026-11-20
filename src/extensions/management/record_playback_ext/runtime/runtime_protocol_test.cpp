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

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "base/exception.h"
#include "cpp/context/context.h"
#include "engine/transport/message_frame.h"
#include "engine/transport/transport_bus.h"
#include "engine/transport/transport_driver_tools.h"
#include "engine/runtime_graph/runtime_graph_agent.h"
#include "engine/runtime_graph/runtime_graph_client.h"
#include "record_playback_ext/runtime/runtime_playback_stream.h"
#include "record_playback_ext/runtime/runtime_protocol.h"
#include "engine/runtime_graph/runtime_registry.h"
#include "engine/topic_io/runtime_tap_stream.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::record_playback_extension {

using namespace ibmw::runtime::core::runtime_graph;
using ibmw::runtime::core::topic_io::PublishTapCapability;
using ibmw::runtime::core::topic_io::RuntimeTapServer;
using ibmw::runtime::core::topic_io::UnixRuntimeTapClient;
namespace {

class RuntimeTemporaryDirectory {
public:
    RuntimeTemporaryDirectory()
    {
        static std::atomic<uint64_t> sequence{0};
        path_ = std::filesystem::temp_directory_path() /
                ("ibmw-runtime-protocol-" + std::to_string(::getpid()) + "-" + std::to_string(sequence.fetch_add(1)));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
        std::filesystem::permissions(path_, std::filesystem::perms::owner_all);
        std::filesystem::create_directory(RegistryDirectory());
        std::filesystem::permissions(RegistryDirectory(), std::filesystem::perms::owner_all);
    }

    ~RuntimeTemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& Path() const noexcept { return path_; }
    std::filesystem::path RegistryDirectory() const { return ibmw::extension::RuntimeRegistryDirectory(path_); }

private:
    std::filesystem::path path_;
};

std::unordered_set<std::string> SerializationFormats(const ibmw::runtime::core::transport::MessageFrame& frame)
{
    std::unordered_set<std::string> formats;
    for (const auto& [format, payload] : frame.serialization_cache) {
        static_cast<void>(payload);
        formats.emplace(format);
    }
    return formats;
}

ibmw::extension::MessageView MakeTapView(ibmw::runtime::core::transport::MessageFrame& frame)
{
    return ibmw::extension::MessageView{.topic = frame.info.topic_name,
                                        .msg_type = frame.info.msg_type,
                                        .module_name = frame.info.module_name,
                                        .endpoint_index = frame.info.index,
                                        .context = frame.ctx_ref,
                                        .has_typed_message = frame.msg_ptr != nullptr,
                                        .available_serialization_types = SerializationFormats(frame),
                                        .acquire_serialized = [&frame](std::string_view format) {
                                            return ibmw::runtime::core::transport::TrySerializeMsgWithCache(frame,
                                                                                                            format);
                                        }};
}

class TestPublishTapCapability final : public PublishTapCapability {
public:
    explicit TestPublishTapCapability(ibmw::runtime::core::transport::TransportBus& transportBus)
        : transport_bus_(transportBus)
    {}

    uint64_t Register(Callback callback) override
    {
        return transport_bus_.RegisterPublishTap(
            [callback = std::move(callback)](ibmw::runtime::core::transport::MessageFrame& frame) {
                ibmw::extension::MessageView view = MakeTapView(frame);
                callback(view);
            });
    }

    bool Unregister(uint64_t handle) override { return transport_bus_.UnregisterPublishTap(handle); }

private:
    ibmw::runtime::core::transport::TransportBus& transport_bus_;
};

int ConnectUnixSocket(const std::filesystem::path& path)
{
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.string().size() >= sizeof(address.sun_path)) {
        ::close(fd);
        return -1;
    }
    std::copy_n(path.c_str(), path.string().size() + 1, address.sun_path);
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool SendExactly(int fd, const void* data, size_t size)
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t sent = ::send(fd, bytes + offset, size - offset, MSG_NOSIGNAL);
        if (sent <= 0) {
            return false;
        }
        offset += static_cast<size_t>(sent);
    }
    return true;
}

bool ReceiveExactly(int fd, void* data, size_t size)
{
    auto* bytes = static_cast<uint8_t*>(data);
    size_t offset = 0;
    while (offset < size) {
        const ssize_t received = ::recv(fd, bytes + offset, size - offset, 0);
        if (received <= 0) {
            return false;
        }
        offset += static_cast<size_t>(received);
    }
    return true;
}

uint64_t NetworkToHost64(uint64_t value)
{
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    constexpr unsigned halfBits = 32;
    return (static_cast<uint64_t>(ntohl(static_cast<uint32_t>(value))) << halfBits) |
           ntohl(static_cast<uint32_t>(value >> halfBits));
#else
    return value;
#endif
}

TopicAdvertisement TestAdvertisement(std::string runtimeId)
{
    const std::string schemaData = "struct RuntimeMessage { octet value; };";
    return TopicAdvertisement{.runtime_id = std::move(runtimeId),
                              .publisher_id = "publisher-0",
                              .topic = {.topic = "runtime_protocol_test",
                                        .msg_type = "dds:RuntimeMessage",
                                        .serialization_type = "cdr",
                                        .schema = {.type_name = "dds:RuntimeMessage",
                                                   .serialization_type = "cdr",
                                                   .schema_name = "RuntimeMessage",
                                                   .schema_encoding = "omgidl",
                                                   .schema_data = schemaData,
                                                   .schema_hash = ibmw::util::ComputeSchemaHash(schemaData)}}};
}

mode_t Permissions(const std::filesystem::path& path)
{
    struct stat value {};
    EXPECT_EQ(::lstat(path.c_str(), &value), 0);
    constexpr mode_t permissionBits = 0777;
    return value.st_mode & permissionBits;
}

TEST(RuntimeProtocolTest, RegistrationRequiresV2AndOwnerOnlyPermissions)
{
    RuntimeTemporaryDirectory temporary;
    const auto registrationPath = temporary.RegistryDirectory() / "runtime.json";
    const auto startTime = ReadProcessStartTimeTicks(::getpid());
    ASSERT_TRUE(startTime.has_value());
    RuntimeRegistration registration{.runtime_id = "runtime",
                                     .pid = ::getpid(),
                                     .process_start_time_ticks = *startTime,
                                     .control_socket = (temporary.RegistryDirectory() / "runtime.sock").string()};
    WriteRuntimeRegistration(registration, registrationPath);

    EXPECT_EQ(Permissions(temporary.Path()), 0700);
    EXPECT_EQ(Permissions(registrationPath), 0600);
    std::ifstream input(registrationPath);
    const auto json = nlohmann::json::parse(input);
    EXPECT_EQ(json.at("protocol_version"), kRuntimeProtocolVersion);
    EXPECT_EQ(RuntimeRegistrationFromJson(json).protocol_version, kRuntimeProtocolVersion);

    auto missing = json;
    missing.erase("protocol_version");
    EXPECT_THROW(RuntimeRegistrationFromJson(missing), ibmw::common::util::IbmwException);
    auto future = json;
    future["protocol_version"] = kRuntimeProtocolVersion + 1;
    EXPECT_THROW(RuntimeRegistrationFromJson(future), ibmw::common::util::IbmwException);
}

TEST(RuntimeProtocolTest, DiscoveryRemovesAStaleSameUidRegistration)
{
    RuntimeTemporaryDirectory temporary;
    std::filesystem::permissions(temporary.Path(), std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    const auto socketPath = temporary.RegistryDirectory() / "stale.sock";
    const int socketFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_GE(socketFd, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    ASSERT_LT(socketPath.string().size(), sizeof(address.sun_path));
    std::copy_n(socketPath.c_str(), socketPath.string().size() + 1, address.sun_path);
    ASSERT_EQ(::bind(socketFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
    std::filesystem::permissions(socketPath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);

    const auto startTime = ReadProcessStartTimeTicks(::getpid());
    ASSERT_TRUE(startTime.has_value());
    const auto registrationPath = temporary.RegistryDirectory() / "stale.json";
    WriteRuntimeRegistration(RuntimeRegistration{.runtime_id = "stale",
                                                 .pid = ::getpid(),
                                                 .process_start_time_ticks = *startTime + 1,
                                                 .control_socket = socketPath.string()},
                             registrationPath);

    EXPECT_TRUE(RuntimeRegistry(temporary.Path()).DiscoverLocalRuntimes().empty());
    EXPECT_FALSE(std::filesystem::exists(registrationPath));
    EXPECT_FALSE(std::filesystem::exists(socketPath));
    ::close(socketFd);
}

TEST(RuntimeProtocolTest, DiscoveryRejectsAControlSocketOutsideRegistry)
{
    RuntimeTemporaryDirectory registry;
    RuntimeTemporaryDirectory outside;
    std::filesystem::permissions(registry.Path(), std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    const auto outsideSocket = outside.Path() / "runtime.sock";
    const int socketFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_GE(socketFd, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    ASSERT_LT(outsideSocket.string().size(), sizeof(address.sun_path));
    std::copy_n(outsideSocket.c_str(), outsideSocket.string().size() + 1, address.sun_path);
    ASSERT_EQ(::bind(socketFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
    std::filesystem::permissions(outsideSocket,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);

    const auto startTime = ReadProcessStartTimeTicks(::getpid());
    ASSERT_TRUE(startTime.has_value());
    const auto registrationPath = registry.RegistryDirectory() / "runtime.json";
    const auto registration = RuntimeRegistration{.runtime_id = "runtime",
                                                  .pid = ::getpid(),
                                                  .process_start_time_ticks = *startTime,
                                                  .control_socket = outsideSocket.string()};
    std::ofstream(registrationPath) << RuntimeRegistrationToJson(registration).dump() << '\n';
    std::filesystem::permissions(registrationPath,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);

    EXPECT_TRUE(RuntimeRegistry(registry.Path()).DiscoverLocalRuntimes().empty());
    EXPECT_TRUE(std::filesystem::exists(registrationPath));
    EXPECT_TRUE(std::filesystem::exists(outsideSocket));
    ::close(socketFd);
}

TEST(RuntimeProtocolTest, AgentRejectsUnsafeRuntimeId)
{
    RuntimeTemporaryDirectory temporary;
    RuntimeGraphAgent agent(RuntimeGraphAgent::Options{.registration = RuntimeRegistration{.runtime_id = "../escape"},
                                                       .registry_path = temporary.Path()});
    EXPECT_THROW(agent.Initialize(), ibmw::common::util::IbmwException);
    EXPECT_FALSE(std::filesystem::exists(temporary.Path().parent_path() / "escape.json"));
}

TEST(RuntimeProtocolTest, DiscoveryPreservesOversizedRegistration)
{
    RuntimeTemporaryDirectory temporary;
    std::filesystem::permissions(temporary.Path(), std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    const auto registrationPath = temporary.RegistryDirectory() / "oversized.json";
    {
        std::ofstream output(registrationPath, std::ios::binary);
        ASSERT_TRUE(output.is_open());
        output.seekp(static_cast<std::streamoff>(kRuntimeMaxControlMessage));
        output.put('\0');
    }
    std::filesystem::permissions(registrationPath,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);

    EXPECT_TRUE(RuntimeRegistry(temporary.Path()).DiscoverLocalRuntimes().empty());
    EXPECT_TRUE(std::filesystem::exists(registrationPath));
}

TEST(RuntimeProtocolTest, DiscoveryPreservesCorruptRegistrationAndOwnedSocket)
{
    RuntimeTemporaryDirectory temporary;
    std::filesystem::permissions(temporary.Path(), std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::replace);
    const auto registrationPath = temporary.RegistryDirectory() / "corrupt.json";
    std::ofstream(registrationPath) << "{not-json\n";
    const auto socketPath = temporary.RegistryDirectory() / "corrupt.sock";
    const int socketFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    ASSERT_GE(socketFd, 0);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    ASSERT_LT(socketPath.string().size(), sizeof(address.sun_path));
    std::copy_n(socketPath.c_str(), socketPath.string().size() + 1, address.sun_path);
    ASSERT_EQ(::bind(socketFd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)), 0);
    std::filesystem::permissions(registrationPath,
                                 std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);
    std::filesystem::permissions(socketPath, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);

    EXPECT_TRUE(RuntimeRegistry(temporary.Path()).DiscoverLocalRuntimes().empty());
    EXPECT_TRUE(std::filesystem::exists(registrationPath));
    EXPECT_TRUE(std::filesystem::exists(socketPath));
    ::close(socketFd);
}

TEST(RuntimeProtocolTest, ExplicitRegistryRootIsIsolatedAndUnknownVersionsArePreserved)
{
    RuntimeTemporaryDirectory temporary;
    const auto legacy = temporary.Path() / "legacy.json";
    std::ofstream(legacy) << "{old-data}";
    RuntimeGraphAgent agent({.registration = {.runtime_id = "current"}, .registry_path = temporary.Path()});
    ASSERT_NO_THROW(agent.Initialize());
    const auto registrationPath = temporary.RegistryDirectory() / "current.json";
    const auto socketPath = temporary.RegistryDirectory() / "current.sock";
    EXPECT_EQ(agent.Registration().control_socket, socketPath.string());
    ASSERT_EQ(RuntimeRegistry(temporary.Path()).DiscoverLocalRuntimes().size(), 1u);
    EXPECT_FALSE(std::filesystem::exists(temporary.Path() / "current.json"));
    auto json = RuntimeRegistrationToJson(agent.Registration());
    for (const auto version : {1u, kRuntimeProtocolVersion + 1}) {
        json["protocol_version"] = version;
        std::ofstream(registrationPath) << json.dump();
        EXPECT_TRUE(RuntimeRegistry(temporary.Path()).DiscoverLocalRuntimes().empty());
        EXPECT_TRUE(std::filesystem::exists(registrationPath));
        EXPECT_TRUE(std::filesystem::exists(socketPath));
    }
    EXPECT_TRUE(std::filesystem::exists(legacy));
    agent.Shutdown();
}

TEST(RuntimeProtocolTest, ControlRpcRejectsAnUnknownVersion)
{
    RuntimeTemporaryDirectory temporary;
    RuntimeGraphAgent agent(RuntimeGraphAgent::Options{.registration = RuntimeRegistration{.runtime_id = "agent"},
                                                       .registry_path = temporary.Path()});
    ASSERT_NO_THROW(agent.Initialize());
    agent.Start();
    EXPECT_EQ(Permissions(temporary.Path()), 0700);
    EXPECT_EQ(Permissions(agent.Registration().control_socket), 0600);
    EXPECT_TRUE(RuntimeGraphAgentClient(agent.Registration().control_socket).ListTopics().empty());

    const int fd = ConnectUnixSocket(agent.Registration().control_socket);
    ASSERT_GE(fd, 0);
    const std::string request =
        nlohmann::json{{"protocol_version", kRuntimeProtocolVersion + 1}, {"id", 7}, {"method", "ListTopics"}}.dump() +
        "\n";
    ASSERT_TRUE(SendExactly(fd, request.data(), request.size()));
    std::string responseData;
    char byte = 0;
    while (::recv(fd, &byte, 1, 0) == 1 && byte != '\n') {
        responseData.push_back(byte);
    }
    ::close(fd);
    const auto response = nlohmann::json::parse(responseData);
    EXPECT_EQ(response.at("protocol_version"), kRuntimeProtocolVersion);
    EXPECT_FALSE(response.at("ok").get<bool>());
    EXPECT_NE(response.at("error").get<std::string>().find("protocol version"), std::string::npos);
    agent.Shutdown();
}

// Reads one tap frame from `fd` and checks its header and payload.
void ExpectTapMessage(int fd, const std::string& payload)
{
    RuntimeStreamHeader header{};
    ASSERT_TRUE(ReceiveExactly(fd, &header, sizeof(header)));
    EXPECT_EQ(ntohl(header.magic), kRuntimeTapMagic);
    EXPECT_EQ(ntohl(header.protocol_version), kRuntimeProtocolVersion);
    EXPECT_EQ(header.reserved, 0U);
    const uint32_t jsonSize = ntohl(header.json_size);
    const uint64_t payloadSize = NetworkToHost64(header.payload_size);
    ASSERT_LE(jsonSize, kRuntimeMaxStreamHeader);
    ASSERT_EQ(payloadSize, payload.size());
    std::string metadata(jsonSize, '\0');
    std::string receivedPayload(payloadSize, '\0');
    ASSERT_TRUE(ReceiveExactly(fd, metadata.data(), metadata.size()));
    ASSERT_TRUE(ReceiveExactly(fd, receivedPayload.data(), receivedPayload.size()));
    EXPECT_EQ(receivedPayload, payload);
    EXPECT_EQ(nlohmann::json::parse(metadata).at("kind"), "message");
}

TEST(RuntimeProtocolTest, TapFramesCarryV1AndOwnerOnlySocket)
{
    RuntimeTemporaryDirectory temporary;
    ibmw::runtime::core::transport::TransportBus transportBus;
    transportBus.Initialize(YAML::Load(R"(
drivers:
  - type: local
publishers:
  - topic: runtime_protocol_test
    enable_drivers: [local]
)"));
    transportBus.Start();
    TestPublishTapCapability publishTap(transportBus);
    RuntimeTapServer server(publishTap, "tap-runtime", temporary.Path());
    server.Start();
    const auto session = server.StartSession(TestAdvertisement("tap-runtime"));
    EXPECT_EQ(Permissions(session.stream_socket), 0600);
    const int fd = ConnectUnixSocket(session.stream_socket);
    ASSERT_GE(fd, 0);

    const std::string payload = "tap-payload";
    auto payloadView = std::make_shared<ibmw::util::BufferArrayView>(payload.data(), payload.size());
    ibmw::transport::Context context;
    ibmw::runtime::core::transport::MessageFrame frame{.info = {.msg_type = "dds:RuntimeMessage",
                                                                .topic_name = "runtime_protocol_test",
                                                                .pkg_path = "test",
                                                                .module_name = "publisher",
                                                                .index = 0},
                                                       .ctx_ref = ibmw::transport::ContextRef(context)};
    frame.serialization_cache.emplace("cdr", payloadView);
    transportBus.Send(std::move(frame));

    ASSERT_NO_FATAL_FAILURE(ExpectTapMessage(fd, payload));

    auto stop = std::async(std::launch::async, [&server, &session] { return server.StopSession(session.session_id); });
    ::shutdown(fd, SHUT_RDWR);
    ::close(fd);
    ASSERT_EQ(stop.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(stop.get());
    server.Shutdown();
    transportBus.Shutdown();
}

TEST(RuntimeProtocolTest, PlaybackRejectsAnUnknownStreamVersion)
{
    RuntimeTemporaryDirectory temporary;
    RuntimePlaybackServer server("play-runtime", temporary.Path(),
                                 [](const auto&, auto&&) { ADD_FAILURE() << "message was accepted"; });
    server.Start();
    const auto session = server.StartSession(TestAdvertisement("play-runtime"));
    EXPECT_EQ(Permissions(session.stream_socket), 0600);
    const int fd = ConnectUnixSocket(session.stream_socket);
    ASSERT_GE(fd, 0);
    RuntimeStreamHeader frame{.magic = htonl(kRuntimePlaybackMagic),
                              .protocol_version = htonl(kRuntimeProtocolVersion + 1),
                              .json_size = 0,
                              .reserved = 0,
                              .payload_size = 0};
    ASSERT_TRUE(SendExactly(fd, &frame, sizeof(frame)));
    ASSERT_EQ(::shutdown(fd, SHUT_WR), 0);

    RuntimeTerminalHeader terminal{};
    ASSERT_TRUE(ReceiveExactly(fd, &terminal, sizeof(terminal)));
    EXPECT_EQ(ntohl(terminal.magic), kRuntimePlaybackTerminalMagic);
    EXPECT_EQ(ntohl(terminal.protocol_version), kRuntimeProtocolVersion);
    const uint32_t jsonSize = ntohl(terminal.json_size);
    ASSERT_LE(jsonSize, kRuntimeMaxStreamHeader);
    std::string body(jsonSize, '\0');
    ASSERT_TRUE(ReceiveExactly(fd, body.data(), body.size()));
    const auto result = nlohmann::json::parse(body);
    EXPECT_FALSE(result.at("ok").get<bool>());
    EXPECT_NE(result.at("error").get<std::string>().find("protocol version"), std::string::npos);
    ::close(fd);
    EXPECT_TRUE(server.StopSession(session.session_id));
    server.Shutdown();
}

// EXT-042: sessions whose client never connects are bounded; one that ended
// no longer counts, and its id can still be stopped.
TEST(RuntimeProtocolTest, PlaybackActiveSessionsAreBounded)
{
    RuntimeTemporaryDirectory temporary;
    RuntimePlaybackServer server("play-runtime", temporary.Path(), [](const auto&, auto&&) {});
    server.Start();
    std::vector<TapSessionDescriptor> sessions;
    for (size_t i = 0; i < RuntimePlaybackServer::kMaxActiveSessions; ++i) {
        sessions.push_back(server.StartSession(TestAdvertisement("play-runtime")));
    }
    EXPECT_THROW(server.StartSession(TestAdvertisement("play-runtime")), ibmw::common::util::IbmwException);

    // The client of the first session ends its stream cleanly.
    const int fd = ConnectUnixSocket(sessions.front().stream_socket);
    ASSERT_GE(fd, 0);
    ASSERT_EQ(::shutdown(fd, SHUT_WR), 0);
    char byte;
    while (::recv(fd, &byte, 1, 0) > 0) {
    }
    ::close(fd);
    std::optional<TapSessionDescriptor> replacement;
    for (int attempt = 0; attempt < 100 && !replacement; ++attempt) {
        try {
            replacement = server.StartSession(TestAdvertisement("play-runtime"));
        } catch (const ibmw::common::util::IbmwException&) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ASSERT_TRUE(replacement);
    EXPECT_TRUE(server.StopSession(sessions.front().session_id));
    EXPECT_TRUE(server.StopSession(replacement->session_id));
    server.Shutdown();
}

} // namespace
} // namespace ibmw::extensions::record_playback_extension
