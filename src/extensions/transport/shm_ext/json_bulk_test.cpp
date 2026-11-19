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

// JSON bulk frames (cpp/util/json_bulk.h): encoding, rejection of foreign or
// damaged frames, and delivery through the shm transport, within one process
// (zero-copy) and from a second process.

#include <algorithm>
#include <charconv>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>

#include "base/url_encode.h"
#include "cpp/util/json_bulk.h"
#include "engine/transport/transport_access.h"
#include "engine/transport/transport_driver_dispatcher.h"
#include "shm_ext/shm_bus.h"
#include "shm_ext/shm_transport_driver.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::extensions::shm_extension {
namespace {

using namespace std::chrono_literals;
namespace transport = runtime::core::transport;
namespace json = ibmw::json;

struct CloudHeader {
    static constexpr const char* kTypeName = "shm_ext_test.CloudHeader";
    static constexpr const char* kJsonSchema =
        R"({"properties":{"frame_id":{"type":"string"},"point_step":{"type":"integer"},"width":{"type":"integer"}}})";
    std::string frame_id;
    uint32_t width{0};
    uint32_t point_step{0};
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CloudHeader, frame_id, width, point_step)
};

// Same name, another definition: a peer built against an older header.
struct CloudHeaderOther {
    static constexpr const char* kTypeName = "shm_ext_test.CloudHeader";
    static constexpr const char* kJsonSchema = R"({"properties":{"frame_id":{"type":"string"}}})";
    std::string frame_id;
    NLOHMANN_DEFINE_TYPE_INTRUSIVE_WITH_DEFAULT(CloudHeaderOther, frame_id)
};

constexpr char kPeerTopicEnv[] = "IBMW_JSON_BULK_PEER_TOPIC";
constexpr char kPeerRootEnv[] = "IBMW_JSON_BULK_PEER_ROOT";
constexpr size_t kCloudBytes = size_t{1} << 20;

bool WaitFor(const std::function<bool()>& pred, std::chrono::milliseconds timeout = 5000ms)
{
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return pred();
}

// The /proc/self/maps line of the mapping holding `address`, empty if none.
std::string MappingOf(const void* address)
{
    std::ifstream maps("/proc/self/maps");
    const auto at = reinterpret_cast<uintptr_t>(address);
    constexpr int HEX_BASE = 16;
    for (std::string line; std::getline(maps, line);) {
        uintptr_t begin = 0;
        uintptr_t end = 0;
        const char* last = line.data() + line.size();
        const auto first = std::from_chars(line.data(), last, begin, HEX_BASE);
        const bool parsed = first.ec == std::errc{} && first.ptr != last && *first.ptr == '-' &&
                            std::from_chars(first.ptr + 1, last, end, HEX_BASE).ec == std::errc{};
        if (parsed && at >= begin && at < end) {
            return line;
        }
    }
    return {};
}

std::vector<std::byte> Pattern(size_t size, uint8_t seed)
{
    std::vector<std::byte> data(size);
    for (size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::byte>((i * 31 + seed) & 0xff);
    }
    return data;
}

std::vector<std::byte> EncodeCloud(const CloudHeader& header, std::span<const std::byte> payload, size_t reserve = 256)
{
    std::vector<std::byte> region(json::JsonBulkFrameSize(reserve, payload.size()));
    std::copy_n(payload.data(), payload.size(), region.data() + json::JsonBulkPayloadOffset(reserve));
    EXPECT_TRUE(json::EncodeJsonBulkFrame(region.data(), region.size(), reserve, header, payload.size()));
    return region;
}

json::JsonBulkFrame FrameOf(const std::vector<std::byte>& region)
{
    json::JsonBulkFrame frame;
    std::copy_n(region.data(), sizeof(frame), reinterpret_cast<std::byte*>(&frame));
    return frame;
}

void StoreFrame(std::vector<std::byte>& region, const json::JsonBulkFrame& frame)
{
    std::copy_n(reinterpret_cast<const std::byte*>(&frame), sizeof(frame), region.data());
}

// ============================================================ frame format

