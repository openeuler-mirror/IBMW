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

#include "dds_ext/dds_transport_driver.h"
#include "dds_ext/detail/dds_qos_descriptor.h"
#include "dds_ext/detail/qos_observation.h"
#include "dds_ext/global.h"
#include "dds_ext/ros2_type_helper.h"
#ifdef IBMW_TF_RECEIPT_HEADER
#include IBMW_TF_RECEIPT_HEADER
#endif
#ifdef IBMW_ENABLE_COMM_TRACE
#include "dds_ext/internal/dds_comm_trace.h"
#endif

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <regex>
#include <sstream>
#include <string_view>
#include <vector>

#include <fastdds/dds/core/LoanableSequence.hpp>
#include <fastdds/dds/core/status/PublicationMatchedStatus.hpp>
#include <fastdds/dds/publisher/qos/PublisherQos.hpp>
#include <fastdds/dds/subscriber/qos/SubscriberQos.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>

#if __has_include(<fastdds/rtps/common/InstanceHandle.hpp>)
#include <fastdds/rtps/common/InstanceHandle.hpp>
#else
#include <fastdds/rtps/common/InstanceHandle.h>
#endif

#include "base/time_util.h"

// Compatibility for ReturnCode_t (FastDDS 3.x vs FastRTPS 2.x)
#if __has_include(<fastdds/dds/core/detail/DDSReturnCode.hpp>)
// FastDDS 3.x
namespace compat_dds = eprosima::fastdds::dds;
using compat_Duration_t = eprosima::fastdds::dds::Duration_t;
inline bool CompatWriteSuccess(const eprosima::fastdds::dds::ReturnCode_t& ret)
{
    return ret == eprosima::fastdds::dds::RETCODE_OK;
}
inline bool CompatWriteSuccess(bool ret)
{
    return ret;
}
inline std::string CompatWriteResultString(const eprosima::fastdds::dds::ReturnCode_t& ret)
{
    std::ostringstream oss;
    oss << ret;
    return oss.str();
}
inline std::string CompatWriteResultString(bool ret)
{
    return ret ? "true" : "false";
}
#define COMPAT_IS_PLAIN(type) (type)->is_plain(eprosima::fastdds::dds::DEFAULT_DATA_REPRESENTATION)
#define COMPAT_TYPE_SIZE(type) (type)->max_serialized_type_size
#define COMPAT_SERIALIZE(ts, data, payload) \
    (ts)->serialize((data), (payload), eprosima::fastdds::dds::DEFAULT_DATA_REPRESENTATION)
#define COMPAT_DESERIALIZE(ts, payload, data) (ts)->deserialize((payload), (data))
using compat_SerializedPayload_t = eprosima::fastdds::rtps::SerializedPayload_t;
#define COMPAT_WRITE_SUCCESS(ret) (CompatWriteSuccess(ret))
#else
// FastRTPS 2.x (e.g., ROS2 Humble)
namespace compat_dds {
using ReturnCode_t = eprosima::fastrtps::types::ReturnCode_t;
constexpr auto RETCODE_OK = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
constexpr auto RETCODE_NO_DATA = eprosima::fastrtps::types::ReturnCode_t::RETCODE_NO_DATA;
} // namespace compat_dds
#define COMPAT_IS_PLAIN(type) (type)->is_plain()
#define COMPAT_TYPE_SIZE(type) (type)->m_typeSize
#define COMPAT_SERIALIZE(ts, data, payload) (ts)->serialize((data), &(payload))
#define COMPAT_DESERIALIZE(ts, payload, data) (ts)->deserialize(&(payload), (data))
using compat_SerializedPayload_t = eprosima::fastrtps::rtps::SerializedPayload_t;
using compat_Duration_t = eprosima::fastrtps::Duration_t;
inline bool CompatWriteSuccess(bool ret)
{
    return ret;
}
inline std::string CompatWriteResultString(bool ret)
{
    return ret ? "true" : "false";
}
inline bool CompatWriteSuccess(const compat_dds::ReturnCode_t& ret)
{
    return ret == compat_dds::RETCODE_OK;
}
inline std::string CompatWriteResultString(const compat_dds::ReturnCode_t& ret)
{
    return std::to_string(ret());
}
#define COMPAT_WRITE_SUCCESS(ret) (CompatWriteSuccess(ret))
#endif

#ifdef IBMW_TF_RECEIPT_HEADER
namespace {
ibmw_tf::Client tf_receipt_client;
bool TfWriterReceipt(unsigned char event, eprosima::fastdds::dds::DataWriter* writer,
                     eprosima::fastdds::dds::DomainParticipant* participant, const std::string& logical,
                     const std::string& topic, const std::string& type)
{
    if (!std::getenv("IBMW_TF_FD") || (logical != "/tf" && logical != "/tf_static")) {
        return true;
    }
    unsigned char gid[24]{};
    unsigned char pg[16]{};
    const auto wg = writer->guid();
    const auto p = participant->guid();
    std::memcpy(gid, wg.guidPrefix.value, 12);
    std::memcpy(gid + 12, wg.entityId.value, 4);
    std::memcpy(pg, p.guidPrefix.value, 12);
    std::memcpy(pg + 12, p.entityId.value, 4);
    return tf_receipt_client.emit(event, 2, gid, pg, logical.c_str(), type.c_str(), "", "", "fastdds", topic.c_str());
}
} // namespace
#endif

namespace YAML {
template <>
struct convert<ibmw::extensions::dds_extension::DdsTransportDriver::QosOptions> {
    using QosOptions = ibmw::extensions::dds_extension::DdsTransportDriver::QosOptions;

    static Node encode(const QosOptions& rhs)
    {
        Node node;
        node["history"] = rhs.history;
        node["depth"] = rhs.depth;
        node["reliability"] = rhs.reliability;
        node["durability"] = rhs.durability;
        return node;
    }

    static bool decode(const Node& node, QosOptions& rhs)
    {
        if (node["history"]) {
            rhs.history = node["history"].as<std::string>();
        }
        if (node["depth"]) {
            rhs.depth = node["depth"].as<int32_t>();
        }
        if (node["reliability"]) {
            rhs.reliability = node["reliability"].as<std::string>();
        }
        if (node["durability"]) {
            rhs.durability = node["durability"].as<std::string>();
        }
        return true;
    }
};

template <>
struct convert<ibmw::extensions::dds_extension::DdsTransportDriver::Options> {
    using Options = ibmw::extensions::dds_extension::DdsTransportDriver::Options;
    using QosOptions = ibmw::extensions::dds_extension::DdsTransportDriver::QosOptions;
    using PubTopicOptions = ibmw::extensions::dds_extension::DdsTransportDriver::PubTopicOptions;
    using SubTopicOptions = ibmw::extensions::dds_extension::DdsTransportDriver::SubTopicOptions;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pubOpt : rhs.pub_topics_options) {
            Node optNode;
            optNode["topic"] = pubOpt.topic_name;
            optNode["qos"] = pubOpt.qos;
            node["publishers"].push_back(optNode);
        }

        node["subscribers"] = YAML::Node();
        for (const auto& subOpt : rhs.sub_topics_options) {
            Node optNode;
            optNode["topic"] = subOpt.topic_name;
            optNode["qos"] = subOpt.qos;
            node["subscribers"].push_back(optNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& optNode : node["publishers"]) {
                PubTopicOptions pubOpt;
                pubOpt.topic_name = optNode["topic"].as<std::string>();
                if (optNode["qos"]) {
                    pubOpt.qos = optNode["qos"].as<QosOptions>();
                }
                rhs.pub_topics_options.emplace_back(std::move(pubOpt));
            }
        }

        if (node["subscribers"] && node["subscribers"].IsSequence()) {
            for (const auto& optNode : node["subscribers"]) {
                SubTopicOptions subOpt;
                subOpt.topic_name = optNode["topic"].as<std::string>();
                if (optNode["qos"]) {
                    subOpt.qos = optNode["qos"].as<QosOptions>();
                }
                if (optNode["executor"]) {
                    subOpt.executor = optNode["executor"].as<std::string>();
                }
                if (optNode["loan_mode"]) {
                    subOpt.loan_mode = optNode["loan_mode"].as<std::string>();
                }
                rhs.sub_topics_options.emplace_back(std::move(subOpt));
            }
        }

