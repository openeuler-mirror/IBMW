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

#include "dma_broker_ext/dma_broker_transport_driver.h"

#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

#include "cpp/transport/transport_context.h"
#include "cpp/util/buffer_array_allocator.h"
#include "dma_broker/popo/publisher.h"
#include "dma_broker/popo/subscriber.h"
#include "dma_broker/popo/wait_set.h"
#include "dma_broker/runtime/registration_types.h"
#include "dma_broker/runtime/runtime.h"
#include "dma_broker_ext/global.h"
#include "dma_broker_ext/internal/frame_codec.h"
#include "engine/thread_tools.h"
#include "engine/transport/transport_driver_tools.h"

namespace ibmw::extensions::dma_broker_extension {

namespace core_transport = runtime::core::transport;

namespace {

constexpr std::string_view DRIVER_NAME = "dma_broker";
// One WaitSet attachment index is reserved for the wake-up trigger.
constexpr uint32_t WAKE_TRIGGER_ID = 0x49424D57U; // "IBMW"
constexpr uint32_t WAKE_TRIGGER_INDEX = 0;
constexpr uint32_t MAX_ENDPOINTS = dma_broker::MAX_WAITSET_ATTACHMENTS - 1;
constexpr size_t MAX_TAKES_PER_NOTIFICATION = 64;
constexpr size_t MAX_MALFORMED_PER_DRAIN = 8;
constexpr size_t INITIAL_SERIALIZED_HINT = 4 * 1024 + 64;

// rmw QoS enum values (rmw/types.h) as carried by dma_broker::QosProfile.
constexpr uint8_t QOS_HISTORY_KEEP_LAST = 1;
constexpr uint8_t QOS_RELIABILITY_RELIABLE = 1;
constexpr uint8_t QOS_DURABILITY_VOLATILE = 2;

std::atomic<DmaBrokerTransportDriver*> g_activeDriver{nullptr};

uint64_t MonotonicNs() noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

std::string_view StripLeadingSlash(std::string_view topic) noexcept
{
    while (!topic.empty() && topic.front() == '/') {
        topic.remove_prefix(1);
    }
    return topic;
}

std::string RosTypeFromMsgType(std::string_view msgType)
{
    std::string out;
    out.reserve(msgType.size());
    for (size_t ii = 0; ii < msgType.size(); ++ii) {
        if (msgType[ii] == ':' && ii + 1 < msgType.size() && msgType[ii + 1] == ':') {
            out.push_back('/');
            ++ii;
        } else {
            out.push_back(msgType[ii]);
        }
    }
    return out;
}

const char* FramingName(DmaBrokerTransportDriver::Framing framing) noexcept
{
    switch (framing) {
        case DmaBrokerTransportDriver::Framing::IBMW:
            return "ibmw";
        case DmaBrokerTransportDriver::Framing::RAW:
            return "raw";
        default:
            return "auto";
    }
}

const char* RequirementName(DmaBrokerTransportDriver::MemoryDomainRequirement req) noexcept
{
    switch (req) {
        case DmaBrokerTransportDriver::MemoryDomainRequirement::CPU_SHM:
            return "cpu_shm";
        case DmaBrokerTransportDriver::MemoryDomainRequirement::NPU_HBM:
            return "npu_hbm";
        default:
            return "any";
    }
}

const char* DomainName(dma_broker::PayloadMemoryDomain domain) noexcept
{
    return domain == dma_broker::PayloadMemoryDomain::NPU_HBM ? "npu_hbm" : "cpu_shm";
}

bool DomainSatisfies(dma_broker::PayloadMemoryDomain domain,
                     DmaBrokerTransportDriver::MemoryDomainRequirement req) noexcept
{
    switch (req) {
        case DmaBrokerTransportDriver::MemoryDomainRequirement::CPU_SHM:
            return domain == dma_broker::PayloadMemoryDomain::CPU_SHM;
        case DmaBrokerTransportDriver::MemoryDomainRequirement::NPU_HBM:
            return domain == dma_broker::PayloadMemoryDomain::NPU_HBM;
        default:
            return true;
    }
}

template <typename T>
T ReadScalar(const YAML::Node& node, const char* key, T fallback)
{
    if (!node[key]) {
        return fallback;
    }
    return node[key].as<T>();
}

void RequireKnownKeys(const YAML::Node& node, std::initializer_list<std::string_view> keys, std::string_view where)
{
    for (const auto& item : node) {
        const auto key = item.first.as<std::string>();
        MW_REQUIRE(std::find(keys.begin(), keys.end(), key) != keys.end(),
                   "dma_broker driver: unknown option '{}' in {}.", key, where);
    }
}

DmaBrokerTransportDriver::MemoryDomainRequirement ParseRequirement(const std::string& value)
{
    if (value.empty() || value == "any") {
        return DmaBrokerTransportDriver::MemoryDomainRequirement::ANY;
    }
    if (value == "cpu_shm") {
        return DmaBrokerTransportDriver::MemoryDomainRequirement::CPU_SHM;
    }
    if (value == "npu_hbm") {
        return DmaBrokerTransportDriver::MemoryDomainRequirement::NPU_HBM;
    }
    MW_THROW("dma_broker driver: memory_domain must be any|cpu_shm|npu_hbm, got '{}'.", value);
}

DmaBrokerTransportDriver::Framing ParseFraming(const std::string& value)
{
    if (value.empty() || value == "auto") {
        return DmaBrokerTransportDriver::Framing::AUTO;
    }
    if (value == "ibmw") {
        return DmaBrokerTransportDriver::Framing::IBMW;
    }
    if (value == "raw") {
        return DmaBrokerTransportDriver::Framing::RAW;
    }
    MW_THROW("dma_broker driver: framing must be auto|ibmw|raw, got '{}'.", value);
}

DmaBrokerTransportDriver::TopicOptions ParseTopicOptions(const YAML::Node& topicNode)
{
    RequireKnownKeys(topicNode,
                     {"topic", "broker_topic", "ros_type", "memory_domain", "framing", "payload_size", "queue_capacity",
                      "allow_copy_fallback", "serialization_type"},
                     "topics[]");
    DmaBrokerTransportDriver::TopicOptions topic;
    topic.topic = ReadScalar<std::string>(topicNode, "topic", "");
    MW_REQUIRE(!topic.topic.empty(), "dma_broker driver: topics[].topic is required.");
    topic.brokerTopic = ReadScalar<std::string>(topicNode, "broker_topic", "");
    topic.rosType = ReadScalar<std::string>(topicNode, "ros_type", "");
    topic.memoryDomain = ParseRequirement(ReadScalar<std::string>(topicNode, "memory_domain", ""));
    topic.framing = ParseFraming(ReadScalar<std::string>(topicNode, "framing", ""));
    topic.payloadSize = ReadScalar<uint64_t>(topicNode, "payload_size", 0);
    topic.queueCapacity = ReadScalar<uint64_t>(topicNode, "queue_capacity", 0);
    topic.allowCopyFallback = ReadScalar<bool>(topicNode, "allow_copy_fallback", false);
    topic.serializationType = ReadScalar<std::string>(topicNode, "serialization_type", "");
    return topic;
}

DmaBrokerTransportDriver::Options ParseOptions(const YAML::Node& node)
{
    DmaBrokerTransportDriver::Options options;
    if (!node || node.IsNull()) {
        return options;
    }
    MW_REQUIRE(node.IsMap(), "dma_broker driver options must be a map.");
    RequireKnownKeys(node,
                     {"socket_path", "runtime_name", "node_name", "node_namespace", "domain_id", "queue_capacity",
                      "broker_max_held", "wait_timeout_ms", "dispatch_thread_name", "dispatch_thread_bind_cpu",
                      "dispatch_thread_sched_policy", "topics"},
                     "driver options");
    options.socketPath = ReadScalar<std::string>(node, "socket_path", options.socketPath);
    options.runtimeName = ReadScalar<std::string>(node, "runtime_name", options.runtimeName);
    options.nodeName = ReadScalar<std::string>(node, "node_name", options.nodeName);
    options.nodeNamespace = ReadScalar<std::string>(node, "node_namespace", options.nodeNamespace);
    options.domainId = ReadScalar<uint32_t>(node, "domain_id", options.domainId);
    options.queueCapacity = ReadScalar<uint64_t>(node, "queue_capacity", options.queueCapacity);
    options.brokerMaxHeld = ReadScalar<uint32_t>(node, "broker_max_held", options.brokerMaxHeld);
    options.waitTimeoutMs = ReadScalar<uint32_t>(node, "wait_timeout_ms", options.waitTimeoutMs);
    options.dispatchThreadName = ReadScalar<std::string>(node, "dispatch_thread_name", options.dispatchThreadName);
    if (node["dispatch_thread_bind_cpu"]) {
        options.dispatchThreadBindCpu = node["dispatch_thread_bind_cpu"].as<std::vector<uint32_t>>();
    }
    options.dispatchThreadSchedPolicy =
        ReadScalar<std::string>(node, "dispatch_thread_sched_policy", options.dispatchThreadSchedPolicy);

    MW_REQUIRE(options.queueCapacity > 0, "dma_broker driver: queue_capacity must be > 0.");
    MW_REQUIRE(options.brokerMaxHeld >= 2 && options.brokerMaxHeld <= dma_broker::MAX_HELD_PER_SUBSCRIBER,
               "dma_broker driver: broker_max_held must be in [2, {}].", dma_broker::MAX_HELD_PER_SUBSCRIBER);
    MW_REQUIRE(options.waitTimeoutMs > 0, "dma_broker driver: wait_timeout_ms must be > 0.");

    if (node["topics"]) {
        MW_REQUIRE(node["topics"].IsSequence(), "dma_broker driver: topics must be a sequence.");
        for (const auto& topicNode : node["topics"]) {
            options.topics.push_back(ParseTopicOptions(topicNode));
        }
    }
    return options;
}

YAML::Node EncodeOptions(const DmaBrokerTransportDriver::Options& options)
{
    YAML::Node node;
    node["socket_path"] = options.socketPath;
    node["runtime_name"] = options.runtimeName;
    node["node_name"] = options.nodeName;
    node["node_namespace"] = options.nodeNamespace;
    node["domain_id"] = options.domainId;
    node["queue_capacity"] = options.queueCapacity;
    node["broker_max_held"] = options.brokerMaxHeld;
    node["wait_timeout_ms"] = options.waitTimeoutMs;
    for (const auto& topic : options.topics) {
        YAML::Node t;
        t["topic"] = topic.topic;
        t["broker_topic"] = topic.brokerTopic;
        t["ros_type"] = topic.rosType;
        t["memory_domain"] = RequirementName(topic.memoryDomain);
        t["framing"] = FramingName(topic.framing);
        t["payload_size"] = topic.payloadSize;
        t["allow_copy_fallback"] = topic.allowCopyFallback;
        node["topics"].push_back(t);
    }
    return node;
}

enum class EndpointKind : uint8_t { K_TYPED, K_LOANED, K_RETAINED, K_DEVICE_FRAME };

const char* KindName(EndpointKind kind) noexcept
{
    switch (kind) {
        case EndpointKind::K_TYPED:
            return "typed";
        case EndpointKind::K_LOANED:
            return "loaned";
        case EndpointKind::K_RETAINED:
            return "retained";
        default:
            return "device_frame";
    }
}

struct EndpointCounters {
    std::atomic<uint64_t> delivered{0};
    std::atomic<uint64_t> zeroCopy{0};
    std::atomic<uint64_t> copied{0};
    std::atomic<uint64_t> dropOutstandingLimit{0};
    std::atomic<uint64_t> dropNonContiguous{0};
    std::atomic<uint64_t> dropInvalid{0};
    std::atomic<uint64_t> takeHeldLimit{0};
    std::atomic<uint64_t> takeErrors{0};
    std::atomic<uint64_t> released{0};
    std::atomic<uint64_t> retained{0};
    std::atomic<uint64_t> maxOutstandingSeen{0};
};

void Bump(std::atomic<uint64_t>& counter) noexcept
{
    counter.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// ---------------------------------------------------------------------------
// Subscription endpoint: one broker subscriber + one IBMW delivery target.
// ---------------------------------------------------------------------------
struct SubEndpoint {
    EndpointKind kind = EndpointKind::K_TYPED;
    std::string topic;
    std::string msgType;
    DmaBrokerTransportDriver::TopicOptions cfg;
    DmaBrokerTransportDriver::Framing framing = DmaBrokerTransportDriver::Framing::IBMW;
    dma_broker::RegistrationResult reg;
    uint32_t waitSetIndex = 0;

    // take/release on one dma_broker::Subscriber must be serialized.
    std::mutex takeMutex;
    std::unique_ptr<dma_broker::Subscriber> sub; // guarded by takeMutex
    bool closed = false;                         // guarded by takeMutex

    std::atomic<bool> stopped{false};

    std::shared_ptr<core_transport::MessageHandlerTool> handlerTool;
    core_transport::LoanedMessageHandlerCallback loanedCallback;
    DeviceFrameCallback deviceCallback;
    DeviceFrameOptions deviceOptions;
    size_t maxOutstanding = 1;
    // Broker held-chunk slots usable by leases (broker_max_held - 1); one slot
    // stays free so over-limit frames can still be taken and dropped.
    size_t heldBudget = 1;

    std::atomic<size_t> outstanding{0};
    // Chunks detached by DeviceFrameLease::Retain(); still held by the broker.
    std::atomic<size_t> retainedHeld{0};
    std::atomic<int> inCallback{0};
    std::atomic<bool> heldLimitReported{false};
    std::mutex quiesceMutex;
    std::condition_variable quiesceCv;

    EndpointCounters c;

    // Returns a chunk to the broker unless the endpoint has been torn down.
    void ReturnChunk(const dma_broker::ChunkRef& ref) noexcept
    {
        std::lock_guard<std::mutex> lock(takeMutex);
        if (!closed && sub) {
            (void)sub->Release(ref);
        }
    }

    void NoteQuiesce() noexcept
    {
        std::lock_guard<std::mutex> lock(quiesceMutex);
        quiesceCv.notify_all();
    }

    void DropOutstanding() noexcept
    {
        outstanding.fetch_sub(1, std::memory_order_acq_rel);
        NoteQuiesce();
    }

    bool WaitQuiescent(std::chrono::milliseconds timeout, int selfInCallback) noexcept
    {
        std::unique_lock<std::mutex> lock(quiesceMutex);
        return quiesceCv.wait_for(lock, timeout, [this, &selfInCallback] {
            return outstanding.load() == 0 && inCallback.load() <= selfInCallback;
        });
    }
};

// Owns one taken chunk until it is handed to a lease. Every exit path that
// does not hand it over returns the chunk and its outstanding slot.
struct TakenChunk {
    TakenChunk(std::shared_ptr<SubEndpoint> endpoint, const dma_broker::ChunkRef& chunkRef) noexcept
        : ep(std::move(endpoint)), ref(chunkRef)
    {}
    ~TakenChunk() { Finish(); }
    TakenChunk(const TakenChunk&) = delete;
    TakenChunk& operator=(const TakenChunk&) = delete;

    void ReturnChunkNow() noexcept
    {
        if (!chunkHeld) {
            return;
        }
        chunkHeld = false;
        ep->ReturnChunk(ref);
    }
    void Finish() noexcept
    {
        ReturnChunkNow();
        if (counted) {
            counted = false;
            ep->DropOutstanding();
        }
    }
    void Disarm() noexcept { chunkHeld = counted = false; }

    std::shared_ptr<SubEndpoint> ep;
    dma_broker::ChunkRef ref;
    bool chunkHeld = true;
    bool counted = false;
};

namespace internal {
// Shared lease state behind loaned/retained release closures and
// DeviceFrameLease. Owns either the broker chunk or a private copy.
class DeviceFrameLeaseState {
public:
    DeviceFrameLeaseState(std::shared_ptr<SubEndpoint> ep, const dma_broker::ChunkRef& ref, bool chunkHeld,
                          std::shared_ptr<std::vector<uint8_t>> copy, const DeviceFrameView& view) noexcept
        : ep_(std::move(ep)), ref_(ref), chunkHeld_(chunkHeld), copy_(std::move(copy)), view_(view)
    {}
    ~DeviceFrameLeaseState() { Release(); }

    const DeviceFrameView& View() const noexcept { return view_; }

    void Release() noexcept
    {
        if (done_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        if (chunkHeld_) {
            ep_->ReturnChunk(ref_);
        }
        copy_.reset();
        Bump(ep_->c.released);
        ep_->DropOutstanding();
    }

    // The chunk stays held by the broker (and keeps occupying a held slot)
    // until the process exits; the driver then never unregisters this
    // subscriber, so the broker cannot recycle it early.
    void Retain() noexcept
    {
        if (done_.exchange(true, std::memory_order_acq_rel)) {
            return;
        }
        if (chunkHeld_) {
            ep_->retainedHeld.fetch_add(1, std::memory_order_acq_rel);
        }
        copy_.reset();
        Bump(ep_->c.retained);
        ep_->DropOutstanding();
    }

private:
    std::shared_ptr<SubEndpoint> ep_;
    dma_broker::ChunkRef ref_;
    bool chunkHeld_;
    std::shared_ptr<std::vector<uint8_t>> copy_;
    DeviceFrameView view_;
    std::atomic<bool> done_{false};
};
} // namespace internal

using LeaseState = internal::DeviceFrameLeaseState;

const char* DeviceMemoryDomainName(DeviceMemoryDomain domain) noexcept
{
    return domain == DeviceMemoryDomain::NPU_HBM ? "npu_hbm" : "cpu_shm";
}

DeviceFrameLease::~DeviceFrameLease()
{
    Release();
}

DeviceFrameLease::DeviceFrameLease(DeviceFrameLease&& other) noexcept : state_(std::move(other.state_)) {}

DeviceFrameLease& DeviceFrameLease::operator=(DeviceFrameLease&& other) noexcept
{
    if (this != &other) {
        Release();
        state_ = std::move(other.state_);
    }
    return *this;
}

const DeviceFrameView& DeviceFrameLease::View() const noexcept
{
    static const DeviceFrameView kEmpty{};
    return state_ ? state_->View() : kEmpty;
}

void DeviceFrameLease::Release() noexcept
{
    if (!state_) {
        return;
    }
    state_->Release();
    state_.reset();
}

void DeviceFrameLease::Retain() noexcept
{
    if (!state_) {
        return;
    }
    state_->Retain();
    state_.reset();
}

namespace {

using DispatchThreadId = std::shared_ptr<std::atomic<std::thread::id>>;

// Subscription handle returned to the dispatcher / AttachDeviceFrames users.
// Co-owns everything it touches, so it may outlive the driver.
class DmaBrokerSubscriptionHandle final : public core_transport::LoanedSubscriptionHandle {
public:
    DmaBrokerSubscriptionHandle(std::shared_ptr<SubEndpoint> ep, DispatchThreadId dispatchThreadId)
        : ep_(std::move(ep)), dispatchThreadId_(std::move(dispatchThreadId))
    {}
    ~DmaBrokerSubscriptionHandle() override { Stop(); }

    // seq_cst pairs with the in_callback increment before the stopped check in
    // Drain: either the dispatcher sees stopped, or Close sees the delivery.
    void Stop() noexcept override { ep_->stopped.store(true); }

    bool Close(std::chrono::milliseconds timeout) noexcept override
    {
        Stop();
        if (dispatchThreadId_->load() == std::this_thread::get_id()) {
            // Cannot wait for our own callback; report the current state.
            return ep_->outstanding.load() == 0 && ep_->inCallback.load() <= 1;
        }
        return ep_->WaitQuiescent(timeout, 0);
    }

private:
    std::shared_ptr<SubEndpoint> ep_;
    DispatchThreadId dispatchThreadId_;
};

} // namespace

// ---------------------------------------------------------------------------
// Publisher endpoint: one broker publisher per IBMW topic.
// ---------------------------------------------------------------------------
struct PubEndpoint {
    std::string topic;
    std::string msgType;
    DmaBrokerTransportDriver::TopicOptions cfg;
    DmaBrokerTransportDriver::Framing framing = DmaBrokerTransportDriver::Framing::IBMW;
    dma_broker::RegistrationResult reg;
    size_t alignment = 1;
    size_t sizeHint = 0;

    std::mutex mutex;
    std::unique_ptr<dma_broker::Publisher> pub; // guarded by mutex
    bool closed = false;                        // guarded by mutex
    uint64_t sequence = 0;                      // guarded by mutex

    // Loans handed to users plus Send calls in flight.
    std::atomic<size_t> loansOutstanding{0};
    std::atomic<uint64_t> published{0};
    std::atomic<uint64_t> loanFailures{0};
    std::atomic<uint64_t> publishFailures{0};
    std::atomic<uint64_t> cancelled{0};
};

struct PublisherLoanToken {
    std::shared_ptr<PubEndpoint> ep;
    dma_broker::ChunkHeader* chunk = nullptr;
    uint32_t totalSize = 0;
    uint8_t* body = nullptr; // first byte after the ibmw header (or payload base)
};

// ---------------------------------------------------------------------------
// Impl
// ---------------------------------------------------------------------------
struct DmaBrokerTransportDriver::Impl {
    enum class State : uint32_t { K_PRE_INIT, K_INIT, K_START, K_SHUTDOWN };

    explicit Impl(DmaBrokerTransportDriver* owner) : self(owner) {}

    DmaBrokerTransportDriver* self;
    Options options;
    std::atomic<State> state{State::K_PRE_INIT};
    mutable std::mutex lifecycleMutex;
    // Written under lifecycleMutex; read lock-free by the publish gate.
    std::atomic<bool> shutdownStarted{false};
    const core_transport::TransportCatalog* catalog = nullptr;

    std::unique_ptr<dma_broker::Runtime> runtime;
    uint32_t nodeId = dma_broker::INVALID_NODE_ID;
    std::string shmName;
    std::unique_ptr<dma_broker::WaitSet> waitset;

    // Registration happens in Init; containers are frozen at Start.
    std::vector<std::shared_ptr<SubEndpoint>> endpoints;
    std::unordered_map<std::string, std::shared_ptr<SubEndpoint>> typedEndpoints; // topic|msg_type
    std::unordered_map<std::string, std::shared_ptr<PubEndpoint>> publishers;     // topic

    std::thread dispatchThread;
    std::atomic<bool> stopDispatch{false};
    DispatchThreadId dispatchThreadId = std::make_shared<std::atomic<std::thread::id>>();
    std::mutex dispatchStopMutex; // serializes StopDispatch callers
    std::mutex dispatchExitMutex;
    std::condition_variable dispatchExitCv;
    bool dispatchExited = true; // guarded by dispatchExitMutex

    // ----- helpers -----

    TopicOptions ResolveTopic(std::string_view topic, std::string_view msgType) const
    {
        TopicOptions cfg;
        const auto bare = StripLeadingSlash(topic);
        for (const auto& item : options.topics) {
            if (StripLeadingSlash(item.topic) == bare) {
                cfg = item;
                break;
            }
        }
        cfg.topic = std::string(topic);
        if (cfg.brokerTopic.empty()) {
            cfg.brokerTopic = std::string(bare);
        }
        cfg.brokerTopic = std::string(StripLeadingSlash(cfg.brokerTopic));
        if (cfg.queueCapacity == 0) {
            cfg.queueCapacity = options.queueCapacity;
        }
        if (cfg.rosType.empty()) {
            auto topicConfig = runtime->GetTopicConfig(cfg.brokerTopic);
            if (!topicConfig.hasError && !topicConfig.rosType.empty()) {
                cfg.rosType = topicConfig.rosType;
            } else {
                cfg.rosType = RosTypeFromMsgType(msgType);
            }
        }
        return cfg;
    }

    // Resolves the wire framing for `cfg` used through a path whose natural
    // framing is `usage`. One broker topic carries a single framing per
    // process; mixing would make receivers misinterpret chunks. Only
    // successfully registered endpoints are consulted, so a rejected
    // registration leaves no trace.
    bool ResolveFraming(const TopicOptions& cfg, Framing usage, Framing& out) const
    {
        const Framing framing = cfg.framing == Framing::AUTO ? usage : cfg.framing;
        auto conflict = [&cfg, &framing](Framing existing) {
            MW_ERROR(
                "dma_broker: topic '{}' already uses {} framing; refusing {} framing. "
                "Set topics[].framing explicitly.",
                cfg.brokerTopic, FramingName(existing), FramingName(framing));
            return false;
        };
        for (const auto& ep : endpoints) {
            if (ep->cfg.brokerTopic == cfg.brokerTopic && ep->framing != framing) {
                return conflict(ep->framing);
            }
        }
        for (const auto& [topic, ep] : publishers) {
            if (ep->cfg.brokerTopic == cfg.brokerTopic && ep->framing != framing) {
                return conflict(ep->framing);
            }
        }
        out = framing;
        return true;
    }

    static dma_broker::QosProfile MakeQos(uint64_t depth) noexcept
    {
        dma_broker::QosProfile qos{};
        qos.history = QOS_HISTORY_KEEP_LAST;
        qos.reliability = QOS_RELIABILITY_RELIABLE;
        qos.durability = QOS_DURABILITY_VOLATILE;
        qos.depth = depth;
        return qos;
    }

    bool CheckInitState(std::string_view what) const
    {
        if (shutdownStarted) {
            return false;
        }
        if (state.load() != State::K_INIT) {
            MW_ERROR("dma_broker: {} is only allowed in Init state.", what);
            return false;
        }
        return true;
    }

    bool RegisterSubscriberEndpoint(const std::shared_ptr<SubEndpoint>& ep)
    {
        dma_broker::SubscriberRegistrationRequest request{};
        request.runtimeId = runtime->GetRuntimeId();
        request.nodeId = nodeId;
        request.service = dma_broker::MakeServiceDescription(ep->cfg.rosType, ep->cfg.brokerTopic,
                                                             dma_broker::InterfaceSource::RMW_DMA);
        request.options.queueCapacity = ep->cfg.queueCapacity;
        request.options.subscribeOnCreate = 1;
        request.qos = MakeQos(ep->cfg.queueCapacity);
        ep->reg = runtime->RegisterSubscriber(request);
        if (ep->reg.hasError) {
            MW_ERROR("dma_broker: register subscriber topic '{}' (ros_type '{}') failed: {}", ep->cfg.brokerTopic,
                     ep->cfg.rosType, ep->reg.error);
            return false;
        }
        auto rollback = [this, &ep](std::string_view reason) {
            MW_ERROR("dma_broker: subscriber topic '{}' rejected: {}", ep->cfg.brokerTopic, reason);
            ep->sub.reset();
            std::string ignored;
            (void)runtime->UnregisterSubscriber(ep->reg.id, ignored);
            return false;
        };
        if (!DomainSatisfies(ep->reg.payloadMemoryDomain, ep->cfg.memoryDomain)) {
            return rollback(fmt::format("pool memory domain is {}, topic requires {}",
                                        DomainName(ep->reg.payloadMemoryDomain),
                                        RequirementName(ep->cfg.memoryDomain)));
        }
        if (ep->cfg.payloadSize != 0 && ep->reg.maxPayloadSize != 0 && ep->cfg.payloadSize > ep->reg.maxPayloadSize) {
            return rollback(fmt::format("payload_size {} exceeds pool max payload {}", ep->cfg.payloadSize,
                                        ep->reg.maxPayloadSize));
        }
        if (!shmName.empty() && !ep->reg.shmName.empty() && ep->reg.shmName != shmName) {
            return rollback(fmt::format("broker shm '{}' differs from '{}'", ep->reg.shmName, shmName));
        }
        ep->sub = std::make_unique<dma_broker::Subscriber>(*runtime, ep->reg);
        if (!ep->sub->IsValid()) {
            return rollback(fmt::format("open failed: {}", ep->sub->Error()));
        }
        if (shmName.empty()) {
            shmName = ep->reg.shmName;
        }

        return true;
    }

    std::shared_ptr<SubEndpoint> CreateSubEndpoint(EndpointKind kind, std::string_view topic, std::string_view msgType,
                                                   Framing usage)
    {
        if (endpoints.size() >= MAX_ENDPOINTS) {
            MW_ERROR("dma_broker: at most {} subscriptions per driver are supported.", MAX_ENDPOINTS);
            return nullptr;
        }
        auto ep = std::make_shared<SubEndpoint>();
        ep->kind = kind;
        ep->topic = std::string(topic);
        ep->msgType = std::string(msgType);
        ep->cfg = ResolveTopic(topic, msgType);
        ep->heldBudget = options.brokerMaxHeld - 1;
        if (!ResolveFraming(ep->cfg, usage, ep->framing)) {
            return nullptr;
        }

        if (!RegisterSubscriberEndpoint(ep)) {
            return nullptr;
        }

        ep->waitSetIndex = static_cast<uint32_t>(endpoints.size()) + 1; // 0 = wake trigger
        endpoints.push_back(ep);
        MW_INFO("dma_broker: {} subscriber '{}' -> broker '{}' ros_type '{}' domain {} framing {} max_payload {}",
                KindName(kind), ep->topic, ep->cfg.brokerTopic, ep->cfg.rosType,
                DomainName(ep->reg.payloadMemoryDomain), FramingName(ep->framing), ep->reg.maxPayloadSize);
        return ep;
    }

    // Undoes the CreateSubEndpoint that produced `ep` (the last endpoint).
    void DropLastEndpoint(const std::shared_ptr<SubEndpoint>& ep) noexcept
    {
        std::string ignored;
        ep->sub.reset();
        (void)runtime->UnregisterSubscriber(ep->reg.id, ignored);
        endpoints.pop_back();
    }

    // Contracts that hold for every registration on a publisher.
    bool CheckPublisherUsage(const PubEndpoint& ep, Framing usage, size_t sizeHint) const
    {
        if (ep.framing == Framing::RAW && usage == Framing::IBMW) {
            MW_ERROR("dma_broker: topic '{}' is published raw; typed Send needs ibmw framing.", ep.topic);
            return false;
        }
        if (ep.cfg.payloadSize != 0 && sizeHint != 0 && ep.framing == Framing::RAW && sizeHint != ep.cfg.payloadSize) {
            MW_ERROR("dma_broker: topic '{}' payload_size contract is {}, publisher registers {}.", ep.topic,
                     ep.cfg.payloadSize, sizeHint);
            return false;
        }
        if (ep.reg.maxPayloadSize != 0 && sizeHint > ep.reg.maxPayloadSize) {
            MW_ERROR("dma_broker: topic '{}' size hint {} exceeds pool max payload {}.", ep.topic, sizeHint,
                     ep.reg.maxPayloadSize);
            return false;
        }
        return true;
    }

    bool RegisterPublisherEndpoint(const std::shared_ptr<PubEndpoint>& ep, size_t sizeHint)
    {
        dma_broker::PublisherRegistrationRequest request{};
        request.runtimeId = runtime->GetRuntimeId();
        request.nodeId = nodeId;
        request.service = dma_broker::MakeServiceDescription(ep->cfg.rosType, ep->cfg.brokerTopic,
                                                             dma_broker::InterfaceSource::RMW_DMA);
        request.options.historyCapacity = 0;
        request.options.offerOnCreate = 1;
        request.qos = MakeQos(ep->cfg.queueCapacity);
        ep->reg = runtime->RegisterPublisher(request);
        if (ep->reg.hasError) {
            MW_ERROR("dma_broker: register publisher topic '{}' (ros_type '{}') failed: {}", ep->cfg.brokerTopic,
                     ep->cfg.rosType, ep->reg.error);
            return false;
        }
        auto rollback = [this, &ep](std::string_view reason) {
            MW_ERROR("dma_broker: publisher topic '{}' rejected: {}", ep->cfg.brokerTopic, reason);
            ep->pub.reset();
            std::string ignored;
            (void)runtime->UnregisterPublisher(ep->reg.publisherId, ignored);
            return false;
        };
        // Same rule as rmw_dma_cpp: CPU writers only; HBM pools are filled by
        // the FPGA/QDMA producer.
        if (ep->reg.payloadMemoryDomain != dma_broker::PayloadMemoryDomain::CPU_SHM) {
            return rollback("IBMW publishers require a CPU DDR pool; HBM pools are device-written");
        }
        if (!DomainSatisfies(ep->reg.payloadMemoryDomain, ep->cfg.memoryDomain)) {
            return rollback(fmt::format("topic requires {}", RequirementName(ep->cfg.memoryDomain)));
        }
        if (ep->reg.maxPayloadSize != 0 && sizeHint > ep->reg.maxPayloadSize) {
            return rollback(fmt::format("size hint {} exceeds pool max payload {}", sizeHint, ep->reg.maxPayloadSize));
        }
        ep->pub = std::make_unique<dma_broker::Publisher>(*runtime, ep->reg, ep->cfg.brokerTopic);
        if (!ep->pub->IsValid()) {
            return rollback(fmt::format("open failed: {}", ep->pub->Error()));
        }

        return true;
    }

    std::shared_ptr<PubEndpoint> EnsurePublisher(std::string_view topic, std::string_view msgType, Framing usage,
                                                 size_t sizeHint, size_t alignment)
    {
        auto itr = publishers.find(std::string(topic));
        if (itr != publishers.end()) {
            const auto& ep = itr->second;
            if (ep->msgType != msgType) {
                MW_ERROR("dma_broker: topic '{}' already published as '{}', refusing '{}'.", topic, ep->msgType,
                         msgType);
                return nullptr;
            }
            const Framing wanted = ep->cfg.framing == Framing::AUTO ? usage : ep->cfg.framing;
            if (wanted != ep->framing) {
                MW_ERROR("dma_broker: topic '{}' publisher uses {} framing; refusing {}.", topic,
                         FramingName(ep->framing), FramingName(wanted));
                return nullptr;
            }
            if (!CheckPublisherUsage(*ep, usage, sizeHint)) {
                return nullptr;
            }
            ep->sizeHint = std::max(ep->sizeHint, sizeHint);
            ep->alignment = std::max(ep->alignment, alignment);
            return ep;
        }

        auto ep = std::make_shared<PubEndpoint>();
        ep->topic = std::string(topic);
        ep->msgType = std::string(msgType);
        ep->cfg = ResolveTopic(topic, msgType);
        ep->sizeHint = sizeHint;
        ep->alignment = std::max<size_t>(alignment, 1);
        if (!ResolveFraming(ep->cfg, usage, ep->framing)) {
            return nullptr;
        }
        if (!CheckPublisherUsage(*ep, usage, sizeHint)) {
            return nullptr;
        }

        if (!RegisterPublisherEndpoint(ep, sizeHint)) {
            return nullptr;
        }

        MW_INFO("dma_broker: publisher '{}' -> broker '{}' ros_type '{}' framing {} max_payload {}", ep->topic,
                ep->cfg.brokerTopic, ep->cfg.rosType, FramingName(ep->framing), ep->reg.maxPayloadSize);
        publishers.emplace(ep->topic, ep);
        return ep;
    }

    // Lock-free: `publishers` is frozen once the driver has started.
    std::shared_ptr<PubEndpoint> FindPublisher(std::string_view topic) const
    {
        auto itr = publishers.find(std::string(topic));
        return itr == publishers.end() ? nullptr : itr->second;
    }

    // ----- receive -----

    void ConfigureDispatchThread()
    {
        if (!options.dispatchThreadName.empty()) {
            runtime::core::util::SetNameForCurrentThread(options.dispatchThreadName);
        }
        if (!options.dispatchThreadBindCpu.empty()) {
            runtime::core::util::BindCpuForCurrentThread(options.dispatchThreadBindCpu);
        }
        if (!options.dispatchThreadSchedPolicy.empty()) {
            runtime::core::util::SetCpuSchedForCurrentThread(options.dispatchThreadSchedPolicy);
        }
    }

    void DispatchLoop()
    {
        dispatchThreadId->store(std::this_thread::get_id());
        try {
            ConfigureDispatchThread();
        } catch (const std::exception& e) {
            MW_WARN("dma_broker: dispatch thread configuration failed: {}", e.what());
        }
        std::array<dma_broker::WaitNotification, dma_broker::MAX_WAITSET_ATTACHMENTS> notes{};
        while (!stopDispatch.load(std::memory_order_acquire)) {
            const uint32_t count =
                waitset->Wait(options.waitTimeoutMs, notes.data(), static_cast<uint32_t>(notes.size()));
            bool backoff = false;
            for (uint32_t ii = 0; ii < count && !stopDispatch.load(std::memory_order_acquire); ++ii) {
                const auto& note = notes[ii];
                if (note.kind == dma_broker::WaitNotificationKind::USER_TRIGGER) {
                    (void)waitset->ConsumeUserNotification(WAKE_TRIGGER_ID, WAKE_TRIGGER_INDEX);
                    continue;
                }
                if (note.kind != dma_broker::WaitNotificationKind::SUBSCRIBER_HAS_DATA) {
                    continue;
                }
                if (note.index == 0 || note.index > endpoints.size()) {
                    continue;
                }
                backoff |= Drain(endpoints[note.index - 1]);
            }
            // WaitSet is level triggered: a subscriber blocked by the held-chunk
            // limit stays active, so yield instead of spinning.
            if (backoff) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        dispatchThreadId->store(std::thread::id{});
        std::lock_guard<std::mutex> lock(dispatchExitMutex);
        dispatchExited = true;
        dispatchExitCv.notify_all();
    }

    struct CallbackScope {
        // seq_cst increment, paired with the seq_cst `stopped` store in Stop().
        explicit CallbackScope(SubEndpoint& endpoint) : ep(endpoint) { ep.inCallback.fetch_add(1); }
        ~CallbackScope()
        {
            ep.inCallback.fetch_sub(1);
            ep.NoteQuiesce();
        }
        SubEndpoint& ep;
    };

    void ReportHeldLimit(SubEndpoint& ep)
    {
        Bump(ep.c.takeHeldLimit);
        // Our own leases never fill the broker's held slots (one is kept
        // free), so hitting the limit means the broker's limit is lower.
        if (ep.outstanding.load() + ep.retainedHeld.load() <= ep.heldBudget && !ep.heldLimitReported.exchange(true)) {
            MW_ERROR(
                "dma_broker: broker held-chunk limit on '{}' is lower than broker_max_held {}; "
                "fix the driver option to match the broker's default_max_held_per_subscriber.",
                ep.topic, options.brokerMaxHeld);
        }
    }

    void DeliverTakenChunk(const std::shared_ptr<SubEndpoint>& ep, const dma_broker::SubscriberTakeResult& take,
                           bool contiguous, uint64_t takeBegin, uint64_t takeEnd)
    {
        // Counted before checking `stopped` so Close() either observes this
        // delivery or this delivery observes Stop().
        CallbackScope scope(*ep);
        TakenChunk chunk(ep, take.ref);
        if (ep->stopped.load()) {
            return;
        }
        try {
            Deliver(chunk, take, contiguous, takeBegin, takeEnd);
        } catch (const std::exception& e) {
            MW_WARN("dma_broker: delivery on '{}' threw: {}", ep->topic, e.what());
        } catch (...) {
            MW_WARN("dma_broker: delivery on '{}' threw an unknown exception.", ep->topic);
        }
    }

    // Returns true when the endpoint could not be drained (needs back-off).
    bool Drain(const std::shared_ptr<SubEndpoint>& ep)
    {
        size_t malformed = 0;
        for (size_t taken = 0; taken < MAX_TAKES_PER_NOTIFICATION; ++taken) {
            if (stopDispatch.load(std::memory_order_acquire)) {
                return false;
            }
            dma_broker::SubscriberTakeResult take;
            bool contiguous = false;
            const uint64_t takeBegin = MonotonicNs();
            {
                std::lock_guard<std::mutex> lock(ep->takeMutex);
                if (ep->closed || !ep->sub) {
                    return false;
                }
                take = ep->sub->TryTake();
                if (take.error == dma_broker::SubscriberTakeError::OK) {
                    contiguous = ep->sub->IsPayloadContiguous(take.ref);
                }
            }
            const uint64_t takeEnd = MonotonicNs();
            switch (take.error) {
                case dma_broker::SubscriberTakeError::OK:
                    break;
                case dma_broker::SubscriberTakeError::TIMEOUT:
                    return false; // queue drained
                case dma_broker::SubscriberTakeError::TOO_MANY_CHUNKS_HELD:
                    ReportHeldLimit(*ep);
                    return true;
                case dma_broker::SubscriberTakeError::MALFORMED_DATA:
                    Bump(ep->c.takeErrors);
                    if (++malformed >= MAX_MALFORMED_PER_DRAIN) {
                        return true;
                    }
                    continue;
                default:
                    Bump(ep->c.takeErrors);
                    return true;
            }
            DeliverTakenChunk(ep, take, contiguous, takeBegin, takeEnd);
        }
        return false;
    }

    void Deliver(TakenChunk& chunk, const dma_broker::SubscriberTakeResult& take, bool contiguous, uint64_t takeBegin,
                 uint64_t takeEnd)
    {
        switch (chunk.ep->kind) {
            case EndpointKind::K_TYPED:
                DeliverTyped(chunk, take, contiguous);
                return;
            case EndpointKind::K_LOANED:
            case EndpointKind::K_RETAINED:
                DeliverLoaned(chunk, take, contiguous);
                return;
            case EndpointKind::K_DEVICE_FRAME:
                DeliverDeviceFrame(chunk, take, contiguous, takeBegin, takeEnd);
                return;
        }
    }

    // Resolves a CPU-readable view of the chunk payload. Returns false (counted)
    // when the payload cannot be used; `chunk` then still owns the chunk. With
    // copy fallback the chunk is returned and `copy` owns the bytes.
    bool CpuView(TakenChunk& chunk, const dma_broker::SubscriberTakeResult& take, bool contiguous,
                 std::shared_ptr<std::vector<uint8_t>>& copy, const uint8_t*& data, size_t& size)
    {
        auto& ep = *chunk.ep;
        if (!take.payload.CanCpuAccessDirectly() || take.ref.payloadSize > take.payload.capacityBytes) {
            Bump(ep.c.dropInvalid);
            return false;
        }
        size = take.ref.payloadSize;
        if (contiguous) {
            data = static_cast<const uint8_t*>(take.payload.payloadAddress);
            return true;
        }
        if (!ep.cfg.allowCopyFallback) {
            Bump(ep.c.dropNonContiguous);
            return false;
        }
        copy = std::make_shared<std::vector<uint8_t>>(size);
        std::string error;
        bool ok = false;
        {
            std::lock_guard<std::mutex> lock(ep.takeMutex);
            ok = !ep.closed && ep.sub && ep.sub->Read(copy->data(), copy->size(), take, error);
        }
        chunk.ReturnChunkNow();
        if (!ok) {
            Bump(ep.c.takeErrors);
            return false;
        }
        Bump(ep.c.copied);
        data = copy->data();
        return true;
    }

    static void FillReceiveMeta(ibmw::transport::Context& ctx, const dma_broker::SubscriberTakeResult& take)
    {
        ctx.SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, DRIVER_NAME);
        if (ctx.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ).empty()) {
            ctx.SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_SEQ, std::to_string(take.ref.sequence));
        }
        if (take.publishTaiNs != 0 && ctx.GetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP).empty()) {
            ctx.SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_PUB_TIMESTAMP, std::to_string(take.publishTaiNs));
        }
    }

