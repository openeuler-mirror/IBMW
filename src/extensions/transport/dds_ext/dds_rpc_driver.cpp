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

#include "dds_ext/dds_rpc_driver.h"

#include <fastdds/dds/subscriber/SampleInfo.hpp>
#if __has_include(<fastdds/dds/core/Time_t.hpp>)
#include <fastdds/dds/core/Time_t.hpp>
#else
#include <fastdds/rtps/common/Time_t.h>
#endif
#if __has_include(<fastdds/rtps/common/InstanceHandle.hpp>)
#include <fastdds/rtps/common/InstanceHandle.hpp>
#else
#include <fastdds/rtps/common/InstanceHandle.h>
#endif
#if __has_include(<fastdds/rtps/common/SampleIdentity.hpp>)
#include <fastdds/rtps/common/SampleIdentity.hpp>
#else
#include <fastdds/rtps/common/SampleIdentity.h>
#endif

#include "cpp/service/rpc_handle.h"
#include "cpp/service/rpc_status.h"
#include "base/url_parser.h"
#include "yaml-cpp/yaml.h"

namespace YAML {
template <>
struct convert<ibmw::extensions::dds_extension::DdsRpcDriver::Options> {
    using Options = ibmw::extensions::dds_extension::DdsRpcDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;
        node["ros2_compatible"] = rhs.ros2_compatible;
        node["timeout_executor"] = rhs.timeout_executor;
        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["ros2_compatible"]) {
            rhs.ros2_compatible = node["ros2_compatible"].as<bool>();
        }
        if (node["timeout_executor"]) {
            rhs.timeout_executor = node["timeout_executor"].as<std::string>();
        }
        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::dds_extension {

namespace {

// KEEP_LAST depth of the RPC request and reply endpoints.
constexpr int32_t RPC_HISTORY_DEPTH = 10;
constexpr int NIBBLE_BITS = 4;
constexpr int LOW_NIBBLE_MASK = 0xF;

#if __has_include(<fastdds/dds/core/Time_t.hpp>)
using DdsRpcAckDuration = eprosima::fastdds::dds::Duration_t;
#else
using DdsRpcAckDuration = eprosima::fastrtps::Duration_t;
#endif

/// Encode a service name for ROS2 compatibility.
/// Non-alphanumeric chars (except '/') are replaced with _XX hex encoding.
/// This matches the Ros2NameEncode logic in ros2_extension.
std::string Ros2NameEncode(std::string_view str)
{
    static constexpr char kHexUpper[] = "0123456789ABCDEF";
    std::string ret;
    ret.reserve(str.size());
    for (unsigned char c : str) {
        if (std::isalnum(c) || c == '/') {
            ret += static_cast<char>(c);
        } else {
            ret += '_';
            ret += kHexUpper[c >> NIBBLE_BITS];
            ret += kHexUpper[c & LOW_NIBBLE_MASK];
        }
    }
    return ret;
}

} // namespace

// ============================================================================
// Construction
// ============================================================================

DdsRpcDriver::DdsRpcDriver(DdsBus& ddsBus) : dds_bus_(ddsBus) {}

// ============================================================================
// Lifecycle
// ============================================================================

void DdsRpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "DDS RPC driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // Create publisher and subscriber
    auto* participant = dds_bus_.GetParticipant();
    MW_REQUIRE(participant, "DDS participant is null.");

    publisher_ = participant->create_publisher(eprosima::fastdds::dds::PUBLISHER_QOS_DEFAULT);
    MW_REQUIRE(publisher_, "Failed to create DDS publisher for RPC.");

    subscriber_ = participant->create_subscriber(eprosima::fastdds::dds::SUBSCRIBER_QOS_DEFAULT);
    MW_REQUIRE(subscriber_, "Failed to create DDS subscriber for RPC.");

    // Setup timeout executor
    if (!options_.timeout_executor.empty()) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");
        timeout_executor_ = get_executor_func_(options_.timeout_executor);
        MW_REQUIRE(timeout_executor_, "Get timeout executor '{}' failed.", options_.timeout_executor);
        MW_TRACE("DDS RPC driver: timeout executor '{}'.", options_.timeout_executor);
    }