        if (node["ros2_compatible"]) {
            rhs.ros2_compatible = node["ros2_compatible"].as<bool>();
        }
        if (node["ros2_topic_prefix"]) {
            rhs.ros2_topic_prefix = node["ros2_topic_prefix"].as<std::string>();
        }
        if (node["qos_preset"]) {
            rhs.qos_preset = node["qos_preset"].as<std::string>();
        }
        if (node["enable_data_sharing"]) {
            rhs.enable_data_sharing = node["enable_data_sharing"].as<bool>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::dds_extension {

namespace {

struct RawCdrSample {
    std::vector<uint8_t> bytes;
};

constexpr size_t kMaxRawPayloadSize = 64u * 1024u * 1024u;
// A CDR payload starts with a 2-byte encapsulation identifier.
constexpr size_t CDR_ENCAPSULATION_ID_SIZE = 2;
constexpr double PERCENT_PER_RATIO = 100.0;
constexpr std::chrono::milliseconds ASYNC_CALLBACK_DRAIN_TIMEOUT{5000};
// Dispatch counts between two periodic profile log lines.
constexpr uint64_t PLAIN_PROFILE_LOG_INTERVAL = 256;
constexpr uint64_t NON_PLAIN_PROFILE_LOG_INTERVAL = 1024;

class RawCdrTopicDataType final : public eprosima::fastdds::dds::TopicDataType {
public:
    explicit RawCdrTopicDataType(const std::string& typeName)
    {
#if IBMW_FASTDDS_V3_PLUS
        set_name(typeName);
        max_serialized_type_size = kMaxRawPayloadSize;
        is_compute_key_provided = false;
#else
        setName(typeName.c_str());
        m_typeSize = kMaxRawPayloadSize;
        m_isGetKeyDefined = false;
        auto_fill_type_object(false);
        auto_fill_type_information(false);
#endif
    }

#if IBMW_FASTDDS_V3_PLUS
    bool serialize(const void* const data, eprosima::fastdds::rtps::SerializedPayload_t& payload,
                   eprosima::fastdds::dds::DataRepresentationId_t) override
    {
        return CopyToPayload(*static_cast<const RawCdrSample*>(data), payload);
    }

    bool deserialize(eprosima::fastdds::rtps::SerializedPayload_t& payload, void* data) override
    {
        return CopyFromPayload(payload, *static_cast<RawCdrSample*>(data));
    }

    uint32_t calculate_serialized_size(const void* const data, eprosima::fastdds::dds::DataRepresentationId_t) override
    {
        return static_cast<uint32_t>(static_cast<const RawCdrSample*>(data)->bytes.size());
    }

    void* create_data() override { return new RawCdrSample(); }
    void delete_data(void* data) override { delete static_cast<RawCdrSample*>(data); }
    bool compute_key(eprosima::fastdds::rtps::SerializedPayload_t&, eprosima::fastdds::rtps::InstanceHandle_t&,
                     bool) override
    {
        return false;
    }
    bool compute_key(const void* const, eprosima::fastdds::rtps::InstanceHandle_t&, bool) override { return false; }
#else
    bool serialize(void* data, eprosima::fastrtps::rtps::SerializedPayload_t* payload) override
    {
        return CopyToPayload(*static_cast<const RawCdrSample*>(data), *payload);
    }

    bool deserialize(eprosima::fastrtps::rtps::SerializedPayload_t* payload, void* data) override
    {
        return CopyFromPayload(*payload, *static_cast<RawCdrSample*>(data));
    }

    std::function<uint32_t()> getSerializedSizeProvider(void* data) override
    {
        return [sample = static_cast<RawCdrSample*>(data)] { return static_cast<uint32_t>(sample->bytes.size()); };
    }

    void* createData() override { return new RawCdrSample(); }
    void deleteData(void* data) override { delete static_cast<RawCdrSample*>(data); }
    bool getKey(void*, eprosima::fastrtps::rtps::InstanceHandle_t*, bool) override { return false; }
#endif

private:
    template <typename Payload>
    static bool CopyToPayload(const RawCdrSample& sample, Payload& payload)
    {
        if (sample.bytes.size() > std::numeric_limits<uint32_t>::max()) {
            return false;
        }
        const auto size = static_cast<uint32_t>(sample.bytes.size());
        if (payload.max_size < size) {
            payload.reserve(size);
            if (payload.max_size < size) {
                return false;
            }
        }
        if (size != 0) {
            std::memcpy(payload.data, sample.bytes.data(), size);
        }
        payload.length = size;
        if (size >= CDR_ENCAPSULATION_ID_SIZE) {
            payload.encapsulation = sample.bytes[1] == 0 ? CDR_BE : CDR_LE;
        }
        return true;
    }

    template <typename Payload>
    static bool CopyFromPayload(const Payload& payload, RawCdrSample& sample)
    {
        if (payload.length > kMaxRawPayloadSize || payload.length > payload.max_size) {
            return false;
        }
        if (payload.length == 0) {
            sample.bytes.clear();
            return true;
        }
        if (payload.data == nullptr) {
            return false;
        }
        sample.bytes.assign(payload.data, payload.data + payload.length);
        return true;
    }
};

std::shared_ptr<ibmw::util::BufferArrayView> MakeOwnedPayload(std::vector<uint8_t> bytes)
{
    auto storage = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
    auto* view = new ibmw::util::BufferArrayView(storage->data(), storage->size());
    return std::shared_ptr<ibmw::util::BufferArrayView>(
        view, [storage](const ibmw::util::BufferArrayView* ptr) { delete ptr; });
}

class SerializedDataReaderListener final : public eprosima::fastdds::dds::DataReaderListener {
public:
    SerializedDataReaderListener(runtime::core::transport::TopicDescriptor descriptor,
                                 runtime::core::transport::SerializedMessageCallback callback)
        : descriptor_(std::move(descriptor)), callback_(std::move(callback))
    {}

    void on_data_available(eprosima::fastdds::dds::DataReader* reader) override
    {
        RawCdrSample sample;
        eprosima::fastdds::dds::SampleInfo info;
        while (reader->take_next_sample(&sample, &info) == compat_dds::RETCODE_OK) {
            if (!info.valid_data) {
                continue;
            }
            std::ostringstream publisher;
            publisher << info.sample_identity.writer_guid();
            const uint64_t sequence = info.sample_identity.sequence_number().to64long();
            const auto publishNs = info.source_timestamp.to_ns();
            try {
                callback_(runtime::core::transport::SerializedMessage{
                    .topic = descriptor_,
                    .identity = {.source_id = "dds", .publisher_id = publisher.str(), .sequence = sequence},
                    .publish_timestamp = publishNs > 0 ? static_cast<uint64_t>(publishNs) : 0,
                    .receive_timestamp = ibmw::common::util::GetCurTimestampNs(),
                    .source_driver = "dds",
                    .payload = MakeOwnedPayload(std::move(sample.bytes))});
            } catch (const std::exception& error) {
                MW_ERROR("Raw DDS subscriber callback failed: {}", error.what());
            } catch (...) {
                MW_ERROR("Raw DDS subscriber callback failed.");
            }
            sample.bytes.clear();
        }
    }

private:
    runtime::core::transport::TopicDescriptor descriptor_;
    runtime::core::transport::SerializedMessageCallback callback_;
};

} // namespace

#ifdef IBMW_ENABLE_COMM_TRACE
struct ExactCallbackInvocationContext final {
    comm_trace::DeliveryKey delivery_key;
    uint64_t start_ns = 0;
    uint64_t expected_registration_id = 0;
    bool admitted = false;
    bool entered = false;
    bool exited = false;
    bool registration_valid = false;
};

void ExactCallbackEnter(void* opaqueContext, uint64_t callbackRegistrationId) noexcept
{
    auto& context = *static_cast<ExactCallbackInvocationContext*>(opaqueContext);
    if (context.entered) {
        return;
    }
    context.entered = true;
    if (!context.admitted || callbackRegistrationId == 0 ||
        callbackRegistrationId != context.expected_registration_id) {
        if (context.admitted) {
            comm_trace::ExactMissingRegistration();
        }
        return;
    }
    context.registration_valid = true;
    context.start_ns = comm_trace::NowNs();
}

void ExactCallbackExit(void* opaqueContext, uint32_t status) noexcept
{
    auto& context = *static_cast<ExactCallbackInvocationContext*>(opaqueContext);
    if (context.exited) {
        return;
    }
    context.exited = true;
    if (!context.entered || !context.registration_valid) {
        return;
    }
    comm_trace::ExactSubmitCallback(context.start_ns, comm_trace::NowNs(), context.delivery_key,
                                    context.expected_registration_id, status == 0 ? 0 : 1);
}
#endif

// ---------------------------------------------------------------------------
// Constructor
// ---------------------------------------------------------------------------

DdsTransportDriver::DdsTransportDriver(DdsBus& ddsBus) : dds_bus_(ddsBus) {}

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

void DdsTransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(state_ == State::kPreInit, "DDS transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    for (const auto& subOpt : options_.sub_topics_options) {
        LoanMode configuredLoanMode = ParseLoanMode(subOpt.loan_mode);
        if (!subOpt.executor.empty()) {
            MW_REQUIRE(get_executor_func_,
                       "DDS subscriber executor '{}' configured for topic pattern '{}' but executor lookup function is "
                       "not set.",
                       subOpt.executor, subOpt.topic_name);

            auto executor = get_executor_func_(subOpt.executor);
            MW_REQUIRE(executor, "Invalid DDS subscriber executor '{}' for topic pattern '{}'.", subOpt.executor,
                       subOpt.topic_name);

            if (configuredLoanMode == LoanMode::SYNC) {
                MW_WARN("DDS subscriber executor '{}' for topic pattern '{}' is ignored because loan_mode is 'sync'.",
                        subOpt.executor, subOpt.topic_name);
            }
        } else {
            MW_REQUIRE(configuredLoanMode != LoanMode::ASYNC,
                       "DDS subscriber loan_mode 'async' for topic pattern '{}' requires subscribers[].executor.",
                       subOpt.topic_name);
        }
    }

    // Load zero-copy configuration
    if (optionsNode && !optionsNode.IsNull()) {
        zero_copy_config_mgr_.LoadGlobalConfig(optionsNode);

        if (optionsNode["publishers"]) {
            for (const auto& topicOpt : optionsNode["publishers"]) {
                if (topicOpt["topic"]) {
                    std::string topicName = topicOpt["topic"].as<std::string>();
                    zero_copy_config_mgr_.LoadTopicConfig(topicName, topicOpt);
                }
            }
        }
        if (optionsNode["subscribers"]) {
            for (const auto& topicOpt : optionsNode["subscribers"]) {
                if (topicOpt["topic"]) {
                    std::string topicName = topicOpt["topic"].as<std::string>();
                    zero_copy_config_mgr_.LoadTopicConfig(topicName, topicOpt);
                }
            }
        }
    }

    // Create publisher and subscriber
    publisher_ = dds_bus_.GetParticipant()->create_publisher(eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT);

    subscriber_ = dds_bus_.GetParticipant()->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);

    state_ = State::kInit;

    MW_INFO("DDS transport driver initialized.");
}

void DdsTransportDriver::Start()
{
    MW_REQUIRE(state_ == State::kInit, "Method can only be called when state is 'Init'.");

    // Start zero-copy monitoring if enabled
    const auto& globalConfig = zero_copy_config_mgr_.GetGlobalConfig();
    if (globalConfig.monitoring_enabled) {
        zero_copy_monitor_ = std::make_unique<ZeroCopyMonitor>([this]() {
            MW_INFO("========== Zero-Copy Statistics ==========");
            for (const auto& [topic, pubInfo] : publisher_map_) {
                auto ratio = pubInfo.stats.ZeroCopyRatio();
                MW_INFO("  [PUB] {} : loan_ok={}, loan_fail={}, zc={}, fallback={}, ratio={:.1f}%", topic,
                        pubInfo.stats.loan_success.load(), pubInfo.stats.loan_failure.load(),
                        pubInfo.stats.zero_copy_publish.load(), pubInfo.stats.fallback_publish.load(),
                        ratio * PERCENT_PER_RATIO);
            }
            MW_INFO("==========================================");
        });
        zero_copy_monitor_->Start(globalConfig.monitoring_interval_sec);
    }

    state_ = State::kStart;
    MW_INFO("DDS transport driver started.");
}

void DdsTransportDriver::Shutdown()
{
    decltype(subscriber_map_) retiringSubscribers;
    {
        std::lock_guard lock(serialized_subscriber_mutex_);
        if (state_ == State::kShutdown) {
            return;
        }
        state_ = State::kShutdown;
        // Retire readers atomically with status queries. Drain callbacks outside
        // the lock: a callback may itself query subscription status.
        retiringSubscribers.swap(subscriber_map_);
    }

#ifdef IBMW_TF_RECEIPT_HEADER
    // Retire before any potentially blocking drain, including abandoned teardown.
    for (auto& [topic, info] : publisher_map_) {
        if (info.writer) {
            const auto logical = dds_topic_to_ibmw_topic_.find(topic);
            if (logical != dds_topic_to_ibmw_topic_.end()) {
                TfWriterReceipt(2, info.writer, dds_bus_.GetParticipant(), logical->second, topic,
                                info.native_type_support.get_type_name());
            }
        }
    }
#endif

    const bool shutdownProfile = DdsDataReaderListener::IsAsyncProfileEnabled();
    if (shutdownProfile) {
        MW_INFO("DDS shutdown profile [enter]: data_sharing={} subscribers={} publishers={} topics={}",
                options_.enable_data_sharing, retiringSubscribers.size(), publisher_map_.size(), topic_map_.size());
    }

    // Stop zero-copy monitoring
    if (zero_copy_monitor_) {
        if (shutdownProfile) {
            MW_INFO("DDS shutdown profile [zero-copy-monitor-stop-start]");
        }
        zero_copy_monitor_->Stop();
        zero_copy_monitor_.reset();
        if (shutdownProfile) {
            MW_INFO("DDS shutdown profile [zero-copy-monitor-stop-done]");
        }
    }

    {
        std::lock_guard lock(serialized_subscriber_mutex_);
        for (auto& [handle, subInfo] : serialized_subscriber_map_) {
            static_cast<void>(handle);
            if (subInfo.reader) {
                subInfo.reader->set_listener(nullptr);
                subscriber_->delete_datareader(subInfo.reader);
            }
        }
        serialized_subscriber_map_.clear();
    }
    {
        std::lock_guard lock(serialized_publisher_mutex_);
        for (auto& [handle, pubInfo] : serialized_publisher_map_) {
            static_cast<void>(handle);
            if (pubInfo.writer) {
                publisher_->delete_datawriter(pubInfo.writer);
            }
        }
        serialized_publisher_map_.clear();
    }

    // Detach listeners before draining. FastDDS DataSharing can otherwise start
    // a fresh on_data_available while shutdown is waiting on the previous batch,
    // and delete_datareader may deadlock with a callback thread returning a loan.
    const bool abandonFastddsTeardown = options_.enable_data_sharing && !retiringSubscribers.empty();

    if (shutdownProfile) {
        MW_INFO("DDS shutdown profile [listener-detach-start]: subscribers={} abandon_fastdds_teardown={}",
                retiringSubscribers.size(), abandonFastddsTeardown);
    }
    for (auto& [key, subInfo] : retiringSubscribers) {
        if (subInfo.reader) {
            subInfo.reader->set_listener(nullptr);
        }
    }
    if (shutdownProfile) {
        MW_INFO("DDS shutdown profile [listener-detach-done]");
    }

    // Clean up subscribers after the callback/loan drain has reached a stable
    // zero. The listener has already been detached, so no new loan batches can be
    // created while we wait.
    for (auto& [key, subInfo] : retiringSubscribers) {
        if (subInfo.reader) {
            bool drained = true;
            if (subInfo.listener) {
                subInfo.listener->LogAsyncProfileOnShutdown("shutdown-start");
                drained = subInfo.listener->WaitForAsyncCallbacks(ASYNC_CALLBACK_DRAIN_TIMEOUT);
                if (drained) {
                    subInfo.listener->StopReclaimerAndDrain();
                } else {
                    subInfo.listener->LogAsyncProfileOnShutdown("shutdown-timeout");
                }
            }

            if (!drained) {
                MW_ERROR(
                    "DDS subscriber '{}' still has async callbacks in flight; skipping DataReader deletion to avoid "
                    "loan UAF.",
                    key);
                (void)subInfo.listener.release();
                continue;
            }

            if (abandonFastddsTeardown) {
                continue;
            }

            auto ret = subscriber_->delete_datareader(subInfo.reader);
            if (ret != compat_dds::RETCODE_OK) {
                MW_ERROR("Failed to delete DDS DataReader for '{}'.", key);
                (void)subInfo.listener.release();
            }
        }
    }

    if (abandonFastddsTeardown) {
        retiringSubscribers.clear();
        dds_bus_.AbandonShutdown();
        MW_WARN(
            "DDS DataSharing subscriber shutdown: skipped FastDDS entity deletion to avoid known DataSharing teardown "
            "deadlock; OS will reclaim resources.");
        MW_INFO("DDS transport driver shutdown.");
        return;
    }
    retiringSubscribers.clear();

    // Clean up publishers after readers have been detached/deleted. This avoids
    // reliable/DataSharing writer teardown waiting on an active local reader.
    for (auto& [key, pubInfo] : publisher_map_) {
        LogPublishProfileSnapshot(pubInfo.publish_profile_stats, "shutdown", key);
        if (pubInfo.writer) {
            publisher_->delete_datawriter(pubInfo.writer);
        }
    }
    publisher_map_.clear();

    // Delete topics
    for (auto& [key, topic] : topic_map_) {
        if (topic) {
            dds_bus_.GetParticipant()->delete_topic(topic);
        }
    }
    topic_map_.clear();

    if (publisher_) {
        dds_bus_.GetParticipant()->delete_publisher(publisher_);
        publisher_ = nullptr;
    }

    if (subscriber_) {
        dds_bus_.GetParticipant()->delete_subscriber(subscriber_);
        subscriber_ = nullptr;
    }

    MW_INFO("DDS transport driver shutdown.");
}

// ---------------------------------------------------------------------------
// Initialization report
// ---------------------------------------------------------------------------

std::list<std::pair<std::string, std::string>> DdsTransportDriver::GenInitializationReport() const noexcept
{
    std::list<std::pair<std::string, std::string>> report;

    report.emplace_back("DDS publishers", std::to_string(publisher_map_.size()));
    report.emplace_back("DDS raw publishers", std::to_string(serialized_publisher_map_.size()));
    report.emplace_back("DDS subscribers", std::to_string(subscriber_map_.size()));
    report.emplace_back("ROS2 compatible", options_.ros2_compatible ? "true" : "false");
    report.emplace_back("DataSharing enabled", options_.enable_data_sharing ? "true" : "false");

    return report;
}

// ---------------------------------------------------------------------------
// Topic naming
// ---------------------------------------------------------------------------

std::string DdsTransportDriver::GetDdsTopicName(const std::string& ibmwTopic, const std::string& msgType) const
{
    bool isRos2Type = ROS2TypeHelper::IsROS2Type(msgType);

    // ROS2 compatible mode
    if (options_.ros2_compatible && isRos2Type) {
        return ROS2TypeHelper::ConvertToDdsTopicName(ibmwTopic, options_.ros2_topic_prefix);
    }

    // Native ibmw mode: encode type name into topic name
    std::string encodedType = msgType;
    std::replace(encodedType.begin(), encodedType.end(), ':', '_');
    std::replace(encodedType.begin(), encodedType.end(), '.', '_');

    return ibmwTopic + "_native_" + encodedType;
}

// ---------------------------------------------------------------------------
// QoS helpers
// ---------------------------------------------------------------------------

static void ApplyQosOptions(const DdsTransportDriver::QosOptions& qosOpt, eprosima::fastdds::dds::DataWriterQos& qos)
{
    if (qosOpt.history == "keep_last") {
        qos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        qos.history().depth = qosOpt.depth;
        if (qosOpt.depth > 0) {
            // FastDDS requires resource limits to be large enough for the requested
            // KEEP_LAST depth. Preserve unlimited (-1) limits, but raise finite
            // defaults that would otherwise cap or reject the configured depth.
            if (qos.resource_limits().max_samples_per_instance >= 0 &&
                qos.resource_limits().max_samples_per_instance < qosOpt.depth) {
                qos.resource_limits().max_samples_per_instance = qosOpt.depth;
            }
            if (qos.resource_limits().max_samples >= 0 && qos.resource_limits().max_samples < qosOpt.depth) {
                qos.resource_limits().max_samples = qosOpt.depth;
            }
        }
    } else if (qosOpt.history == "keep_all") {
        qos.history().kind = eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS;
    }

    if (qosOpt.reliability == "reliable") {
        qos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
    } else if (qosOpt.reliability == "best_effort") {
        qos.reliability().kind = eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS;
    }

    if (qosOpt.durability == "volatile") {
        qos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
    } else if (qosOpt.durability == "transient_local") {
        qos.durability().kind = eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS;
    }
}

static void ApplyWriterResourceHeadroom(eprosima::fastdds::dds::DataWriterQos& qos)
{
    if (qos.history().kind != eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS ||
        qos.reliability().kind != eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS) {
        return;
    }

    constexpr int32_t kSafeDefaultExtraSamples = 100;
    int32_t extraSamples = kSafeDefaultExtraSamples;
    const char* configured = std::getenv("IBMW_DDS_RELIABLE_EXTRA_SAMPLES");
    if (configured != nullptr && configured[0] != '\0') {
        char* end = nullptr;
        errno = 0;
        const long parsed = std::strtol(configured, &end, 10);
        if (errno == ERANGE || end == configured || *end != '\0' || parsed < -1 ||
            parsed > std::numeric_limits<int32_t>::max()) {
            MW_WARN("Invalid IBMW_DDS_RELIABLE_EXTRA_SAMPLES='{}'; using safe default {}.", configured,
                    kSafeDefaultExtraSamples);
        } else if (parsed == -1) {
            return;
        } else {
            extraSamples = static_cast<int32_t>(parsed);
        }
    }

    // Additional slots keep payload allocation available while a full writer
    // history or outstanding loans temporarily retain cache entries.
    qos.resource_limits().extra_samples = extraSamples;
}

static bool IsEnvFlagEnabled(const char* name) noexcept
{
    const char* value = std::getenv(name);
    return value != nullptr && value[0] != '\0' && std::string_view(value) != "0";
}

static bool IsReliableLowLatencyProfileEnabled() noexcept
{
    return IsEnvFlagEnabled("IBMW_DDS_RELIABLE_LOW_LATENCY_PROFILE");
}

static bool IsReliableTimingProfileEnabled() noexcept
{
    return IsEnvFlagEnabled("IBMW_DDS_RELIABLE_TIMING_PROFILE") || IsReliableLowLatencyProfileEnabled();
}

static bool IsSyncPublishProfileEnabled() noexcept
{
    return IsEnvFlagEnabled("IBMW_DDS_SYNC_PUBLISH_PROFILE") || IsReliableLowLatencyProfileEnabled();
}

static void ApplyReliableTimingProfile(eprosima::fastdds::dds::DataWriterQos& qos)
{
    if (qos.reliability().kind != eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS) {
        return;
    }

    qos.reliable_writer_qos().times.IBMW_FASTDDS_WRITER_INITIAL_HEARTBEAT_DELAY = {0, 1000000};
    qos.reliable_writer_qos().times.IBMW_FASTDDS_WRITER_HEARTBEAT_PERIOD = {0, 20000000};
    qos.reliable_writer_qos().times.IBMW_FASTDDS_WRITER_NACK_RESPONSE_DELAY = {0, 1000000};
    qos.reliable_writer_qos().disable_heartbeat_piggyback = false;
}

static void ApplySyncPublishProfile(eprosima::fastdds::dds::DataWriterQos& qos)
{
    if (qos.reliability().kind != eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS) {
        return;
    }

    qos.publish_mode().kind = eprosima::fastdds::dds::SYNCHRONOUS_PUBLISH_MODE;
}

static void ApplyReliableTimingProfile(eprosima::fastdds::dds::DataReaderQos& qos)
{
    if (qos.reliability().kind != eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS) {
        return;
    }

    qos.reliable_reader_qos().times.IBMW_FASTDDS_READER_INITIAL_ACKNACK_DELAY = {0, 1000000};
    qos.reliable_reader_qos().times.IBMW_FASTDDS_READER_HEARTBEAT_RESPONSE_DELAY = {0, 1000000};
}

static void ApplyQosOptions(const DdsTransportDriver::QosOptions& qosOpt, eprosima::fastdds::dds::DataReaderQos& qos)
{
    if (qosOpt.history == "keep_last") {
        qos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        qos.history().depth = qosOpt.depth;
        if (qosOpt.depth > 0) {
            // FastDDS requires resource limits to be large enough for the requested
            // KEEP_LAST depth. Preserve unlimited (-1) limits, but raise finite
            // defaults that would otherwise cap or reject the configured depth.
            if (qos.resource_limits().max_samples_per_instance >= 0 &&
                qos.resource_limits().max_samples_per_instance < qosOpt.depth) {
                qos.resource_limits().max_samples_per_instance = qosOpt.depth;
            }
            if (qos.resource_limits().max_samples >= 0 && qos.resource_limits().max_samples < qosOpt.depth) {
                qos.resource_limits().max_samples = qosOpt.depth;
            }
        }
    } else if (qosOpt.history == "keep_all") {
        qos.history().kind = eprosima::fastdds::dds::KEEP_ALL_HISTORY_QOS;
    }

    if (qosOpt.reliability == "reliable") {
        qos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
    } else if (qosOpt.reliability == "best_effort") {
        qos.reliability().kind = eprosima::fastdds::dds::BEST_EFFORT_RELIABILITY_QOS;
    }

    if (qosOpt.durability == "volatile") {
        qos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
    } else if (qosOpt.durability == "transient_local") {
        qos.durability().kind = eprosima::fastdds::dds::TRANSIENT_LOCAL_DURABILITY_QOS;
    }
}

eprosima::fastdds::dds::DataWriterQos DdsTransportDriver::GetWriterQos(const std::string& topicName,
                                                                       const std::string& ddsTopicName) const
{
    eprosima::fastdds::dds::DataWriterQos qos;

    // Start with defaults
    ApplyQosOptions(options_.default_pub_qos, qos);

    // Override with per-topic options
    for (const auto& pubOpt : options_.pub_topics_options) {
        try {
            const std::regex topicPattern(pubOpt.topic_name);
            if (std::regex_match(topicName, topicPattern) || std::regex_match(ddsTopicName, topicPattern)) {
                ApplyQosOptions(pubOpt.qos, qos);
            }
        } catch (const std::exception& e) {
            MW_WARN("QoS regex error for '{}': {}", pubOpt.topic_name, e.what());
        }
    }

    if (IsReliableTimingProfileEnabled()) {
        ApplyReliableTimingProfile(qos);
    }
    if (IsSyncPublishProfileEnabled()) {
        ApplySyncPublishProfile(qos);
    }
    ApplyWriterResourceHeadroom(qos);

    return qos;
}

eprosima::fastdds::dds::DataReaderQos DdsTransportDriver::GetReaderQos(const std::string& topicName,
                                                                       const std::string& ddsTopicName) const
{
    eprosima::fastdds::dds::DataReaderQos qos;

    // Start with defaults
    ApplyQosOptions(options_.default_sub_qos, qos);

    // Override with per-topic options
    for (const auto& subOpt : options_.sub_topics_options) {
        try {
            const std::regex topicPattern(subOpt.topic_name);
            if (std::regex_match(topicName, topicPattern) || std::regex_match(ddsTopicName, topicPattern)) {
                ApplyQosOptions(subOpt.qos, qos);
            }
        } catch (const std::exception& e) {
            MW_WARN("QoS regex error for '{}': {}", subOpt.topic_name, e.what());
        }
    }

    if (IsReliableTimingProfileEnabled()) {
        ApplyReliableTimingProfile(qos);
    }

    return qos;
}

runtime::core::transport::QosDescriptor DdsTransportDriver::PublisherQos(std::string_view topic,
                                                                         std::string_view msgType) const noexcept
{
    try {
        const std::string topicName(topic);
        const std::string typeName(msgType);
        const auto it = publisher_map_.find(GetDdsTopicName(topicName, typeName));
        if (it != publisher_map_.end() && it->second.writer && it->second.topic) {
            return detail::observation::Actual(*it->second.writer, *publisher_, *it->second.topic);
        }
        std::lock_guard lock(serialized_publisher_mutex_);
        runtime::core::transport::QosDescriptor result;
        for (const auto& [handle, entry] : serialized_publisher_map_) {
            if (entry.descriptor.topic != topic || entry.descriptor.msg_type != msgType || !entry.writer ||
                !entry.topic) {
                continue;
            }
            auto actual = detail::observation::Actual(*entry.writer, *publisher_, *entry.topic);
            // This callback addresses a logical topic/type, not a specific native endpoint.
            if (!result.Empty() && result.policies != actual.policies) {
                return {};
            }
            result = std::move(actual);
        }
        return result;
    } catch (const std::exception& error) {
        MW_ERROR("Cannot describe DDS Publisher QoS: {}", error.what());
        return {};
    }
}

runtime::core::transport::QosDescriptor DdsTransportDriver::SubscriberQos(std::string_view topic,
                                                                          std::string_view msgType) const noexcept
{
    try {
        const std::string topicName(topic);
        const std::string typeName(msgType);
        // The native reader map is retired under this mutex too.
        std::lock_guard lock(serialized_subscriber_mutex_);
        const auto it = subscriber_map_.find(GetDdsTopicName(topicName, typeName));
        if (it != subscriber_map_.end() && it->second.reader && it->second.topic) {
            return detail::observation::Actual(*it->second.reader, *subscriber_, *it->second.topic);
        }
        runtime::core::transport::QosDescriptor result;
        for (const auto& [handle, entry] : serialized_subscriber_map_) {
            if (entry.descriptor.topic != topic || entry.descriptor.msg_type != msgType || !entry.reader ||
                !entry.topic) {
                continue;
            }
            auto actual = detail::observation::Actual(*entry.reader, *subscriber_, *entry.topic);
            if (!result.Empty() && result.policies != actual.policies) {
                return {};
            }
            result = std::move(actual);
        }
        return result;
    } catch (const std::exception& error) {
        MW_ERROR("Cannot describe DDS Subscriber QoS: {}", error.what());
        return {};
    }
}

// ---------------------------------------------------------------------------
// Helper: executor and loan mode
// ---------------------------------------------------------------------------

std::pair<ibmw::executor::ExecutorHandle, LoanMode> DdsTransportDriver::GetExecutorAndLoanMode(
    const std::string& topicName) const
{
    ibmw::executor::ExecutorHandle executor;
    LoanMode loanMode = LoanMode::SYNC;

    for (const auto& subOpt : options_.sub_topics_options) {
        bool matched = false;
        try {
            matched = std::regex_match(topicName, std::regex(subOpt.topic_name));
        } catch (const std::regex_error& e) {
            MW_WARN("Regex error: {}", e.what());
            continue;
        }

        if (!matched) {
            continue;
        }

        LoanMode configuredLoanMode = ParseLoanMode(subOpt.loan_mode);

        if (!subOpt.executor.empty() && get_executor_func_) {
            executor = get_executor_func_(subOpt.executor);
        }

        MW_REQUIRE(subOpt.executor.empty() || executor, "Invalid DDS subscriber executor '{}' for topic '{}'.",
                   subOpt.executor, topicName);

        loanMode = ResolveEffectiveLoanMode(configuredLoanMode, static_cast<bool>(executor));

        MW_REQUIRE(loanMode != LoanMode::ASYNC || executor,
                   "DDS subscriber loan_mode 'async' for topic '{}' requires subscribers[].executor.", topicName);

        if (executor && configuredLoanMode == LoanMode::SYNC) {
            MW_WARN("DDS subscriber executor '{}' for topic '{}' is ignored because loan_mode is 'sync'.",
                    subOpt.executor, topicName);
        } else if (executor) {
            MW_INFO("Using executor '{}' for topic '{}'.", subOpt.executor, topicName);
        }
        break;
    }

    return {executor, loanMode};
}

// ---------------------------------------------------------------------------
// Helper: ROS2 DDS type detection
// ---------------------------------------------------------------------------

bool DdsTransportDriver::IsRos2DdsType(const std::string& ddsTypeName)
{
    return (ddsTypeName.find("::dds_::") != std::string::npos) && (!ddsTypeName.empty() && ddsTypeName.back() == '_');
}

// ---------------------------------------------------------------------------
// Helper: get or create DDS topic
// ---------------------------------------------------------------------------

static eprosima::fastdds::dds::Topic* GetOrCreateTopic(
    eprosima::fastdds::dds::DomainParticipant* participant, const std::string& ddsTopicName,
    const std::string& typeName, std::unordered_map<std::string, eprosima::fastdds::dds::Topic*>& topicMap)
{
    auto it = topicMap.find(ddsTopicName);
    if (it != topicMap.end()) {
        return it->second;
    }

    // Check if already exists in participant
    auto* topicDesc = participant->lookup_topicdescription(ddsTopicName);
    if (topicDesc != nullptr) {
        auto* topic = dynamic_cast<eprosima::fastdds::dds::Topic*>(topicDesc);
        if (topic) {
            topicMap[ddsTopicName] = topic;
            return topic;
        }
        return nullptr;
    }

    // Create new topic
    auto* topic = participant->create_topic(ddsTopicName, typeName, eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);

    if (topic) {
        topicMap[ddsTopicName] = topic;
    }
    return topic;
}

// ---------------------------------------------------------------------------
// RegisterSendType
// ---------------------------------------------------------------------------

bool DdsTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        MW_REQUIRE(state_ == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = sendTypeWrapper.info;

        bool isRos2Type = ROS2TypeHelper::IsROS2Type(info.msg_type);

        eprosima::fastdds::dds::TypeSupport type;

        // Detect native DDS type: type name starts with "dds:" or is ROS2
        bool isNativeDds = (info.msg_type.substr(0, 4) == "dds:") || isRos2Type;
        const void* customPtr = info.msg_type_support_ref.CustomTypeSupportPtr();

        if (isNativeDds && customPtr != nullptr) {
            type = *static_cast<const eprosima::fastdds::dds::TypeSupport*>(customPtr);

            if (isRos2Type) {
                MW_INFO("Using ROS2 native type for topic '{}', type: '{}'.", info.topic_name, info.msg_type);
            } else {
                MW_INFO("Using native DDS type for topic '{}', type: '{}'.", info.topic_name, info.msg_type);
            }
        } else {
            MW_ERROR(
                "Only native DDS mode is supported. Topic '{}', type: '{}'. "
                "Use ibmw::transport::RegisterSendType<DdsType, DdsPubSubType>().",
                info.topic_name, info.msg_type);
            return false;
        }

        std::string ddsTopicName = GetDdsTopicName(info.topic_name, info.msg_type);

        // Check if already registered
        if (publisher_map_.find(ddsTopicName) != publisher_map_.end()) {
            return true;
        }

        // Register type with participant
        type.register_type(dds_bus_.GetParticipant());

        if (isRos2Type && options_.ros2_compatible) {
            MW_INFO("ROS2 compatible mode: ibmw topic '{}' -> DDS topic '{}', DDS type: '{}'.", info.topic_name,
                    ddsTopicName, type.get_type_name());
        }

        // Get or create topic
        auto* topic = GetOrCreateTopic(dds_bus_.GetParticipant(), ddsTopicName, type.get_type_name(), topic_map_);

        if (topic == nullptr) {
            MW_ERROR("Failed to create DDS topic: {}.", ddsTopicName);
            return false;
        }

        // Get QoS
        auto writerQos = GetWriterQos(info.topic_name, ddsTopicName);

        // Writer-side DataSharing gate. Keep this explicit-only for ROS2-compatible
        // interop: stock ROS2 CLI/listener peers should negotiate the default
        // FastDDS data path unless the user deliberately opts into shared-memory
        // data sharing for a controlled deployment.
        if (options_.enable_data_sharing) {
            writerQos.data_sharing().automatic();
            MW_INFO("DataSharing enabled for writer (ros2_compatible={}, enable_data_sharing={}).",
                    options_.ros2_compatible, options_.enable_data_sharing);
        }

        // Create DataWriter
        auto* writer = publisher_->create_datawriter(topic, writerQos);

        if (writer == nullptr) {
            MW_ERROR("Failed to create DataWriter for topic: {}.", ddsTopicName);
            return false;
        }

#ifdef IBMW_TF_RECEIPT_HEADER
        auto retireUnregistered = [this, &info, &ddsTopicName, &type](eprosima::fastdds::dds::DataWriter* pending) {
            TfWriterReceipt(2, pending, dds_bus_.GetParticipant(), info.topic_name, ddsTopicName, type.get_type_name());
            publisher_->delete_datawriter(pending);
        };
        std::unique_ptr<eprosima::fastdds::dds::DataWriter, decltype(retireUnregistered)> unregistered(
            writer, retireUnregistered);
        if (!TfWriterReceipt(1, writer, dds_bus_.GetParticipant(), info.topic_name, ddsTopicName,
                             type.get_type_name())) {
            MW_ERROR("Owned TF writer receipt failed for '{}'.", ddsTopicName);
            return false;
        }
#endif

        // Detect plain type
        bool isPlain = COMPAT_IS_PLAIN(type);
        uint32_t typeSize = static_cast<uint32_t>(COMPAT_TYPE_SIZE(type));

        MW_INFO("Publisher registered: topic='{}', dds_topic='{}', is_plain={}, type_size={} bytes.", info.topic_name,
                ddsTopicName, isPlain, typeSize);

        // Store publisher info
        PublisherInfo pubInfo;
        pubInfo.topic = topic;
        pubInfo.writer = writer;
        pubInfo.native_type_support = type;
        pubInfo.is_plain = isPlain;
        pubInfo.type_size = typeSize;
        if (!isPlain && IsPublishProfileEnabled()) {
            pubInfo.publish_profile_stats = std::make_shared<PublishProfileStats>();
        }

        dds_topic_to_ibmw_topic_[ddsTopicName] = info.topic_name;
        publisher_map_.emplace(ddsTopicName, std::move(pubInfo));

#ifdef IBMW_TF_RECEIPT_HEADER
        unregistered.release();
#endif

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("RegisterSendType failed: {}.", e.what());
        return false;
    }
}

