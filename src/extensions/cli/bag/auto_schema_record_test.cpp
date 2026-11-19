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

#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <string_view>
#include <thread>
#include <sys/socket.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <unistd.h>

#include "engine/runtime_graph/runtime_graph_agent.h"
#include "engine/runtime_graph/type_support_registry.h"
#include "record_playback_ext/storage/bag_reader_factory.h"
#include "zenoh_ext/zenoh_bus.h"
#include "base/buffer_util.h"
#include "gtest/gtest.h"

namespace {
using namespace std::chrono_literals;
namespace graph = ibmw::runtime::core::runtime_graph;
namespace bag = ibmw::extensions::record_playback_extension;
using Clock = std::chrono::steady_clock;

class RecorderProcess {
public:
    RecorderProcess(const std::filesystem::path& registry, const std::filesystem::path& output,
                    const std::filesystem::path& log)
    {
        const std::string registryPath = registry.string();
        const std::string outputPath = output.string();
        const int fd = ::open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) {
            throw std::runtime_error("Cannot open recorder log");
        }
        pid_ = ::fork();
        if (pid_ == 0) {
            constexpr int execFailedExitCode = 127;
            ::dup2(fd, STDOUT_FILENO);
            ::dup2(fd, STDERR_FILENO);
            ::close(fd);
            ::execl(IBMW_RECORD_TEST_EXECUTABLE, IBMW_RECORD_TEST_EXECUTABLE, "bag", "record", "-a", "--registry",
                    "--registry-path", registryPath.c_str(), "--serialization-format", "auto", "-o", outputPath.c_str(),
                    nullptr);
            ::_exit(execFailedExitCode);
        }
        ::close(fd);
        if (pid_ < 0) {
            throw std::runtime_error("Cannot start recorder");
        }
    }
    ~RecorderProcess() { Stop(); }
    int Stop()
    {
        if (pid_ <= 0) {
            return status_;
        }
        ::kill(pid_, SIGINT);
        const auto deadline = Clock::now() + 5s;
        while (::waitpid(pid_, &status_, WNOHANG) == 0) {
            if (Clock::now() > deadline) {
                ::kill(pid_, SIGKILL);
                ::waitpid(pid_, &status_, 0);
                break;
            }
            std::this_thread::sleep_for(20ms);
        }
        pid_ = -1;
        return status_;
    }

private:
    pid_t pid_ = -1;
    int status_ = 0;
};

class BagAutoSchemaRecord : public testing::TestWithParam<bool> {};

constexpr size_t ZENOH_TEST_BUFFER_BYTES = 1024 * 1024;
constexpr size_t ENVELOPE_LENGTH_BYTES = 4;
constexpr std::string_view EMPTY_JSON = "{}";

struct TemporaryDirectory {
    std::filesystem::path path;
    ~TemporaryDirectory() { std::filesystem::remove_all(path); }
};