    optionsNode = options_;

    MW_INFO("DDS RPC driver initialized, ros2_compatible={}.", options_.ros2_compatible);
}

void DdsRpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    MW_INFO("DDS RPC driver started ({} servers, {} clients).", server_endpoints_.size(), client_endpoints_.size());
}

DdsRpcDriver::~DdsRpcDriver()
{
    // A timeout callback may still be in Shutdown, or after it on the timer thread.
    if (state_.load() == State::kShutdown) {
        WaitForShutdown();
    }
    if (builtin_timeout_timer_) {
        builtin_timeout_timer_->Stop();
    }
}

// Not in a timeout task: the first Shutdown may be waiting for that task.
// Not on the thread of the first Shutdown either (re-entered from a callback).
void DdsRpcDriver::WaitForShutdown() const
{
    if (shutdown_thread_.load() == std::this_thread::get_id()) {
        return;
    }
    if (timeout_executor_ && timeout_executor_.IsInCurrentExecutor()) {
        return;
    }
    shutdown_done_.wait(false);
}

void DdsRpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        // The first Shutdown may run in a timeout callback: wait for it.
        WaitForShutdown();
        return;
    }
    shutdown_thread_.store(std::this_thread::get_id());
    struct Done {
        std::atomic<bool>& flag;
        ~Done()
        {
            flag.store(true);
            flag.notify_all();
        }
    } done{shutdown_done_};

    auto* participant = dds_bus_.GetParticipant();

    // First the built-in timer: a running timeout ends before the endpoints go.
    if (builtin_timeout_timer_) {
        builtin_timeout_timer_->Stop();
    }

    // Clean up client endpoints. Without readers no answer arrives any more;
    // the calls still waiting get a result (also from a timeout callback).
    for (auto& [key, ep] : client_endpoints_) {
        if (ep->reader) {
            subscriber_->delete_datareader(ep->reader);
        }
        if (ep->writer) {
            publisher_->delete_datawriter(ep->writer);
        }
        ep->client_tool.AbandonAll([](std::shared_ptr<runtime::core::service::ServiceMessageFrame>&& frame) {
            runtime::core::service::CallResultCallback(*frame,
                                                       ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
        });
    }
    client_listeners_.clear();
    client_endpoints_.clear();

    // Clean up server endpoints
    for (auto& [key, ep] : server_endpoints_) {
        if (ep->reader) {
            subscriber_->delete_datareader(ep->reader);
        }
        if (ep->writer) {
            const auto ret = ep->writer->wait_for_acknowledgments(DdsRpcAckDuration{2, 0u});
            if (!DdsRpcWriteSucceeded(ret)) {
                MW_WARN("DDS RPC server '{}' response acknowledgment timed out during shutdown.", key);
            }
            publisher_->delete_datawriter(ep->writer);
        }
    }
    server_listeners_.clear();
    server_endpoints_.clear();

    // Clean up topics
    for (auto& [name, topic] : topic_map_) {
        participant->delete_topic(topic);
    }
    topic_map_.clear();

    if (publisher_) {
        participant->delete_publisher(publisher_);
        publisher_ = nullptr;
    }
    if (subscriber_) {
        participant->delete_subscriber(subscriber_);
        subscriber_ = nullptr;
    }

    MW_INFO("DDS RPC driver shutdown.");
}

// ============================================================================
// Topic naming helpers
// ============================================================================

std::string DdsRpcDriver::ExtractServiceName(const std::string& funcName)
{
    // func_name may be "ros2:/add_two_ints" or just "/add_two_ints"
    auto pos = funcName.find(':');
    if (pos != std::string::npos) {
        return funcName.substr(pos + 1);
    }
    return funcName;
}

std::string DdsRpcDriver::GetRequestTopicName(const std::string& funcName) const
{
    std::string svc = ExtractServiceName(funcName);
    if (options_.ros2_compatible) {
        // ROS2 convention: rq/<service_name>Request
        // Encode non-alphanumeric chars (except '/') for ROS2 compatibility
        svc = Ros2NameEncode(svc);
        if (!svc.empty() && svc[0] == '/') {
            svc = svc.substr(1);
        }
        return "rq/" + svc + "Request";
    }
    // Non-ROS2 mode
    if (!svc.empty() && svc[0] == '/') {
        svc = svc.substr(1);
    }
    return "ibmw_rpc/rq/" + svc;
}

