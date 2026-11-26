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

#include "shm_ext/shm_transport_driver.h"

#include <limits>
#include <stdexcept>

#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "cpp/util/buffer_array_allocator.h"
#include "shm_ext/global.h"
#include "shm_ext/internal/reporter_bridge.h"
#ifdef IBMW_ENABLE_REPORTER_V1
#include "shm_ext/internal/reporter_sidecar.h"
#endif

namespace YAML {
template <>
struct convert<ibmw::extensions::shm_extension::ShmTransportDriver::Options> {
    using Options = ibmw::extensions::shm_extension::ShmTransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;
        node["listener_thread_name"] = rhs.listener_thread_name;
        node["listener_thread_sched_policy"] = rhs.listener_thread_sched_policy;
        node["listener_thread_bind_cpu"] = rhs.listener_thread_bind_cpu;
        node["benchmark_profile"] = rhs.benchmark_profile;
        node["subscriber_queue_capacity"] = rhs.subscriber_queue_capacity;
        node["publisher_too_slow_policy"] = rhs.publisher_too_slow_policy;
        node["subscriber_queue_full_policy"] = rhs.subscriber_queue_full_policy;
        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }
        if (node["listener_thread_name"]) {
            rhs.listener_thread_name = node["listener_thread_name"].as<std::string>();
        }
        if (node["listener_thread_sched_policy"]) {
            rhs.listener_thread_sched_policy = node["listener_thread_sched_policy"].as<std::string>();
        }
        if (node["listener_thread_bind_cpu"]) {
            rhs.listener_thread_bind_cpu = node["listener_thread_bind_cpu"].as<std::vector<uint32_t>>();
        }
        if (node["benchmark_profile"]) {
            rhs.benchmark_profile = node["benchmark_profile"].as<std::string>();
        }
        if (node["subscriber_queue_capacity"]) {
            rhs.subscriber_queue_capacity = node["subscriber_queue_capacity"].as<uint64_t>();
        }
        if (node["publisher_too_slow_policy"]) {
            rhs.publisher_too_slow_policy = node["publisher_too_slow_policy"].as<std::string>();
        }
        if (node["subscriber_queue_full_policy"]) {
            rhs.subscriber_queue_full_policy = node["subscriber_queue_full_policy"].as<std::string>();
        }
        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::shm_extension {

namespace transport = runtime::core::transport;

namespace {

// Gives a loan back unless disarmed, so a throwing serializer or allocator
// cannot leak the chunk (and the bus's loan count, which gates shutdown).
template <class ReleaseFn>
class LoanGuard {
public:
    explicit LoanGuard(ReleaseFn release) noexcept : release_(std::move(release)) {}
    ~LoanGuard()
    {
        if (armed_) {
            release_();
        }
    }
    LoanGuard(const LoanGuard&) = delete;
    LoanGuard& operator=(const LoanGuard&) = delete;
    void Disarm() noexcept { armed_ = false; }

private:
    ReleaseFn release_;
    bool armed_ = true;
};

constexpr std::string_view kCoreMetricsLosslessProfile = "core_metrics_e2e_lossless_v1";
constexpr uint64_t kCoreMetricsLosslessQueueCapacity = 256;

// LoanSerializedSample: first payload guess and growth bound (4 KB * 2^16).
constexpr size_t kInitialPayloadHint = 4 * 1024 + 64;
constexpr size_t kMaxLoanRetries = 16;

std::string MakeStdTransportUrl(std::string_view topic, std::string_view msgType)
{
    namespace util = ibmw::common::util;
    return std::string("/transport/") + util::UrlEncode(topic) + "/" + util::UrlEncode(msgType);
}

std::string MakePodUrl(std::string_view topic, std::string_view msgType)
{
    namespace util = ibmw::common::util;
    return std::string("/transport_zc_pod/") + util::UrlEncode(topic) + "/" + util::UrlEncode(msgType);
}

// Lookup key of the frozen publisher maps, without an allocation per message
// once the thread's buffer has grown. Valid until the thread's next call. NUL
// cannot occur in a registered name, unlike '|', so two topics cannot collide.
std::string_view TopicKey(std::string_view topic, std::string_view msgType)
{
    thread_local std::string key;
    key.assign(topic);
    key.push_back('\0');
    key.append(msgType);
    return key;
}

// Effective domain from "<root>/ibmw_shm.<owner>.<domain>" (the owner has no
// dot): the options may have left it to $IBMW_SHM_DOMAIN.
std::string DomainOfServiceDirectory(std::string_view dir)
{
    constexpr std::string_view kPrefix = "ibmw_shm.";
    const auto name = dir.substr(dir.rfind('/') + 1);
    if (name.substr(0, kPrefix.size()) != kPrefix) {
        return {};
    }
    const auto dot = name.find('.', kPrefix.size());
    return dot == std::string_view::npos ? std::string() : std::string(name.substr(dot + 1));
}

// MW_REQUIRE logs every failure; Send() failures are logged rate-limited by
// RecordSendFailure(), so they only throw here.
#define SHM_SEND_REQUIRE(__expr__, __fmt__, ...)                                  \
    do {                                                                          \
        if (!(__expr__)) [[unlikely]] {                                           \
            throw std::runtime_error(::ibmw_fmt::format(__fmt__, ##__VA_ARGS__)); \
        }                                                                         \
    } while (0)

bool CheckedAddSize(size_t lhs, size_t rhs, size_t& result) noexcept
{
    if (rhs > std::numeric_limits<size_t>::max() - lhs) {
        return false;
    }
    result = lhs + rhs;
    return true;
}

// pkg_size prefix of a received frame: at least itself, at most the chunk.
std::optional<uint32_t> ValidateEncodedPayloadSize(const void* payload, size_t payloadSize) noexcept
{
    if (payload == nullptr || payloadSize < sizeof(uint32_t)) {
        return std::nullopt;
    }
    const auto encoded = ibmw::common::util::GetUint32FromBuf(static_cast<const char*>(payload));
    if (encoded < sizeof(uint32_t) || encoded > payloadSize) {
        return std::nullopt;
    }
    return encoded;
}

std::string_view SerializationTypeOf(const ibmw::transport::Context& ctx, const transport::TransportInfo& info)
{
    std::string_view serializationType = ctx.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }
    return serializationType;
}

void ClearHandle(transport::LoanedSampleHandle& handle) noexcept
{
    handle.user_payload_ptr = nullptr;
    handle.driver_token = nullptr;
    handle.user_payload_size = 0;
    handle.source_driver = nullptr;
}

// Points outHandle at the payload of a loaned slot.
void FillSlotHandle(transport::LoanedSampleHandle& outHandle, void* payload, size_t payloadSize,
                    transport::LoanMode mode, void* token, transport::TransportDriver* driver) noexcept
{
    outHandle.user_payload_ptr = payload;
    outHandle.user_payload_size = payloadSize;
    outHandle.mode = mode;
    outHandle.driver_token = token;
    outHandle.source_driver = driver;
}

// Frame of a standard topic:
// pkg_size | serialization_type | ctx_num | (ctx_key | ctx_val)* | msg_buffer
constexpr size_t kPkgSizeFieldSize = 4;
// Length of serialization_type, and ctx_num.
constexpr size_t kUint8FieldSize = 1;
// Length prefix of each ctx_key and ctx_val.
constexpr size_t kUint16LenPrefixSize = 2;
// The meta array holds a key and a value per entry.
constexpr size_t kStringsPerMetaEntry = 2;
constexpr size_t kMaxMetaEntries = 255;
constexpr uint64_t kReceiveLogIntervalMs = 1000;

// Header of a standard-topic frame, ahead of the message.
struct FrameHeader {
    std::string_view serialization_type;
    ibmw_string_view_array_t meta;
    size_t size; // pkg_size included
};

// Checks the header fields and sizes the header.
FrameHeader MakeFrameHeader(const ibmw::transport::ContextRef& ctxRef, const transport::TransportInfo& info)
{
    std::string_view serializationType = ctxRef.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }
    SHM_SEND_REQUIRE(serializationType.size() <= std::numeric_limits<uint8_t>::max(),
                     "Serialization type '{}' is too long.", serializationType);

    const ibmw_string_view_array_t meta = ctxRef.GetMetaKeyValsArray();
    SHM_SEND_REQUIRE(meta.len / kStringsPerMetaEntry <= kMaxMetaEntries,
                     "Too much context meta, require less than 255, but actually {}.", meta.len / kStringsPerMetaEntry);
    size_t contextMetaKvSize = kUint8FieldSize;
    for (size_t ii = 0; ii < meta.len; ++ii) {
        SHM_SEND_REQUIRE(meta.str_array[ii].len <= std::numeric_limits<uint16_t>::max(), "Context meta is too long.");
        contextMetaKvSize += kUint16LenPrefixSize + meta.str_array[ii].len;
    }
    return FrameHeader{serializationType, meta,
                       kPkgSizeFieldSize + kUint8FieldSize + serializationType.size() + contextMetaKvSize};
}

// Writes the header fields after pkg_size.
void WriteFrameHeader(ibmw::common::util::BufferOperator& bufOper, const FrameHeader& header)
{
    namespace util = ibmw::common::util;
    bufOper.SetString(header.serialization_type, util::BufferLenType::kUInt8);
    bufOper.SetUint8(static_cast<uint8_t>(header.meta.len / kStringsPerMetaEntry));
    for (size_t ii = 0; ii < header.meta.len; ++ii) {
        bufOper.SetString(ibmw::util::ToStdStringView(header.meta.str_array[ii]), util::BufferLenType::kUInt16);
    }
}

// Publishes a frame of a cached serialization. Returns quietly when the
// publisher is closing.
void PublishCachedFrame(ShmPublisher* pub, const std::string& url, const FrameHeader& header,
                        const std::shared_ptr<ibmw::util::BufferArrayView>& view)
{
    const auto* buffers = view->Data();
    const size_t bufferCount = view->Size();
    size_t totalSize = 0;
    SHM_SEND_REQUIRE(
        CheckedAddSize(header.size, view->BufferSize(), totalSize) && totalSize <= std::numeric_limits<uint32_t>::max(),
        "Message on '{}' is too large for shm.", url);
    void* chunk = pub->Loan(totalSize);
    if (chunk == nullptr && pub->IsClosing()) {
        return;
    }
    SHM_SEND_REQUIRE(chunk != nullptr, "Shm loan of {} bytes on '{}' failed.", totalSize, url);
    LoanGuard guard([pub, chunk] { pub->Release(chunk); });
    ibmw::common::util::BufferOperator bufOper(static_cast<char*>(chunk), totalSize);
    bufOper.SetUint32(static_cast<uint32_t>(totalSize));
    WriteFrameHeader(bufOper, header);
    for (size_t ii = 0; ii < bufferCount; ++ii) {
        bufOper.SetBuffer(static_cast<const char*>(buffers[ii].data), buffers[ii].len);
    }
    // A chunk the library refuses stays on loan: the guard gives it back.
    const bool published = pub->Publish(chunk);
    if (published) {
        guard.Disarm();
    }
    SHM_SEND_REQUIRE(published, "Shm publish of {} bytes on '{}' was refused.", totalSize, url);
    MW_TRACE("Shm publish to '{}'", url);
}

// Serializes the message into a loaned frame and publishes it. Returns
// quietly when the publisher is closing.
void PublishSerializedFrame(ShmPublisher* pub, const std::string& url, const FrameHeader& header,
                            const transport::TransportInfo& info, const void* msgPtr)
{
    auto loanSize = NextShmLoanSize(pub->SizeHint(), header.size);
    SHM_SEND_REQUIRE(loanSize.has_value(), "Message header on '{}' is too large for shm.", url);
    while (true) {
        void* chunk = pub->Loan(*loanSize);
        if (chunk == nullptr && pub->IsClosing()) {
            return;
        }
        SHM_SEND_REQUIRE(chunk != nullptr, "Shm loan of {} bytes on '{}' failed.", *loanSize, url);
        LoanGuard guard([pub, chunk] { pub->Release(chunk); });

        ibmw::common::util::BufferOperator bufOper(static_cast<char*>(chunk), *loanSize);
        bufOper.Skip(kPkgSizeFieldSize);
        WriteFrameHeader(bufOper, header);

        ibmw::util::InlineFlatBufferArrayAllocator allocator(static_cast<char*>(chunk) + header.size,
                                                             *loanSize - header.size);
        ibmw::util::BufferArray bufferArray(allocator.NativeHandle());
        const bool serializeRet =
            info.msg_type_support_ref.Serialize(header.serialization_type, msgPtr, bufferArray.AllocatorNativeHandle(),
                                                bufferArray.BufferArrayNativeHandle());
        if (!serializeRet) [[unlikely]] {
            SHM_SEND_REQUIRE(allocator.IsOutOfMemory(), "Serialize failed.");
            loanSize = NextShmLoanSize(*loanSize, *loanSize + 1);
            SHM_SEND_REQUIRE(loanSize.has_value(), "Message on '{}' is too large for shm.", url);
            continue;
        }

        bufOper.JumpTo(0);
        bufOper.SetUint32(static_cast<uint32_t>(header.size + bufferArray.BufferSize()));
        pub->RaiseSizeHint(*loanSize);
        const bool published = pub->Publish(chunk);
        if (published) {
            guard.Disarm();
        }
        SHM_SEND_REQUIRE(published, "Shm publish of {} bytes on '{}' was refused.", *loanSize, url);
        MW_TRACE("Shm publish to '{}'", url);
        return;
    }
}

// Decodes a received frame of pkgSize bytes and hands it to the handlers.
void DeliverShmTransportFrame(transport::MessageHandlerTool& msgHandlerTool, const std::string& driverName,
                              const void* payload, uint32_t pkgSize) noexcept
{
    namespace util = ibmw::common::util;
    try {
        // pkg_size | serialization_type | ctx_num | (ctx_key | ctx_val)* | msg_buffer
        auto ctxPtr = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);
        util::ConstBufferOperator bufOper(static_cast<const char*>(payload) + kPkgSizeFieldSize,
                                          pkgSize - kPkgSizeFieldSize);

        std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
        ctxPtr->SetSerializationType(serializationType);

        size_t ctxNum = bufOper.GetUint8();
        for (size_t ii = 0; ii < ctxNum; ++ii) {
            auto key = bufOper.GetString(util::BufferLenType::kUInt16);
            auto val = bufOper.GetString(util::BufferLenType::kUInt16);
            ctxPtr->SetMetaValue(key, val);
        }
        ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, driverName);

        auto remainingBuf = bufOper.GetRemainingBuffer();
        msgHandlerTool.DoMessageCallback(ctxPtr, serializationType, static_cast<const void*>(remainingBuf.data()),
                                         remainingBuf.size());
    } catch (const std::exception& e) {
        MW_WARN_INTERVAL(kReceiveLogIntervalMs, "Handle shm transport msg failed, exception info: {}", e.what());
    } catch (...) {
        MW_WARN_INTERVAL(kReceiveLogIntervalMs, "Handle shm transport msg failed with an unknown exception.");
    }
}

// Subscriber handle of a standard topic.
ShmMessageHandler MakeShmTransportHandle(std::shared_ptr<transport::MessageHandlerTool> msgHandlerTool,
                                         std::string driverName)
{
    return [msgHandlerTool = std::move(msgHandlerTool), driverName = std::move(driverName)](
               const void* payload, size_t payloadSize, std::function<void()>&& release) {
        const auto validatedPkgSize = ValidateEncodedPayloadSize(payload, payloadSize);
        if (!validatedPkgSize) {
            MW_WARN_INTERVAL(kReceiveLogIntervalMs, "Discard malformed shm transport chunk: size {}.", payloadSize);
        } else {
            DeliverShmTransportFrame(*msgHandlerTool, driverName, payload, *validatedPkgSize);
        }
        if (release) {
            release();
        }
    };
}

// Header size and first chunk size of a serialized loan; false when either is
// out of range.
bool SerializedLoanSizes(std::string_view serializationType,
                         const std::unordered_map<std::string_view, std::string_view>& kvMap, size_t& headerSize,
                         size_t& chunkSize) noexcept
{
    headerSize = ShmTransportDriver::ComputeCtxMetaHeaderSize(serializationType, kvMap);
    if (headerSize == 0) {
        return false;
    }
    return CheckedAddSize(headerSize, kInitialPayloadHint, chunkSize) &&
           chunkSize <= std::numeric_limits<uint32_t>::max();
}

// Writes the ctx-meta header of a chunk that holds payloadSize serialized bytes.
bool WriteSerializedHeader(void* chunk, size_t chunkSize, size_t headerSize, size_t payloadSize,
                           std::string_view serializationType,
                           const std::unordered_map<std::string_view, std::string_view>& kvMap) noexcept
{
    size_t totalSize = 0;
    return CheckedAddSize(headerSize, payloadSize, totalSize) && totalSize <= std::numeric_limits<uint32_t>::max() &&
           ShmTransportDriver::EncodeCtxMetaHeader(chunk, chunkSize, static_cast<uint32_t>(totalSize),
                                                   serializationType, kvMap) == headerSize;
}

class ShmLoanedSubscriptionHandle final : public transport::LoanedSubscriptionHandle {
public:
    explicit ShmLoanedSubscriptionHandle(std::shared_ptr<ShmSubscription> subscription)
        : subscription_(std::move(subscription))
    {}
    ~ShmLoanedSubscriptionHandle() override { Stop(); }