TEST(JsonBulkFrameTest, RoundTripKeepsHeaderAndPayload)
{
    const auto payload = Pattern(1000, 7);
    const CloudHeader in{.frame_id = "lidar", .width = 125, .point_step = 8};
    auto region = EncodeCloud(in, payload);

    const auto frame = FrameOf(region);
    EXPECT_EQ(frame.magic, json::kJsonBulkMagic);
    EXPECT_EQ(frame.version, json::kJsonBulkVersion);
    EXPECT_EQ(frame.payload_offset % json::kJsonBulkPayloadAlignment, 0u);
    EXPECT_EQ(frame.schema_hash, json::JsonBulkSchemaHash<CloudHeader>());

    CloudHeader out;
    std::span<const std::byte> view;
    ASSERT_EQ(json::DecodeJsonBulkFrame(region.data(), region.size(), out, view), json::JsonBulkStatus::kOk);
    EXPECT_EQ(out.frame_id, "lidar");
    EXPECT_EQ(out.width, 125u);
    EXPECT_EQ(out.point_step, 8u);
    ASSERT_EQ(view.size(), payload.size());
    EXPECT_EQ(std::memcmp(view.data(), payload.data(), payload.size()), 0);
    EXPECT_EQ(view.data(), region.data() + frame.payload_offset); // a view, not a copy
}

TEST(JsonBulkFrameTest, EmptyPayloadIsValid)
{
    auto region = EncodeCloud(CloudHeader{.frame_id = "map"}, {});
    CloudHeader out;
    std::span<const std::byte> view;
    ASSERT_EQ(json::DecodeJsonBulkFrame(region.data(), region.size(), out, view), json::JsonBulkStatus::kOk);
    EXPECT_TRUE(view.empty());
    EXPECT_EQ(out.frame_id, "map");
}

TEST(JsonBulkFrameTest, HeaderLargerThanReserveIsRefused)
{
    const CloudHeader in{.frame_id = std::string(300, 'x')};
    std::vector<std::byte> region(json::JsonBulkFrameSize(64, 0), std::byte{0x5a});
    EXPECT_FALSE(json::EncodeJsonBulkFrame(region.data(), region.size(), 64, in, 0));
    EXPECT_EQ(region[0], std::byte{0x5a});                                                       // untouched
    EXPECT_FALSE(json::EncodeJsonBulkFrame(region.data(), region.size(), 64, CloudHeader{}, 1)); // no room
}

TEST(JsonBulkFrameTest, DamagedOrForeignFramesAreRejected)
{
    const auto payload = Pattern(256, 3);
    const auto good = EncodeCloud(CloudHeader{.frame_id = "a", .width = 32, .point_step = 8}, payload);
    CloudHeader out;
    std::span<const std::byte> view;
    auto decode = [&out, &view](const std::vector<std::byte>& region, size_t size) {
        return json::DecodeJsonBulkFrame(region.data(), size, out, view);
    };

    EXPECT_EQ(decode(good, sizeof(json::JsonBulkFrame) - 1), json::JsonBulkStatus::kTooSmall);
    EXPECT_EQ(json::DecodeJsonBulkFrame(nullptr, 100, out, view), json::JsonBulkStatus::kTooSmall);

    auto bad = good;
    auto frame = FrameOf(bad);
    frame.magic ^= 1;
    StoreFrame(bad, frame);
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadMagic);

    bad = good;
    frame = FrameOf(bad);
    frame.version = json::kJsonBulkVersion + 1;
    StoreFrame(bad, frame);
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadVersion);

    bad = good;
    frame = FrameOf(bad);
    frame.payload_len = bad.size(); // runs past the region
    StoreFrame(bad, frame);
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadLayout);

    bad = good;
    frame = FrameOf(bad);
    frame.payload_offset += 1; // misaligned
    StoreFrame(bad, frame);
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadLayout);

    bad = good;
    frame = FrameOf(bad);
    frame.header_len = static_cast<uint32_t>(frame.payload_offset); // overlaps the payload
    StoreFrame(bad, frame);
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadLayout);

    bad = good;
    bad[sizeof(json::JsonBulkFrame)] = std::byte{'['}; // header JSON no longer parses into the type
    EXPECT_EQ(decode(bad, bad.size()), json::JsonBulkStatus::kBadHeader);

    // Truncated region: the payload does not fit any more.
    EXPECT_EQ(decode(good, good.size() - 1), json::JsonBulkStatus::kBadLayout);

    CloudHeaderOther other;
    EXPECT_EQ(json::DecodeJsonBulkFrame(good.data(), good.size(), other, view), json::JsonBulkStatus::kSchemaMismatch);
    EXPECT_NE(json::JsonBulkSchemaHash<CloudHeader>(), json::JsonBulkSchemaHash<CloudHeaderOther>());
    EXPECT_EQ(decode(good, good.size()), json::JsonBulkStatus::kOk);
}