std::string DdsRpcDriver::GetReplyTopicName(const std::string& funcName) const
{
    std::string svc = ExtractServiceName(funcName);
    if (options_.ros2_compatible) {
        svc = Ros2NameEncode(svc);
        if (!svc.empty() && svc[0] == '/') {
            svc = svc.substr(1);
        }
        return "rr/" + svc + "Reply";
    }
    if (!svc.empty() && svc[0] == '/') {
        svc = svc.substr(1);
    }
    return "ibmw_rpc/rr/" + svc;
}

eprosima::fastdds::dds::Topic* DdsRpcDriver::GetOrCreateTopic(const std::string& topicName,
                                                              eprosima::fastdds::dds::TypeSupport typeSupport)
{
    auto it = topic_map_.find(topicName);
    if (it != topic_map_.end()) {
        return it->second;
    }

    auto* participant = dds_bus_.GetParticipant();

    // Register type if needed
    typeSupport.register_type(participant);

    auto* topic =
        participant->create_topic(topicName, typeSupport.get_type_name(), eprosima::fastdds::dds::TOPIC_QOS_DEFAULT);
    MW_REQUIRE(topic, "Failed to create DDS topic '{}'.", topicName);

    topic_map_[topicName] = topic;
    return topic;
}

// ============================================================================
// RegisterServiceFunc
// ============================================================================

bool DdsRpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = serviceFuncWrapper.info;
        auto serverKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        if (server_endpoints_.count(serverKey)) {
            MW_WARN("Service '{}' already registered in DDS RPC driver.", serverKey);
            return false;
        }

        auto ep = std::make_unique<ServerEndpoint>();
        ep->func_name = info.func_name;
        ep->service_func_wrapper = &serviceFuncWrapper;

        // Create topics using native DDS TypeSupport from the service's type supports.
        // This enables wire-compatible interop with ROS2 standard services.
        // If custom_type_support_ptr is set, it points to a C string containing the
        // ROS2 service name (e.g. "/add_two_ints") to use for topic naming instead
        // of the func_name. The name is already in ROS2-ready format, so we
        // construct topics directly (no Ros2NameEncode needed).
        if (info.custom_type_support_ptr) {
            std::string svc(static_cast<const char*>(info.custom_type_support_ptr));
            if (!svc.empty() && svc[0] == '/') {
                svc = svc.substr(1);
            }
            ep->dds_topic_rq = "rq/" + svc + "Request";
            ep->dds_topic_rr = "rr/" + svc + "Reply";
        } else {
            ep->dds_topic_rq = GetRequestTopicName(info.func_name);
            ep->dds_topic_rr = GetReplyTopicName(info.func_name);
        }

        auto* reqDdsTsPtr =
            static_cast<const eprosima::fastdds::dds::TypeSupport*>(info.req_type_support_ref.CustomTypeSupportPtr());
        auto* rspDdsTsPtr =
            static_cast<const eprosima::fastdds::dds::TypeSupport*>(info.rsp_type_support_ref.CustomTypeSupportPtr());
        MW_REQUIRE(reqDdsTsPtr && *reqDdsTsPtr, "Request DDS TypeSupport is null for service '{}'.", info.func_name);
        MW_REQUIRE(rspDdsTsPtr && *rspDdsTsPtr, "Response DDS TypeSupport is null for service '{}'.", info.func_name);

        ep->topic_rq = GetOrCreateTopic(ep->dds_topic_rq, *reqDdsTsPtr);
        ep->topic_rr = GetOrCreateTopic(ep->dds_topic_rr, *rspDdsTsPtr);

        // QoS: RELIABLE + VOLATILE + KEEP_LAST(10) + data_sharing OFF
        eprosima::fastdds::dds::DataReaderQos rdrQos;
        rdrQos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
        rdrQos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
        rdrQos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        rdrQos.history().depth = RPC_HISTORY_DEPTH;
        rdrQos.data_sharing().off();
        // RPC strings/sequences can exceed the default-constructed type size.
        // Let the DDS history pool grow its own buffers before codec serialization.
        rdrQos.endpoint().history_memory_policy = dds_rpc_rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;

        eprosima::fastdds::dds::DataWriterQos wrtQos;
        wrtQos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
        wrtQos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
        wrtQos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        wrtQos.history().depth = RPC_HISTORY_DEPTH;
        wrtQos.data_sharing().off();
        wrtQos.endpoint().history_memory_policy = dds_rpc_rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;

        // Create listener
        auto listener = std::make_unique<ServerListener>(*this, *ep);

        // Create DataReader for requests (with listener)
        ep->reader = subscriber_->create_datareader(ep->topic_rq, rdrQos, listener.get());
        MW_REQUIRE(ep->reader, "Failed to create DataReader for '{}'.", ep->dds_topic_rq);

        // Create DataWriter for responses
        ep->writer = publisher_->create_datawriter(ep->topic_rr, wrtQos);
        MW_REQUIRE(ep->writer, "Failed to create DataWriter for '{}'.", ep->dds_topic_rr);

        MW_INFO("DDS RPC server registered: func='{}', rq='{}', rr='{}'", info.func_name, ep->dds_topic_rq,
                ep->dds_topic_rr);

        server_listeners_[serverKey] = std::move(listener);
        server_endpoints_[serverKey] = std::move(ep);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("RegisterServiceFunc failed: {}", e.what());
        return false;
    }
}