    void Stop() noexcept override { subscription_->Stop(); }
    bool Close(std::chrono::milliseconds timeout) noexcept override { return subscription_->Close(timeout); }

private:
    std::shared_ptr<ShmSubscription> subscription_;
};

} // namespace

std::optional<ShmDeliveryOptions> ShmTransportDriver::ResolveDeliveryOptions(const Options& options) noexcept
{
    const bool anyExplicit = !options.benchmark_profile.empty() || !options.publisher_too_slow_policy.empty() ||
                             !options.subscriber_queue_full_policy.empty() || options.subscriber_queue_capacity != 1;
    if (!anyExplicit) {
        return ShmDeliveryOptions{};
    }
    if (options.benchmark_profile != kCoreMetricsLosslessProfile ||
        options.publisher_too_slow_policy != "WAIT_FOR_CONSUMER" ||
        options.subscriber_queue_full_policy != "BLOCK_PRODUCER" ||
        options.subscriber_queue_capacity != kCoreMetricsLosslessQueueCapacity) {
        return std::nullopt;
    }
    ShmDeliveryOptions delivery;
    delivery.lossless = true;
    delivery.queue_capacity = static_cast<uint32_t>(kCoreMetricsLosslessQueueCapacity);
    return delivery;
}

void ShmTransportDriver::Initialize(YAML::Node optionsNode)
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    MW_REQUIRE(state_.load() == State::kPreInit, "Shm transport driver can only be initialized once.");

    Options options;
    if (optionsNode && !optionsNode.IsNull()) {
        MW_REQUIRE(
            !optionsNode["executor"] && !optionsNode["callback_executor"] && !optionsNode["subscribers"],
            "Shm transport driver does not support callback executor options; "
            "use listener_thread_* options or the Context::CreateSubscriber(..., executor, cb) API-layer binding.");
        options = optionsNode.as<Options>();
    }

    const auto delivery = ResolveDeliveryOptions(options);
    MW_REQUIRE(delivery.has_value(),
               "Shm benchmark delivery controls must be omitted (legacy defaults) or exactly "
               "core_metrics_e2e_lossless_v1 with WAIT_FOR_CONSUMER, BLOCK_PRODUCER, and queue capacity 256.");
    bus_.SetDeliveryOptions(*delivery);
    if (!options.listener_thread_name.empty()) {
        bus_.SetListenerThreadName(options.listener_thread_name);
    }
    if (!options.listener_thread_name.empty() || !options.listener_thread_bind_cpu.empty() ||
        !options.listener_thread_sched_policy.empty()) {
        bus_.SetListenerThreadSetup([name = options.listener_thread_name, cpus = options.listener_thread_bind_cpu,
                                     sched = options.listener_thread_sched_policy] {
            if (!name.empty()) {
                runtime::core::util::SetNameForCurrentThread(name);
            }
            if (!cpus.empty()) {
                runtime::core::util::BindCpuForCurrentThread(cpus);
            }
            if (!sched.empty()) {
                runtime::core::util::SetCpuSchedForCurrentThread(sched);
            }
        });
    }
    options_ = std::move(options);
    reporter_state_ = CreateDriverReporterState(name_);
    state_.store(State::kInit);
}