    void DeliverTyped(TakenChunk& chunk, const dma_broker::SubscriberTakeResult& take, bool contiguous)
    {
        auto& ep = *chunk.ep;
        std::shared_ptr<std::vector<uint8_t>> copy;
        const uint8_t* data = nullptr;
        size_t size = 0;
        if (!CpuView(chunk, take, contiguous, copy, data, size)) {
            return;
        }

        auto ctx = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);
        std::string serializationType;
        const uint8_t* payload = data;
        size_t payloadSize = size;
        if (ep.framing == Framing::IBMW) {
            auto frame = internal::DecodeFrame(data, size);
            if (!frame) {
                Bump(ep.c.dropInvalid);
                MW_WARN("dma_broker: discard malformed ibmw frame on '{}' (size {}).", ep.topic, size);
                return;
            }
            serializationType = std::string(frame->serializationType);
            for (const auto& [key, val] : frame->ctxMeta) {
                ctx->SetMetaValue(key, val);
            }
            payload = frame->payload;
            payloadSize = frame->payloadSize;
        } else {
            serializationType = ep.cfg.serializationType;
        }
        ctx->SetSerializationType(serializationType);
        FillReceiveMeta(*ctx, take);

        // Deserialization is synchronous inside DoMessageCallback, so `chunk`
        // returns the chunk right after it (also when it throws).
        ep.handlerTool->DoMessageCallback(ctx, serializationType, static_cast<const void*>(payload), payloadSize);
        if (!copy) {
            Bump(ep.c.zeroCopy);
        }
        Bump(ep.c.delivered);
    }

    // Claims a lease slot. Retained chunks keep occupying broker held slots, so
    // they count against the held budget too.
    static bool AcquireOutstanding(TakenChunk& chunk) noexcept
    {
        auto& ep = *chunk.ep;
        size_t current = ep.outstanding.load(std::memory_order_acquire);
        do {
            if (current >= ep.maxOutstanding ||
                current + ep.retainedHeld.load(std::memory_order_acquire) >= ep.heldBudget) {
                Bump(ep.c.dropOutstandingLimit);
                return false;
            }
        } while (!ep.outstanding.compare_exchange_weak(current, current + 1, std::memory_order_acq_rel));
        chunk.counted = true;
        uint64_t seen = ep.c.maxOutstandingSeen.load(std::memory_order_relaxed);
        while (current + 1 > seen &&
               !ep.c.maxOutstandingSeen.compare_exchange_weak(seen, current + 1, std::memory_order_relaxed)) {
        }
        return true;
    }

    void DeliverLoaned(TakenChunk& chunk, const dma_broker::SubscriberTakeResult& take, bool contiguous)
    {
        auto& ep = *chunk.ep;
        if (!AcquireOutstanding(chunk)) {
            return;
        }
        std::shared_ptr<std::vector<uint8_t>> copy;
        const uint8_t* data = nullptr;
        size_t size = 0;
        if (!CpuView(chunk, take, contiguous, copy, data, size)) {
            return;
        }

        ibmw::transport::Context ctx(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);
        const uint8_t* payload = data;
        size_t payloadSize = size;
        bool valid = true;
        if (ep.framing == Framing::IBMW) {
            auto frame = internal::DecodeFrame(data, size);
            valid = frame.has_value();
            if (valid) {
                ctx.SetSerializationType(frame->serializationType);
                for (const auto& [key, val] : frame->ctxMeta) {
                    ctx.SetMetaValue(key, val);
                }
                payload = frame->payload;
                payloadSize = frame->payloadSize;
            }
        }
        if (valid && ep.cfg.payloadSize != 0 && payloadSize != ep.cfg.payloadSize) {
            valid = false;
        }
        if (!valid) {
            Bump(ep.c.dropInvalid);
            return;
        }
        FillReceiveMeta(ctx, take);

        // The lease owns the chunk (or the copy) from here on; dropping the
        // release closure without calling it releases as well.
        auto state =
            std::make_shared<LeaseState>(chunk.ep, take.ref, chunk.chunkHeld, std::move(copy), DeviceFrameView{});
        if (chunk.chunkHeld) {
            Bump(ep.c.zeroCopy);
        }
        chunk.Disarm();
        Bump(ep.c.delivered);
        ep.loanedCallback(ctx.NativeHandle(), payload, payloadSize, [state] { state->Release(); });
    }

    static bool MatchesDeviceFrameDomain(DeviceFrameOptions::Domain required,
                                         dma_broker::PayloadMemoryDomain actual) noexcept
    {
        using Domain = DeviceFrameOptions::Domain;
        return (required != Domain::NPU_HBM || actual == dma_broker::PayloadMemoryDomain::NPU_HBM) &&
               (required != Domain::CPU_SHM || actual == dma_broker::PayloadMemoryDomain::CPU_SHM);
    }

    static std::string DeviceFrameRegistrationError(const SubEndpoint& ep, const DeviceFrameOptions& options)
    {
        if (ep.framing != Framing::RAW) {
            return "device frames require raw framing";
        }
        const auto domain = ep.reg.payloadMemoryDomain;
        if (!MatchesDeviceFrameDomain(options.requiredDomain, domain)) {
            return fmt::format("pool domain is {}", DomainName(domain));
        }
        if (options.requiredDeviceId != UINT32_MAX && ep.reg.deviceId != options.requiredDeviceId) {
            return fmt::format("pool device_id is {}, required {}", ep.reg.deviceId, options.requiredDeviceId);
        }
        const uint64_t fieldEnd = static_cast<uint64_t>(options.fieldOffset) + options.fieldBytes;
        if (ep.reg.maxPayloadSize != 0 && fieldEnd > ep.reg.maxPayloadSize) {
            return fmt::format("field [{}, {}) exceeds pool max payload {}", options.fieldOffset, fieldEnd,
                               ep.reg.maxPayloadSize);
        }
        return {};
    }

    static DeviceFrameView MakeDeviceFrameView(const dma_broker::SubscriberTakeResult& take,
                                               const DeviceFrameOptions& opts, uint64_t fieldBytes, uint64_t takeBegin,
                                               uint64_t takeEnd) noexcept
    {
        const auto& info = take.payload;
        DeviceFrameView view;
        view.address = static_cast<const uint8_t*>(info.payloadAddress) + opts.fieldOffset;
        view.bytes = static_cast<size_t>(fieldBytes);
        view.memoryDomain = info.payloadMemoryDomain == dma_broker::PayloadMemoryDomain::NPU_HBM
                                ? DeviceMemoryDomain::NPU_HBM
                                : DeviceMemoryDomain::CPU_SHM;
        view.deviceId = info.deviceId;
        view.sequence = take.ref.sequence;
        view.publishTaiNs = take.publishTaiNs;
        view.queuePushNs = take.ref.queuePushNs;
        view.waitsetNotifyNs = take.ref.waitsetNotifyNs;
        view.takeBeginNs = takeBegin;
        view.takeEndNs = takeEnd;
        view.chunkId = take.ref.chunkId;
        view.chunkGeneration = take.ref.generation;
        view.payloadSize = take.ref.payloadSize;

        return view;
    }

    void DeliverDeviceFrame(TakenChunk& chunk, const dma_broker::SubscriberTakeResult& take, bool contiguous,
                            uint64_t takeBegin, uint64_t takeEnd)
    {
        auto& ep = *chunk.ep;
        const auto& opts = ep.deviceOptions;
        const auto& info = take.payload;
        const uint64_t payloadSize = take.ref.payloadSize;
        const uint64_t fieldBytes = opts.fieldBytes != 0
                                        ? opts.fieldBytes
                                        : (payloadSize > opts.fieldOffset ? payloadSize - opts.fieldOffset : 0);
        bool valid = info.HasPayloadAddress() && fieldBytes != 0 && opts.fieldOffset <= payloadSize &&
                     fieldBytes <= payloadSize - opts.fieldOffset && payloadSize <= info.capacityBytes;
        if (valid && opts.requiredDeviceId != UINT32_MAX && info.deviceId != opts.requiredDeviceId) {
            valid = false;
        }
        valid = valid && MatchesDeviceFrameDomain(opts.requiredDomain, info.payloadMemoryDomain);
        if (!valid) {
            Bump(ep.c.dropInvalid);
            return;
        }
        if (!contiguous) {
            Bump(ep.c.dropNonContiguous);
            return;
        }
        if (!AcquireOutstanding(chunk)) {
            return;
        }

        const auto view = MakeDeviceFrameView(take, opts, fieldBytes, takeBegin, takeEnd);
        auto state = std::make_shared<LeaseState>(chunk.ep, take.ref, true, nullptr, view);
        chunk.Disarm();
        Bump(ep.c.zeroCopy);
        Bump(ep.c.delivered);
        ep.deviceCallback(DeviceFrameLease(std::move(state)));
    }

    std::unique_ptr<core_transport::LoanedSubscriptionHandle> MakeHandle(std::shared_ptr<SubEndpoint> ep)
    {
        return std::make_unique<DmaBrokerSubscriptionHandle>(std::move(ep), dispatchThreadId);
    }

    // ----- lifecycle -----

    // Stops and joins the dispatch thread. With a timeout, returns false (and
    // keeps the thread joinable for a retry) when a callback is still running.
    // Never joins from the dispatch thread itself.
    bool StopDispatch(std::optional<std::chrono::milliseconds> timeout) noexcept
    {
        std::lock_guard<std::mutex> guard(dispatchStopMutex);
        if (!dispatchThread.joinable()) {
            return true;
        }
        if (dispatchThread.get_id() == std::this_thread::get_id()) {
            return false;
        }
        stopDispatch.store(true, std::memory_order_release);
        if (waitset) {
            (void)waitset->TriggerUserNotification(WAKE_TRIGGER_ID, WAKE_TRIGGER_INDEX);
        }
        {
            std::unique_lock<std::mutex> lock(dispatchExitMutex);
            if (timeout) {
                if (!dispatchExitCv.wait_for(lock, *timeout, [this] { return dispatchExited; })) {
                    return false;
                }
            } else {
                dispatchExitCv.wait(lock, [this] { return dispatchExited; });
            }
        }
        dispatchThread.join();
        return true;
    }

    bool WaitAllQuiescent(std::chrono::steady_clock::time_point deadline) noexcept
    {
        for (const auto& ep : endpoints) {
            const auto now = std::chrono::steady_clock::now();
            const auto left = now >= deadline ? std::chrono::milliseconds(0)
                                              : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            if (!ep->WaitQuiescent(left, 0)) {
                MW_WARN("dma_broker: subscription '{}' still has {} outstanding lease(s).", ep->topic,
                        ep->outstanding.load());
                return false;
            }
        }
        for (const auto& [topic, ep] : publishers) {
            while (ep->loansOutstanding.load(std::memory_order_acquire) != 0) {
                if (std::chrono::steady_clock::now() >= deadline) {
                    MW_WARN("dma_broker: publisher '{}' still has {} outstanding loan(s).", topic,
                            ep->loansOutstanding.load());
                    return false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return true;
    }

    // Destroys broker resources; the dispatch thread must already be stopped.
    // Endpoints that still hold chunks or loans (outstanding or retained
    // leases, publisher loans) are deliberately leaked (never destroyed)
    // together with the runtime: late releases then still reach a live subscriber, retained
    // chunks stay valid, and the broker reclaims them when the process exits.
    // Idle endpoints are always closed and unregistered.
    void Teardown() noexcept
    {
        auto subBusy = [](const SubEndpoint& ep) { return ep.outstanding.load() + ep.retainedHeld.load() != 0; };
        size_t busy = 0;
        std::string error;
        for (const auto& ep : endpoints) {
            if (subBusy(*ep)) {
                ++busy;
                MW_ERROR(
                    "dma_broker: subscription '{}' still holds {} lease(s) and {} retained chunk(s); leaking it "
                    "until process exit.",
                    ep->topic, ep->outstanding.load(), ep->retainedHeld.load());
                // Pin the endpoint so its Subscriber is never destroyed (that would
                // let the broker recycle or quarantine retained chunks early).
                new std::shared_ptr<SubEndpoint>(ep);
                continue;
            }
            std::lock_guard<std::mutex> lock(ep->takeMutex);
            ep->closed = true;
            ep->sub.reset();
            if (runtime && !runtime->UnregisterSubscriber(ep->reg.id, error)) {
                MW_WARN("dma_broker: unregister subscriber '{}' failed: {}", ep->topic, error);
            }
        }
        for (const auto& [topic, ep] : publishers) {
            if (ep->loansOutstanding.load() != 0) {
                ++busy;
                MW_ERROR("dma_broker: publisher '{}' still has {} loan(s); leaking it until process exit.", topic,
                         ep->loansOutstanding.load());
                new std::shared_ptr<PubEndpoint>(ep);
                continue;
            }
            std::lock_guard<std::mutex> lock(ep->mutex);
            ep->closed = true;
            ep->pub.reset();
            if (runtime && !runtime->UnregisterPublisher(ep->reg.publisherId, error)) {
                MW_WARN("dma_broker: unregister publisher '{}' failed: {}", topic, error);
            }
        }
        if (busy != 0) {
            (void)waitset.release();
            (void)runtime.release();
            return;
        }
        waitset.reset();
        if (runtime && nodeId != dma_broker::INVALID_NODE_ID) {
            (void)runtime->UnregisterNode(nodeId, error);
        }
        nodeId = dma_broker::INVALID_NODE_ID;
        runtime.reset();
    }

    // ----- publish -----

    // Counts a Send / loan against `ep` and admits it only while the driver is
    // started and not shutting down. The count is taken before the check so
    // TryPrepareShutdown either rejects the call or waits for it.
    class PublishGate {
    public:
        // seq_cst pairs with the shutdownStarted store in TryPrepareShutdown
        // (lock-free, so publishers never contend on lifecycleMutex).
        PublishGate(Impl& impl, std::shared_ptr<PubEndpoint> ep) : ep_(std::move(ep))
        {
            ep_->loansOutstanding.fetch_add(1, std::memory_order_seq_cst);
            admitted_ = !impl.shutdownStarted.load(std::memory_order_seq_cst) && impl.state.load() == State::K_START;
        }
        ~PublishGate()
        {
            if (armed_) {
                ep_->loansOutstanding.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
        PublishGate(const PublishGate&) = delete;
        PublishGate& operator=(const PublishGate&) = delete;

        bool Admitted() const noexcept { return admitted_; }
        // Keeps the count; the matching decrement happens in PublishLoaned /
        // ReleaseLoaned.
        void Keep() noexcept { armed_ = false; }

    private:
        std::shared_ptr<PubEndpoint> ep_;
        bool admitted_ = false;
        bool armed_ = true;
    };

    struct LoanFrameLayout {
        std::string_view serializationType;
        internal::CtxMetaKv metadata;
        size_t headerSize = 0;
    };

    static bool ResolveLoanFrameLayout(const core_transport::TransportInfo& info, size_t requestedSize,
                                       core_transport::LoanMode mode, const ibmw::transport::Context* ctx,
                                       const PubEndpoint& ep, LoanFrameLayout& layout)
    {
        if (mode == core_transport::LoanMode::kPodOnly) {
            if (ep.framing != Framing::RAW) {
                MW_WARN("dma_broker LoanSample: '{}' is not a raw POD topic; call RegisterLoanedPodTopic.",
                        info.topic_name);
                return false;
            }
            if (ep.cfg.payloadSize != 0 && requestedSize != ep.cfg.payloadSize) {
                MW_WARN("dma_broker LoanSample: '{}' requires payload_size {}, got {}.", info.topic_name,
                        ep.cfg.payloadSize, requestedSize);
                return false;
            }
            return true;
        }
        if (mode != core_transport::LoanMode::kCtxMetaThenPayload || ctx == nullptr || ep.framing != Framing::IBMW) {
            return false;
        }
        layout.serializationType = ctx->GetSerializationType();
        if (layout.serializationType.empty()) {
            layout.serializationType = info.msg_type_support_ref.DefaultSerializationType();
        }
        layout.metadata = KvFromMap(ctx->GetMetaKeyVals());
        layout.headerSize = internal::ComputeFrameHeaderSize(layout.serializationType, layout.metadata);
        return layout.headerSize != 0;
    }

    static bool LoanSampleChunk(const std::shared_ptr<PubEndpoint>& ep, const LoanFrameLayout& layout, size_t total,
                                core_transport::LoanMode mode, PublisherLoanToken& token)
    {
        const auto headerSize = layout.headerSize;
        const auto alignment = mode == core_transport::LoanMode::kPodOnly ? ep->alignment : size_t{8};
        auto loan = ep->pub->LoanChunk(
            dma_broker::ChunkSettings{static_cast<uint32_t>(total), static_cast<uint32_t>(alignment)});
        if (loan.error != dma_broker::PublisherLoanError::OK || loan.chunk == nullptr ||
            !loan.payload.CanCpuAccessDirectly()) {
            Bump(ep->loanFailures);
            if (loan.chunk != nullptr) {
                (void)ep->pub->CancelLoan(*loan.chunk);
            }
            return false;
        }
        auto* base = static_cast<uint8_t*>(loan.payload.payloadAddress);
        if (headerSize != 0 &&
            internal::EncodeFrameHeader(base, loan.payload.capacityBytes, static_cast<uint32_t>(total),
                                        layout.serializationType, layout.metadata) != headerSize) {
            (void)ep->pub->CancelLoan(*loan.chunk);
            return false;
        }
        token = PublisherLoanToken{ep, loan.chunk, static_cast<uint32_t>(total), base + headerSize};
        return true;
    }

    struct SerializedChunkRequest {
        const core_transport::TransportInfo& info;
        std::string_view serializationType;
        const internal::CtxMetaKv& metadata;
        const void* message;
        const ibmw::util::BufferArrayView* cached;
        size_t headerSize;
    };

    struct SerializedBody {
        size_t bytes = 0;
        bool ok = false;
        bool outOfMemory = false;
    };

    static size_t CopyCachedBody(const ibmw::util::BufferArrayView& cached, uint8_t* base, size_t offset)
    {
        const auto* buffers = cached.Data();
        const auto begin = offset;
        for (size_t ii = 0; ii < cached.Size(); ++ii) {
            std::memcpy(base + offset, buffers[ii].data, buffers[ii].len);
            offset += buffers[ii].len;
        }
        return offset - begin;
    }

    static SerializedBody WriteSerializedBody(const SerializedChunkRequest& request, uint8_t* base, size_t capacity)
    {
        if (request.cached) {
            return {CopyCachedBody(*request.cached, base, request.headerSize), true, false};
        }
        ibmw::util::FlatBufferArrayAllocator allocator(base + request.headerSize, capacity - request.headerSize);
        ibmw::util::BufferArray bufferArray(allocator.NativeHandle());
        const bool ok = request.info.msg_type_support_ref.Serialize(request.serializationType, request.message,
                                                                    bufferArray.AllocatorNativeHandle(),
                                                                    bufferArray.BufferArrayNativeHandle());
        const bool outOfMemory = !ok && allocator.IsOutOfMemory();
        return {bufferArray.BufferSize(), ok, outOfMemory};
    }

    static bool CompleteSerializedChunk(const std::shared_ptr<PubEndpoint>& endpointPtr,
                                        const SerializedChunkRequest& request, dma_broker::ChunkHeader& chunk,
                                        uint8_t* base, size_t capacity, size_t body, PublisherLoanToken& token)
    {
        auto& ep = *endpointPtr;
        const auto headerSize = request.headerSize;
        const auto serializationType = request.serializationType;
        const auto& kv = request.metadata;
        const size_t total = headerSize + body;
        if (total > capacity || total > std::numeric_limits<uint32_t>::max() ||
            internal::EncodeFrameHeader(base, capacity, static_cast<uint32_t>(total), serializationType, kv) !=
                headerSize) {
            (void)ep.pub->CancelLoan(chunk);
            return false;
        }
        token = PublisherLoanToken{endpointPtr, &chunk, static_cast<uint32_t>(total), base + headerSize};
        return true;
    }

    enum class SerializeAttempt { K_COMPLETE, K_RETRY, K_FAILED };

    static SerializeAttempt TrySerializeChunk(const std::shared_ptr<PubEndpoint>& endpointPtr,
                                              const SerializedChunkRequest& request, size_t maxTotal, size_t& want,
                                              PublisherLoanToken& token)
    {
        auto& ep = *endpointPtr;
        auto loan = ep.pub->LoanChunk(dma_broker::ChunkSettings{static_cast<uint32_t>(want), 8});
        if (loan.error != dma_broker::PublisherLoanError::OK || loan.chunk == nullptr ||
            !loan.payload.CanCpuAccessDirectly()) {
            Bump(ep.loanFailures);
            if (loan.chunk != nullptr) {
                (void)ep.pub->CancelLoan(*loan.chunk);
            }
            MW_WARN("dma_broker: loanChunk({}) on '{}' failed (error {}).", want, ep.topic,
                    static_cast<int>(loan.error));
            return SerializeAttempt::K_FAILED;
        }
        auto* base = static_cast<uint8_t*>(loan.payload.payloadAddress);
        const size_t capacity = static_cast<size_t>(std::min<uint64_t>(loan.payload.capacityBytes, maxTotal));
        SerializedBody body;
        try {
            body = WriteSerializedBody(request, base, capacity);
        } catch (...) {
            (void)ep.pub->CancelLoan(*loan.chunk);
            MW_ERROR("dma_broker: serialize '{}' on '{}' threw.", request.info.msg_type, ep.topic);
            return SerializeAttempt::K_FAILED;
        }
        if (body.ok) {
            const bool completed =
                CompleteSerializedChunk(endpointPtr, request, *loan.chunk, base, capacity, body.bytes, token);
            return completed ? SerializeAttempt::K_COMPLETE : SerializeAttempt::K_FAILED;
        }
        (void)ep.pub->CancelLoan(*loan.chunk);
        if (!body.outOfMemory || capacity >= maxTotal) {
            MW_ERROR("dma_broker: serialize '{}' on '{}' failed{}.", request.info.msg_type, ep.topic,
                     body.outOfMemory ? " (exceeds pool max payload)" : "");
            return SerializeAttempt::K_FAILED;
        }
        want = capacity * 2;
        return SerializeAttempt::K_RETRY;
    }

    // Serializes into a loaned chunk and keeps the endpoint locked across retries.
    bool SerializeIntoChunk(const std::shared_ptr<PubEndpoint>& endpointPtr, const core_transport::TransportInfo& info,
                            std::string_view serializationType, const internal::CtxMetaKv& kv, const void* msgPtr,
                            const ibmw::util::BufferArrayView* cached, PublisherLoanToken& token)
    {
        auto& ep = *endpointPtr;
        const size_t headerSize = internal::ComputeFrameHeaderSize(serializationType, kv);
        if (headerSize == 0) {
            return false;
        }
        const size_t maxTotal =
            ep.reg.maxPayloadSize != 0 ? ep.reg.maxPayloadSize : std::numeric_limits<uint32_t>::max();
        size_t want =
            cached ? headerSize + cached->BufferSize() : headerSize + std::max(INITIAL_SERIALIZED_HINT, ep.sizeHint);
        std::lock_guard<std::mutex> lock(ep.mutex);
        if (ep.closed || !ep.pub) {
            return false;
        }
        const SerializedChunkRequest request{info, serializationType, kv, msgPtr, cached, headerSize};
        while (true) {
            if (want > maxTotal) {
                if (cached || headerSize >= maxTotal) {
                    MW_ERROR("dma_broker: message on '{}' needs {} bytes, pool max is {}.", ep.topic, want, maxTotal);
                    return false;
                }
                want = maxTotal;
            }
            const auto attempt = TrySerializeChunk(endpointPtr, request, maxTotal, want, token);
            if (attempt != SerializeAttempt::K_RETRY) {
                return attempt == SerializeAttempt::K_COMPLETE;
            }
        }
    }

    static bool PublishToken(const PublisherLoanToken& token) noexcept
    {
        auto& ep = *token.ep;
        std::lock_guard<std::mutex> lock(ep.mutex);
        if (ep.closed || !ep.pub) {
            Bump(ep.publishFailures);
            return false;
        }
        if (!ep.pub->PublishChunk(*token.chunk, token.totalSize, ++ep.sequence)) {
            Bump(ep.publishFailures);
            (void)ep.pub->CancelLoan(*token.chunk);
            MW_WARN("dma_broker: publishChunk on '{}' failed.", ep.topic);
            return false;
        }
        Bump(ep.published);
        return true;
    }

    static void CancelToken(const PublisherLoanToken& token) noexcept
    {
        auto& ep = *token.ep;
        std::lock_guard<std::mutex> lock(ep.mutex);
        if (!ep.closed && ep.pub) {
            (void)ep.pub->CancelLoan(*token.chunk);
        }
        Bump(ep.cancelled);
    }

    static internal::CtxMetaKv KvFromMap(const std::unordered_map<std::string_view, std::string_view>& map)
    {
        internal::CtxMetaKv kv;
        kv.reserve(map.size());
        for (const auto& item : map) {
            if (item.first == IBMW_TRANSPORT_CONTEXT_KEY_SERIALIZATION_TYPE) {
                continue;
            }
            kv.emplace_back(item.first, item.second);
        }
        return kv;
    }
};

// ---------------------------------------------------------------------------
// DmaBrokerTransportDriver
// ---------------------------------------------------------------------------

DmaBrokerTransportDriver::DmaBrokerTransportDriver() : impl_(std::make_unique<Impl>(this)) {}

DmaBrokerTransportDriver::~DmaBrokerTransportDriver()
{
    DmaBrokerTransportDriver* expected = this;
    g_activeDriver.compare_exchange_strong(expected, nullptr);
    if (impl_->state.load() == Impl::State::K_SHUTDOWN) {
        return;
    }
    if (!impl_->StopDispatch(std::nullopt)) {
        MW_ERROR("dma_broker driver: destroyed from its own dispatch callback; this is not supported.");
        std::terminate();
    }
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    impl_->shutdownStarted = true;
    impl_->Teardown();
}

DmaBrokerTransportDriver* DmaBrokerTransportDriver::Active() noexcept
{
    return g_activeDriver.load();
}

const DmaBrokerTransportDriver::Options& DmaBrokerTransportDriver::GetOptions() const noexcept
{
    return impl_->options;
}

void DmaBrokerTransportDriver::SetTransportCatalog(const core_transport::TransportCatalog* transportCatalogPtr) noexcept
{
    impl_->catalog = transportCatalogPtr;
}

void DmaBrokerTransportDriver::Initialize(YAML::Node optionsNode)
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    MW_REQUIRE(impl_->state.load() == Impl::State::K_PRE_INIT, "dma_broker driver can only be initialized once.");

    auto options = ParseOptions(optionsNode);
    if (options.runtimeName.empty()) {
        options.runtimeName = "ibmw_" + std::to_string(::getpid());
    }
    if (options.nodeName.empty()) {
        options.nodeName = options.runtimeName;
    }

    auto runtime = std::make_unique<dma_broker::Runtime>(
        options.socketPath.empty() ? dma_broker::Runtime::InitRuntime(options.runtimeName)
                                   : dma_broker::Runtime::InitRuntime(options.runtimeName, options.socketPath));
    std::string error;
    MW_REQUIRE(runtime->RegisterRuntime(error),
               "dma_broker driver: cannot register runtime '{}' with the broker (socket '{}'): {}. "
               "Is dma-broker running?",
               options.runtimeName, options.socketPath.empty() ? "default" : options.socketPath, error);

    dma_broker::NodeRegistrationRequest nodeRequest{};
    nodeRequest.runtimeId = runtime->GetRuntimeId();
    nodeRequest.domainId = options.domainId;
    nodeRequest.deviceIdentifier = static_cast<uint64_t>(::getpid());
    MW_REQUIRE(dma_broker::AssignFixedString(nodeRequest.nodeName, options.nodeName) &&
                   dma_broker::AssignFixedString(nodeRequest.nodeNamespace, options.nodeNamespace),
               "dma_broker driver: node name/namespace too long.");
    const auto node = runtime->RegisterNode(nodeRequest);
    MW_REQUIRE(!node.hasError, "dma_broker driver: register node '{}' failed: {}", options.nodeName, node.error);

    impl_->runtime = std::move(runtime);
    impl_->nodeId = node.nodeId;
    impl_->options = std::move(options);
    impl_->state.store(Impl::State::K_INIT);
    g_activeDriver.store(this);
    MW_INFO("dma_broker driver initialized: runtime '{}' id {} node '{}' id {}", impl_->options.runtimeName,
            impl_->runtime->GetRuntimeId(), impl_->options.nodeName, impl_->nodeId);
}

void DmaBrokerTransportDriver::Start()
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    MW_REQUIRE(impl_->state.load() == Impl::State::K_INIT, "Method can only be called when state is 'Init'.");
    MW_REQUIRE(!impl_->shutdownStarted.load(), "dma_broker driver: Start after TryPrepareShutdown.");
    if (!impl_->endpoints.empty()) {
        MW_REQUIRE(!impl_->shmName.empty(), "dma_broker driver: broker did not report a shm name.");
        impl_->waitset = std::make_unique<dma_broker::WaitSet>(impl_->shmName, impl_->runtime->GetRuntimeId());
        MW_REQUIRE(impl_->waitset->IsValid(), "dma_broker driver: create WaitSet failed: {}", impl_->waitset->Error());
        MW_REQUIRE(impl_->waitset->AttachUserTrigger(WAKE_TRIGGER_ID, WAKE_TRIGGER_INDEX),
                   "dma_broker driver: attach wake trigger failed: {}", impl_->waitset->Error());
        for (const auto& ep : impl_->endpoints) {
            MW_REQUIRE(impl_->waitset->AttachSubscriber(ep->reg.id, ep->waitSetIndex),
                       "dma_broker driver: attach subscriber '{}' to WaitSet failed: {}", ep->topic,
                       impl_->waitset->Error());
        }
        impl_->stopDispatch.store(false);
        {
            std::lock_guard<std::mutex> lock(impl_->dispatchExitMutex);
            impl_->dispatchExited = false;
        }
        impl_->dispatchThread = std::thread([this] { impl_->DispatchLoop(); });
    }
    impl_->state.store(Impl::State::K_START);
}

bool DmaBrokerTransportDriver::CanShutdownFromCurrentThread() const noexcept
{
    return impl_->dispatchThreadId->load() != std::this_thread::get_id();
}

bool DmaBrokerTransportDriver::TryPrepareShutdown(std::chrono::milliseconds timeout) noexcept
{
    if (!CanShutdownFromCurrentThread()) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    {
        std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
        impl_->shutdownStarted = true;
    }
    if (!impl_->StopDispatch(timeout)) {
        MW_WARN("dma_broker driver: dispatch thread still inside a callback after {} ms.", timeout.count());
        return false;
    }
    return impl_->WaitAllQuiescent(deadline);
}

void DmaBrokerTransportDriver::Shutdown()
{
    if (!CanShutdownFromCurrentThread()) {
        MW_ERROR("dma_broker driver: Shutdown cannot run on the dispatch thread.");
        return;
    }
    if (impl_->state.load() == Impl::State::K_SHUTDOWN) {
        return;
    }
    if (!TryPrepareShutdown(std::chrono::seconds(1))) {
        MW_ERROR(
            "dma_broker driver: Shutdown could not prepare (leases outstanding); resources remain intact "
            "for a retry.");
        return;
    }
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    impl_->Teardown();
    impl_->state.store(Impl::State::K_SHUTDOWN);
}

std::list<std::pair<std::string, std::string>> DmaBrokerTransportDriver::GenInitializationReport() const noexcept
{
    std::list<std::pair<std::string, std::string>> report;
    try {
        std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
        report.emplace_back("options", YAML::Dump(EncodeOptions(impl_->options)));
        for (const auto& ep : impl_->endpoints) {
            report.emplace_back(
                fmt::format("subscriber[{}]", ep->topic),
                fmt::format("kind={} broker_topic={} ros_type={} domain={} device_id={} framing={} max_payload={} "
                            "max_outstanding={}",
                            KindName(ep->kind), ep->cfg.brokerTopic, ep->cfg.rosType,
                            DomainName(ep->reg.payloadMemoryDomain), ep->reg.deviceId, FramingName(ep->framing),
                            ep->reg.maxPayloadSize, ep->maxOutstanding));
        }
        for (const auto& [topic, ep] : impl_->publishers) {
            report.emplace_back(
                fmt::format("publisher[{}]", topic),
                fmt::format("broker_topic={} ros_type={} framing={} max_payload={}", ep->cfg.brokerTopic,
                            ep->cfg.rosType, FramingName(ep->framing), ep->reg.maxPayloadSize));
        }
    } catch (...) {
    }
    return report;
}

bool DmaBrokerTransportDriver::RegisterSendType(const core_transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("RegisterSendType")) {
            return false;
        }
        const auto& info = sendTypeWrapper.info;
        return impl_->EnsurePublisher(info.topic_name, info.msg_type, Framing::IBMW, 0, 1) != nullptr;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker RegisterSendType: {}", e.what());
        return false;
    }
}