// ============================================================================
// RegisterClientFunc
// ============================================================================

bool DdsRpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::kInit) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        const auto& info = clientFuncWrapper.info;
        auto clientKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        if (client_endpoints_.count(clientKey)) {
            MW_WARN("Client '{}' already registered in DDS RPC driver.", clientKey);
            return false;
        }

        auto ep = std::make_unique<ClientEndpoint>();
        ep->func_name = info.func_name;
        ep->client_func_wrapper = &clientFuncWrapper;

        // Create topics using native DDS TypeSupport
        // If custom_type_support_ptr is set, use it as ROS2 service name for topics.
        if (info.custom_type_support_ptr) {
            std::string svc(static_cast<const char*>(info.custom_type_support_ptr));
            if (!svc.empty() && svc[0] == '/') {
                svc = svc.substr(1);
            }
            ep->dds_topic_rq = "rq/" + svc + "Request";
            ep->dds_topic_rr = "rr/" + svc + "Reply";
        } else {
            ep->dds_topic_rq = GetRequestTopicName(info.func_name);
            ep->dds_topic_rr = GetReplyTopicName(info.func_name);
        }

        auto* reqDdsTsPtr =
            static_cast<const eprosima::fastdds::dds::TypeSupport*>(info.req_type_support_ref.CustomTypeSupportPtr());
        auto* rspDdsTsPtr =
            static_cast<const eprosima::fastdds::dds::TypeSupport*>(info.rsp_type_support_ref.CustomTypeSupportPtr());
        MW_REQUIRE(reqDdsTsPtr && *reqDdsTsPtr, "Request DDS TypeSupport is null for client '{}'.", info.func_name);
        MW_REQUIRE(rspDdsTsPtr && *rspDdsTsPtr, "Response DDS TypeSupport is null for client '{}'.", info.func_name);

        ep->topic_rq = GetOrCreateTopic(ep->dds_topic_rq, *reqDdsTsPtr);
        ep->topic_rr = GetOrCreateTopic(ep->dds_topic_rr, *rspDdsTsPtr);

        // QoS
        eprosima::fastdds::dds::DataWriterQos wrtQos;
        wrtQos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
        wrtQos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
        wrtQos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        wrtQos.history().depth = RPC_HISTORY_DEPTH;
        wrtQos.data_sharing().off();
        wrtQos.endpoint().history_memory_policy = dds_rpc_rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;

        eprosima::fastdds::dds::DataReaderQos rdrQos;
        rdrQos.reliability().kind = eprosima::fastdds::dds::RELIABLE_RELIABILITY_QOS;
        rdrQos.durability().kind = eprosima::fastdds::dds::VOLATILE_DURABILITY_QOS;
        rdrQos.history().kind = eprosima::fastdds::dds::KEEP_LAST_HISTORY_QOS;
        rdrQos.history().depth = RPC_HISTORY_DEPTH;
        rdrQos.data_sharing().off();
        rdrQos.endpoint().history_memory_policy = dds_rpc_rtps::PREALLOCATED_WITH_REALLOC_MEMORY_MODE;

        // Create listener
        auto listener = std::make_unique<ClientListener>(*this, *ep);

        // Create DataWriter for requests
        ep->writer = publisher_->create_datawriter(ep->topic_rq, wrtQos);
        MW_REQUIRE(ep->writer, "Failed to create DataWriter for '{}'.", ep->dds_topic_rq);

        // Create DataReader for replies (with listener)
        ep->reader = subscriber_->create_datareader(ep->topic_rr, rdrQos, listener.get());
        MW_REQUIRE(ep->reader, "Failed to create DataReader for '{}'.", ep->dds_topic_rr);

        // Get reply DataReader GUID for SampleIdentity
        auto instanceHandle = ep->reader->get_instance_handle();
        dds_rpc_rtps::iHandle2GUID(ep->reply_reader_guid, instanceHandle);

        // Setup timeout. Always on: a native .srv server cannot answer a failure,
        // so without a configured timeout_executor a built-in timer is started
        // with the first client (TRANS-049).
        if (!timeout_executor_) {
            builtin_timeout_timer_ = std::make_unique<RpcTimeoutTimer>();
            timeout_executor_ = builtin_timeout_timer_->Handle();
            MW_TRACE("DDS RPC driver: no timeout executor configured, using the built-in timer.");
        }
        ep->client_tool.RegisterTimeoutExecutor(timeout_executor_);
        ep->client_tool.RegisterTimeoutHandle([](std::shared_ptr<runtime::core::service::ServiceMessageFrame>&& frame) {
            runtime::core::service::CallResultCallback(*frame, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });

        MW_INFO("DDS RPC client registered: func='{}', rq='{}', rr='{}'", info.func_name, ep->dds_topic_rq,
                ep->dds_topic_rr);

        client_listeners_[clientKey] = std::move(listener);
        client_endpoints_[clientKey] = std::move(ep);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("RegisterClientFunc failed: {}", e.what());
        return false;
    }
}