void ShmTransportDriver::Start()
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    // A Start() that threw while attaching may be retried: attaching is
    // idempotent, so the retry attaches the rest.
    MW_REQUIRE(state_.load() == State::kInit || (state_.load() == State::kStart && !delivery_started_),
               "Start() can only be called in state 'Init', or again after a Start() that threw.");
    // kStart first: a callback may Send() as soon as its subscription attaches.
    state_.store(State::kStart);
    bus_.StartDelivery();
    delivery_started_ = true;
}

bool ShmTransportDriver::CanShutdownFromCurrentThread() const noexcept
{
    return !IsShmCallbackThread();
}

bool ShmTransportDriver::TryPrepareShutdown(std::chrono::milliseconds timeout) noexcept
{
    if (!CanShutdownFromCurrentThread()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
        shutdown_started_ = true;
    }
    // The bus this driver served is gone; its new generation has another driver.
    if (bus_.Generation() != bus_generation_) {
        return true;
    }
    return bus_.TryPrepareShutdown(timeout);
}

void ShmTransportDriver::Shutdown()
{
    if (IsShmCallbackThread()) {
        MW_ERROR(
            "ShmTransportDriver::Shutdown cannot run on a shm listener callback thread; runtime lifecycle "
            "shutdown must run on its owner thread.");
        return;
    }
    if (state_.load() == State::kShutdown) {
        return;
    }
    if (!TryPrepareShutdown(std::chrono::seconds(1))) {
        MW_ERROR("ShmTransportDriver::Shutdown could not prepare; resources remain intact for a retry.");
        return;
    }
    if (bus_.Generation() == bus_generation_) {
        bus_.Shutdown();
    }
    state_.store(State::kShutdown);
}