// Binds an ephemeral loopback port, keeping multicast out of this fixture.
std::string ReserveLoopbackEndpoint()
{
    const int socket = ::socket(AF_INET, SOCK_STREAM, 0);
    if (socket < 0) {
        throw std::runtime_error("Cannot create the endpoint socket");
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    const bool bound = ::bind(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                       ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size) == 0;
    ::close(socket);
    if (!bound) {
        throw std::runtime_error("Cannot reserve a loopback endpoint");
    }
    return "tcp/127.0.0.1:" + std::to_string(ntohs(address.sin_port));
}

void WriteZenohConfigs(const std::filesystem::path& serverConfig, const std::filesystem::path& clientConfig,
                       const std::string& endpoint)
{
    std::ofstream(serverConfig) << "{mode:'peer',scouting:{multicast:{enabled:false}},listen:{endpoints:['" << endpoint
                                << "']}}";
    std::ofstream(clientConfig) << "{mode:'peer',scouting:{multicast:{enabled:false}},listen:{endpoints:['tcp/"
                                   "127.0.0.1:0']},connect:{endpoints:['"
                                << endpoint << "']}}";
}

graph::TopicAdvertisement MakeAutoSchemaTopic(const std::string& name, const std::filesystem::path& clientConfig,
                                              graph::TypeSupportRegistry& schemas)
{
    graph::TopicAdvertisement topic{
        .publisher_id = name,
        .topic = {.topic = name,
                  .msg_type = "test:AutoSchema",
                  .serialization_type = "cdr",
                  .available_drivers = {"zenoh"}},
        .type_support_package = AUTO_SCHEMA_PACKAGE,
        .capture_capabilities = {{"zenoh",
                                  {.abi_version = 2,
                                   .mode = "native_serialized",
                                   .priority = 1,
                                   .extension_name = "zenoh_extension",
                                   .extension_path = ZENOH_RECORD_EXTENSION,
                                   .extension_options_yaml = "native_cfg_path: " + clientConfig.string()}}}};
    topic.topic.schema = *schemas.FindSchema("test:AutoSchema", "cdr");
    return topic;
}

// A zenoh envelope that declares `format` and carries an empty JSON object.
std::string MakeEnvelope(const std::string& format)
{
    std::string bytes(ENVELOPE_LENGTH_BYTES + 1 + format.size() + 1 + EMPTY_JSON.size(), '\0');
    ibmw::common::util::BufferOperator buffer(bytes.data(), bytes.size());
    buffer.SetUint32(bytes.size() - ENVELOPE_LENGTH_BYTES);
    buffer.SetString(format, ibmw::common::util::BufferLenType::kUInt8);
    buffer.SetUint8(0);
    buffer.SetBuffer(EMPTY_JSON.data(), EMPTY_JSON.size());
    return bytes;
}

void SendFor(ibmw::extensions::zenoh_extension::ZenohBus& sender, std::string& bytes,
             std::chrono::milliseconds duration, bool late)
{
    const auto deadline = Clock::now() + duration;
    while (Clock::now() < deadline) {
        sender.Send("transport/%2Finitial/test%3AAutoSchema", bytes.data(), bytes.size());
        if (late) {
            sender.Send("transport/%2Flate/test%3AAutoSchema", bytes.data(), bytes.size());
        }
        std::this_thread::sleep_for(30ms);
    }
}

void ExpectRecordedJson(const std::filesystem::path& output, graph::TypeSupportRegistry& schemas,
                        const std::string& diagnostic)
{
    auto reader = bag::CreateBagReader(output);
    ASSERT_TRUE(reader->Info().closed_cleanly) << diagnostic;
    ASSERT_TRUE(reader->Info().error_message.empty());
    std::map<std::string, unsigned> counts;
    reader->ReadMessages({}, [&schemas, &counts](bag::BagMessage&& message) {
        EXPECT_EQ(message.channel.topic.serialization_type, "json");
        EXPECT_EQ(message.channel.topic.schema.serialization_type, "json");
        EXPECT_EQ(message.channel.topic.schema.schema_hash, schemas.FindSchema("test:AutoSchema", "json")->schema_hash);
        EXPECT_EQ(message.payload->JoinToString(), "{}");
        ++counts[message.channel.topic.topic];
        return true;
    });
    EXPECT_GT(counts["/initial"], 0u) << diagnostic;
    EXPECT_GT(counts["/late"], 0u) << diagnostic;
}

TEST_P(BagAutoSchemaRecord, ResolvesActualZenohFormatForInitialAndLateRegistryTopics)
{
    std::string pattern = "/tmp/ibmw-auto-schema-XXXXXX";
    ASSERT_NE(::mkdtemp(pattern.data()), nullptr);
    const TemporaryDirectory directory{pattern};
    const auto serverConfig = directory.path / "server.json5";
    const auto clientConfig = directory.path / "client.json5";
    WriteZenohConfigs(serverConfig, clientConfig, ReserveLoopbackEndpoint());
    ibmw::extensions::zenoh_extension::ZenohBus sender;
    sender.Initialize(serverConfig.string(), ZENOH_TEST_BUFFER_BYTES);
    ASSERT_TRUE(sender.RegisterPublisher("transport/%2Finitial/test%3AAutoSchema", false));
    ASSERT_TRUE(sender.RegisterPublisher("transport/%2Flate/test%3AAutoSchema", false));
    graph::TypeSupportRegistry schemas;
    schemas.Load(AUTO_SCHEMA_PACKAGE);
    ASSERT_FALSE(schemas.Find("test:AutoSchema"));
    const auto registry = directory.path / "registry";
    graph::RuntimeGraphAgent initial(
        {.registration = {.runtime_id = "initial", .topics = {MakeAutoSchemaTopic("/initial", clientConfig, schemas)}},
         .registry_path = registry});
    initial.Initialize();
    const auto output = directory.path / "bag";
    RecorderProcess recorder(registry, output, directory.path / "record.log");
    std::string bytes = MakeEnvelope(GetParam() ? "unknown" : "json");
    SendFor(sender, bytes, 3s, false);
    graph::RuntimeGraphAgent late(
        {.registration = {.runtime_id = "late", .topics = {MakeAutoSchemaTopic("/late", clientConfig, schemas)}},
         .registry_path = registry});
    late.Initialize();
    SendFor(sender, bytes, 2s, true);
    const int status = recorder.Stop();
    std::ifstream log(directory.path / "record.log");
    const std::string diagnostic((std::istreambuf_iterator<char>(log)), {});
    ASSERT_TRUE(WIFEXITED(status)) << diagnostic;
    if (GetParam()) {
        EXPECT_EQ(WEXITSTATUS(status), 1) << diagnostic;
        EXPECT_NE(diagnostic.find("No schema for received topic"), std::string::npos) << diagnostic;
        EXPECT_NE(diagnostic.find("unknown"), std::string::npos);
        return;
    }
    ASSERT_EQ(WEXITSTATUS(status), 0) << diagnostic;
    ExpectRecordedJson(output, schemas, diagnostic);
}
INSTANTIATE_TEST_SUITE_P(EnvelopeFormats, BagAutoSchemaRecord, testing::Bool());
} // namespace