bool DmaBrokerTransportDriver::RegisterLoanedPodTopic(const core_transport::TransportInfo& info, size_t initialSizeHint,
                                                      size_t alignment) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("RegisterLoanedPodTopic")) {
            return false;
        }
        if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
            MW_ERROR("dma_broker: invalid POD alignment {} for '{}'.", alignment, info.topic_name);
            return false;
        }
        return impl_->EnsurePublisher(info.topic_name, info.msg_type, Framing::RAW, initialSizeHint, alignment) !=
               nullptr;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker RegisterLoanedPodTopic: {}", e.what());
        return false;
    }
}

bool DmaBrokerTransportDriver::OnMessage(const core_transport::MessageHandlerWrapper& messageHandler) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("OnMessage")) {
            return false;
        }
        const auto& info = messageHandler.info;
        const std::string key = info.topic_name + "|" + info.msg_type;
        auto itr = impl_->typedEndpoints.find(key);
        if (itr != impl_->typedEndpoints.end()) {
            itr->second->handlerTool->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }
        auto ep = impl_->CreateSubEndpoint(EndpointKind::K_TYPED, info.topic_name, info.msg_type, Framing::IBMW);
        if (!ep) {
            return false;
        }
        if (ep->reg.payloadMemoryDomain != dma_broker::PayloadMemoryDomain::CPU_SHM ||
            (ep->framing == Framing::RAW && ep->cfg.serializationType.empty())) {
            MW_ERROR(
                "dma_broker: typed subscription '{}' needs a CPU pool and, for raw framing, "
                "topics[].serialization_type.",
                info.topic_name);
            impl_->DropLastEndpoint(ep);
            return false;
        }
        ep->handlerTool = std::make_shared<core_transport::MessageHandlerTool>();
        ep->handlerTool->AddMessageHandlerWrapper(&messageHandler);
        impl_->typedEndpoints.emplace(key, ep);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker OnMessage: {}", e.what());
        return false;
    }
}