std::list<std::pair<std::string, std::string>> ShmTransportDriver::GenInitializationReport() const noexcept
{
    try {
        const auto delivery = bus_.DeliveryOptions();
        const auto stats = bus_.Stats();
        const std::string serviceDirectory = shm::Runtime::ServiceDirectory();
        return {
            {"driver", name_},
            {"implementation", "ibmw selfdev shm (daemonless, memfd + futex)"},
            // Effective location after IBMW_SHM_ROOT / IBMW_SHM_DOMAIN / IBMW_SHM_GROUP.
            {"domain", DomainOfServiceDirectory(serviceDirectory)},
            {"service directory", serviceDirectory},
            {"require read only", bus_.Options().require_read_only ? "true" : "false"},
            {"delivery", delivery.lossless ? std::string("lossless") : std::string("latest")},
            {"subscriber queue capacity", std::to_string(delivery.queue_capacity)},
            {"publishers", std::to_string(bus_.PublisherCount())},
            {"subscriptions", std::to_string(bus_.SubscriptionCount())},
            {"listener threads", std::to_string(bus_.ListenerThreads())},
            {"send failures", std::to_string(SendFailures())},
            {"send failure logs suppressed", std::to_string(SendFailureLogsSuppressed())},
            {"quarantined", std::to_string(stats.quarantined)},
            {"quarantined chunks", std::to_string(stats.quarantined_chunks)},
            {"unverifiable peers", std::to_string(stats.unverifiable_peers)},
            {"unsealed segments", std::to_string(stats.unsealed_segments)},
            {"unknown messages", std::to_string(stats.unknown_messages)},
            {"deferred sends", std::to_string(stats.deferred_sends)},
            {"send queue overflows", std::to_string(stats.send_queue_overflows)},
            {"connect retries", std::to_string(stats.connect_retries)},
        };
    } catch (...) {
        return {};
    }
}

