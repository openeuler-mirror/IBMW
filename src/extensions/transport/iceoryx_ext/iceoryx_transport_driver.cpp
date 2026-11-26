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

#include "iceoryx_ext/iceoryx_transport_driver.h"
#include "cpp/util/buffer_array_allocator.h"
#include "iceoryx_ext/global.h"
#include "iceoryx_ext/internal/checked_size.h"
#include "iceoryx_ext/internal/payload_size.h"
#include "iceoryx_ext/internal/reporter_bridge.h"
#ifdef IBMW_ENABLE_REPORTER_V1
#include "iceoryx_ext/internal/reporter_sidecar.h"
#endif
#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "iceoryx_posh/mepoo/chunk_header.hpp"
#include <limits>
#include "extension_api/ibmw_reporter_v1.h"
#include <dlfcn.h>

#if defined(__GNUC__) || defined(__clang__)
#define IBMW_NOINLINE __attribute__((noinline))
#else
#define IBMW_NOINLINE
#endif

namespace YAML {
template <>
struct convert<ibmw::extensions::iceoryx_extension::IceoryxTransportDriver::Options> {
    using Options = ibmw::extensions::iceoryx_extension::IceoryxTransportDriver::Options;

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

namespace ibmw::extensions::iceoryx_extension {
namespace {
constexpr std::string_view CORE_METRICS_LOSSLESS_PROFILE = "core_metrics_e2e_lossless_v1";
constexpr uint64_t CORE_METRICS_LOSSLESS_QUEUE_CAPACITY = 256;
// Byte size of the uint32 package size written at the start of every sample.
constexpr size_t PKG_SIZE_FIELD_SIZE = 4;
// Largest value a uint8 count field in the sample header can hold.
constexpr size_t MAX_UINT8_FIELD_VALUE = 255;
// Context meta is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;
// Byte size of the uint16 length prefix written before each meta string.
constexpr size_t UINT16_LEN_PREFIX_SIZE = 2;
// A loan that was too small is retried with a chunk this many times larger.
constexpr size_t CHUNK_GROWTH_FACTOR = 2;

} // namespace

std::optional<IoxDeliveryOptions> IceoryxTransportDriver::ResolveDeliveryOptions(const Options& options) noexcept
{
    const bool anyExplicit = !options.benchmark_profile.empty() || !options.publisher_too_slow_policy.empty() ||
                             !options.subscriber_queue_full_policy.empty() || options.subscriber_queue_capacity != 1;
    if (!anyExplicit) {
        return IoxDeliveryOptions{};
    }
    if (options.benchmark_profile != CORE_METRICS_LOSSLESS_PROFILE ||
        options.publisher_too_slow_policy != "WAIT_FOR_CONSUMER" ||
        options.subscriber_queue_full_policy != "BLOCK_PRODUCER" ||
        options.subscriber_queue_capacity != CORE_METRICS_LOSSLESS_QUEUE_CAPACITY) {
        return std::nullopt;
    }
    return IoxDeliveryOptions{.lossless = true, .queue_capacity = CORE_METRICS_LOSSLESS_QUEUE_CAPACITY};
}

IceoryxTransportDriver::~IceoryxTransportDriver()
{
    DestroyDriverReporterState(reporter_state_);
}

namespace {
const ibmw_reporter_v1* QueryHostReporter() noexcept
{
    void* host = dlopen(nullptr, RTLD_NOW | RTLD_LOCAL);
    if (!host) {
        return nullptr;
    }
    using Query = const ibmw_reporter_v1* (*)(void);
    auto query = reinterpret_cast<Query>(dlsym(host, "ibmw_reporter_query_v1"));
    const ibmw_reporter_v1* api = query ? query() : nullptr;
    dlclose(host);
    return api;
}
} // namespace
#ifdef IBMW_ENABLE_REPORTER_V1
namespace {
bool ValidReporter(const ibmw_reporter_v1* api) noexcept
{
    return api && api->abi_version == IBMW_REPORTER_ABI_VERSION_V1 &&
           api->struct_size >= offsetof(ibmw_reporter_v1, add) + sizeof(api->add) && api->register_slot && api->add;
}
void ReporterAdd(const ibmw_reporter_v1* api, ibmw_reporter_slot_v1* slot, uint64_t value) noexcept
{
    if (api && api->add && slot) {
        api->add(api->owner, slot, value);
    }
}
} // namespace
#endif

extern "C" IBMW_ICEORYX_EXPORT const ibmw_reporter_v1* ibmw_iceoryx_query_host_reporter_v1(void) noexcept
{
    const auto* api = QueryHostReporter();
#ifdef IBMW_ENABLE_REPORTER_V1
    return ValidReporter(api) ? api : nullptr;
#else
    return api;
#endif
}
void IceoryxTransportDriver::Initialize(YAML::Node optionsNode)
{
    static_assert(std::is_nothrow_move_assignable_v<Options>);
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    // shm_init_size is an extension option checked by IceoryxBus::Initialize;
    // a copy in the driver options is a legacy field and ignored.

    MW_REQUIRE(state_.load() == State::kPreInit, "Iceoryx transport driver can only be initialized once.");

    Options options;
    if (optionsNode && !optionsNode.IsNull()) {
        MW_REQUIRE(
            !optionsNode["executor"] && !optionsNode["callback_executor"] && !optionsNode["subscribers"],
            "Iceoryx transport driver does not support callback executor options; "
            "use listener_thread_* options or the Context::CreateSubscriber(..., executor, cb) API-layer binding.");
        options = optionsNode.as<Options>();
    }

    const auto delivery = ResolveDeliveryOptions(options);
    MW_REQUIRE(delivery.has_value(),
               "Iceoryx benchmark delivery controls must be omitted (legacy "
               "defaults) or exactly core_metrics_e2e_lossless_v1 with "
               "WAIT_FOR_CONSUMER, BLOCK_PRODUCER, and queue capacity 256.");
    iceoryx_bus_.SetDeliveryOptions(*delivery);
    options_ = std::move(options);
    reporter_state_ = CreateDriverReporterState();
    if (DriverReporterActive(reporter_state_)) {
        raw_ctx_loan_dispatch_ = &IceoryxTransportDriver::ReportedRawCtxLoan;
        serialized_ctx_loan_dispatch_ = &IceoryxTransportDriver::ReportedSerializedCtxLoan;
    } else {
        raw_ctx_loan_dispatch_ = &IceoryxTransportDriver::PlainRawCtxLoan;
        serialized_ctx_loan_dispatch_ = &IceoryxTransportDriver::PlainSerializedCtxLoan;
    }
    state_.store(State::kInit);
}

void IceoryxTransportDriver::Start()
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    state_.store(State::kStart);
}

bool IceoryxTransportDriver::CanShutdownFromCurrentThread() const noexcept
{
    return !IsIceoryxListenerCallbackThread();
}

bool IceoryxTransportDriver::TryPrepareShutdown(std::chrono::milliseconds timeout) noexcept
{
    if (!CanShutdownFromCurrentThread()) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
        shutdown_started_ = true;
    }
    return iceoryx_bus_.TryPrepareShutdown(timeout);
}

void IceoryxTransportDriver::Shutdown()
{
    if (IsIceoryxListenerCallbackThread()) {
        MW_ERROR(
            "IceoryxTransportDriver::Shutdown cannot run on an iceoryx listener callback thread; runtime lifecycle "
            "shutdown must run on its owner thread.");
        return;
    }
    if (state_.load() == State::kShutdown) {
        return;
    }
    if (!TryPrepareShutdown(std::chrono::seconds(1))) {
        MW_ERROR(
            "IceoryxTransportDriver::Shutdown could not prepare; resources "
            "remain intact for a retry.");
        return;
    }

    iceoryx_bus_.Shutdown();
    state_.store(State::kShutdown);
}

bool IceoryxTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_) {
            return false;
        }
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
        namespace util = ibmw::common::util;

        const auto& info = sendTypeWrapper.info;
        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        bool publisherCreated = false;
        auto* publisher = iceoryx_bus_.RegisterPublisher(pattern, 0, &publisherCreated);
        if (!publisher) {
            return false;
        }
        if (!internal::PreparePublisherRegistration(
                publisherCreated,
                [this, &publisher, &info, &publisherCreated] {
                    return PreparePublisherReporter(reporter_state_, publisher, info, publisherCreated);
                },
                [this, &pattern, &publisher] { iceoryx_bus_.RollbackPublisher(pattern, publisher); })) {
            return false;
        }

        MW_INFO("Register publish type to iceoryx transport, url: {}", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    } catch (...) {
        MW_ERROR("RegisterSendType failed with an unknown exception.");
        return false;
    }
}