bool DmaBrokerTransportDriver::AttachLoaned(const core_transport::LoanedMessageHandlerWrapper& messageHandler) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("AttachLoaned")) {
            return false;
        }
        const auto& info = messageHandler.info;
        auto ep = impl_->CreateSubEndpoint(EndpointKind::K_LOANED, info.topic_name, info.msg_type, Framing::RAW);
        if (!ep) {
            return false;
        }
        if (ep->reg.payloadMemoryDomain != dma_broker::PayloadMemoryDomain::CPU_SHM) {
            MW_ERROR("dma_broker: AttachLoaned '{}' needs a CPU pool; use AttachDeviceFrames for {}.", info.topic_name,
                     DomainName(ep->reg.payloadMemoryDomain));
            impl_->DropLastEndpoint(ep);
            return false;
        }
        ep->loanedCallback = messageHandler.callback;
        ep->maxOutstanding = impl_->options.brokerMaxHeld - 1;
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker AttachLoaned: {}", e.what());
        return false;
    }
}

std::unique_ptr<core_transport::LoanedSubscriptionHandle> DmaBrokerTransportDriver::AttachLoanedRetained(
    const core_transport::LoanedMessageHandlerWrapper& messageHandler,
    core_transport::RetainedLoanOptions options) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("AttachLoanedRetained")) {
            return nullptr;
        }
        // One held slot stays free so a frame over the limit can still be taken
        // and dropped instead of stalling the queue.
        if (options.max_outstanding == 0 || options.max_outstanding >= impl_->options.brokerMaxHeld) {
            MW_ERROR("dma_broker: retained max_outstanding {} must be in [1, {}] (broker_max_held - 1).",
                     options.max_outstanding, impl_->options.brokerMaxHeld - 1);
            return nullptr;
        }
        const auto& info = messageHandler.info;
        auto ep = impl_->CreateSubEndpoint(EndpointKind::K_RETAINED, info.topic_name, info.msg_type, Framing::RAW);
        if (!ep) {
            return nullptr;
        }
        if (ep->reg.payloadMemoryDomain != dma_broker::PayloadMemoryDomain::CPU_SHM) {
            MW_ERROR("dma_broker: AttachLoanedRetained '{}' needs a CPU pool; use AttachDeviceFrames for {}.",
                     info.topic_name, DomainName(ep->reg.payloadMemoryDomain));
            impl_->DropLastEndpoint(ep);
            return nullptr;
        }
        ep->loanedCallback = messageHandler.callback;
        ep->maxOutstanding = options.max_outstanding;
        return impl_->MakeHandle(ep);
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker AttachLoanedRetained: {}", e.what());
        return nullptr;
    }
}