bool ShmTransportDriver::RegisterSendType(const transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_) {
            return false;
        }
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
        const auto& info = sendTypeWrapper.info;
        std::string url = MakeStdTransportUrl(info.topic_name, info.msg_type);
        // The Reporter V1 slots are registered before the publisher is visible, so
        // a failure leaves nothing another thread could already be using.
        auto* publisher = bus_.RegisterPublisher(url, 0, nullptr, [this, &info](ShmPublisher& created) {
            return PreparePublisherReporter(reporter_state_.get(), created, info);
        });
        if (publisher == nullptr) {
            MW_ERROR("Cannot register the Reporter V1 slots of shm publisher '{}'.", url);
            return false;
        }
        std_pub_map_.emplace(TopicKey(info.topic_name, info.msg_type), publisher);
        MW_INFO("Register publish type to shm transport, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    } catch (...) {
        MW_ERROR("RegisterSendType failed with an unknown exception.");
        return false;
    }
}

bool ShmTransportDriver::RegisterLoanedPodTopic(const transport::TransportInfo& info, size_t initialSizeHint,
                                                size_t alignment) noexcept
{
    if (state_.load() != State::kInit) {
        MW_ERROR("Loaned POD topics can only be registered in Init state.");
        return false;
    }
    return EnsurePodTopic(info.topic_name, info.msg_type, initialSizeHint, alignment);
}

bool ShmTransportDriver::OnMessage(const transport::MessageHandlerWrapper& messageHandler) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_) {
            return false;
        }
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }

        const auto& info = messageHandler.info;
        std::string url = MakeStdTransportUrl(info.topic_name, info.msg_type);
        if (auto it = message_handler_map_.find(url); it != message_handler_map_.end()) {
            it->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        auto msgHandlerTool = std::make_shared<transport::MessageHandlerTool>();
        msgHandlerTool->AddMessageHandlerWrapper(&messageHandler);

        auto handle = MakeShmTransportHandle(msgHandlerTool, name_);

        auto registration = bus_.RegisterSubscriber(url, std::move(handle));
        try {
            if (!message_handler_map_.emplace(url, std::move(msgHandlerTool)).second) {
                throw std::runtime_error("Shm message handler URL is already registered");
            }
        } catch (...) {
            registration->Stop();
            throw;
        }
        MW_INFO("Register subscribe type to shm transport, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

// Framed publish. The loan starts at the publisher's size hint and doubles
// while serialization runs out of space; the size that fitted becomes the
// next hint, so steady-state messages need a single loan.
void ShmTransportDriver::Send(transport::MessageFrame& msgWrapper) noexcept
{
    try {
        // Refusals by shutdown are expected and neither logged nor counted.
        const State state = state_.load();
        if (state == State::kShutdown) {
            return;
        }
        SHM_SEND_REQUIRE(state == State::kStart, "Method can only be called when state is 'Start'.");
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return;
        }
        // A driver of a bus generation that was shut down is not running either.
        if (bus_.Generation() != bus_generation_) {
            return;
        }
        const auto& info = msgWrapper.info;
        auto* pub = FindStdPublisher(operation, info.topic_name, info.msg_type);
        SHM_SEND_REQUIRE(pub != nullptr, "Url: {} not registered for publishing!",
                         MakeStdTransportUrl(info.topic_name, info.msg_type));
        const std::string& url = pub->Url();
        const FrameHeader header = MakeFrameHeader(msgWrapper.ctx_ref, info);

        auto& serializationCache = msgWrapper.serialization_cache;
        if (auto finditr = serializationCache.find(header.serialization_type); finditr != serializationCache.end()) {
            PublishCachedFrame(pub, url, header, finditr->second);
            return;
        }

        CheckMsg(msgWrapper);
        PublishSerializedFrame(pub, url, header, info, msgWrapper.msg_ptr);
    } catch (const std::exception& e) {
        RecordSendFailure(e.what());
    } catch (...) {
        RecordSendFailure("Shm send threw an unknown exception.");
    }
}

ShmPublisher* ShmTransportDriver::FindStdPublisher(const ShmOperationGate::Lease& lease, std::string_view topic,
                                                   std::string_view msgType) const
{
    if (!lease || bus_.Generation() != bus_generation_) {
        return nullptr;
    }
    if (state_.load() == State::kStart) {
        const auto it = std_pub_map_.find(TopicKey(topic, msgType));
        if (it != std_pub_map_.end()) {
            return it->second;
        }
    }
    return bus_.GetPublisher(lease, MakeStdTransportUrl(topic, msgType));
}

void ShmTransportDriver::RecordSendFailure(const char* what) noexcept
{
    constexpr int64_t kLogIntervalNs = 1'000'000'000;
    send_failures_.fetch_add(1, std::memory_order_relaxed);
    const int64_t now =
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    int64_t last = last_send_failure_log_ns_.load(std::memory_order_relaxed);
    if (now - last < kLogIntervalNs ||
        !last_send_failure_log_ns_.compare_exchange_strong(last, now, std::memory_order_relaxed)) {
        send_failure_logs_suppressed_.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    MW_ERROR("{} ({} send failures so far, {} of them not logged)", what, SendFailures(), SendFailureLogsSuppressed());
}

bool ShmTransportDriver::EnsurePodTopic(std::string_view topic, std::string_view msgType, size_t initialSizeHint,
                                        size_t alignment) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_ || state_.load() != State::kInit) {
            return false;
        }
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        if (initialSizeHint == 0 || initialSizeHint > std::numeric_limits<uint32_t>::max() || alignment == 0 ||
            alignment > shm::kMaxPayloadAlignment || (alignment & (alignment - 1)) != 0) {
            MW_ERROR("EnsurePodTopic: invalid size/alignment ({}, {})", initialSizeHint, alignment);
            return false;
        }
        const std::string key(TopicKey(topic, msgType));
        if (const auto existing = pod_pub_map_.find(key); existing != pod_pub_map_.end()) {
            return existing->second.initial_size_hint == initialSizeHint && existing->second.alignment == alignment;
        }
        auto url = MakePodUrl(topic, msgType);
        auto* pub = bus_.RegisterPublisher(url, initialSizeHint);
        if (pub == nullptr) {
            MW_ERROR("EnsurePodTopic: failed to obtain publisher for url={}", url);
            return false;
        }
        pod_pub_map_.emplace(key, PodPublisherEndpoint{pub, initialSizeHint, alignment});
        MW_INFO("Registered shm zero-copy POD publisher, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("EnsurePodTopic exception: {}", e.what());
        return false;
    }
}