// ============================================================================
// Call (client side)
// ============================================================================

bool DdsRpcDriver::IsClientReady(std::string_view module, std::string_view function) const noexcept
{
    try {
        // Like Call(): refuse outside Start. Callers must not overlap Shutdown(),
        // which clears client_endpoints_.
        if (state_.load() != State::kStart) {
            return false;
        }
        const auto it = client_endpoints_.find(std::string(module) + ":" + std::string(function));
        if (it == client_endpoints_.end()) {
            return false;
        }
        eprosima::fastdds::dds::PublicationMatchedStatus requests;
        eprosima::fastdds::dds::SubscriptionMatchedStatus responses;
        return it->second->writer->get_publication_matched_status(requests) == kDdsRpcReturnOk &&
               it->second->reader->get_subscription_matched_status(responses) == kDdsRpcReturnOk &&
               requests.current_count > 0 && responses.current_count > 0;
    } catch (...) {
        return false;
    }
}

void DdsRpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    try {
        if (state_.load() != State::kStart) [[unlikely]] {
            MW_WARN("DDS RPC driver: Call when not in Start state.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        const auto& info = clientCallWrapperPtr->info;
        auto clientKey = std::string(info.module_name) + ":" + std::string(info.func_name);

        auto it = client_endpoints_.find(clientKey);
        if (it == client_endpoints_.end()) {
            MW_WARN("Client '{}' not registered in DDS RPC driver.", clientKey);
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_FUNC_NOT_REGISTERED));
            return;
        }

        auto& ep = *it->second;

        // Generate sequence number
        uint32_t seq = ep.seq_counter.fetch_add(1) + 1;

        // Record for response matching
        auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
        auto recordCopy = clientCallWrapperPtr;
        bool recordRet = ep.client_tool.Record(seq, timeout, std::move(recordCopy));
        if (!recordRet) [[unlikely]] {
            recordRet = ep.client_tool.RetryRecord(seq, timeout, clientCallWrapperPtr,
                                                   [&ep] { return ep.seq_counter.fetch_add(1) + 1; });
        }
        if (!recordRet) [[unlikely]] {
            MW_ERROR("Failed to record DDS RPC request seq={}.", seq);
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        // Send request directly — the native DDS TypeSupport (GenericDdsPubSubType<T>)
        // handles CDR serialization, producing wire-compatible .srv Request payloads.
        dds_rpc_rtps::WriteParams wparams;
        wparams.related_sample_identity().writer_guid() = ep.reply_reader_guid;
        wparams.related_sample_identity().sequence_number(dds_rpc_rtps::SequenceNumber_t(0, seq));
        auto writeRet = ep.writer->write(const_cast<void*>(clientCallWrapperPtr->req_ptr), wparams);
        if (!DdsRpcWriteSucceeded(writeRet)) [[unlikely]] {
            MW_WARN("DDS RPC client write failed, func='{}'.", info.func_name);
            // Only if still recorded: a timeout or Shutdown may have completed it.
            if (ep.client_tool.GetRecord(seq)) {
                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SEND_REQ_FAILED));
            }
            return;
        }

        MW_TRACE("DDS RPC client sent request: func='{}', seq={}.", info.func_name, seq);
    } catch (const std::exception& e) {
        MW_ERROR("DDS RPC Call exception: {}", e.what());
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
    }
}