// ---------------------------------------------------------------------------
// Subscribe
// ---------------------------------------------------------------------------

bool DdsTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        std::lock_guard lock(serialized_subscriber_mutex_);
        MW_REQUIRE(state_ == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = messageHandler.info;

        bool isRos2Type = ROS2TypeHelper::IsROS2Type(info.msg_type);

        eprosima::fastdds::dds::TypeSupport type;

        bool isNativeDds = (info.msg_type.substr(0, 4) == "dds:") || isRos2Type;
        const void* customPtr = info.msg_type_support_ref.CustomTypeSupportPtr();

        if (isNativeDds && customPtr != nullptr) {
            type = *static_cast<const eprosima::fastdds::dds::TypeSupport*>(customPtr);

            if (isRos2Type) {
                MW_INFO("Using ROS2 native type for subscription '{}', type: '{}'.", info.topic_name, info.msg_type);
            } else {
                MW_INFO("Using native DDS type for subscription '{}', type: '{}'.", info.topic_name, info.msg_type);
            }
        } else {
            MW_ERROR(
                "Only native DDS mode is supported. Subscription '{}', type: '{}'. "
                "Use ibmw::transport::Subscribe<DdsType, DdsPubSubType>().",
                info.topic_name, info.msg_type);
            return false;
        }

        std::string ddsTopicName = GetDdsTopicName(info.topic_name, info.msg_type);

        // Check if already subscribed - add to existing tool
        auto subIt = subscriber_map_.find(ddsTopicName);
        if (subIt != subscriber_map_.end()) {
            subIt->second.message_handler_tool->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        // Register type with participant
        type.register_type(dds_bus_.GetParticipant());

        if (isRos2Type && options_.ros2_compatible) {
            MW_INFO("ROS2 compatible mode: ibmw topic '{}' -> DDS topic '{}', DDS type: '{}'.", info.topic_name,
                    ddsTopicName, type.get_type_name());
        }

        // Get or create topic
        auto* topic = GetOrCreateTopic(dds_bus_.GetParticipant(), ddsTopicName, type.get_type_name(), topic_map_);

        if (topic == nullptr) {
            MW_ERROR("Failed to create DDS topic: {}.", ddsTopicName);
            return false;
        }

        // Get QoS
        auto readerQos = GetReaderQos(info.topic_name, ddsTopicName);
        detail::ApplyQosDescriptor(messageHandler.requested_qos, readerQos);

        // Reader-side DataSharing gate -- mirror the writer-side decision.
        if (options_.enable_data_sharing) {
            readerQos.data_sharing().automatic();
            MW_INFO("DataSharing enabled for reader (ros2_compatible={}, enable_data_sharing={}).",
                    options_.ros2_compatible, options_.enable_data_sharing);
        }

        // Get executor and loan mode
        auto [executor, loanMode] = GetExecutorAndLoanMode(info.topic_name);

        // Detect plain type
        bool isPlain = COMPAT_IS_PLAIN(type);
        uint32_t typeSize = static_cast<uint32_t>(COMPAT_TYPE_SIZE(type));

        const bool usePlainLoanReceive = isPlain && !isRos2Type;

        MW_INFO(
            "Subscriber registered: topic='{}', dds_topic='{}', is_plain={}, type_size={} bytes, "
            "loan_mode={}, receive_path={}. ",
            info.topic_name, ddsTopicName, isPlain, typeSize, LoanModeToString(loanMode),
            usePlainLoanReceive ? "plain-loan" : "typed-object");

        // Create subscribe tool
        auto messageHandlerTool = std::make_shared<runtime::core::transport::MessageHandlerTool>();
        messageHandlerTool->AddMessageHandlerWrapper(&messageHandler);

        // Create listener
        auto listener = std::make_unique<DdsDataReaderListener>(messageHandlerTool, messageHandler, ddsTopicName,
                                                                usePlainLoanReceive, executor, loanMode);

        // Create DataReader with listener
        auto* reader = subscriber_->create_datareader(topic, readerQos, listener.get());

        if (reader == nullptr) {
            MW_ERROR("Failed to create DataReader for topic: {}.", ddsTopicName);
            return false;
        }

        // Store subscriber info
        SubscriberInfo subInfo;
        subInfo.topic = topic;
        subInfo.reader = reader;
        subInfo.message_handler_tool = std::move(messageHandlerTool);
        subInfo.listener = std::move(listener);
        subInfo.executor = executor;
        subInfo.loan_mode = loanMode;

        subscriber_map_[ddsTopicName] = std::move(subInfo);
        dds_topic_to_ibmw_topic_[ddsTopicName] = info.topic_name;

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("Subscribe failed: {}.", e.what());
        return false;
    }
}