bool ShmTransportDriver::RegisterPodSubscriber(std::string_view topic, std::string_view msgType,
                                               PodMessageCallback callback) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_ || state_.load() != State::kInit) {
            return false;
        }
        auto url = MakePodUrl(topic, msgType);
        auto handle = [cb = std::move(callback)](const void* payload, size_t payloadSize,
                                                 std::function<void()>&& release) {
            try {
                cb(payload, payloadSize);
            } catch (const std::exception& e) {
                MW_WARN_INTERVAL(1000, "POD subscriber callback threw: {}", e.what());
            } catch (...) {
                MW_WARN_INTERVAL(1000, "POD subscriber callback threw an unknown exception.");
            }
            if (release) {
                release();
            }
        };
        bus_.RegisterSubscriber(url, std::move(handle));
        MW_INFO("Registered shm zero-copy POD subscriber, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("RegisterPodSubscriber exception: {}", e.what());
        return false;
    }
}

bool ShmTransportDriver::AttachLoaned(const transport::LoanedMessageHandlerWrapper& messageHandler) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    if (state_.load() != State::kInit) [[unlikely]] {
        MW_ERROR("AttachLoaned called outside Init state.");
        return false;
    }
    if (shutdown_started_) {
        return false;
    }
    try {
        const auto& info = messageHandler.info;
        auto handle = [loanedCb = messageHandler.callback](const void* payload, size_t size,
                                                           std::function<void()>&& release) {
            loanedCb(nullptr, payload, size, std::move(release)); // ctxPtr = nullptr
        };
        return static_cast<bool>(
            bus_.RegisterSubscriber(MakePodUrl(info.topic_name, info.msg_type), std::move(handle)));
    } catch (const std::exception& e) {
        MW_ERROR("AttachLoaned exception: {}", e.what());
        return false;
    }
}

std::unique_ptr<transport::LoanedSubscriptionHandle> ShmTransportDriver::AttachLoanedRetained(
    const transport::LoanedMessageHandlerWrapper& messageHandler, transport::RetainedLoanOptions options) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    if (state_.load() != State::kInit || options.max_outstanding == 0 ||
        options.max_outstanding > shm::kMaxChunksHeldPerSubscriber) {
        MW_ERROR("Invalid retained loan max_outstanding {}; shm supports 1..{}.", options.max_outstanding,
                 shm::kMaxChunksHeldPerSubscriber);
        return nullptr;
    }
    if (shutdown_started_) {
        return nullptr;
    }
    std::string url; // built inside the try: allocation may throw in this noexcept function
    try {
        url = MakePodUrl(messageHandler.info.topic_name, messageHandler.info.msg_type);
        ShmSubscriptionOptions subscriptionOptions;
        if (!ReserveRetainedSubscription(url, messageHandler.info, options, subscriptionOptions)) {
            return nullptr;
        }
        auto subscription = bus_.RegisterSubscriber(
            url,
            [callback = messageHandler.callback](const void* payload, size_t size, std::function<void()>&& release) {
                callback(nullptr, payload, size, std::move(release));
            },
            subscriptionOptions);
        if (!CommitSubscriptionReporter(subscriptionOptions)) {
            // Init state: nothing was delivered, so this frees the URL at once.
            subscription->Stop();
            subscription->TryFinalize();
            MW_ERROR("Cannot commit the Reporter V1 slots of retained shm subscriber '{}'.", url);
            return nullptr;
        }
        return std::make_unique<ShmLoanedSubscriptionHandle>(std::move(subscription));
    } catch (const std::exception& e) {
        if (!url.empty()) {
            bus_.RollbackSubscriberUrl(url);
        }
        MW_ERROR("AttachLoanedRetained exception: {}", e.what());
        return nullptr;
    } catch (...) {
        if (!url.empty()) {
            bus_.RollbackSubscriberUrl(url);
        }
        MW_ERROR("AttachLoanedRetained failed with an unknown exception.");
        return nullptr;
    }
}

bool ShmTransportDriver::ReserveRetainedSubscription(const std::string& url, const transport::TransportInfo& info,
                                                     const transport::RetainedLoanOptions& options,
                                                     ShmSubscriptionOptions& subscriptionOptions)
{
    if (!bus_.ReserveSubscriberUrl(url)) {
        return false;
    }
    subscriptionOptions.retained = true;
    subscriptionOptions.max_outstanding = options.max_outstanding;
    subscriptionOptions.url_reserved = true;
    if (!PrepareSubscriptionReporter(reporter_state_.get(), subscriptionOptions, info.topic_name, info.msg_type)) {
        bus_.RollbackSubscriberUrl(url);
        MW_ERROR("Cannot register the Reporter V1 slots of retained shm subscriber '{}'.", url);
        return false;
    }
    return true;
}