bool IceoryxTransportDriver::RegisterLoanedPodTopic(const runtime::core::transport::TransportInfo& info,
                                                    size_t initialSizeHint, size_t alignment) noexcept
{
    if (state_.load() != State::kInit) {
        MW_ERROR("Loaned POD topics can only be registered in Init state.");
        return false;
    }
    return EnsurePodTopic(info.topic_name, info.msg_type, initialSizeHint, alignment);
}

namespace {
// Applies the listener thread options once, on the first message.
void ApplyListenerThreadOptions(const IceoryxTransportDriver::Options& listenerOptions)
{
    auto threadName = listenerOptions.listener_thread_name;
    if (!threadName.empty()) {
        runtime::core::util::SetNameForCurrentThread(threadName);
    }

    auto cpuSet = listenerOptions.listener_thread_bind_cpu;
    if (!cpuSet.empty()) {
        runtime::core::util::BindCpuForCurrentThread(cpuSet);
    }

    auto schedPolicy = listenerOptions.listener_thread_sched_policy;
    if (!schedPolicy.empty()) {
        runtime::core::util::SetCpuSchedForCurrentThread(schedPolicy);
    }
}

// read data from shared memory : pkg_size | serialization_type | ctx_num | ctx_key1 | ctx_val1 | ... |
// ctx_keyN | ctx_valN | msg_buffer
void DeliverTransportSample(runtime::core::transport::MessageHandlerTool& msgHandlerTool, const void* payload,
                            uint32_t pkgSize)
{
    namespace util = ibmw::common::util;

    auto ctxPtr =
        std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

    util::ConstBufferOperator bufOper(static_cast<const char*>(payload) + PKG_SIZE_FIELD_SIZE,
                                      pkgSize - PKG_SIZE_FIELD_SIZE);

    // get serialization type
    std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
    ctxPtr->SetSerializationType(serializationType);

    //  get context meta
    size_t ctxNum = bufOper.GetUint8();
    for (size_t ii = 0; ii < ctxNum; ++ii) {
        auto key = bufOper.GetString(util::BufferLenType::kUInt16);
        auto val = bufOper.GetString(util::BufferLenType::kUInt16);
        ctxPtr->SetMetaValue(key, val);
    }

    ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, "iceoryx");

    // get msg buffer
    auto remainingBuf = bufOper.GetRemainingBuffer();

    msgHandlerTool.DoMessageCallback(ctxPtr, serializationType, static_cast<const void*>(remainingBuf.data()),
                                     remainingBuf.size());
}

// Message handle of one subscribed url; listener thread options apply on its first message.
IceoryxBus::MsgHandleFunc MakeTransportHandle(
    const IceoryxTransportDriver::Options& options,
    std::shared_ptr<runtime::core::transport::MessageHandlerTool> msgHandlerTool)
{
    auto schedInfoSet = std::make_shared<std::atomic_bool>(false);
    auto listenerOptions = options;

    return [schedInfoSet, listenerOptions = std::move(listenerOptions), msgHandlerTool](
               const void* payload, size_t payloadSize, std::function<void()>&& release) {
        const auto validatedPkgSize = internal::ValidateEncodedPayloadSize(payload, payloadSize);
        if (!validatedPkgSize) {
            MW_WARN_INTERVAL(1000, "Discard malformed iceoryx transport chunk: size {}.", payloadSize);
            if (release) {
                release();
            }
            return;
        }
        try {
            // if not set sched info, set it
            if (!schedInfoSet->exchange(true)) [[unlikely]] {
                ApplyListenerThreadOptions(listenerOptions);
            }
            DeliverTransportSample(*msgHandlerTool, payload, *validatedPkgSize);
        } catch (const std::exception& e) {
            MW_WARN_INTERVAL(1000, "Handle Iceoryx transport msg failed, exception info: {}", e.what());
        } catch (...) {
            MW_WARN_INTERVAL(1000, "Handle Iceoryx transport msg failed with an unknown exception.");
        }
        if (release) {
            release();
        }
    };
}
} // namespace

bool IceoryxTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_) {
            return false;
        }
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = messageHandler.info;
        std::string pattern =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        auto findItr = message_handler_map_.find(pattern);
        if (findItr != message_handler_map_.end()) {
            findItr->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        // if not registered, register subscriber with url bind to handle to iceoryx
        auto msgHandlerTool = std::make_shared<runtime::core::transport::MessageHandlerTool>();
        msgHandlerTool->AddMessageHandlerWrapper(&messageHandler);

        auto handle = MakeTransportHandle(options_, msgHandlerTool);

        auto registration = iceoryx_bus_.RegisterSubscriber(pattern, std::move(handle));
        try {
            const auto emplaceResult = message_handler_map_.emplace(pattern, std::move(msgHandlerTool));
            if (!emplaceResult.second) {
                throw std::runtime_error("Iceoryx message handler URL is already registered");
            }
        } catch (...) {
            registration->Stop();
            throw;
        }

        MW_INFO("Register subscribe type  to iceoryx transport, url: {}", pattern);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

// dynamic allocation for loaned shm:
//         .---------------if not enough -----------------.
//         |                                              |
//         v                                              |
// release old shm   ——> loan double size   ——> try to write msg on shm  ——> if enough then publish
namespace {
template <typename MetaArray>
void WriteSerializationAndMeta(ibmw::common::util::BufferOperator& bufOper, std::string_view serializationType,
                               const MetaArray& metaKeyValsArray, size_t metaKeyValsArrayLen)
{
    namespace util = ibmw::common::util;

    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

    bufOper.SetUint8(static_cast<uint8_t>(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY));
    for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
        bufOper.SetString(ibmw::util::ToStdStringView(metaKeyValsArray[ii]), util::BufferLenType::kUInt16);
    }
}

// publish with cache
template <typename MetaArray>
void PublishCached(IoxPublisher& pub, const ibmw::util::BufferArrayView& bufferArrayView,
                   std::string_view serializationType, const MetaArray& metaKeyValsArray, size_t metaKeyValsArrayLen,
                   size_t contextMetaKvSize)
{
    const auto* bufferArrayData = bufferArrayView.Data();
    const size_t bufferArrayLen = bufferArrayView.Size();
    size_t msgSize = bufferArrayView.BufferSize();

    size_t shnSize = PKG_SIZE_FIELD_SIZE + 1 + serializationType.size() + contextMetaKvSize + msgSize;
    auto loanedShm = pub.LoanShm(shnSize);
    ibmw::common::util::BufferOperator bufOper(static_cast<char*>(loanedShm.Ptr()), loanedShm.Size());

    bufOper.SetUint32(shnSize);

    WriteSerializationAndMeta(bufOper, serializationType, metaKeyValsArray, metaKeyValsArrayLen);

    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
        bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
    }

    pub.SendShm(loanedShm);
}