runtime::core::transport::SerializedSubscriberHandle DdsTransportDriver::AttachSerializedSubscriber(
    const runtime::core::transport::SerializedSubscriberOptionsV2& options,
    runtime::core::transport::SerializedMessageCallback callback) noexcept
{
    try {
        MW_REQUIRE(state_ == State::kInit || state_ == State::kStart,
                   "Serialized subscription requires an initialized DDS driver.");
        MW_REQUIRE(callback, "Serialized subscriber callback cannot be empty.");
        const auto& descriptor = options.topic;
        MW_REQUIRE(!descriptor.topic.empty(), "DDS topic cannot be empty.");
        MW_REQUIRE(options.wire_topic_name.empty() == options.wire_type_name.empty(),
                   "DDS subscription requires both native topic and type names.");
        const bool isRos2Type = ROS2TypeHelper::IsROS2Type(descriptor.msg_type);
        MW_REQUIRE(descriptor.msg_type.starts_with("dds:") || isRos2Type,
                   "Raw DDS subscription requires a 'dds:' or 'ros2:' message type, got "
                   "'{}'.",
                   descriptor.msg_type);
        MW_REQUIRE(descriptor.serialization_type == "cdr" || (isRos2Type && descriptor.serialization_type == "ros2"),
                   "Raw DDS subscription only supports 'cdr' for DDS or 'ros2' CDR for "
                   "ROS2, got '{}'.",
                   descriptor.serialization_type);

        const std::string ddsTypeName =
            !options.wire_type_name.empty() ? options.wire_type_name
            : isRos2Type
                ? ROS2TypeHelper::ConvertToDdsTypeName(ROS2TypeHelper::ExtractROS2TypeName(descriptor.msg_type))
                : descriptor.msg_type.substr(4);
        const std::string ddsTopicName = options.wire_topic_name.empty()
                                             ? GetDdsTopicName(descriptor.topic, descriptor.msg_type)
                                             : options.wire_topic_name;
        eprosima::fastdds::dds::TypeSupport type(new RawCdrTopicDataType(ddsTypeName));
        type.register_type(dds_bus_.GetParticipant());

        auto* topic = GetOrCreateTopic(dds_bus_.GetParticipant(), ddsTopicName, type.get_type_name(), topic_map_);
        MW_REQUIRE(topic != nullptr, "Failed to create DDS topic '{}'.", ddsTopicName);
        MW_REQUIRE(topic->get_type_name() == ddsTypeName,
                   "DDS topic '{}' changed type from '{}' to '{}'; restart the subscription owner.", ddsTopicName,
                   topic->get_type_name(), ddsTypeName);

        auto listener = std::make_unique<SerializedDataReaderListener>(descriptor, std::move(callback));
        auto readerQos = GetReaderQos(descriptor.topic, ddsTopicName);
        detail::ApplyQosDescriptor(options.requested_qos.Empty() ? descriptor.qos : options.requested_qos, readerQos);
        auto* reader = subscriber_->create_datareader(topic, readerQos, listener.get());
        MW_REQUIRE(reader != nullptr, "Failed to create raw DDS DataReader for '{}'.", ddsTopicName);

        const uint64_t handle = next_serialized_subscriber_handle_.fetch_add(1);
        {
            std::lock_guard lock(serialized_subscriber_mutex_);
            serialized_subscriber_map_.emplace(handle, SerializedSubscriberInfo{.descriptor = descriptor,
                                                                                .topic = topic,
                                                                                .reader = reader,
                                                                                .native_type_support = std::move(type),
                                                                                .listener = std::move(listener)});
        }
        MW_INFO(
            "Raw DDS subscriber registered: ibmw_topic='{}', dds_topic='{}', "
            "dds_type='{}'.",
            descriptor.topic, ddsTopicName, ddsTypeName);
        return {.value = handle};
    } catch (const std::exception& error) {
        MW_ERROR("AttachSerializedSubscriber failed: {}", error.what());
        return {};
    }
}