// ============================================================================
// ServerListener::on_data_available
// ============================================================================

void DdsRpcDriver::ServerListener::on_data_available(eprosima::fastdds::dds::DataReader* reader)
{
    const auto* sfw = ep_.service_func_wrapper;
    if (!sfw) {
        MW_ERROR("DDS RPC server: no service func wrapper.");
        return;
    }

    const auto& info = sfw->info;
    eprosima::fastdds::dds::SampleInfo sampleInfo;

    // Create request object for DDS deserialization
    auto serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();

    while (reader->take_next_sample(serviceReqPtr.get(), &sampleInfo) == kDdsRpcReturnOk) {
        if (!sampleInfo.valid_data) {
            continue;
        }

        // Capture the request identity for response correlation.
        // Identity is transported via RTPS inline QoS (WriteParams/SampleInfo),
        // matching rmw_fastrtps behavior:
        //   - sample_identity = request writer identity (GUID + seq)
        //   - related_sample_identity.writer_guid = client's reply reader GUID
        dds_rpc_rtps::SampleIdentity reqIdentity = sampleInfo.sample_identity;
        const auto& relatedGuid = sampleInfo.related_sample_identity.writer_guid();
        if (relatedGuid != dds_rpc_rtps::GUID_t::unknown()) {
            reqIdentity.writer_guid() = relatedGuid;
        }

        MW_TRACE("DDS RPC server received request: func='{}', identity seq=({},{})", info.func_name,
                 reqIdentity.sequence_number().high, reqIdentity.sequence_number().low);

        // Create service invoke wrapper
        auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
            runtime::core::service::ServiceMessageFrame{.info = info});

        // Create context
        auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
        serviceInvokeWrapperPtr->ctx_ref = ctxPtr;
        ctxPtr->SetFunctionName(info.func_name);
        ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, "dds");

        // Request is already deserialized by DDS GenericDdsPubSubType — no framework deserialization needed
        serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

        // Create response object
        auto serviceRspPtr = info.rsp_type_support_ref.CreateSharedPtr();
        serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

        // Set callback — will be called when service func completes
        auto rid = std::make_shared<dds_rpc_rtps::SampleIdentity>(reqIdentity);

        serviceInvokeWrapperPtr->callback = [this, serviceInvokeWrapperPtr, ctxPtr,
                                             serviceReqPtrCaptured = serviceReqPtr, serviceRspPtr,
                                             rid](ibmw::rpc::Status status) {
            MW_TRACE("DDS RPC server: service completed, func='{}', status={}.", ep_.func_name, status.Code());

            if (!status.OK()) [[unlikely]] {
                MW_WARN(
                    "DDS RPC server: service failed for '{}', status={}. "
                    "Cannot communicate error in native .srv mode.",
                    ep_.func_name, status.Code());
                // In native .srv mode we cannot send error codes — just don't respond.
                // The client will timeout.
                return;
            }

            // Write response directly — GenericDdsPubSubType handles CDR serialization
            dds_rpc_rtps::WriteParams wparams;
            wparams.related_sample_identity(*rid);
            auto writeOk = ep_.writer->write(serviceRspPtr.get(), wparams);
            if (!DdsRpcWriteSucceeded(writeOk)) [[unlikely]] {
                MW_ERROR("DDS RPC server: failed to write response for '{}'.", ep_.func_name);
            } else {
                MW_TRACE("DDS RPC server sent response: func='{}', identity seq=({},{})", ep_.func_name,
                         rid->sequence_number().high, rid->sequence_number().low);
            }
        };

        // Invoke service
        sfw->service_func(serviceInvokeWrapperPtr);

        // Allocate a fresh request object for the next iteration
        serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();
    }
}