std::unique_ptr<core_transport::LoanedSubscriptionHandle> DmaBrokerTransportDriver::AttachDeviceFrames(
    std::string_view topic, std::string_view msgType, const DeviceFrameOptions& options,
    DeviceFrameCallback callback) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    try {
        if (!impl_->CheckInitState("AttachDeviceFrames")) {
            return nullptr;
        }
        if (!callback) {
            return nullptr;
        }
        if (options.maxOutstanding == 0 || options.maxOutstanding >= impl_->options.brokerMaxHeld) {
            MW_ERROR("dma_broker: device frame max_outstanding {} must be in [1, {}].", options.maxOutstanding,
                     impl_->options.brokerMaxHeld - 1);
            return nullptr;
        }
        auto ep = impl_->CreateSubEndpoint(EndpointKind::K_DEVICE_FRAME, topic, msgType, Framing::RAW);
        if (!ep) {
            return nullptr;
        }
        const auto error = Impl::DeviceFrameRegistrationError(*ep, options);
        if (!error.empty()) {
            MW_ERROR("dma_broker: AttachDeviceFrames '{}' rejected: {}", topic, error);
            impl_->DropLastEndpoint(ep);
            return nullptr;
        }
        ep->deviceOptions = options;
        ep->deviceCallback = std::move(callback);
        ep->maxOutstanding = options.maxOutstanding;
        return impl_->MakeHandle(ep);
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker AttachDeviceFrames: {}", e.what());
        return nullptr;
    }
}