bool DdsTransportDriver::DetachSerializedSubscriber(
    runtime::core::transport::SerializedSubscriberHandle handle) noexcept
{
    try {
        std::lock_guard lock(serialized_subscriber_mutex_);
        const auto found = serialized_subscriber_map_.find(handle.value);
        if (found == serialized_subscriber_map_.end()) {
            return false;
        }
        if (found->second.reader) {
            found->second.reader->set_listener(nullptr);
            const auto result = subscriber_->delete_datareader(found->second.reader);
            if (result != compat_dds::RETCODE_OK) {
                MW_ERROR("Failed to delete raw DDS DataReader.");
                return false;
            }
        }
        serialized_subscriber_map_.erase(found);
        return true;
    } catch (const std::exception& error) {
        MW_ERROR("DetachSerializedSubscriber failed: {}", error.what());
        return false;
    }
}

runtime::core::transport::SerializedPublisherHandle DdsTransportDriver::RegisterSerializedPublisher(
    const runtime::core::transport::SerializedPublisherOptions& options) noexcept
{
    try {
        MW_REQUIRE(state_ == State::kInit || state_ == State::kStart,
                   "Serialized publisher requires an initialized DDS driver.");
        const auto& descriptor = options.topic;
        MW_REQUIRE(!descriptor.topic.empty(), "DDS topic cannot be empty.");
        const bool isRos2Type = ROS2TypeHelper::IsROS2Type(descriptor.msg_type);
        MW_REQUIRE(descriptor.msg_type.starts_with("dds:") || isRos2Type,
                   "Raw DDS publisher requires a 'dds:' or 'ros2:' message type, got "
                   "'{}'.",
                   descriptor.msg_type);
        MW_REQUIRE(descriptor.serialization_type == "cdr" || (isRos2Type && descriptor.serialization_type == "ros2"),
                   "Raw DDS publisher only supports 'cdr' for DDS or 'ros2' CDR for "
                   "ROS2, got '{}'.",
                   descriptor.serialization_type);

        const std::string ddsTypeName =
            isRos2Type ? ROS2TypeHelper::ConvertToDdsTypeName(ROS2TypeHelper::ExtractROS2TypeName(descriptor.msg_type))
                       : descriptor.msg_type.substr(4);
        const std::string ddsTopicName = GetDdsTopicName(descriptor.topic, descriptor.msg_type);
        eprosima::fastdds::dds::TypeSupport type(new RawCdrTopicDataType(ddsTypeName));
        type.register_type(dds_bus_.GetParticipant());
        auto* topic = GetOrCreateTopic(dds_bus_.GetParticipant(), ddsTopicName, type.get_type_name(), topic_map_);
        MW_REQUIRE(topic != nullptr, "Failed to create DDS topic '{}'.", ddsTopicName);
        auto writerQos = GetWriterQos(descriptor.topic, ddsTopicName);
        detail::ApplyQosDescriptor(descriptor.qos, writerQos);
        auto* writer = publisher_->create_datawriter(topic, writerQos);
        MW_REQUIRE(writer != nullptr, "Failed to create raw DDS DataWriter for '{}'.", ddsTopicName);

        const uint64_t handle = next_serialized_publisher_handle_.fetch_add(1);
        {
            std::lock_guard lock(serialized_publisher_mutex_);
            serialized_publisher_map_.emplace(handle, SerializedPublisherInfo{.descriptor = descriptor,
                                                                              .topic = topic,
                                                                              .writer = writer,
                                                                              .native_type_support = std::move(type)});
        }
        MW_INFO(
            "Raw DDS publisher registered: ibmw_topic='{}', dds_topic='{}', "
            "dds_type='{}'.",
            descriptor.topic, ddsTopicName, ddsTypeName);
        return {.value = handle};
    } catch (const std::exception& error) {
        MW_ERROR("RegisterSerializedPublisher failed: {}", error.what());
        return {};
    }
}

bool DdsTransportDriver::SendSerialized(runtime::core::transport::SerializedPublisherHandle handle,
                                        const runtime::core::transport::SerializedMessage& message) noexcept
{
    try {
        MW_REQUIRE(state_ == State::kStart, "Serialized publish requires a started DDS driver.");
        MW_REQUIRE(message.payload != nullptr, "Serialized payload cannot be null.");
        std::lock_guard lock(serialized_publisher_mutex_);
        const auto found = serialized_publisher_map_.find(handle.value);
        MW_REQUIRE(found != serialized_publisher_map_.end(), "Unknown publisher handle.");
        MW_REQUIRE(message.topic.topic == found->second.descriptor.topic &&
                       message.topic.msg_type == found->second.descriptor.msg_type &&
                       message.topic.serialization_type == found->second.descriptor.serialization_type,
                   "Serialized message does not match its DDS publisher.");
        const std::string payload = message.payload->JoinToString();
        RawCdrSample sample{.bytes = std::vector<uint8_t>(payload.begin(), payload.end())};
        const auto result = found->second.writer->write(&sample);
        return COMPAT_WRITE_SUCCESS(result);
    } catch (const std::exception& error) {
        MW_ERROR("SendSerialized failed: {}", error.what());
        return false;
    }
}

bool DdsTransportDriver::WaitForSerializedAcknowledgments(std::chrono::milliseconds timeout) noexcept
{
    try {
        std::lock_guard lock(serialized_publisher_mutex_);
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        for (const auto& [handle, publisher] : serialized_publisher_map_) {
            static_cast<void>(handle);
            const auto now = std::chrono::steady_clock::now();
            const auto remaining = now >= deadline
                                       ? std::chrono::milliseconds::zero()
                                       : std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(remaining);
            const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(remaining - seconds);
            const compat_Duration_t duration(static_cast<int32_t>(seconds.count()),
                                             static_cast<uint32_t>(nanoseconds.count()));
            if (!CompatWriteSuccess(publisher.writer->wait_for_acknowledgments(duration))) {
                return false;
            }
        }
        return true;
    } catch (const std::exception& error) {
        MW_ERROR("WaitForSerializedAcknowledgments failed: {}", error.what());
        return false;
    }
}

// ---------------------------------------------------------------------------
// Publish
// ---------------------------------------------------------------------------

bool DdsTransportDriver::IsPublishProfileEnabled() noexcept
{
    const char* value = std::getenv("IBMW_DDS_PUBLISH_PROFILE");
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

void DdsTransportDriver::LogPublishProfileSnapshot(const std::shared_ptr<PublishProfileStats>& stats,
                                                   std::string_view reason, std::string_view ddsTopicName)
{
    if (!stats) {
        return;
    }

    const uint64_t count = stats->nonplain_write_count.load();
    const uint64_t totalNs = stats->nonplain_write_total_ns.load();
    const uint64_t maxNs = stats->nonplain_write_max_ns.load();
    MW_INFO(
        "DDS publish profile [{}]: topic={} nonplain_write_count={} "
        "nonplain_write_avg_ns={} nonplain_write_max_ns={} nonplain_write_failures={}",
        reason, ddsTopicName, count, count == 0 ? 0 : totalNs / count, maxNs, stats->nonplain_write_failures.load());
}

void DdsTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
#ifdef IBMW_ENABLE_COMM_TRACE
    SendImpl(msgWrapper, nullptr);
}

const runtime::core::transport::internal::OverlayDescriptorV1& DdsTransportDriver::Descriptor() const noexcept
{
    static constexpr runtime::core::transport::internal::OverlayDescriptorV1 descriptor{
        runtime::core::transport::internal::kPublishEnvelopeAbiV1,
        sizeof(runtime::core::transport::internal::OverlayDescriptorV1),
        sizeof(runtime::core::transport::internal::PublishEnvelopeV1), 0,
        runtime::core::transport::internal::kCommTraceSendOverlayIdV1};
    return descriptor;
}

void DdsTransportDriver::SendObserved(runtime::core::transport::MessageFrame& msgWrapper,
                                      const runtime::core::transport::internal::PublishEnvelopeV1& envelope) noexcept
{
    SendImpl(msgWrapper, envelope.valid() ? &envelope : nullptr);
}

void DdsTransportDriver::SendImpl(runtime::core::transport::MessageFrame& msgWrapper,
                                  const runtime::core::transport::internal::PublishEnvelopeV1* envelope) noexcept
{
#endif
    try {
        if (state_ != State::kStart) {
            MW_WARN("Publish called when state is not 'Start'.");
            return;
        }

        const auto& info = msgWrapper.info;

        std::string ddsTopicName = GetDdsTopicName(info.topic_name, info.msg_type);

        auto it = publisher_map_.find(ddsTopicName);
        if (it == publisher_map_.end()) {
            MW_WARN("Publisher not found for topic: {}.", ddsTopicName);
            return;
        }

        auto& pubInfo = it->second;

        if (pubInfo.is_plain) {
            SendPlainType(msgWrapper, pubInfo, ddsTopicName);
        } else {
            SendNonPlainType(msgWrapper, pubInfo, ddsTopicName
#ifdef IBMW_ENABLE_COMM_TRACE
                             ,
                             envelope
#endif
            );
        }
    } catch (const std::exception& e) {
        MW_ERROR("Publish failed: {}.", e.what());
    }
}

// ---------------------------------------------------------------------------
// SendPlainType - zero-copy via loan_sample + memcpy (1-copy)
// ---------------------------------------------------------------------------

void DdsTransportDriver::SendPlainType(runtime::core::transport::MessageFrame& msgWrapper, PublisherInfo& pubInfo,
                                       const std::string& ddsTopicName)
{
    MW_TRACE("Publishing plain type to topic: {}.", ddsTopicName);

    // Ensure msg_ptr is available
    runtime::core::transport::CheckMsg(msgWrapper);
    const void* msgPtr = msgWrapper.msg_ptr;

    void* loanedSample = nullptr;

    auto loanRet = pubInfo.writer->loan_sample(loanedSample);

    if (loanRet == compat_dds::RETCODE_OK && loanedSample != nullptr) {
        pubInfo.stats.loan_success++;

        try {
            // Plain type: direct memcpy to loaned (shared memory) region
            constexpr size_t kCdrHeaderSize = 4;
            size_t dataSize = pubInfo.type_size;
            if (dataSize >= kCdrHeaderSize) {
                dataSize -= kCdrHeaderSize;
            }

            std::memcpy(loanedSample, msgPtr, dataSize);

            auto writeRet = pubInfo.writer->write(loanedSample);

            if (COMPAT_WRITE_SUCCESS(writeRet)) {
                pubInfo.stats.zero_copy_publish++;
                MW_TRACE("Published plain type via loan_sample (1-copy) to topic: {}.", ddsTopicName);
            } else {
                pubInfo.stats.fallback_publish++;
                MW_WARN("Failed to write loaned sample for plain type, topic: {}.", ddsTopicName);
                pubInfo.writer->discard_loan(loanedSample);
            }
        } catch (const std::exception& e) {
            MW_ERROR("Exception during plain type publish: {}.", e.what());
            pubInfo.writer->discard_loan(loanedSample);
            pubInfo.stats.fallback_publish++;
        }
    } else {
        // Fallback: loan failed, use regular write (2-copy)
        pubInfo.stats.loan_failure++;
        pubInfo.stats.fallback_publish++;
        MW_TRACE("loan_sample failed for plain type, using fallback write for topic: {}.", ddsTopicName);
        pubInfo.writer->write(const_cast<void*>(msgPtr));
    }
}

// ---------------------------------------------------------------------------
// SendNonPlainType - regular write for constructed C++ objects
// ---------------------------------------------------------------------------

void DdsTransportDriver::SendNonPlainType(runtime::core::transport::MessageFrame& msgWrapper, PublisherInfo& pubInfo,
                                          const std::string& ddsTopicName
#ifdef IBMW_ENABLE_COMM_TRACE
                                          ,
                                          const runtime::core::transport::internal::PublishEnvelopeV1* envelope
#endif
)
{
    MW_TRACE("Publishing non-plain type to topic: {}.", ddsTopicName);

    // Ensure msg_ptr is available
    runtime::core::transport::CheckMsg(msgWrapper);
    const void* msgPtr = msgWrapper.msg_ptr;

    // Non-plain types (std::string/std::vector-backed ROS2 messages, etc.) must
    // be passed to FastDDS as constructed C++ objects.  DataWriter::write() will
    // serialize via TopicDataType::serialize().  Do not loan raw memory and then
    // deserialize into it: heap-owning fields would be unconstructed/invalid.
    const auto& profileStats = pubInfo.publish_profile_stats;
    const uint64_t writeStartNs = profileStats ? DdsLoanedAsyncProfileStats::NowNs() : 0;
    const auto completeWrite = [&profileStats, &writeStartNs, &pubInfo, &ddsTopicName](const auto& writeRet) {
        if (profileStats) {
            const uint64_t writeNs = DdsLoanedAsyncProfileStats::NowNs() - writeStartNs;
            profileStats->nonplain_write_count.fetch_add(1, std::memory_order_relaxed);
            profileStats->nonplain_write_total_ns.fetch_add(writeNs, std::memory_order_relaxed);
            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->nonplain_write_max_ns, writeNs);
        }
        if (COMPAT_WRITE_SUCCESS(writeRet)) {
            pubInfo.stats.fallback_publish++;
            MW_TRACE("Published non-plain type via regular write to topic: {}.", ddsTopicName);
        } else {
            if (profileStats) {
                profileStats->nonplain_write_failures.fetch_add(1, std::memory_order_relaxed);
            }
            pubInfo.stats.fallback_publish++;
            MW_WARN("Failed to write non-plain type to topic: {}, ret={}", ddsTopicName,
                    CompatWriteResultString(writeRet));
        }
    };