// ============================================================================
// ClientListener::on_data_available
// ============================================================================

void DdsRpcDriver::ClientListener::on_data_available(eprosima::fastdds::dds::DataReader* reader)
{
    const auto& info = ep_.client_func_wrapper->info;
    eprosima::fastdds::dds::SampleInfo sampleInfo;

    // Create temp response object for DDS deserialization
    auto tempRsp = info.rsp_type_support_ref.CreateSharedPtr();

    while (reader->take_next_sample(tempRsp.get(), &sampleInfo) == kDdsRpcReturnOk) {
        if (!sampleInfo.valid_data) {
            continue;
        }

        // Extract identity for correlation from RTPS SampleInfo
        // (matches rmw_fastrtps __rmw_take_response: uses related_sample_identity)
        auto& relatedId = sampleInfo.related_sample_identity;

        // Check if this response is for us (match GUID and the full id)
        const auto replySeq = DdsRpcReplySeq(relatedId, ep_.reply_reader_guid);
        if (!replySeq) {
            continue;
        }
        uint32_t seq = *replySeq;

        MW_TRACE("DDS RPC client received response: func='{}', seq={}.", ep_.func_name, seq);

        auto msgRecorder = ep_.client_tool.GetRecord(seq);
        if (!msgRecorder) [[unlikely]] {
            MW_TRACE("DDS RPC client: no record for seq={} (timeout?).", seq);
            // Allocate fresh temp for next iteration
            tempRsp = info.rsp_type_support_ref.CreateSharedPtr();
            continue;
        }

        auto clientCallWrapperPtr = std::move(*msgRecorder);

        // Copy response data from temp into the client's pre-allocated rsp_ptr
        info.rsp_type_support_ref.Copy(tempRsp.get(), clientCallWrapperPtr->rsp_ptr);

        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));

        // Allocate fresh temp for next iteration
        tempRsp = info.rsp_type_support_ref.CreateSharedPtr();
    }
}

// ============================================================================
// GenInitializationReport
// ============================================================================

std::list<std::pair<std::string, std::string>> DdsRpcDriver::GenInitializationReport() const noexcept
{
    std::vector<std::vector<std::string>> srvTable = {{"func name", "rq topic", "rr topic"}};
    for (const auto& [key, ep] : server_endpoints_) {
        srvTable.push_back({key, ep->dds_topic_rq, ep->dds_topic_rr});
    }

    std::vector<std::vector<std::string>> cliTable = {{"func name", "rq topic", "rr topic"}};
    for (const auto& [key, ep] : client_endpoints_) {
        cliTable.push_back({key, ep->dds_topic_rq, ep->dds_topic_rr});
    }

    return {
        {"DDS RPC Servers", ibmw::common::util::FormatTree(srvTable)},
        {"DDS RPC Clients", ibmw::common::util::FormatTree(cliTable)},
    };
}

} // namespace ibmw::extensions::dds_extension