void DmaBrokerTransportDriver::Send(core_transport::MessageFrame& msgWrapper) noexcept
{
    try {
        const auto& info = msgWrapper.info;
        if (impl_->state.load() != Impl::State::K_START) {
            MW_ERROR("dma_broker Send: driver is not started.");
            return;
        }
        auto ep = impl_->FindPublisher(info.topic_name);
        if (ep == nullptr || ep->framing != Framing::IBMW) {
            MW_ERROR("dma_broker Send: topic '{}' is not registered for typed publishing.", info.topic_name);
            return;
        }
        Impl::PublishGate gate(*impl_, ep);
        if (!gate.Admitted()) {
            return;
        }
        std::string_view serializationType = msgWrapper.ctx_ref.GetSerializationType();
        if (serializationType.empty()) {
            serializationType = info.msg_type_support_ref.DefaultSerializationType();
        }

        auto [metaArray, metaLen] = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        internal::CtxMetaKv kv;
        kv.reserve(metaLen / 2);
        for (size_t ii = 0; ii + 1 < metaLen; ii += 2) {
            auto key = ibmw::util::ToStdStringView(metaArray[ii]);
            if (key == IBMW_TRANSPORT_CONTEXT_KEY_SERIALIZATION_TYPE) {
                continue;
            }
            kv.emplace_back(key, ibmw::util::ToStdStringView(metaArray[ii + 1]));
        }

        const ibmw::util::BufferArrayView* cached = nullptr;
        auto cacheItr = msgWrapper.serialization_cache.find(serializationType);
        if (cacheItr != msgWrapper.serialization_cache.end()) {
            cached = cacheItr->second.get();
        } else {
            core_transport::CheckMsg(msgWrapper);
        }
        PublisherLoanToken token{};
        if (!impl_->SerializeIntoChunk(ep, info, serializationType, kv, msgWrapper.msg_ptr, cached, token)) {
            return;
        }
        Impl::PublishToken(token);
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker Send: {}", e.what());
    }
}