TEST(JsonBulkFrameTest, MessageTypeNamesTheHeaderType)
{
    EXPECT_EQ(json::JsonBulkMsgType<CloudHeader>(), "jsonbin:shm_ext_test.CloudHeader");
}

// ============================================================ shm transport

// One shm bus and driver behind a dispatcher, reached through the public
// SenderRef / ReceiverRef as a module would.
class JsonBulkNode {
public:
    JsonBulkNode()
    {
        bus_.Initialize({});
        driver_ = std::make_unique<ShmTransportDriver>(bus_, "shm");
        driver_->Initialize(YAML::Node());
        dispatcher_.SetTransportCatalog(&catalog_);
        dispatcher_.SetPubTopicsDriversRules({{".*", {"shm"}}});
        dispatcher_.SetSubTopicsDriversRules({{".*", {"shm"}}});
        dispatcher_.RegisterTransportDriver(
            driver_.get(), transport::TransportDriverCapabilitiesV1{
                               .shutdown_v1 = static_cast<transport::TransportShutdownCapabilityV1*>(driver_.get()),
                               .loaned_pod_registration_v1 =
                                   static_cast<transport::LoanedPodRegistrationCapabilityV1*>(driver_.get())});
        dispatcher_.Initialize();
    }
    ~JsonBulkNode() { driver_->Shutdown(); }

    ibmw::transport::SenderRef Sender(const std::string& topic)
    {
        senders_.push_back(
            std::make_unique<transport::SenderAccess>("pkg", "module", topic, logger_, dispatcher_, passed_keys_));
        return ibmw::transport::SenderRef(senders_.back()->NativeHandle());
    }
    ibmw::transport::ReceiverRef Receiver(const std::string& topic)
    {
        receivers_.push_back(std::make_unique<transport::ReceiverAccess>("pkg", "module", topic, dispatcher_));
        return ibmw::transport::ReceiverRef(receivers_.back()->NativeHandle());
    }
    void Start() { dispatcher_.Start(); }

    bool HasSubscribers(const std::string& topic, const std::string& msgType)
    {
        auto lease = bus_.TryAcquireOperation();
        auto* pub = bus_.GetPublisher(
            lease, "/transport_zc_pod/" + common::util::UrlEncode(topic) + "/" + common::util::UrlEncode(msgType));
        return pub != nullptr && pub->HasSubscribers();
    }

private:
    ShmBus bus_;
    std::unique_ptr<ShmTransportDriver> driver_;
    transport::TransportCatalog catalog_;
    transport::TransportDriverDispatcher dispatcher_;
    ibmw::common::util::LoggerWrapper logger_;
    std::unordered_set<std::string> passed_keys_;
    std::vector<std::unique_ptr<transport::SenderAccess>> senders_;
    std::vector<std::unique_ptr<transport::ReceiverAccess>> receivers_;
};

std::string UniqueTopic()
{
    const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
    return std::string("/ibmw/json_bulk/") + info->name() + "/" + std::to_string(::getpid());
}

struct Received {
    std::mutex mu;
    std::vector<CloudHeader> headers;
    std::vector<std::vector<std::byte>> payloads;
    std::vector<const std::byte*> addresses;
    std::atomic<int> count{0};

    json::JsonBulkSubscriber<CloudHeader>::Callback Callback()
    {
        return [this](const CloudHeader& header, std::span<const std::byte> payload) {
            {
                std::lock_guard<std::mutex> lock(mu);
                headers.push_back(header);
                payloads.emplace_back(payload.begin(), payload.end());
                addresses.push_back(payload.data());
            }
            count.fetch_add(1);
        };
    }
};