// release old shm and loan a new size shm
void GrowLoanedShm(IoxPublisher& pub, IoxLoanedShm& loanedShm)
{
    if (loanedShm.Size() == std::numeric_limits<size_t>::max()) {
        throw std::length_error("Iceoryx shm growth overflow");
    }
    pub.UpdateLoanShm(loanedShm, loanedShm.Size() + 1U);
}

// publish without cache
template <typename MetaArray>
void PublishSerialized(IoxPublisher& pub, const runtime::core::transport::MessageFrame& msgWrapper,
                       std::string_view serializationType, const MetaArray& metaKeyValsArray,
                       size_t metaKeyValsArrayLen, size_t contextMetaKvSize)
{
    size_t minShmSize = PKG_SIZE_FIELD_SIZE + 1 + serializationType.size() + contextMetaKvSize;
    auto loanedShm = pub.LoanShm(minShmSize);

    while (true) {
        ibmw::common::util::BufferOperator bufOper(static_cast<char*>(loanedShm.Ptr()), loanedShm.Size());

        // skip pkg_size
        bufOper.Skip(PKG_SIZE_FIELD_SIZE);

        // write serialization type and context meta on loaned shm
        WriteSerializationAndMeta(bufOper, serializationType, metaKeyValsArray, metaKeyValsArrayLen);

        // write msg on loaned shm
        ibmw::util::InlineFlatBufferArrayAllocator allocator(static_cast<char*>(loanedShm.Ptr()) + minShmSize,
                                                             loanedShm.Size() - minShmSize);
        ibmw::util::BufferArray bufferArray(allocator.NativeHandle());

        bool serializeRet = msgWrapper.info.msg_type_support_ref.Serialize(serializationType, msgWrapper.msg_ptr,
                                                                           bufferArray.AllocatorNativeHandle(),
                                                                           bufferArray.BufferArrayNativeHandle());
        if (!serializeRet) [[unlikely]] {
            if (!allocator.IsOutOfMemory()) {
                MW_THROW("Serialize failed.");
            }
            GrowLoanedShm(pub, loanedShm);
            continue;
        }

        // write info pkg length on loaned shm
        bufOper.JumpTo(0);
        bufOper.SetUint32(minShmSize + bufferArray.BufferSize());

        break;
    }

    pub.SendShm(loanedShm);
}
} // namespace

// dynamic allocation for loaned shm:
//         .---------------if not enough -----------------.
//         |                                              |
//         v                                              |
// release old shm   ——> loan double size   ——> try to write msg on shm  ——> if enough then publish
void IceoryxTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return;
        }
        namespace util = ibmw::common::util;

        const auto& info = msgWrapper.info;

        std::string iceoryxPubTopic =
            std::string("/transport/") + util::UrlEncode(info.topic_name) + "/" + util::UrlEncode(info.msg_type);

        // find publisher
        auto* ioxPubCtxPtr = iceoryx_bus_.GetPublisher(operation, iceoryxPubTopic);
        MW_REQUIRE(ioxPubCtxPtr != nullptr, "Url: {} not registered for publishing!", iceoryxPubTopic);

        auto publishTypeSupportRef = info.msg_type_support_ref;

        // get serialization type
        std::string_view serializationType = msgWrapper.ctx_ref.GetSerializationType();
        if (serializationType.empty()) {
            serializationType = publishTypeSupportRef.DefaultSerializationType();
        }

        // statistics context meta
        auto [metaKeyValsArray, metaKeyValsArrayLen] = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        MW_REQUIRE(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY <= MAX_UINT8_FIELD_VALUE,
                   "Too much context meta, require less than {}, but actually {}.", MAX_UINT8_FIELD_VALUE,
                   metaKeyValsArrayLen / META_STRINGS_PER_ENTRY);

        size_t contextMetaKvSize = 1;
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            contextMetaKvSize += (UINT16_LEN_PREFIX_SIZE + metaKeyValsArray[ii].len);
        }

        // check serialization cache
        auto& serializationCache = msgWrapper.serialization_cache;
        auto finditr = serializationCache.find(serializationType);
        if (finditr != serializationCache.end()) {
            PublishCached(*ioxPubCtxPtr, *finditr->second, serializationType, metaKeyValsArray, metaKeyValsArrayLen,
                          contextMetaKvSize);

            MW_TRACE("Iceoryx publish to '{}'", iceoryxPubTopic);

            return;
        }

        // publish without cache
        CheckMsg(msgWrapper);

        PublishSerialized(*ioxPubCtxPtr, msgWrapper, serializationType, metaKeyValsArray, metaKeyValsArrayLen,
                          contextMetaKvSize);

        MW_TRACE("Iceoryx publish to '{}'", iceoryxPubTopic);

        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

// ====================================================================
// Zero-copy POD path
// ====================================================================
// URL convention:
//   normal pub/sub : /transport/<topic>/<msg_type>
//   POD zero-copy  : /transport_zc_pod/<topic>/<msg_type>
// Different URL prefix => different iceoryx ServiceDescription, so POD
// subscribers never see standard publishers' framed bytes (which would
// otherwise be misinterpreted as raw payload).