bool DmaBrokerTransportDriver::LoanSample(const core_transport::TransportInfo& info, size_t requestedSize,
                                          core_transport::LoanMode mode, const ibmw::transport::Context* ctx,
                                          core_transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        if (impl_->state.load() != Impl::State::K_START) {
            return false;
        }
        auto ep = impl_->FindPublisher(info.topic_name);
        if (ep == nullptr || requestedSize == 0) {
            return false;
        }
        Impl::PublishGate gate(*impl_, ep);
        if (!gate.Admitted()) {
            return false;
        }

        Impl::LoanFrameLayout layout;
        if (!Impl::ResolveLoanFrameLayout(info, requestedSize, mode, ctx, *ep, layout)) {
            return false;
        }
        const size_t total = layout.headerSize + requestedSize;
        if (total > std::numeric_limits<uint32_t>::max() ||
            (ep->reg.maxPayloadSize != 0 && total > ep->reg.maxPayloadSize)) {
            return false;
        }

        // Allocated before the loan so nothing can throw while a chunk is loaned.
        auto token = std::make_unique<PublisherLoanToken>();
        std::lock_guard<std::mutex> lock(ep->mutex);
        if (ep->closed || !ep->pub) {
            return false;
        }
        if (!Impl::LoanSampleChunk(ep, layout, total, mode, *token)) {
            return false;
        }
        gate.Keep();
        outHandle.user_payload_ptr = token->body;
        outHandle.user_payload_size = requestedSize;
        outHandle.mode = mode;
        outHandle.driver_token = token.release();
        outHandle.source_driver = this;
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker LoanSample: {}", e.what());
        return false;
    }
}