TEST(JsonBulkShmTest, InProcessDeliveryIsZeroCopy)
{
    const auto topic = UniqueTopic();
    JsonBulkNode node;
    json::JsonBulkPublisher<CloudHeader> publisher(node.Sender(topic), 512);
    ASSERT_TRUE(publisher.Register(kCloudBytes));
    Received rx;
    auto stats = std::make_shared<json::JsonBulkStats>();
    ASSERT_TRUE(json::JsonBulkSubscriber<CloudHeader>::Attach(node.Receiver(topic), rx.Callback(), stats));
    node.Start();
    ASSERT_TRUE(WaitFor([&node, &topic] { return node.HasSubscribers(topic, json::JsonBulkMsgType<CloudHeader>()); }));

    const auto data = Pattern(kCloudBytes, 11);
    auto loan = publisher.Borrow(data.size());
    ASSERT_TRUE(loan);
    ASSERT_EQ(loan.payload().size(), data.size());
    EXPECT_EQ(reinterpret_cast<uintptr_t>(loan.payload().data()) % json::kJsonBulkPayloadAlignment, 0u);
    std::copy_n(data.data(), data.size(), loan.payload().data());
    const auto* written = loan.payload().data();
    ASSERT_TRUE(publisher.Publish(std::move(loan), CloudHeader{.frame_id = "lidar", .width = 131072, .point_step = 8}));

    ASSERT_TRUE(WaitFor([&rx] { return rx.count.load() == 1; }));
    std::lock_guard<std::mutex> lock(rx.mu);
    EXPECT_EQ(rx.headers[0].frame_id, "lidar");
    EXPECT_EQ(rx.headers[0].width, 131072u);
    EXPECT_EQ(rx.payloads[0], data);
    // Both sides use the shared memory itself: the subscriber maps the chunk
    // the publisher wrote (at another address), it gets no heap copy.
    const auto writtenMapping = MappingOf(written);
    const auto readMapping = MappingOf(rx.addresses[0]);
    EXPECT_NE(writtenMapping.find("memfd:"), std::string::npos) << writtenMapping;
    EXPECT_NE(readMapping.find("memfd:"), std::string::npos) << readMapping;
    EXPECT_EQ(stats->delivered.load(), 1u);
    EXPECT_EQ(stats->rejected.load(), 0u);
}

TEST(JsonBulkShmTest, CopyPublishAndOversizedHeader)
{
    const auto topic = UniqueTopic();
    JsonBulkNode node;
    json::JsonBulkPublisher<CloudHeader> publisher(node.Sender(topic), 128);
    ASSERT_TRUE(publisher.Register(4096));
    Received rx;
    ASSERT_TRUE(json::JsonBulkSubscriber<CloudHeader>::Attach(node.Receiver(topic), rx.Callback()));
    node.Start();
    ASSERT_TRUE(WaitFor([&node, &topic] { return node.HasSubscribers(topic, json::JsonBulkMsgType<CloudHeader>()); }));

    // A header beyond the reserve is refused and its chunk returned.
    EXPECT_FALSE(publisher.Publish(CloudHeader{.frame_id = std::string(200, 'x')}, Pattern(64, 1)));
    // Larger than the registration hint: still served.
    const auto data = Pattern(64 * 1024, 2);
    EXPECT_TRUE(publisher.Publish(CloudHeader{.frame_id = "scan"}, data));
    ASSERT_TRUE(WaitFor([&rx] { return rx.count.load() == 1; }));
    std::this_thread::sleep_for(50ms);
    std::lock_guard<std::mutex> lock(rx.mu);
    ASSERT_EQ(rx.count.load(), 1);
    EXPECT_EQ(rx.headers[0].frame_id, "scan");
    EXPECT_EQ(rx.payloads[0], data);
}

TEST(JsonBulkShmTest, ForeignDefinitionIsCountedNotDelivered)
{
    const auto topic = UniqueTopic();
    JsonBulkNode node;
    json::JsonBulkPublisher<CloudHeader> publisher(node.Sender(topic));
    ASSERT_TRUE(publisher.Register(1024));
    // Same message type string, so the same shm topic, but another schema.
    std::atomic<int> delivered{0};
    auto stats = std::make_shared<json::JsonBulkStats>();
    ASSERT_TRUE(json::JsonBulkSubscriber<CloudHeaderOther>::Attach(
        node.Receiver(topic),
        [&delivered](const CloudHeaderOther&, std::span<const std::byte>) { delivered.fetch_add(1); }, stats));
    node.Start();
    ASSERT_TRUE(WaitFor([&node, &topic] { return node.HasSubscribers(topic, json::JsonBulkMsgType<CloudHeader>()); }));

    EXPECT_TRUE(publisher.Publish(CloudHeader{.frame_id = "x"}, Pattern(100, 5)));
    ASSERT_TRUE(WaitFor([&stats] { return stats->schema_mismatch.load() == 1; }));
    EXPECT_EQ(stats->rejected.load(), 1u);
    EXPECT_EQ(delivered.load(), 0);
}