namespace {
inline std::string MakePodKey(std::string_view topic, std::string_view msgType)
{
    std::string k;
    k.reserve(topic.size() + 1 + msgType.size());
    k.append(topic).append("|").append(msgType);
    return k;
}

inline std::string MakePodUrl(std::string_view topic, std::string_view msgType)
{
    namespace util = ibmw::common::util;
    return std::string("/transport_zc_pod/") + util::UrlEncode(topic) + "/" + util::UrlEncode(msgType);
}

inline std::string MakeStdTransportUrl(std::string_view topic, std::string_view msgType)
{
    namespace util = ibmw::common::util;
    return std::string("/transport/") + util::UrlEncode(topic) + "/" + util::UrlEncode(msgType);
}

// The handle mode distinguishes this two-pointer plain token from the
// ops-backed reported token. POD handles store IoxPublisher* directly.
struct PlainCtxMetaLoanToken {
    ibmw::extensions::iceoryx_extension::IoxPublisher* pub;
    void* chunkPtr;
};
static_assert(sizeof(PlainCtxMetaLoanToken) == sizeof(IoxPublisher*) + sizeof(void*));

struct CtxMetaLoanToken {
    ibmw::extensions::iceoryx_extension::IoxPublisher* pub;
    void* chunkPtr; // start of iceoryx user payload (i.e. base of header)
#ifdef IBMW_ENABLE_REPORTER_V1
    const DirectPublisherOps* ops;
#else
    size_t totalSize; // header_size + payload_size, for pkg_size field
#endif
};
static_assert(sizeof(CtxMetaLoanToken) == sizeof(IoxPublisher*) + sizeof(void*) +
#ifdef IBMW_ENABLE_REPORTER_V1
                                              sizeof(DirectPublisherOps*)
#else
                                              sizeof(size_t)
#endif
);

class RawLoanGuard {
public:
    RawLoanGuard(IoxPublisher* publisher, void* chunk) noexcept : publisher_(publisher), chunk_(chunk) {}
    ~RawLoanGuard()
    {
        if (chunk_ != nullptr) {
            publisher_->ReleaseRaw(chunk_);
        }
    }

    RawLoanGuard(const RawLoanGuard&) = delete;
    RawLoanGuard& operator=(const RawLoanGuard&) = delete;

    void Disarm() noexcept { chunk_ = nullptr; }

private:
    IoxPublisher* publisher_;
    void* chunk_;
};
} // namespace

bool IceoryxTransportDriver::EnsurePodTopic(std::string_view topic, std::string_view msgType, size_t initialSizeHint,
                                            size_t alignment) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_ || state_.load() != State::kInit) {
            return false;
        }
        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        if (initialSizeHint == 0 || initialSizeHint > std::numeric_limits<uint32_t>::max() || alignment == 0 ||
            alignment > std::numeric_limits<uint32_t>::max() || (alignment & (alignment - 1)) != 0) {
            MW_ERROR("EnsurePodTopic: invalid size/alignment ({}, {})", initialSizeHint, alignment);
            return false;
        }
        auto key = MakePodKey(topic, msgType);
        if (const auto existing = pod_pub_map_.find(key); existing != pod_pub_map_.end()) {
            return existing->second.initial_size_hint == initialSizeHint && existing->second.alignment == alignment;
        }

        auto url = MakePodUrl(topic, msgType);
        iceoryx_bus_.RegisterPublisher(url, initialSizeHint);
        auto* pub = iceoryx_bus_.GetPublisher(operation, url);
        if (pub == nullptr) {
            MW_ERROR("EnsurePodTopic: failed to obtain publisher for url={}", url);
            return false;
        }
        pod_pub_map_.emplace(std::move(key), PodPublisherEndpoint{pub, initialSizeHint, alignment});
        MW_INFO("Registered iceoryx zero-copy POD publisher, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("EnsurePodTopic exception: {}", e.what());
        return false;
    }
}

bool IceoryxTransportDriver::RegisterPodSubscriber(std::string_view topic, std::string_view msgType,
                                                   PodMessageCallback callback) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    try {
        if (shutdown_started_ || state_.load() != State::kInit) {
            return false;
        }
        auto url = MakePodUrl(topic, msgType);

        auto cbStorage = std::make_shared<PodMessageCallback>(std::move(callback));

        auto handle = [cbStorage](const void* payload, size_t payloadSize, std::function<void()>&& release) {
            try {
                (*cbStorage)(payload, payloadSize);
            } catch (const std::exception& e) {
                MW_WARN_INTERVAL(1000, "POD subscriber callback threw: {}", e.what());
            } catch (...) {
                MW_WARN_INTERVAL(1000, "POD subscriber callback threw an unknown exception.");
            }
            if (release) {
                release();
            }
        };

        iceoryx_bus_.RegisterSubscriber(url, std::move(handle));
        MW_INFO("Registered iceoryx zero-copy POD subscriber, url: {}", url);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("RegisterPodSubscriber exception: {}", e.what());
        return false;
    }
}

// Phase 7 §7.3 §U: receiver-side zero-copy fast lane override.
// Forward to the existing RegisterPodSubscriber() machinery — same POD
// URL ("/transport_zc_pod/<topic>/<msg_type>") so a sender that loaned
// via LoanSample(kPodOnly) and a receiver that attached via this path
// see each other on the SHM channel without any header / ctx-meta in
// between. The dispatcher-supplied LoanedMessageHandlerCallback gets
// wrapped in a callback that drops ctx_ptr (POD path has none) and forwards
// the real release token to the dispatcher.
bool IceoryxTransportDriver::AttachLoaned(
    const runtime::core::transport::LoanedMessageHandlerWrapper& messageHandler) noexcept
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
        auto loanedCb = messageHandler.callback;
        auto handle = [loanedCb = std::move(loanedCb)](const void* payload, size_t size,
                                                       std::function<void()>&& release) {
            loanedCb(nullptr, payload, size, std::move(release)); // ctxPtr = nullptr
        };
        return static_cast<bool>(
            iceoryx_bus_.RegisterSubscriber(MakePodUrl(info.topic_name, info.msg_type), std::move(handle)));
    } catch (const std::exception& e) {
        MW_ERROR("AttachLoaned exception: {}", e.what());
        return false;
    }
}

namespace {
class IoxLoanedSubscriptionHandle final : public runtime::core::transport::LoanedSubscriptionHandle {
public:
    explicit IoxLoanedSubscriptionHandle(std::shared_ptr<IoxSubscriptionState> state) : state_(std::move(state)) {}
    ~IoxLoanedSubscriptionHandle() override
    {
        // Stop is nonblocking. The state remains strongly owned by the bus
        // registry until its worker has detached the listener and observed both
        // callback and retained-loan quiescence; only then does it deregister.
        Stop();
    }

    void Stop() noexcept override { state_->Stop(); }
    bool Close(std::chrono::milliseconds timeout) noexcept override { return state_->Close(timeout); }

private:
    std::shared_ptr<IoxSubscriptionState> state_;
};
} // namespace