#ifdef IBMW_ENABLE_COMM_TRACE
    if (comm_trace::active()) {
        const bool validPublishEnvelope = envelope != nullptr && envelope->valid();
        const bool emitPublishWrite = comm_trace::ShouldEmitPublishWrite(validPublishEnvelope);
        const uint64_t traceStartNs =
            emitPublishWrite ? (validPublishEnvelope ? envelope->publish_enter_ns : comm_trace::NowNs()) : 0;
        comm_trace::WriteParams traceParams;
        auto writeRet = pubInfo.writer->write(const_cast<void*>(msgPtr), traceParams);
        if (COMPAT_WRITE_SUCCESS(writeRet) && emitPublishWrite) {
            const uint64_t traceEndNs = comm_trace::NowNs();
            comm_trace::SampleKey sampleKey;
            if (comm_trace::MakeSampleKey(traceParams.sample_identity(), &sampleKey) &&
                comm_trace::WriterMatches(sampleKey, pubInfo.writer->guid())) {
                comm_trace::Submit(
                    comm_trace::MakeEvent(traceStartNs, traceEndNs, sampleKey,
                                          comm_trace::TopicHash(ddsTopicName.data(), ddsTopicName.size()),
                                          comm_trace::EventKind::publish_write));
            } else {
                comm_trace::InvalidIdentity();
            }
        }
        completeWrite(writeRet);
        return;
    }
#endif

    auto writeRet = pubInfo.writer->write(const_cast<void*>(msgPtr), eprosima::fastdds::dds::HANDLE_NIL);
    completeWrite(writeRet);
}

// ---------------------------------------------------------------------------
// DdsDataReaderListener::on_data_available
// ---------------------------------------------------------------------------

void DdsTransportDriver::DdsDataReaderListener::on_data_available(eprosima::fastdds::dds::DataReader* reader)
{
    try {
        if (!is_plain_ && nonplain_profile_stats_) {
            const uint64_t entryNs = DdsLoanedAsyncProfileStats::NowNs();
            nonplain_profile_stats_->on_data_available_count.fetch_add(1, std::memory_order_relaxed);
            const uint64_t prevEntryNs =
                nonplain_profile_stats_->on_data_available_last_ns.exchange(entryNs, std::memory_order_relaxed);
            if (prevEntryNs != 0 && entryNs >= prevEntryNs) {
                const uint64_t interarrivalNs = entryNs - prevEntryNs;
                nonplain_profile_stats_->on_data_available_interarrival_count.fetch_add(1, std::memory_order_relaxed);
                nonplain_profile_stats_->on_data_available_interarrival_total_ns.fetch_add(interarrivalNs,
                                                                                           std::memory_order_relaxed);
                DdsLoanedAsyncProfileStats::UpdateMax(nonplain_profile_stats_->on_data_available_interarrival_max_ns,
                                                      interarrivalNs);
                DdsLoanedAsyncProfileStats::ObserveLatencyBucket(
                    nonplain_profile_stats_->on_data_available_interarrival_buckets, interarrivalNs);
            }
        }
        if (is_plain_) {
            HandlePlainType(reader);
        } else {
            HandleNonPlainType(reader);
        }
    } catch (const std::exception& e) {
        MW_ERROR("on_data_available failed: {}.", e.what());
    }
}

void DdsTransportDriver::DdsDataReaderListener::on_requested_deadline_missed(
    eprosima::fastdds::dds::DataReader* /*reader*/, const fastdds_compat::RequestedDeadlineMissedStatus& status)
{
    if (!IsReaderStatusProfileEnabled()) {
        return;
    }
    MW_WARN(
        "DDS reader status: requested_deadline_missed topic='{}' total_count={} "
        "total_count_change={}",
        message_handler_.info.topic_name, status.total_count, status.total_count_change);
}

void DdsTransportDriver::DdsDataReaderListener::on_sample_rejected(eprosima::fastdds::dds::DataReader* /*reader*/,
                                                                   const fastdds_compat::SampleRejectedStatus& status)
{
    if (!IsReaderStatusProfileEnabled()) {
        return;
    }
    MW_WARN(
        "DDS reader status: sample_rejected topic='{}' total_count={} "
        "total_count_change={} last_reason={}",
        message_handler_.info.topic_name, status.total_count, status.total_count_change,
        static_cast<int>(status.last_reason));
}

void DdsTransportDriver::DdsDataReaderListener::on_sample_lost(eprosima::fastdds::dds::DataReader* /*reader*/,
                                                               const eprosima::fastdds::dds::SampleLostStatus& status)
{
    if (!IsReaderStatusProfileEnabled()) {
        return;
    }
    MW_WARN("DDS reader status: sample_lost topic='{}' total_count={} total_count_change={}",
            message_handler_.info.topic_name, status.total_count, status.total_count_change);
}

bool DdsTransportDriver::DdsDataReaderListener::WaitForAsyncCallbacks(std::chrono::milliseconds timeout) const
{
    std::unique_lock<std::mutex> lock(async_state_->mutex);
    return async_state_->cv.wait_for(
        lock, timeout, [state = async_state_] { return state->pending.load(std::memory_order_acquire) == 0; });
}

void DdsTransportDriver::DdsDataReaderListener::StopReclaimerAndDrain()
{
    auto reclaimer = loan_reclaimer_;
    if (reclaimer) {
        reclaimer->StopAndDrain();
        loan_reclaimer_.reset();
    }
    LogAsyncProfileOnShutdown("shutdown");
    LogNonPlainProfileSnapshot(nonplain_profile_stats_, "shutdown",
                               static_cast<uint64_t>(async_state_->pending.load(std::memory_order_acquire)));
}

void DdsTransportDriver::DdsDataReaderListener::FinishAsyncCallback(const std::shared_ptr<AsyncCallbackState>& state)
{
    if (state->pending.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->cv.notify_all();
    }
}

void DdsTransportDriver::DdsDataReaderListener::IncrementAsyncPending(
    const std::shared_ptr<AsyncCallbackState>& state, const std::shared_ptr<DdsLoanedAsyncProfileStats>& stats)
{
    const int pending = state->pending.fetch_add(1, std::memory_order_acq_rel) + 1;
    if (stats) {
        DdsLoanedAsyncProfileStats::UpdateMax(stats->pending_high_water, static_cast<uint64_t>(pending));
    }
}

bool DdsTransportDriver::DdsDataReaderListener::IsAsyncProfileEnabled() noexcept
{
    const char* value = std::getenv("IBMW_DDS_LOANED_ASYNC_PROFILE");
    return value != nullptr && value[0] != '\0' && std::string_view(value) != "0";
}

bool DdsTransportDriver::DdsDataReaderListener::IsReaderStatusProfileEnabled() noexcept
{
    const char* value = std::getenv("IBMW_DDS_READER_STATUS_PROFILE");
    return value != nullptr && value[0] != '\0' && std::string_view(value) != "0";
}

bool DdsTransportDriver::DdsDataReaderListener::IsNonPlainProfileEnabled() noexcept
{
    const char* value = std::getenv("IBMW_DDS_NONPLAIN_PROFILE");
    return value != nullptr && value[0] != '\0' && std::string_view(value) != "0";
}

void DdsTransportDriver::DdsDataReaderListener::LogNonPlainProfileSnapshot(
    const std::shared_ptr<NonPlainProfileStats>& stats, std::string_view reason, uint64_t pendingCurrent)
{
    if (!stats) {
        return;
    }

    const auto avg = [](uint64_t total, uint64_t count) -> uint64_t { return count == 0 ? 0 : total / count; };

    const uint64_t createCount = stats->create_count.load(std::memory_order_relaxed);
    const uint64_t takeCount = stats->take_count.load(std::memory_order_relaxed);
    const uint64_t odaCount = stats->on_data_available_count.load(std::memory_order_relaxed);
    const uint64_t odaInterarrivalCount = stats->on_data_available_interarrival_count.load(std::memory_order_relaxed);
    const uint64_t enqueueCount = stats->dispatch_enqueue_count.load(std::memory_order_relaxed);
    const uint64_t wakeupCount = stats->dispatch_wakeup_count.load(std::memory_order_relaxed);
    const uint64_t dispatchCount = stats->dispatch_count.load(std::memory_order_relaxed);
    if (createCount == 0 && takeCount == 0 && dispatchCount == 0) {
        return;
    }

    MW_INFO(
        "DDS nonplain profile [{}]: on_data_available_count={} "
        "on_data_available_interarrival_avg_ns={} "
        "on_data_available_interarrival_max_ns={} "
        "on_data_available_interarrival_p99_bucket_ns={} "
        "create_count={} create_avg_ns={} create_max_ns={} "
        "take_count={} take_avg_ns={} take_max_ns={} take_p99_bucket_ns={} "
        "valid_samples={} dispatch_count={} dispatch_failures={} pending_current={} "
        "enqueue_avg_ns={} enqueue_max_ns={} enqueue_p99_bucket_ns={} "
        "wakeup_avg_ns={} wakeup_max_ns={} wakeup_p99_bucket_ns={} "
        "callback_before_dispatch_return={} callback_avg_ns={} callback_max_ns={} "
        "callback_p99_bucket_ns={}",
        reason, odaCount,
        avg(stats->on_data_available_interarrival_total_ns.load(std::memory_order_relaxed), odaInterarrivalCount),
        stats->on_data_available_interarrival_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->on_data_available_interarrival_buckets,
                                                        odaInterarrivalCount),
        createCount, avg(stats->create_total_ns.load(std::memory_order_relaxed), createCount),
        stats->create_max_ns.load(std::memory_order_relaxed), takeCount,
        avg(stats->take_total_ns.load(std::memory_order_relaxed), takeCount),
        stats->take_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->take_buckets, takeCount),
        stats->valid_samples.load(std::memory_order_relaxed), dispatchCount,
        stats->dispatch_failures.load(std::memory_order_relaxed), pendingCurrent,
        avg(stats->dispatch_enqueue_total_ns.load(std::memory_order_relaxed), enqueueCount),
        stats->dispatch_enqueue_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->dispatch_enqueue_buckets, enqueueCount),
        avg(stats->dispatch_wakeup_total_ns.load(std::memory_order_relaxed), wakeupCount),
        stats->dispatch_wakeup_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->dispatch_wakeup_buckets, wakeupCount),
        stats->callback_before_dispatch_return.load(std::memory_order_relaxed),
        avg(stats->callback_total_ns.load(std::memory_order_relaxed), dispatchCount),
        stats->callback_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->callback_buckets, dispatchCount));
}

void DdsTransportDriver::DdsDataReaderListener::LogAsyncProfileOnShutdown(std::string_view reason) const
{
    const uint64_t pendingCurrent = static_cast<uint64_t>(async_state_->pending.load(std::memory_order_acquire));
    LogAsyncProfileSnapshot(async_profile_stats_, reason, pendingCurrent);
}

void DdsTransportDriver::DdsDataReaderListener::LogAsyncProfileSnapshot(
    const std::shared_ptr<DdsLoanedAsyncProfileStats>& stats, std::string_view reason, uint64_t pendingCurrent)
{
    if (!stats) {
        return;
    }

    const uint64_t dispatchCount = stats->dispatch_count.load(std::memory_order_relaxed);
    const uint64_t batches = stats->batches.load(std::memory_order_relaxed);

    const auto avg = [](uint64_t total, uint64_t count) -> uint64_t { return count == 0 ? 0 : total / count; };

    const uint64_t returnCount = stats->return_count.load(std::memory_order_relaxed);
    const uint64_t reclaimerEnqueues = stats->reclaimer_enqueues.load(std::memory_order_relaxed);
    const uint64_t enqueueCount = stats->dispatch_enqueue_count.load(std::memory_order_relaxed);
    const uint64_t wakeupCount = stats->dispatch_wakeup_count.load(std::memory_order_relaxed);

    MW_INFO(
        "DDS loaned async profile [{}]: dispatch_count={} dispatch_failures={} "
        "pending_high_water={} pending_current={} "
        "queue_avg_ns={} queue_max_ns={} enqueue_avg_ns={} enqueue_max_ns={} "
        "enqueue_p99_bucket_ns={} wakeup_avg_ns={} wakeup_max_ns={} "
        "wakeup_p99_bucket_ns={} callback_before_dispatch_return={} "
        "callback_avg_ns={} callback_max_ns={} "
        "batches={} valid_samples={} sample_refs={} batch_holds={} "
        "batch_lifetime_avg_ns={} batch_lifetime_max_ns={} reclaimer_enqueues={} "
        "return_count={} return_avg_ns={} return_max_ns={}",
        reason, dispatchCount, stats->dispatch_failures.load(std::memory_order_relaxed),
        stats->pending_high_water.load(std::memory_order_relaxed), pendingCurrent,
        avg(stats->dispatch_queue_total_ns.load(std::memory_order_relaxed), dispatchCount),
        stats->dispatch_queue_max_ns.load(std::memory_order_relaxed),
        avg(stats->dispatch_enqueue_total_ns.load(std::memory_order_relaxed), enqueueCount),
        stats->dispatch_enqueue_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->dispatch_enqueue_buckets, enqueueCount),
        avg(stats->dispatch_wakeup_total_ns.load(std::memory_order_relaxed), wakeupCount),
        stats->dispatch_wakeup_max_ns.load(std::memory_order_relaxed),
        DdsLoanedAsyncProfileStats::EstimateP99BucketNs(stats->dispatch_wakeup_buckets, wakeupCount),
        stats->callback_before_dispatch_return.load(std::memory_order_relaxed),
        avg(stats->callback_total_ns.load(std::memory_order_relaxed), dispatchCount),
        stats->callback_max_ns.load(std::memory_order_relaxed), batches,
        stats->valid_samples.load(std::memory_order_relaxed), stats->sample_refs.load(std::memory_order_relaxed),
        stats->batch_holds.load(std::memory_order_relaxed),
        avg(stats->batch_lifetime_total_ns.load(std::memory_order_relaxed), reclaimerEnqueues),
        stats->batch_lifetime_max_ns.load(std::memory_order_relaxed), reclaimerEnqueues, returnCount,
        avg(stats->return_total_ns.load(std::memory_order_relaxed), returnCount),
        stats->return_max_ns.load(std::memory_order_relaxed));
}