bool ShmTransportDriver::LoanCtxMeta(ShmPublisher* pub, const transport::TransportInfo& info, size_t requestedSize,
                                     const ibmw::transport::Context& ctx, transport::LoanedSampleHandle& outHandle)
{
    const std::string_view serializationType = SerializationTypeOf(ctx, info);
    const auto kvMap = ctx.GetMetaKeyVals();
    const size_t headerSize = ComputeCtxMetaHeaderSize(serializationType, kvMap);
    if (headerSize == 0) {
        return false;
    }
    size_t totalSize = 0;
    if (!CheckedAddSize(headerSize, requestedSize, totalSize) || totalSize > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    ShmLoanSlot* slot = pub->LoanSlot(totalSize);
    if (slot == nullptr) {
        return false;
    }
    if (EncodeCtxMetaHeader(slot->Chunk(), totalSize, static_cast<uint32_t>(totalSize), serializationType, kvMap) !=
        headerSize) {
        pub->ReleaseSlot(slot->Token());
        return false;
    }
    FillSlotHandle(outHandle, static_cast<char*>(slot->Chunk()) + headerSize, requestedSize,
                   transport::LoanMode::kCtxMetaThenPayloadUnreported, slot->Token(), this);
    return true;
}

bool ShmTransportDriver::LoanSample(const transport::TransportInfo& info, size_t requestedSize,
                                    transport::LoanMode mode, const ibmw::transport::Context* ctx,
                                    transport::LoanedSampleHandle& outHandle) noexcept
{
    if (mode == transport::LoanMode::kCtxMetaThenPayload) {
        if (ctx == nullptr) {
            MW_WARN("LoanSample: kCtxMetaThenPayload requires non-null ctx.");
            return false;
        }
        return LoanCtxMetaSample(info, requestedSize, *ctx, outHandle);
    }
    return LoanPodSample(info, requestedSize, outHandle);
}

bool ShmTransportDriver::LoanCtxMetaSample(const transport::TransportInfo& info, size_t requestedSize,
                                           const ibmw::transport::Context& ctx,
                                           transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        auto* pub = FindStdPublisher(operation, info.topic_name, info.msg_type);
        if (pub == nullptr) {
            MW_WARN(
                "LoanSample[ctx-meta]: standard topic not registered. Call RegisterSendType() for topic={} "
                "msg_type={} first.",
                info.topic_name, info.msg_type);
            return false;
        }
#ifdef IBMW_ENABLE_REPORTER_V1
        DirectLoanReporterOutcome outcome(pub->Reporter());
        if (!LoanCtxMeta(pub, info, requestedSize, ctx, outHandle)) {
            return false;
        }
        if (outcome.Reported()) {
            outHandle.mode = transport::LoanMode::kCtxMetaThenPayload;
        }
        outcome.MarkSuccess();
        return true;
#else
        return LoanCtxMeta(pub, info, requestedSize, ctx, outHandle);
#endif
    } catch (const std::exception& e) {
        MW_ERROR("LoanSample[ctx-meta] exception: {}", e.what());
        return false;
    }
}

// Inlined into LoanSample(), the only caller: the POD loan hot path stays one
// frame, with one prologue and one stack check.
[[gnu::always_inline]] inline bool ShmTransportDriver::LoanPodSample(const transport::TransportInfo& info,
                                                                     size_t requestedSize,
                                                                     transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        if (bus_.Generation() != bus_generation_) {
            return false;
        }
        // pod_pub_map_ is written under lifecycle_mutex_ in Init state only and is
        // frozen once kStart is stored (seq_cst); before that, look up under the
        // lock. The endpoint is copied: the lease keeps its publisher alive.
        std::optional<PodPublisherEndpoint> endpoint;
        {
            std::unique_lock<std::mutex> initLock(lifecycle_mutex_, std::defer_lock);
            if (state_.load() != State::kStart) {
                initLock.lock();
            }
            if (auto it = pod_pub_map_.find(TopicKey(info.topic_name, info.msg_type)); it != pod_pub_map_.end()) {
                endpoint = it->second;
            }
        }
        if (!endpoint) {
            MW_WARN("LoanSample: POD topic not registered. Call EnsurePodTopic first. topic={} msg_type={}",
                    info.topic_name, info.msg_type);
            return false;
        }
        // A slot, like ctx-meta loans: its tagged token tells a stale handle
        // from a new loan of the same chunk.
        ShmLoanSlot* slot = endpoint->publisher->LoanSlot(requestedSize, endpoint->alignment);
        if (slot == nullptr) {
            return false;
        }
        FillSlotHandle(outHandle, slot->Chunk(), requestedSize, transport::LoanMode::kPodOnly, slot->Token(), this);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("LoanSample exception: {}", e.what());
        return false;
    }
}

bool ShmTransportDriver::LoanSerialized(ShmPublisher* pub, const transport::TransportInfo& info,
                                        const ibmw::transport::Context& ctx, const void* msgPtr,
                                        transport::LoanedSampleHandle& outHandle, size_t& retries)
{
    const std::string_view serializationType = SerializationTypeOf(ctx, info);
    const auto kvMap = ctx.GetMetaKeyVals();
    size_t headerSize = 0;
    size_t chunkSize = 0;
    if (!SerializedLoanSizes(serializationType, kvMap, headerSize, chunkSize)) {
        return false;
    }
    for (size_t attempt = 0; attempt < kMaxLoanRetries; ++attempt) {
        ShmLoanSlot* slot = pub->LoanSlot(chunkSize);
        if (slot == nullptr) {
            MW_WARN("LoanSerializedSample: loan of {} bytes returned null on attempt {}", chunkSize, attempt);
            return false;
        }
        void* const token = slot->Token();
        void* const chunk = slot->Chunk();
        LoanGuard guard([pub, token] { pub->ReleaseSlot(token); });
        ibmw::util::InlineFlatBufferArrayAllocator allocator(static_cast<char*>(chunk) + headerSize,
                                                             chunkSize - headerSize);
        ibmw::util::BufferArray bufferArray(allocator.NativeHandle());
        if (info.msg_type_support_ref.Serialize(serializationType, msgPtr, bufferArray.AllocatorNativeHandle(),
                                                bufferArray.BufferArrayNativeHandle())) {
            const size_t payloadSize = bufferArray.BufferSize();
            if (!WriteSerializedHeader(chunk, chunkSize, headerSize, payloadSize, serializationType, kvMap)) {
                return false;
            }
            FillSlotHandle(outHandle, static_cast<char*>(chunk) + headerSize, payloadSize,
                           transport::LoanMode::kCtxMetaThenPayloadUnreported, token, this);
            guard.Disarm();
            return true;
        }
        if (!allocator.IsOutOfMemory()) {
            MW_ERROR("LoanSerializedSample: serialize failed for non-OOM reason (topic={} msg_type={})",
                     info.topic_name, info.msg_type);
            return false;
        }
        if (chunkSize > std::numeric_limits<uint32_t>::max() / 2) {
            break;
        }
        chunkSize *= 2;
        // A retry only when another loan follows; the last OOM ends the loop.
        if (attempt + 1 < kMaxLoanRetries) {
            ++retries;
        }
    }
    MW_ERROR("LoanSerializedSample: gave up after {} growth retries (final chunk_size={})", kMaxLoanRetries, chunkSize);
    return false;
}