std::unique_ptr<runtime::core::transport::LoanedSubscriptionHandle> IceoryxTransportDriver::AttachLoanedRetained(
    const runtime::core::transport::LoanedMessageHandlerWrapper& messageHandler,
    runtime::core::transport::RetainedLoanOptions options) noexcept
{
    std::lock_guard<std::mutex> lifecycleLock(lifecycle_mutex_);
    if (state_.load() != State::kInit || options.max_outstanding == 0 ||
        options.max_outstanding > iox::MAX_CHUNKS_HELD_PER_SUBSCRIBER_SIMULTANEOUSLY) {
        MW_ERROR("Invalid retained loan max_outstanding {}; iceoryx supports 1..{}.", options.max_outstanding,
                 iox::MAX_CHUNKS_HELD_PER_SUBSCRIBER_SIMULTANEOUSLY);
        return nullptr;
    }
    if (shutdown_started_) {
        return nullptr;
    }

    try {
        const auto& info = messageHandler.info;
        const auto url = MakePodUrl(info.topic_name, info.msg_type);
        if (!iceoryx_bus_.ReserveSubscriberUrl(url)) {
            return nullptr;
        }
        auto callback = messageHandler.callback;
        IoxSubscriberRegistrationOptions registrationOptions{
            .retained = true, .url_reserved = true, .max_outstanding = options.max_outstanding};
        if (!PrepareSubscriptionReporter(reporter_state_, registrationOptions, info.topic_name, info.msg_type)) {
            iceoryx_bus_.RollbackSubscriberUrl(url);
            return nullptr;
        }
        auto state = iceoryx_bus_.RegisterSubscriber(
            url,
            [callback = std::move(callback)](const void* payload, size_t size, std::function<void()>&& release) {
                callback(nullptr, payload, size, std::move(release));
            },
            std::move(registrationOptions));
        if (!CommitSubscriptionReporter(state.get())) {
            // The state owns the transaction. Its stop worker closes and detaches
            // callbacks, waits for callbacks and retained loans, removes the
            // committed URL, and only then destroys (aborts) the transaction.
            iceoryx_bus_.AbortSubscriber(state);
            return nullptr;
        }
        return std::make_unique<IoxLoanedSubscriptionHandle>(std::move(state));
    } catch (const std::exception& e) {
        iceoryx_bus_.RollbackSubscriberUrl(MakePodUrl(messageHandler.info.topic_name, messageHandler.info.msg_type));
        MW_ERROR("AttachLoanedRetained exception: {}", e.what());
        return nullptr;
    } catch (...) {
        iceoryx_bus_.RollbackSubscriberUrl(MakePodUrl(messageHandler.info.topic_name, messageHandler.info.msg_type));
        MW_ERROR("AttachLoanedRetained failed with an unknown exception.");
        return nullptr;
    }
}

#ifdef IBMW_ENABLE_REPORTER_V1
template <bool Reported>
IBMW_NOINLINE bool DirectPublisherOps::RawLoanImpl(const DirectPublisherOps* ops, IceoryxTransportDriver* driver,
                                                   IoxPublisher* pub,
                                                   const runtime::core::transport::TransportInfo& info,
                                                   size_t requestedSize, const ibmw::transport::Context& ctx,
                                                   runtime::core::transport::LoanedSampleHandle& outHandle)
{
    DirectLoanReporterOutcome<Reported> outcome(Reported ? const_cast<DirectReporterBinding*>(&ops->binding) : nullptr);
    std::string_view serializationType = ctx.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }
    auto kvMap = ctx.GetMetaKeyVals();
    const size_t headerSize = driver->ComputeCtxMetaHeaderSize(serializationType, kvMap);
    if (headerSize == 0) {
        return false;
    }
    size_t totalSize = 0;
    if (!internal::CheckedAddSize(headerSize, requestedSize, totalSize) ||
        totalSize > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    void* chunk = pub->LoanRaw(totalSize);
    if (!chunk) {
        return false;
    }
    RawLoanGuard chunkGuard(pub, chunk);
    if (driver->EncodeCtxMetaHeader(chunk, totalSize, static_cast<uint32_t>(totalSize), serializationType, kvMap) !=
        headerSize) {
        return false;
    }
    auto* token = new CtxMetaLoanToken{pub, chunk, ops};
    chunkGuard.Disarm();
    outHandle.user_payload_ptr = static_cast<char*>(chunk) + headerSize;
    outHandle.user_payload_size = requestedSize;
    outHandle.mode = runtime::core::transport::LoanMode::kCtxMetaThenPayload;
    outHandle.driver_token = token;
    outHandle.source_driver = driver;
    if constexpr (Reported) {
        outcome.MarkSuccess();
    }
    return true;
}

bool IceoryxTransportDriver::ReportedRawCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* pub,
                                                const runtime::core::transport::TransportInfo& info,
                                                size_t requestedSize, const ibmw::transport::Context& ctx,
                                                runtime::core::transport::LoanedSampleHandle& outHandle)
{
    const auto* ops = ReporterSidecarAccess::DirectOps(pub);
    if (ops == nullptr || ops->raw_loan == nullptr) {
        return false;
    }
    return ops->raw_loan(ops, driver, pub, info, requestedSize, ctx, outHandle);
}

template bool DirectPublisherOps::RawLoanImpl<true>(const DirectPublisherOps*, IceoryxTransportDriver*, IoxPublisher*,
                                                    const runtime::core::transport::TransportInfo&, size_t,
                                                    const ibmw::transport::Context&,
                                                    runtime::core::transport::LoanedSampleHandle&);
#endif

bool IceoryxTransportDriver::PlainRawCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* pub,
                                             const runtime::core::transport::TransportInfo& info, size_t requestedSize,
                                             const ibmw::transport::Context& ctx,
                                             runtime::core::transport::LoanedSampleHandle& outHandle)
{
    std::string_view serializationType = ctx.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }
    auto kvMap = ctx.GetMetaKeyVals();
    const size_t headerSize = ComputeCtxMetaHeaderSize(serializationType, kvMap);
    if (headerSize == 0) {
        return false;
    }
    size_t totalSize = 0;
    if (!internal::CheckedAddSize(headerSize, requestedSize, totalSize) ||
        totalSize > std::numeric_limits<uint32_t>::max()) {
        return false;
    }
    void* chunk = pub->LoanRaw(totalSize);
    if (chunk == nullptr) {
        return false;
    }
    RawLoanGuard chunkGuard(pub, chunk);
    if (EncodeCtxMetaHeader(chunk, totalSize, static_cast<uint32_t>(totalSize), serializationType, kvMap) !=
        headerSize) {
        return false;
    }
    auto* token = new PlainCtxMetaLoanToken{pub, chunk};
    chunkGuard.Disarm();
    outHandle.user_payload_ptr = static_cast<char*>(chunk) + headerSize;
    outHandle.user_payload_size = requestedSize;
    outHandle.mode = runtime::core::transport::LoanMode::kCtxMetaThenPayloadUnreported;
    outHandle.driver_token = token;
    outHandle.source_driver = driver;
    return true;
}

#ifndef IBMW_ENABLE_REPORTER_V1
bool IceoryxTransportDriver::ReportedRawCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* publisher,
                                                const runtime::core::transport::TransportInfo& info,
                                                size_t requestedSize, const ibmw::transport::Context& context,
                                                runtime::core::transport::LoanedSampleHandle& handle)
{
    return PlainRawCtxLoan(driver, publisher, info, requestedSize, context, handle);
}
#endif