void DdsTransportDriver::DdsDataReaderListener::HandlePlainType(eprosima::fastdds::dds::DataReader* reader)
{
    // Create loan batch
    std::shared_ptr<DdsLoanReclaimer> reclaimer;
    {
        std::lock_guard<std::mutex> readerLock(*reader_mutex_);
        if (!loan_reclaimer_) {
            loan_reclaimer_ = std::make_shared<DdsLoanReclaimer>(reader, reader_mutex_);
        }
        reclaimer = loan_reclaimer_;
    }
    auto loanBatch = DdsLoanBus::CreateLoanBatch(std::move(reclaimer), "", async_profile_stats_);

    auto ret = loanBatch->TakeLoan();
    if (ret != kRetcodeOk) {
        return;
    }

    const bool asyncDispatch = (loan_mode_ == LoanMode::ASYNC && executor_);
    std::shared_ptr<void> asyncBatchPendingHold;
    if (asyncDispatch) {
        IncrementAsyncPending(async_state_, async_profile_stats_);
        asyncBatchPendingHold =
            std::shared_ptr<void>(nullptr, [state = async_state_](void*) { FinishAsyncCallback(state); });
    }

    size_t sampleCount = loanBatch->GetSampleCount();
    auto batchHold = loanBatch->CreateBatchHold(loanBatch);
    if (!batchHold) {
        return;
    }

    for (size_t i = 0; i < sampleCount; ++i) {
        if (!loanBatch->IsValidSample(i)) {
            continue;
        }

        // Create shared_ptr that holds a reference to the loan batch (zero-copy)
        auto msgSharedPtr = loanBatch->CreateSharedPtr(i, loanBatch);
        if (!msgSharedPtr) {
            continue;
        }

        // Create context
        auto ctxPtr = std::make_shared<ibmw::transport::Context>(
            ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

        // Route to executor or call synchronously. Fan-out is centralized through
        // MessageHandlerTool so same-topic subscribers all receive the sample.
        if (asyncDispatch) {
            const auto profileStats = async_profile_stats_;
            IncrementAsyncPending(async_state_, profileStats);
            const uint64_t dispatchSubmitNs = profileStats ? DdsLoanedAsyncProfileStats::NowNs() : 0;
            auto dispatchReturnNs = profileStats ? std::make_shared<std::atomic<uint64_t>>(0) : nullptr;
            try {
                executor_.Dispatch([ctxPtr, msgSharedPtr, handlerTool = message_handler_tool_,
                                    messageHandler = &message_handler_, state = async_state_, profileStats,
                                    dispatchSubmitNs, dispatchReturnNs]() mutable {
                    uint64_t callbackStartNs = 0;
                    uint64_t currentDispatchCount = 0;
                    if (profileStats) {
                        callbackStartNs = DdsLoanedAsyncProfileStats::NowNs();
                        const uint64_t queueNs = callbackStartNs - dispatchSubmitNs;
                        const uint64_t dispatchReturnValue =
                            dispatchReturnNs ? dispatchReturnNs->load(std::memory_order_acquire) : 0;
                        currentDispatchCount = profileStats->dispatch_count.fetch_add(1, std::memory_order_relaxed) + 1;
                        profileStats->dispatch_queue_total_ns.fetch_add(queueNs, std::memory_order_relaxed);
                        DdsLoanedAsyncProfileStats::UpdateMax(profileStats->dispatch_queue_max_ns, queueNs);
                        if (dispatchReturnValue != 0 && callbackStartNs >= dispatchReturnValue) {
                            const uint64_t wakeupNs = callbackStartNs - dispatchReturnValue;
                            profileStats->dispatch_wakeup_count.fetch_add(1, std::memory_order_relaxed);
                            profileStats->dispatch_wakeup_total_ns.fetch_add(wakeupNs, std::memory_order_relaxed);
                            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->dispatch_wakeup_max_ns, wakeupNs);
                            DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->dispatch_wakeup_buckets,
                                                                             wakeupNs);
                        } else {
                            profileStats->callback_before_dispatch_return.fetch_add(1, std::memory_order_relaxed);
                        }
                    }
                    try {
                        handlerTool->DoMessageCallback(ctxPtr, *messageHandler, msgSharedPtr);
                    } catch (...) {
                        if (profileStats) {
                            const uint64_t callbackNs = DdsLoanedAsyncProfileStats::NowNs() - callbackStartNs;
                            profileStats->callback_total_ns.fetch_add(callbackNs, std::memory_order_relaxed);
                            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->callback_max_ns, callbackNs);
                        }
                        msgSharedPtr.reset();
                        FinishAsyncCallback(state);
                        throw;
                    }
                    if (profileStats) {
                        const uint64_t callbackNs = DdsLoanedAsyncProfileStats::NowNs() - callbackStartNs;
                        profileStats->callback_total_ns.fetch_add(callbackNs, std::memory_order_relaxed);
                        DdsLoanedAsyncProfileStats::UpdateMax(profileStats->callback_max_ns, callbackNs);
                        if (currentDispatchCount % PLAIN_PROFILE_LOG_INTERVAL == 0) {
                            const uint64_t pendingCurrent =
                                static_cast<uint64_t>(state->pending.load(std::memory_order_acquire));
                            LogAsyncProfileSnapshot(profileStats, "periodic", pendingCurrent);
                        }
                    }
                    msgSharedPtr.reset();
                    FinishAsyncCallback(state);
                });
                if (profileStats) {
                    const uint64_t dispatchReturnValue = DdsLoanedAsyncProfileStats::NowNs();
                    dispatchReturnNs->store(dispatchReturnValue, std::memory_order_release);
                    const uint64_t enqueueNs = dispatchReturnValue - dispatchSubmitNs;
                    profileStats->dispatch_enqueue_count.fetch_add(1, std::memory_order_relaxed);
                    profileStats->dispatch_enqueue_total_ns.fetch_add(enqueueNs, std::memory_order_relaxed);
                    DdsLoanedAsyncProfileStats::UpdateMax(profileStats->dispatch_enqueue_max_ns, enqueueNs);
                    DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->dispatch_enqueue_buckets, enqueueNs);
                }
            } catch (...) {
                if (profileStats) {
                    profileStats->dispatch_failures.fetch_add(1, std::memory_order_relaxed);
                }
                FinishAsyncCallback(async_state_);
                throw;
            }
        } else {
            message_handler_tool_->DoMessageCallback(ctxPtr, message_handler_, msgSharedPtr);
        }
    }
}

// ---------------------------------------------------------------------------
// HandleNonPlainType - take_next_sample (1-copy)
// ---------------------------------------------------------------------------

void DdsTransportDriver::DdsDataReaderListener::HandleNonPlainType(eprosima::fastdds::dds::DataReader* reader)
{
    eprosima::fastdds::dds::SampleInfo sampleInfo;
    const auto profileStats = nonplain_profile_stats_;

    while (true) {
        // For non-plain native DDS types, use the TypeSupport to create/delete data
        const void* customPtr = message_handler_.info.msg_type_support_ref.CustomTypeSupportPtr();
        if (!customPtr) {
            MW_ERROR("No custom type support for non-plain type topic='{}' type='{}'.",
                     message_handler_.info.topic_name, message_handler_.info.msg_type);
            break;
        }

        auto nativeTs = *static_cast<const eprosima::fastdds::dds::TypeSupport*>(customPtr);
        const uint64_t createStartNs = profileStats ? DdsLoanedAsyncProfileStats::NowNs() : 0;
        void* ddsMsg = nativeTs.create_data();
        if (profileStats) {
            const uint64_t createNs = DdsLoanedAsyncProfileStats::NowNs() - createStartNs;
            profileStats->create_count.fetch_add(1, std::memory_order_relaxed);
            profileStats->create_total_ns.fetch_add(createNs, std::memory_order_relaxed);
            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->create_max_ns, createNs);
        }
        if (ddsMsg == nullptr) {
            MW_ERROR("DDS non-plain create_data returned null topic='{}' type='{}'.", message_handler_.info.topic_name,
                     message_handler_.info.msg_type);
            break;
        }

        const uint64_t takeStartNs = profileStats ? DdsLoanedAsyncProfileStats::NowNs() : 0;
#ifdef IBMW_ENABLE_COMM_TRACE
        const bool traceActive = comm_trace::active();
        const uint64_t traceTakeStartNs = traceActive ? comm_trace::NowNs() : 0;
#endif
        auto ret = reader->take_next_sample(ddsMsg, &sampleInfo);
#ifdef IBMW_ENABLE_COMM_TRACE
        const uint64_t traceTakeEndNs = traceActive ? comm_trace::NowNs() : 0;
#endif
        if (profileStats) {
            const uint64_t takeNs = DdsLoanedAsyncProfileStats::NowNs() - takeStartNs;
            profileStats->take_count.fetch_add(1, std::memory_order_relaxed);
            profileStats->take_total_ns.fetch_add(takeNs, std::memory_order_relaxed);
            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->take_max_ns, takeNs);
            DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->take_buckets, takeNs);
        }
        if (ret != kRetcodeOk) {
            nativeTs.delete_data(ddsMsg);
            break;
        }

        if (sampleInfo.valid_data) {
#ifdef IBMW_ENABLE_COMM_TRACE
            comm_trace::DeliveryKey traceDeliveryKey;
            const bool traceIdentityValid =
                traceActive &&
                comm_trace::MakeDeliveryKey(sampleInfo.sample_identity, reader->guid(), &traceDeliveryKey);
            if (traceActive) {
                if (traceIdentityValid) {
                    comm_trace::Submit(
                        comm_trace::MakeEvent(traceTakeStartNs, traceTakeEndNs, traceDeliveryKey,
                                              comm_trace::TopicHash(dds_topic_name_.data(), dds_topic_name_.size()),
                                              comm_trace::EventKind::take_receive));
                } else {
                    comm_trace::InvalidIdentity();
                    if (comm_trace::ExactActive()) {
                        comm_trace::ExactInvalidIdentity();
                    }
                }
            }
#endif
            if (profileStats) {
                profileStats->valid_samples.fetch_add(1, std::memory_order_relaxed);
            }
            auto ctxPtr = std::make_shared<ibmw::transport::Context>(
                ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

            // Wrap in shared_ptr with custom deleter
            auto msgSharedPtr =
                std::shared_ptr<void>(ddsMsg, [tsCopy = nativeTs](void* ptr) mutable { tsCopy.delete_data(ptr); });

            if (loan_mode_ == LoanMode::ASYNC && executor_) {
#ifdef IBMW_ENABLE_COMM_TRACE
                if (traceActive && traceIdentityValid) {
                    comm_trace::UnsupportedAsync();
                }
                if (comm_trace::ExactActive()) {
                    comm_trace::ExactUnsupportedAsync();
                }
#endif
                IncrementAsyncPending(async_state_, async_profile_stats_);
                const uint64_t dispatchSubmitNs = profileStats ? DdsLoanedAsyncProfileStats::NowNs() : 0;
                auto dispatchReturnNs = profileStats ? std::make_shared<std::atomic<uint64_t>>(0) : nullptr;
                try {
                    executor_.Dispatch([ctxPtr, msgSharedPtr, handlerTool = message_handler_tool_,
                                        messageHandler = &message_handler_, state = async_state_, profileStats,
                                        dispatchSubmitNs, dispatchReturnNs]() mutable {
                        uint64_t callbackStartNs = 0;
                        uint64_t currentDispatchCount = 0;
                        if (profileStats) {
                            callbackStartNs = DdsLoanedAsyncProfileStats::NowNs();
                            const uint64_t queueNs = callbackStartNs - dispatchSubmitNs;
                            const uint64_t dispatchReturnValue =
                                dispatchReturnNs ? dispatchReturnNs->load(std::memory_order_acquire) : 0;
                            currentDispatchCount =
                                profileStats->dispatch_count.fetch_add(1, std::memory_order_relaxed) + 1;
                            if (dispatchReturnValue != 0 && callbackStartNs >= dispatchReturnValue) {
                                const uint64_t wakeupNs = callbackStartNs - dispatchReturnValue;
                                profileStats->dispatch_wakeup_count.fetch_add(1, std::memory_order_relaxed);
                                profileStats->dispatch_wakeup_total_ns.fetch_add(wakeupNs, std::memory_order_relaxed);
                                DdsLoanedAsyncProfileStats::UpdateMax(profileStats->dispatch_wakeup_max_ns, wakeupNs);
                                DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->dispatch_wakeup_buckets,
                                                                                 wakeupNs);
                            } else {
                                profileStats->callback_before_dispatch_return.fetch_add(1, std::memory_order_relaxed);
                            }
                        }
                        try {
                            handlerTool->DoMessageCallback(ctxPtr, *messageHandler, msgSharedPtr);
                        } catch (...) {
                            if (profileStats) {
                                const uint64_t callbackNs = DdsLoanedAsyncProfileStats::NowNs() - callbackStartNs;
                                profileStats->callback_total_ns.fetch_add(callbackNs, std::memory_order_relaxed);
                                DdsLoanedAsyncProfileStats::UpdateMax(profileStats->callback_max_ns, callbackNs);
                                DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->callback_buckets,
                                                                                 callbackNs);
                            }
                            msgSharedPtr.reset();
                            FinishAsyncCallback(state);
                            throw;
                        }
                        if (profileStats) {
                            const uint64_t callbackNs = DdsLoanedAsyncProfileStats::NowNs() - callbackStartNs;
                            profileStats->callback_total_ns.fetch_add(callbackNs, std::memory_order_relaxed);
                            DdsLoanedAsyncProfileStats::UpdateMax(profileStats->callback_max_ns, callbackNs);
                            DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->callback_buckets,
                                                                             callbackNs);
                            if (currentDispatchCount % NON_PLAIN_PROFILE_LOG_INTERVAL == 0) {
                                const uint64_t pendingCurrent =
                                    static_cast<uint64_t>(state->pending.load(std::memory_order_acquire));
                                LogNonPlainProfileSnapshot(profileStats, "periodic", pendingCurrent);
                            }
                        }
                        msgSharedPtr.reset();
                        FinishAsyncCallback(state);
                    });
                    if (profileStats) {
                        const uint64_t dispatchReturnValue = DdsLoanedAsyncProfileStats::NowNs();
                        dispatchReturnNs->store(dispatchReturnValue, std::memory_order_release);
                        const uint64_t enqueueNs = dispatchReturnValue - dispatchSubmitNs;
                        profileStats->dispatch_enqueue_count.fetch_add(1, std::memory_order_relaxed);
                        profileStats->dispatch_enqueue_total_ns.fetch_add(enqueueNs, std::memory_order_relaxed);
                        DdsLoanedAsyncProfileStats::UpdateMax(profileStats->dispatch_enqueue_max_ns, enqueueNs);
                        DdsLoanedAsyncProfileStats::ObserveLatencyBucket(profileStats->dispatch_enqueue_buckets,
                                                                         enqueueNs);
                    }
                } catch (...) {
                    if (profileStats) {
                        profileStats->dispatch_failures.fetch_add(1, std::memory_order_relaxed);
                    }
                    FinishAsyncCallback(async_state_);
                    throw;
                }
            } else {
#ifdef IBMW_ENABLE_COMM_TRACE
                const uint64_t traceDispatchStartNs = traceActive && traceIdentityValid ? comm_trace::NowNs() : 0;
                const bool exactCallbackAdmitted =
                    traceActive && traceIdentityValid && comm_trace::ExactCallbackBegin();
#endif
                try {
#ifdef IBMW_ENABLE_COMM_TRACE
                    if (comm_trace::ExactActive() && traceIdentityValid) {
                        const size_t handlerCount = message_handler_tool_->MessageHandlerCount();
                        message_handler_tool_->DoMessageCallbackWithInvoker(
                            ctxPtr, message_handler_, msgSharedPtr,
                            [traceDeliveryKey, handlerCount, exactCallbackAdmitted, multiReported = false](
                                const auto& handler, auto&& invoke) mutable {
                                if (handlerCount != 1) {
                                    if (!multiReported) {
                                        comm_trace::ExactUnsupportedMultiHandler();
                                        multiReported = true;
                                    }
                                    invoke(handler, nullptr);
                                    return;
                                }
                                if (handler.callback_registration_id == 0) {
                                    comm_trace::ExactMissingRegistration();
                                    invoke(handler, nullptr);
                                    return;
                                }
                                if (!exactCallbackAdmitted) {
                                    invoke(handler, nullptr);
                                    return;
                                }
                                ExactCallbackInvocationContext context{
                                    .delivery_key = traceDeliveryKey,
                                    .expected_registration_id = handler.callback_registration_id,
                                    .admitted = true};
                                const runtime::core::transport::internal::CallbackInvocationEnvelopeV1 envelope{
                                    .abi_version = runtime::core::transport::internal::kCallbackInvocationEnvelopeAbiV1,
                                    .struct_size = sizeof(envelope),
                                    .flags = runtime::core::transport::internal::kCallbackInvocationEnvelopeValid,
                                    .reserved = 0,
                                    .context = &context,
                                    .enter = &ExactCallbackEnter,
                                    .exit = &ExactCallbackExit};
                                invoke(handler, &envelope);
                            });
                    } else {
                        message_handler_tool_->DoMessageCallback(ctxPtr, message_handler_, msgSharedPtr);
                    }
#else
                    message_handler_tool_->DoMessageCallback(ctxPtr, message_handler_, msgSharedPtr);
#endif
                } catch (...) {
#ifdef IBMW_ENABLE_COMM_TRACE
                    if (exactCallbackAdmitted) {
                        comm_trace::ExactCallbackEnd();
                    }
#endif
#ifdef IBMW_ENABLE_COMM_TRACE
                    if (traceActive && traceIdentityValid) {
                        comm_trace::Submit(
                            comm_trace::MakeEvent(traceDispatchStartNs, comm_trace::NowNs(), traceDeliveryKey,
                                                  comm_trace::TopicHash(dds_topic_name_.data(), dds_topic_name_.size()),
                                                  comm_trace::EventKind::dispatch, 1));
                    }
#endif
                    throw;
                }
#ifdef IBMW_ENABLE_COMM_TRACE
                if (exactCallbackAdmitted) {
                    comm_trace::ExactCallbackEnd();
                }
#endif
#ifdef IBMW_ENABLE_COMM_TRACE
                if (traceActive && traceIdentityValid) {
                    comm_trace::Submit(
                        comm_trace::MakeEvent(traceDispatchStartNs, comm_trace::NowNs(), traceDeliveryKey,
                                              comm_trace::TopicHash(dds_topic_name_.data(), dds_topic_name_.size()),
                                              comm_trace::EventKind::dispatch));
                }
#endif
            }
        } else {
            nativeTs.delete_data(ddsMsg);
        }
    }
}