bool ShmTransportDriver::LoanSerializedSample(const transport::TransportInfo& info, const ibmw::transport::Context& ctx,
                                              const void* msgPtr, transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        if (msgPtr == nullptr) {
            return false;
        }
        if (!info.msg_type_support_ref) {
            MW_WARN("LoanSerializedSample: msg_type_support_ref is empty -- caller must populate it.");
            return false;
        }
        auto* pub = FindStdPublisher(operation, info.topic_name, info.msg_type);
        if (pub == nullptr) {
            MW_WARN(
                "LoanSerializedSample: standard topic not registered. Call RegisterSendType() for topic={} "
                "msg_type={} first.",
                info.topic_name, info.msg_type);
            return false;
        }
#ifdef IBMW_ENABLE_REPORTER_V1
        DirectLoanReporterOutcome outcome(pub->Reporter());
        if (!LoanSerialized(pub, info, ctx, msgPtr, outHandle, outcome.retries)) {
            return false;
        }
        if (outcome.Reported()) {
            outHandle.mode = transport::LoanMode::kCtxMetaThenPayload;
        }
        outcome.MarkSuccess();
        return true;
#else
        size_t retries = 0;
        return LoanSerialized(pub, info, ctx, msgPtr, outHandle, retries);
#endif
    } catch (const std::exception& e) {
        MW_ERROR("LoanSerializedSample exception: {}", e.what());
        return false;
    } catch (...) {
        MW_ERROR("LoanSerializedSample threw an unknown exception.");
        return false;
    }
}

size_t ShmTransportDriver::ComputeCtxMetaHeaderSize(
    std::string_view serializationType, const std::unordered_map<std::string_view, std::string_view>& kv) noexcept
{
    if (serializationType.size() > std::numeric_limits<uint8_t>::max()) {
        return 0;
    }
    if (kv.size() > std::numeric_limits<uint8_t>::max()) {
        return 0;
    }
    size_t size = 4 + 1 + serializationType.size() + 1;
    for (const auto& [k, v] : kv) {
        if (k.size() > std::numeric_limits<uint16_t>::max() || v.size() > std::numeric_limits<uint16_t>::max()) {
            return 0;
        }
        size += 2 + k.size() + 2 + v.size();
    }
    return size;
}

size_t ShmTransportDriver::EncodeCtxMetaHeader(
    void* buffer, size_t bufferSize, uint32_t totalSize, std::string_view serializationType,
    const std::unordered_map<std::string_view, std::string_view>& kv) noexcept
{
    try {
        namespace util = ibmw::common::util;
        const size_t headerSize = ComputeCtxMetaHeaderSize(serializationType, kv);
        if (headerSize == 0 || bufferSize < headerSize) {
            return 0;
        }
        util::BufferOperator bufOper(static_cast<char*>(buffer), bufferSize);
        bufOper.SetUint32(totalSize);
        bufOper.SetString(serializationType, util::BufferLenType::kUInt8);
        bufOper.SetUint8(static_cast<uint8_t>(kv.size()));
        for (const auto& [k, v] : kv) {
            bufOper.SetString(k, util::BufferLenType::kUInt16);
            bufOper.SetString(v, util::BufferLenType::kUInt16);
        }
        return headerSize;
    } catch (const std::exception&) {
        return 0;
    }
}

void ShmTransportDriver::PublishLoaned(transport::LoanedSampleHandle& handle) noexcept
{
    TryPublishLoaned(handle);
}

namespace {

// kCtxMetaThenPayload: a ctx-meta loan counted in direct_shm_loan (same token).
bool IsShmLoanMode(transport::LoanMode mode) noexcept
{
#ifdef IBMW_ENABLE_REPORTER_V1
    if (mode == transport::LoanMode::kCtxMetaThenPayload) {
        return true;
    }
#endif
    return mode == transport::LoanMode::kCtxMetaThenPayloadUnreported || mode == transport::LoanMode::kPodOnly;
}

} // namespace

// The slot lives in its publisher, which ShmBus::Shutdown() frees, so a
// token is looked at only under a loan-return lease of this driver's bus
// generation. That gate stays open while shutdown prepares: a loan still held
// then can be given back, which is what the preparation waits for.
bool ShmTransportDriver::TryPublishLoaned(transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr || handle.source_driver != this ||
        !IsShmLoanMode(handle.mode)) {
        return false;
    }
    bool published = false;
    if (auto lease = bus_.TryAcquireLoanReturn(); lease && bus_.Generation() == bus_generation_) {
        ShmPublisher* owner = ShmLoanSlot::FromToken(handle.driver_token)->owner;
#ifdef IBMW_ENABLE_REPORTER_V1
        bool released = false;
        published = owner->PublishSlot(handle.driver_token, &released);
        if (handle.mode == transport::LoanMode::kCtxMetaThenPayload) {
            ReportDirectLoanReturn(owner->Reporter(), published, released);
        }
#else
        published = owner->PublishSlot(handle.driver_token);
#endif
    }
    ClearHandle(handle);
    return published;
}

void ShmTransportDriver::ReleaseLoaned(transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr || handle.source_driver != this ||
        !IsShmLoanMode(handle.mode)) {
        return;
    }
    if (auto lease = bus_.TryAcquireLoanReturn(); lease && bus_.Generation() == bus_generation_) {
        ShmPublisher* owner = ShmLoanSlot::FromToken(handle.driver_token)->owner;
#ifdef IBMW_ENABLE_REPORTER_V1
        const bool released = owner->ReleaseSlot(handle.driver_token);
        if (handle.mode == transport::LoanMode::kCtxMetaThenPayload) {
            ReportDirectLoanReturn(owner->Reporter(), false, released);
        }
#else
        owner->ReleaseSlot(handle.driver_token);
#endif
    }
    ClearHandle(handle);
}

#undef SHM_SEND_REQUIRE

} // namespace ibmw::extensions::shm_extension