bool IceoryxTransportDriver::LoanSample(const runtime::core::transport::TransportInfo& info, size_t requestedSize,
                                        runtime::core::transport::LoanMode mode, const ibmw::transport::Context* ctx,
                                        runtime::core::transport::LoanedSampleHandle& outHandle) noexcept
{
    // Phase 7 §X1: ctx-meta path collapsed into the base virtual function.
    if (mode == runtime::core::transport::LoanMode::kCtxMetaThenPayload) {
        if (ctx == nullptr) {
            MW_WARN("LoanSample: kCtxMetaThenPayload requires non-null ctx.");
            return false;
        }
        return LoanCtxMetaSample(info, requestedSize, *ctx, outHandle);
    }

    // kPodOnly path (ctx ignored).
    return LoanPodSample(info, requestedSize, outHandle);
}

bool IceoryxTransportDriver::LoanCtxMetaSample(const runtime::core::transport::TransportInfo& info,
                                               size_t requestedSize, const ibmw::transport::Context& ctx,
                                               runtime::core::transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        auto url = MakeStdTransportUrl(info.topic_name, info.msg_type);
        auto* pub = iceoryx_bus_.GetPublisher(operation, url);
        if (pub == nullptr) {
            MW_WARN(
                "LoanSample[ctx-meta]: standard topic not registered. "
                "Call RegisterSendType() for topic={} msg_type={} first.",
                info.topic_name, info.msg_type);
            return false;
        }

        return raw_ctx_loan_dispatch_(this, pub, info, requestedSize, ctx, outHandle);
    } catch (const std::exception& e) {
        MW_ERROR("LoanSample[ctx-meta] exception: {}", e.what());
        return false;
    }
}

// Inlined into LoanSample(), the only caller: the POD loan hot path stays one
// frame, with one prologue and one stack check.
[[gnu::always_inline]] inline bool IceoryxTransportDriver::LoanPodSample(
    const runtime::core::transport::TransportInfo& info, size_t requestedSize,
    runtime::core::transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        auto key = MakePodKey(info.topic_name, info.msg_type);
        auto it = pod_pub_map_.find(key);
        if (it == pod_pub_map_.end()) {
            MW_WARN(
                "LoanSample: POD topic not registered. Call EnsurePodTopic first. "
                "topic={} msg_type={}",
                info.topic_name, info.msg_type);
            return false;
        }
        void* chunk = it->second.publisher->LoanRaw(requestedSize, it->second.alignment);
        if (chunk == nullptr) {
            return false;
        }

        outHandle.user_payload_ptr = chunk;
        outHandle.user_payload_size = requestedSize;
        outHandle.mode = runtime::core::transport::LoanMode::kPodOnly;
        outHandle.driver_token = static_cast<void*>(it->second.publisher);
        outHandle.source_driver = this; // Phase 7 §7.3 §K-3.3
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("LoanSample exception: {}", e.what());
        return false;
    }
}

// Mirrors the auto-grow loop in Send() but expressed against the public
// LoanRaw/ReleaseRaw API (LoanRaw doesn't have UpdateLoanShm-style in-place
// growth; we must release the old chunk and loan a bigger one). Each retry
// re-encodes the header because the chunkPtr changes; this is cheap (the
// header is 9 bytes for "cdr"+0 ctx-meta, ~50 B with a couple of KVs) and
// keeps the post-condition simple: chunk is fully populated on success.
// `INITIAL_PAYLOAD_HINT` is the starting payload region size when no better
// hint is available. The small margin covers ordinary CDR encapsulation,
// alignment, and sequence-length overhead around a 4 KiB value. Larger
// payloads still grow geometrically.
namespace {
constexpr size_t INITIAL_PAYLOAD_HINT = 4 * 1024 + 64;
constexpr size_t MAX_LOAN_RETRIES = 16; // 4 KB * 2^16 ~= 256 MB cap

struct PlainSerializedLoanPolicy {
    void Retry() noexcept {}
    void MarkSuccess() noexcept {}
    void* MakeToken(IoxPublisher* pub, void* chunk, runtime::core::transport::LoanedSampleHandle& outHandle) const
    {
        outHandle.mode = runtime::core::transport::LoanMode::kCtxMetaThenPayloadUnreported;
        return new PlainCtxMetaLoanToken{pub, chunk};
    }
};

#ifdef IBMW_ENABLE_REPORTER_V1
struct ReportedSerializedLoanPolicy {
    ReportedSerializedLoanPolicy(const DirectPublisherOps* directOps, DirectReporterBinding* reporterBinding)
        : ops(directOps), binding(reporterBinding), outcome(binding)
    {}

    void Retry() noexcept { ReporterAdd(binding->api, binding->slots.retry, 1); }
    void MarkSuccess() noexcept { outcome.MarkSuccess(); }
    void* MakeToken(IoxPublisher* pub, void* chunk, runtime::core::transport::LoanedSampleHandle& outHandle) const
    {
        outHandle.mode = runtime::core::transport::LoanMode::kCtxMetaThenPayload;
        return new CtxMetaLoanToken{pub, chunk, ops};
    }

    const DirectPublisherOps* ops;
    DirectReporterBinding* binding;
    DirectLoanReporterOutcome<true> outcome;
};

struct UnreportedDirectSerializedLoanPolicy {
    explicit UnreportedDirectSerializedLoanPolicy(const DirectPublisherOps* directOps) noexcept : ops(directOps) {}

    void Retry() noexcept {}
    void MarkSuccess() noexcept {}
    void* MakeToken(IoxPublisher* pub, void* chunk, runtime::core::transport::LoanedSampleHandle& outHandle) const
    {
        outHandle.mode = runtime::core::transport::LoanMode::kCtxMetaThenPayload;
        return new CtxMetaLoanToken{pub, chunk, ops};
    }