// ---------------------------------------------------------------------------
// Zero-copy API helpers
// ---------------------------------------------------------------------------

bool DdsTransportDriver::IsPlainType(const std::string& ddsTopicName) const
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it != publisher_map_.end()) {
        return it->second.is_plain;
    }
    return false;
}

bool DdsTransportDriver::CanLoanMessages(const std::string& ddsTopicName) const
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it == publisher_map_.end()) {
        return false;
    }
    return it->second.is_plain; // Only plain types support zero-copy loan
}

eprosima::fastdds::dds::DataWriter* DdsTransportDriver::GetDataWriter(const std::string& ddsTopicName)
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it != publisher_map_.end()) {
        return it->second.writer;
    }
    return nullptr;
}

int DdsTransportDriver::GetPublicationMatchedCount(const std::string& ddsTopicName) const
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it == publisher_map_.end() || it->second.writer == nullptr) {
        return -1;
    }

    eprosima::fastdds::dds::PublicationMatchedStatus status;
    const auto ret = it->second.writer->get_publication_matched_status(status);
    if (ret != compat_dds::RETCODE_OK) {
        return -1;
    }
    return status.current_count;
}

int DdsTransportDriver::GetSubscriptionMatchedCount(const std::string& ddsTopicName) const
{
    std::lock_guard lock(serialized_subscriber_mutex_);
    const auto it = subscriber_map_.find(ddsTopicName);
    if (it == subscriber_map_.end() || it->second.reader == nullptr) {
        return -1;
    }

    eprosima::fastdds::dds::SubscriptionMatchedStatus status;
    const auto ret = it->second.reader->get_subscription_matched_status(status);
    if (ret != compat_dds::RETCODE_OK) {
        return -1;
    }
    return status.current_count;
}

const ZeroCopyStats* DdsTransportDriver::GetZeroCopyStats(const std::string& ddsTopicName) const
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it != publisher_map_.end()) {
        return &it->second.stats;
    }
    return nullptr;
}

void DdsTransportDriver::UpdateStats(const std::string& ddsTopicName, bool isZeroCopy)
{
    auto it = publisher_map_.find(ddsTopicName);
    if (it == publisher_map_.end()) {
        return;
    }
    if (isZeroCopy) {
        it->second.stats.zero_copy_publish++;
    } else {
        it->second.stats.fallback_publish++;
    }
}

const ZeroCopyConfig& DdsTransportDriver::GetZeroCopyConfig(const std::string& ddsTopicName) const
{
    // Reverse-map to ibmw topic name
    auto revIt = dds_topic_to_ibmw_topic_.find(ddsTopicName);
    if (revIt != dds_topic_to_ibmw_topic_.end()) {
        return zero_copy_config_mgr_.GetConfig(revIt->second);
    }
    return zero_copy_config_mgr_.GetGlobalConfig();
}

// ---------------------------------------------------------------------------
// Phase 7 §7.3 §K-3.6: user-level zero-copy loan fast lane (POD only)
//
// Routes core dispatcher's Loan/PublishLoaned/ReleaseLoaned to FastDDS'
// native loan_sample / write / discard_loan. Restricted to plain (PlainCdr)
// types: CDR encapsulation differs from native struct layout, so non-plain
// types cannot be loaned in place — we'd need a serialize step that defeats
// the purpose. Returning false on non-plain lets the dispatcher try the
// next driver (typically iceoryx for the bench types).
//
// Layout note: FastDDS 2.6 / 3.x loan_sample returns a region of size
// (m_typeSize), where PlainDdsPubSubType<T> sets m_typeSize = sizeof(T) + 4
// (4-byte CDR encapsulation header). The user-visible payload begins at
// offset 0 within the loaned chunk and is sizeof(T) bytes — FastDDS
// internally manages the encapsulation prefix. This matches what
// SendPlainType() does today (memcpy data_size = type_size - 4 to offset 0).
// ---------------------------------------------------------------------------

namespace {
constexpr size_t kPlainCdrEncapHeaderBytes = 4;
} // namespace

bool DdsTransportDriver::LoanSample(const runtime::core::transport::TransportInfo& info, size_t requestedSize,
                                    runtime::core::transport::LoanMode mode, const ibmw::transport::Context* /*ctx*/,
                                    runtime::core::transport::LoanedSampleHandle& outHandle) noexcept
{
    if (mode != runtime::core::transport::LoanMode::kPodOnly) {
        MW_TRACE(
            "DdsTransportDriver::LoanSample: only kPodOnly supported "
            "(ctx-meta would require re-serialize); returning false.");
        return false;
    }
    try {
        if (state_ != State::kStart) {
            return false;
        }

        std::string ddsTopicName = GetDdsTopicName(info.topic_name, info.msg_type);
        auto it = publisher_map_.find(ddsTopicName);
        if (it == publisher_map_.end()) {
            MW_TRACE(
                "DdsTransportDriver::LoanSample: publisher not found for "
                "topic={} msg_type={} (dds_topic={})",
                info.topic_name, info.msg_type, ddsTopicName);
            return false;
        }
        auto& pubInfo = it->second;

        if (!pubInfo.is_plain || pubInfo.writer == nullptr) {
            MW_TRACE(
                "DdsTransportDriver::LoanSample: topic={} not plain or writer "
                "null; cannot loan.",
                ddsTopicName);
            return false;
        }

        // FastDDS loan_sample chunk size is fixed at type_size - encap header
        // bytes (the user-visible payload region). Reject oversized requests
        // up front so the user sees a clean failure instead of buffer overrun.
        size_t usableSize =
            (pubInfo.type_size > kPlainCdrEncapHeaderBytes) ? (pubInfo.type_size - kPlainCdrEncapHeaderBytes) : 0;
        if (requestedSize > usableSize) {
            MW_WARN(
                "DdsTransportDriver::LoanSample: requested_size={} exceeds "
                "PlainCdr usable size={} (type_size={}) for topic={}",
                requestedSize, usableSize, pubInfo.type_size, ddsTopicName);
            return false;
        }

        void* loaned = nullptr;
        auto ret = pubInfo.writer->loan_sample(loaned);
        if (ret != compat_dds::RETCODE_OK || loaned == nullptr) {
            pubInfo.stats.loan_failure++;
            return false;
        }
        pubInfo.stats.loan_success++;

        outHandle.user_payload_ptr = loaned;
        outHandle.user_payload_size = usableSize;
        outHandle.mode = runtime::core::transport::LoanMode::kPodOnly;
        // driver_token holds the writer pointer so PublishLoaned/ReleaseLoaned
        // can route back without re-doing the publisher_map_ lookup.
        outHandle.driver_token = static_cast<void*>(pubInfo.writer);
        outHandle.source_driver = this; // §K-3.3: dispatcher routing key
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("DdsTransportDriver::LoanSample exception: {}", e.what());
        return false;
    }
}

void DdsTransportDriver::PublishLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr) {
        return;
    }
    auto* writer = static_cast<eprosima::fastdds::dds::DataWriter*>(handle.driver_token);
    try {
        auto ret = writer->write(handle.user_payload_ptr);
        if (!COMPAT_WRITE_SUCCESS(ret)) {
            MW_WARN("DdsTransportDriver::PublishLoaned: write failed; discarding loan.");
            writer->discard_loan(handle.user_payload_ptr);
        }
    } catch (const std::exception& e) {
        MW_ERROR("DdsTransportDriver::PublishLoaned exception: {}", e.what());
        // Best-effort recovery: try to release the loan so the chunk doesn't leak.
        try {
            writer->discard_loan(handle.user_payload_ptr);
        } catch (...) {
        }
    }
    handle.user_payload_ptr = nullptr;
    handle.user_payload_size = 0;
    handle.driver_token = nullptr;
    handle.source_driver = nullptr;
}

void DdsTransportDriver::ReleaseLoaned(runtime::core::transport::LoanedSampleHandle& handle) noexcept
{
    if (handle.driver_token == nullptr || handle.user_payload_ptr == nullptr) {
        return;
    }
    auto* writer = static_cast<eprosima::fastdds::dds::DataWriter*>(handle.driver_token);
    try {
        writer->discard_loan(handle.user_payload_ptr);
    } catch (const std::exception& e) {
        MW_ERROR("DdsTransportDriver::ReleaseLoaned exception: {}", e.what());
    }
    handle.user_payload_ptr = nullptr;
    handle.user_payload_size = 0;
    handle.driver_token = nullptr;
    handle.source_driver = nullptr;
}

} // namespace ibmw::extensions::dds_extension