bool DmaBrokerTransportDriver::LoanSerializedSample(const core_transport::TransportInfo& info,
                                                    const ibmw::transport::Context& ctx, const void* msgPtr,
                                                    core_transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        if (impl_->state.load() != Impl::State::K_START) {
            return false;
        }
        if (msgPtr == nullptr || !info.msg_type_support_ref) {
            return false;
        }
        auto ep = impl_->FindPublisher(info.topic_name);
        if (ep == nullptr || ep->framing != Framing::IBMW) {
            return false;
        }
        Impl::PublishGate gate(*impl_, ep);
        if (!gate.Admitted()) {
            return false;
        }
        std::string_view serializationType = ctx.GetSerializationType();
        if (serializationType.empty()) {
            serializationType = info.msg_type_support_ref.DefaultSerializationType();
        }
        const auto kv = Impl::KvFromMap(ctx.GetMetaKeyVals());
        const size_t headerSize = internal::ComputeFrameHeaderSize(serializationType, kv);
        auto token = std::make_unique<PublisherLoanToken>();
        if (!impl_->SerializeIntoChunk(ep, info, serializationType, kv, msgPtr, nullptr, *token)) {
            return false;
        }
        gate.Keep();
        outHandle.user_payload_ptr = token->body;
        outHandle.user_payload_size = token->totalSize - headerSize;
        outHandle.mode = core_transport::LoanMode::kCtxMetaThenPayload;
        outHandle.driver_token = token.release();
        outHandle.source_driver = this;
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("dma_broker LoanSerializedSample: {}", e.what());
        return false;
    }
}

void DmaBrokerTransportDriver::PublishLoaned(core_transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.source_driver != this) {
        return;
    }
    std::unique_ptr<PublisherLoanToken> token(static_cast<PublisherLoanToken*>(handle.driver_token));
    (void)Impl::PublishToken(*token);
    token->ep->loansOutstanding.fetch_sub(1, std::memory_order_acq_rel);
    handle = core_transport::LoanedSampleHandle{};
}

void DmaBrokerTransportDriver::ReleaseLoaned(core_transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.source_driver != this) {
        return;
    }
    std::unique_ptr<PublisherLoanToken> token(static_cast<PublisherLoanToken*>(handle.driver_token));
    Impl::CancelToken(*token);
    token->ep->loansOutstanding.fetch_sub(1, std::memory_order_acq_rel);
    handle = core_transport::LoanedSampleHandle{};
}

std::vector<DmaBrokerTransportDriver::EndpointStats> DmaBrokerTransportDriver::GetEndpointStats() const
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    std::vector<EndpointStats> out;
    for (const auto& ep : impl_->endpoints) {
        EndpointStats s;
        s.topic = ep->topic;
        s.brokerTopic = ep->cfg.brokerTopic;
        s.kind = KindName(ep->kind);
        s.memoryDomain = DomainName(ep->reg.payloadMemoryDomain);
        s.delivered = ep->c.delivered.load();
        s.zeroCopy = ep->c.zeroCopy.load();
        s.copied = ep->c.copied.load();
        s.dropOutstandingLimit = ep->c.dropOutstandingLimit.load();
        s.dropNonContiguous = ep->c.dropNonContiguous.load();
        s.dropInvalid = ep->c.dropInvalid.load();
        s.takeHeldLimit = ep->c.takeHeldLimit.load();
        s.takeErrors = ep->c.takeErrors.load();
        s.released = ep->c.released.load();
        s.retained = ep->c.retained.load();
        s.retainedHeld = ep->retainedHeld.load();
        s.outstanding = ep->outstanding.load();
        s.maxOutstandingSeen = ep->c.maxOutstandingSeen.load();
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<DmaBrokerTransportDriver::PublisherStats> DmaBrokerTransportDriver::GetPublisherStats() const
{
    std::lock_guard<std::mutex> lifecycleLock(impl_->lifecycleMutex);
    std::vector<PublisherStats> out;
    for (const auto& [topic, ep] : impl_->publishers) {
        PublisherStats s;
        s.topic = topic;
        s.brokerTopic = ep->cfg.brokerTopic;
        s.published = ep->published.load();
        s.loanFailures = ep->loanFailures.load();
        s.publishFailures = ep->publishFailures.load();
        s.cancelled = ep->cancelled.load();
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace ibmw::extensions::dma_broker_extension