    const DirectPublisherOps* ops;
};
#endif

// Result of serializing a message into one loaned chunk.
enum class ChunkFill : uint8_t { DONE, TOO_SMALL, FAILED };

// Serializes the message after the header room of chunk and then writes the
// header. The chunk is released unless the result is DONE.
ChunkFill FillSerializedChunk(IoxPublisher* pub, void* chunk, size_t chunkSize, size_t headerSize,
                              const runtime::core::transport::TransportInfo& info, std::string_view serializationType,
                              const std::unordered_map<std::string_view, std::string_view>& kvMap, const void* msgPtr,
                              size_t& actualPayloadSize)
{
    // Serialize into the post-header region. We do NOT write the header
    // yet because we don't know the final pkg_size (depends on what the
    // serializer produces). Header is written after a successful serialize.
    void* payloadRegion = static_cast<char*>(chunk) + headerSize;
    size_t payloadCapacity = chunkSize - headerSize;

    ibmw::util::InlineFlatBufferArrayAllocator allocator(payloadRegion, payloadCapacity);
    ibmw::util::BufferArray bufferArray(allocator.NativeHandle());

    bool serializeRet = info.msg_type_support_ref.Serialize(
        serializationType, msgPtr, bufferArray.AllocatorNativeHandle(), bufferArray.BufferArrayNativeHandle());
    if (serializeRet) {
        actualPayloadSize = bufferArray.BufferSize();
        // Now write the header with the final pkg_size.
        size_t totalSize = 0;
        if (!internal::CheckedAddSize(headerSize, actualPayloadSize, totalSize) ||
            totalSize > std::numeric_limits<uint32_t>::max()) {
            pub->ReleaseRaw(chunk);
            return ChunkFill::FAILED;
        }
        size_t written = IceoryxTransportDriver::EncodeCtxMetaHeader(chunk, chunkSize, static_cast<uint32_t>(totalSize),
                                                                     serializationType, kvMap);
        if (written != headerSize) {
            // Should never happen (we sized chunk_size >= header_size), but
            // be defensive.
            pub->ReleaseRaw(chunk);
            return ChunkFill::FAILED;
        }
        return ChunkFill::DONE;
    }

    // Serialize failed. If it was OOM, double and retry; otherwise the
    // serializer is broken for this message -- give up.
    pub->ReleaseRaw(chunk);
    if (!allocator.IsOutOfMemory()) {
        MW_ERROR(
            "LoanSerializedSample: serialize failed for non-OOM "
            "reason (topic={} msg_type={})",
            info.topic_name, info.msg_type);
        return ChunkFill::FAILED;
    }
    return ChunkFill::TOO_SMALL;
}

std::string_view CtxSerializationType(const ibmw::transport::Context& ctx,
                                      const runtime::core::transport::TransportInfo& info)
{
    std::string_view serializationType = ctx.GetSerializationType();
    if (serializationType.empty()) {
        serializationType = info.msg_type_support_ref.DefaultSerializationType();
    }
    return serializationType;
}

bool InitialChunkSize(size_t headerSize, size_t& chunkSize) noexcept
{
    return internal::CheckedAddSize(headerSize, INITIAL_PAYLOAD_HINT, chunkSize) &&
           chunkSize <= std::numeric_limits<uint32_t>::max();
}

// Hands the filled chunk to outHandle.
template <typename LoanPolicy>
void CompleteSerializedLoan(IceoryxTransportDriver* driver, IoxPublisher* pub, void* chunk, size_t headerSize,
                            size_t actualPayloadSize, runtime::core::transport::LoanedSampleHandle& outHandle,
                            LoanPolicy& policy)
{
    RawLoanGuard chunkGuard(pub, chunk);
    void* token = policy.MakeToken(pub, chunk, outHandle);
    chunkGuard.Disarm();
    outHandle.user_payload_ptr = static_cast<void*>(static_cast<char*>(chunk) + headerSize);
    outHandle.user_payload_size = actualPayloadSize;
    outHandle.driver_token = static_cast<void*>(token);
    outHandle.source_driver = driver; // Phase 7 §7.3 §K-3.3
    policy.MarkSuccess();
}

template <typename LoanPolicy>
IBMW_NOINLINE bool LoanSerializedSampleImpl(IceoryxTransportDriver* driver, IoxPublisher* pub,
                                            const runtime::core::transport::TransportInfo& info,
                                            const ibmw::transport::Context& ctx, const void* msgPtr,
                                            runtime::core::transport::LoanedSampleHandle& outHandle, LoanPolicy& policy)
{
    std::string_view serializationType = CtxSerializationType(ctx, info);

    auto kvMap = ctx.GetMetaKeyVals();
    size_t headerSize = IceoryxTransportDriver::ComputeCtxMetaHeaderSize(serializationType, kvMap);
    if (headerSize == 0) {
        return false;
    }

    // Start with header_size + a generous payload hint. On serialize-OOM we
    // double the chunk size and retry. Capped to avoid runaway growth.
    size_t chunkSize = 0;
    if (!InitialChunkSize(headerSize, chunkSize)) {
        return false;
    }
    size_t actualPayloadSize = 0;

    for (size_t attempt = 0; attempt < MAX_LOAN_RETRIES; ++attempt) {
        void* chunk = pub->LoanRaw(chunkSize);
        if (chunk == nullptr) {
            // iceoryx pool exhausted -- bail; nothing else to try.
            MW_WARN(
                "LoanSerializedSample: LoanRaw({}) returned null on "
                "attempt {}",
                chunkSize, attempt);
            return false;
        }

        const auto fill = FillSerializedChunk(pub, chunk, chunkSize, headerSize, info, serializationType, kvMap, msgPtr,
                                              actualPayloadSize);
        if (fill == ChunkFill::DONE) {
            CompleteSerializedLoan(driver, pub, chunk, headerSize, actualPayloadSize, outHandle, policy);
            return true;
        }
        if (fill == ChunkFill::FAILED) {
            return false;
        }
        // A retry means another LoanRaw/Serialize attempt will actually occur;
        // terminal OOM on the final allowed attempt is not a retry.
        if (attempt + 1 >= MAX_LOAN_RETRIES || chunkSize > std::numeric_limits<uint32_t>::max() / CHUNK_GROWTH_FACTOR) {
            break;
        }
        chunkSize *= CHUNK_GROWTH_FACTOR;
        policy.Retry();
    }

    MW_ERROR(
        "LoanSerializedSample: gave up after {} growth retries "
        "(final chunk_size={})",
        MAX_LOAN_RETRIES, chunkSize);
    return false;
}

} // namespace

#ifdef IBMW_ENABLE_REPORTER_V1
template <bool Reported>
IBMW_NOINLINE bool DirectPublisherOps::LoanImpl(const DirectPublisherOps* ops, IceoryxTransportDriver* driver,
                                                IoxPublisher* pub, const runtime::core::transport::TransportInfo& info,
                                                const ibmw::transport::Context& ctx, const void* msgPtr,
                                                runtime::core::transport::LoanedSampleHandle& outHandle)
{
    if constexpr (Reported) {
        ReportedSerializedLoanPolicy policy{ops, const_cast<DirectReporterBinding*>(&ops->binding)};
        return LoanSerializedSampleImpl(driver, pub, info, ctx, msgPtr, outHandle, policy);
    } else {
        UnreportedDirectSerializedLoanPolicy policy{ops};
        return LoanSerializedSampleImpl(driver, pub, info, ctx, msgPtr, outHandle, policy);
    }
}

bool IceoryxTransportDriver::ReportedSerializedCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* pub,
                                                       const runtime::core::transport::TransportInfo& info,
                                                       const ibmw::transport::Context& ctx, const void* msgPtr,
                                                       runtime::core::transport::LoanedSampleHandle& outHandle)
{
    const auto* ops = ReporterSidecarAccess::DirectOps(pub);
    if (ops == nullptr || ops->serialized_loan == nullptr) {
        return false;
    }
    return ops->serialized_loan(ops, driver, pub, info, ctx, msgPtr, outHandle);
}

template <bool Reported, bool Publish>
IBMW_NOINLINE void DirectPublisherOps::CompleteImpl(const DirectPublisherOps* ops, IoxPublisher* pub,
                                                    void* chunkPtr) noexcept
{
    auto completion = [](void* context) noexcept {
        if constexpr (Reported) {
            const auto* directOps = static_cast<const DirectPublisherOps*>(context);
            const auto& binding = directOps->binding;
            ReporterAdd(binding.api, Publish ? binding.slots.publish : binding.slots.release, 1);
        }
    };
    if (chunkPtr == nullptr) {
        return;
    }
    pub->loan_tracker_.CompleteTrackedLoan([pub, chunkPtr, completion, ops] {
        if constexpr (Publish) {
            pub->publisher_.publish(chunkPtr);
        } else {
            pub->publisher_.release(chunkPtr);
        }
        completion(const_cast<DirectPublisherOps*>(ops));
    });
}