// ------------------------------------------------------------ cross process

// Peer role, run by CrossProcessDelivery in a child process of this binary;
// skipped otherwise. Publishes three clouds once a subscriber is seen.
TEST(JsonBulkPeerRole, Publish)
{
    const char* topicEnv = std::getenv(kPeerTopicEnv);
    if (topicEnv == nullptr) {
        GTEST_SKIP() << "peer role only";
    }
    const std::string topic(topicEnv);
    // The test environment of this process made its own root; join the parent's.
    const char* root = std::getenv(kPeerRootEnv);
    ASSERT_NE(root, nullptr);
    ::setenv("IBMW_SHM_ROOT", root, 1);
    JsonBulkNode node;
    json::JsonBulkPublisher<CloudHeader> publisher(node.Sender(topic));
    ASSERT_TRUE(publisher.Register(kCloudBytes));
    node.Start();
    ASSERT_TRUE(
        WaitFor([&node, &topic] { return node.HasSubscribers(topic, json::JsonBulkMsgType<CloudHeader>()); }, 10000ms));
    for (uint8_t i = 0; i < 3; ++i) {
        auto loan = publisher.Borrow(kCloudBytes);
        ASSERT_TRUE(loan);
        const auto data = Pattern(kCloudBytes, i);
        std::copy_n(data.data(), data.size(), loan.payload().data());
        ASSERT_TRUE(publisher.Publish(std::move(loan), CloudHeader{.frame_id = "peer", .width = i, .point_step = 16}));
        std::this_thread::sleep_for(20ms);
    }
    // Keep the chunks mapped until the parent has read them.
    std::this_thread::sleep_for(500ms);
}

TEST(JsonBulkShmTest, CrossProcessDelivery)
{
    const auto topic = UniqueTopic();
    JsonBulkNode node;
    Received rx;
    auto stats = std::make_shared<json::JsonBulkStats>();
    ASSERT_TRUE(json::JsonBulkSubscriber<CloudHeader>::Attach(node.Receiver(topic), rx.Callback(), stats));
    node.Start();

    // The child is this test binary in the peer role, told the shm root of this
    // process (set by the test environment), so both share one shm domain.
    std::vector<std::string> envStrings;
    for (char** e = environ; *e != nullptr; ++e) {
        envStrings.emplace_back(*e);
    }
    envStrings.push_back(std::string(kPeerTopicEnv) + "=" + topic);
    const char* root = std::getenv("IBMW_SHM_ROOT");
    ASSERT_NE(root, nullptr);
    envStrings.push_back(std::string(kPeerRootEnv) + "=" + root);
    std::vector<char*> envp;
    for (auto& e : envStrings) {
        envp.push_back(e.data());
    }
    envp.push_back(nullptr);
    std::string exe = "/proc/self/exe";
    std::string filter = "--gtest_filter=JsonBulkPeerRole.Publish";
    char* argv[] = {exe.data(), filter.data(), nullptr};
    pid_t pid = -1;
    ASSERT_EQ(::posix_spawn(&pid, exe.c_str(), nullptr, nullptr, argv, envp.data()), 0);

    const bool got = WaitFor([&rx] { return rx.count.load() == 3; }, 15000ms);
    int status = 0;
    for (int i = 0; i < 1000 && ::waitpid(pid, &status, WNOHANG) == 0; ++i) {
        std::this_thread::sleep_for(10ms);
    }
    if (::waitpid(pid, &status, WNOHANG) == 0) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }
    ASSERT_TRUE(got) << "received " << rx.count.load();
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    std::lock_guard<std::mutex> lock(rx.mu);
    for (uint8_t i = 0; i < 3; ++i) {
        EXPECT_EQ(rx.headers[i].frame_id, "peer");
        EXPECT_EQ(rx.headers[i].width, i);
        EXPECT_EQ(rx.payloads[i], Pattern(kCloudBytes, i));
    }
    EXPECT_EQ(stats->rejected.load(), 0u);
}

} // namespace
} // namespace ibmw::extensions::shm_extension