template bool DirectPublisherOps::LoanImpl<true>(const DirectPublisherOps*, IceoryxTransportDriver*, IoxPublisher*,
                                                 const runtime::core::transport::TransportInfo&,
                                                 const ibmw::transport::Context&, const void*,
                                                 runtime::core::transport::LoanedSampleHandle&);
template void DirectPublisherOps::CompleteImpl<true, true>(const DirectPublisherOps*, IoxPublisher*, void*) noexcept;
template void DirectPublisherOps::CompleteImpl<true, false>(const DirectPublisherOps*, IoxPublisher*, void*) noexcept;

std::unique_ptr<const DirectPublisherOps> MakeUnreportedDirectPublisherOps()
{
    return std::make_unique<const DirectPublisherOps>(
        DirectPublisherOps{&DirectPublisherOps::RawLoanImpl<false>,
                           &DirectPublisherOps::LoanImpl<false>,
                           &DirectPublisherOps::CompleteImpl<false, true>,
                           &DirectPublisherOps::CompleteImpl<false, false>,
                           {}});
}

#endif

bool IceoryxTransportDriver::PlainSerializedCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* pub,
                                                    const runtime::core::transport::TransportInfo& info,
                                                    const ibmw::transport::Context& ctx, const void* msgPtr,
                                                    runtime::core::transport::LoanedSampleHandle& outHandle)
{
    PlainSerializedLoanPolicy policy;
    return LoanSerializedSampleImpl(driver, pub, info, ctx, msgPtr, outHandle, policy);
}

#ifndef IBMW_ENABLE_REPORTER_V1
bool IceoryxTransportDriver::ReportedSerializedCtxLoan(IceoryxTransportDriver* driver, IoxPublisher* publisher,
                                                       const runtime::core::transport::TransportInfo& info,
                                                       const ibmw::transport::Context& context, const void* message,
                                                       runtime::core::transport::LoanedSampleHandle& handle)
{
    return PlainSerializedCtxLoan(driver, publisher, info, context, message, handle);
}
#endif

#undef IBMW_NOINLINE

bool IceoryxTransportDriver::LoanSerializedSample(const runtime::core::transport::TransportInfo& info,
                                                  const ibmw::transport::Context& ctx, const void* msgPtr,
                                                  runtime::core::transport::LoanedSampleHandle& outHandle) noexcept
{
    try {
        auto operation = iceoryx_bus_.TryAcquireOperation();
        if (!operation) {
            return false;
        }
        if (msgPtr == nullptr) {
            return false;
        }
        if (!info.msg_type_support_ref) {
            MW_WARN(
                "LoanSerializedSample: msg_type_support_ref is empty -- "
                "caller must populate it (see IoxCtxMetaTypedPublisher).");
            return false;
        }

        auto url = MakeStdTransportUrl(info.topic_name, info.msg_type);
        auto* pub = iceoryx_bus_.GetPublisher(operation, url);
        if (pub == nullptr) {
            MW_WARN(
                "LoanSerializedSample: standard topic not registered. "
                "Call RegisterSendType() for topic={} msg_type={} first.",
                info.topic_name, info.msg_type);
            return false;
        }
        return serialized_ctx_loan_dispatch_(this, pub, info, ctx, msgPtr, outHandle);
    } catch (const std::exception& e) {
        MW_ERROR("LoanSerializedSample exception: {}", e.what());
        return false;
    }
}

size_t IceoryxTransportDriver::ComputeCtxMetaHeaderSize(
    std::string_view serializationType, const std::unordered_map<std::string_view, std::string_view>& kv) noexcept
{
    if (serializationType.size() > std::numeric_limits<uint8_t>::max()) {
        return 0;
    }
    if (kv.size() > std::numeric_limits<uint8_t>::max()) {
        return 0;
    }

    size_t size = PKG_SIZE_FIELD_SIZE + 1 + serializationType.size() + 1;
    for (const auto& [k, v] : kv) {
        if (k.size() > std::numeric_limits<uint16_t>::max() || v.size() > std::numeric_limits<uint16_t>::max()) {
            return 0;
        }
        size += UINT16_LEN_PREFIX_SIZE + k.size() + UINT16_LEN_PREFIX_SIZE + v.size();
    }
    return size;
}

size_t IceoryxTransportDriver::EncodeCtxMetaHeader(
    void* buffer, size_t bufferSize, uint32_t totalSize, std::string_view serializationType,
    const std::unordered_map<std::string_view, std::string_view>& kv) noexcept
{
    try {
        namespace util = ibmw::common::util;
        size_t headerSize = ComputeCtxMetaHeaderSize(serializationType, kv);
        if (headerSize == 0) {
            return 0;
        }
        if (bufferSize < headerSize) {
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

void IceoryxTransportDriver::PublishLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr) {
        return;
    }
    switch (handle.mode) {
        case runtime::core::transport::LoanMode::kCtxMetaThenPayloadUnreported: {
            auto* token = static_cast<PlainCtxMetaLoanToken*>(handle.driver_token);
            token->pub->PublishRaw(token->chunkPtr);
            delete token;
            break;
        }
#ifdef IBMW_ENABLE_REPORTER_V1
        case runtime::core::transport::LoanMode::kCtxMetaThenPayload: {
            auto* token = static_cast<CtxMetaLoanToken*>(handle.driver_token);
            token->ops->publish(token->ops, token->pub, token->chunkPtr);
            delete token;
            break;
        }
#endif
        case runtime::core::transport::LoanMode::kPodOnly:
            static_cast<IoxPublisher*>(handle.driver_token)->PublishRaw(handle.user_payload_ptr);
            break;
        default:
            return;
    }
    handle.user_payload_ptr = nullptr;
    handle.driver_token = nullptr;
    handle.user_payload_size = 0;
    handle.source_driver = nullptr;
}

void IceoryxTransportDriver::ReleaseLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr) {
        return;
    }
    switch (handle.mode) {
        case runtime::core::transport::LoanMode::kCtxMetaThenPayloadUnreported: {
            auto* token = static_cast<PlainCtxMetaLoanToken*>(handle.driver_token);
            token->pub->ReleaseRaw(token->chunkPtr);
            delete token;
            break;
        }
#ifdef IBMW_ENABLE_REPORTER_V1
        case runtime::core::transport::LoanMode::kCtxMetaThenPayload: {
            auto* token = static_cast<CtxMetaLoanToken*>(handle.driver_token);
            token->ops->release(token->ops, token->pub, token->chunkPtr);
            delete token;
            break;
        }
#endif
        case runtime::core::transport::LoanMode::kPodOnly:
            static_cast<IoxPublisher*>(handle.driver_token)->ReleaseRaw(handle.user_payload_ptr);
            break;
        default:
            return;
    }
    handle.user_payload_ptr = nullptr;
    handle.driver_token = nullptr;
    handle.user_payload_size = 0;
    handle.source_driver = nullptr;
}

} // namespace ibmw::extensions::iceoryx_extension
