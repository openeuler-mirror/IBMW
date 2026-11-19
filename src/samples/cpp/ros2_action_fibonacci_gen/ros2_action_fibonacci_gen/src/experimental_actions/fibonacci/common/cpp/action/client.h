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

// Public ROS 2 Action (DDS-only) client primitives.
//
// ibmw::action::client provides the generic FastDDS plumbing shared by every
// DDS-only action client: a typed service client endpoint (request writer +
// reply reader), a reply listener that filters replies by the canonical
// service identity, a synchronous CallService helper, and endpoint-match
// waiting. The reader GUID accessor reproduces the rmw_fastrtps reply-routing
// convention exactly.
//
// Per the thin-primitives design, this facade owns NO action orchestration:
// the send-goal / get-result / cancel sequencing and any result validation
// stay in user code. The wire-critical helpers (QoS profiles, WriteParams,
// reply matching) are NOT re-exported: every primitive calls the internal
// ros2_action_dds helpers under the hood so the byte-exact wire contract stays
// centralized and internal.

#ifndef IBMW_API_CPP_ACTION_CLIENT_H_
#define IBMW_API_CPP_ACTION_CLIENT_H_

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/DataReaderListener.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

#include "cpp/action/action_log.h"
#include "internal/ros2_action_dds/fastdds_typesupport.h"
#include "internal/ros2_action_dds/fastdds_wire_contract.h"

namespace ibmw::action::client {

namespace dds = eprosima::fastdds::dds;
namespace rtps = ibmw::internal::ros2_action_dds::rtps_compat;

#if IBMW_ACTION_HAS_MODERN_FASTDDS
inline constexpr auto kReturnOk = eprosima::fastdds::dds::RETCODE_OK;
#else
inline constexpr auto kReturnOk = eprosima::fastrtps::types::ReturnCode_t::RETCODE_OK;
#endif

template <typename RspT>
struct ReplySlot {
    std::mutex mutex;
    std::condition_variable cv;
    std::optional<RspT> response;
};

template <typename RspT>
struct ServiceCallResult {
    bool write_ok = false;
    std::optional<RspT> response;
};

class ScopeExit {
public:
    explicit ScopeExit(std::function<void()> onExit) : on_exit_(std::move(onExit)) {}
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ~ScopeExit()
    {
        if (on_exit_) {
            on_exit_();
        }
    }

private:
    std::function<void()> on_exit_;
};

// Reply listener: accepts only the reply whose related sample identity matches
// the originating request (reply_reader_guid + sequence), then publishes it to
// the slot. Non-matching replies are discarded so concurrent in-flight calls
// on shared endpoints never cross-deliver.
template <typename RspT>
class ReplyListener final : public dds::DataReaderListener {
public:
    ReplyListener(const rtps::GUID_t& replyReaderGuid, uint32_t sequence, ReplySlot<RspT>& slot)
        : reply_reader_guid_(replyReaderGuid), sequence_(sequence), slot_(slot)
    {}

    void on_data_available(dds::DataReader* reader) override
    {
        dds::SampleInfo sampleInfo;
        RspT response;
        while (reader->take_next_sample(&response, &sampleInfo) == kReturnOk) {
            if (!sampleInfo.valid_data) {
                continue;
            }
            const auto& relatedId = sampleInfo.related_sample_identity;
            if (!ibmw::internal::ros2_action_dds::ServiceReplyMatchesRequest(relatedId, reply_reader_guid_,
                                                                             sequence_)) {
                response = RspT();
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(slot_.mutex);
                slot_.response = response;
            }
            slot_.cv.notify_all();
            response = RspT();
        }
    }

private:
    rtps::GUID_t reply_reader_guid_;
    uint32_t sequence_;
    ReplySlot<RspT>& slot_;
};

// Reproduces the rmw_fastrtps reply-routing GUID convention: a service client
// stamps requests with its reply reader's GUID so the server echoes it back in
// the related sample identity.
inline rtps::GUID_t ReaderGuid(dds::DataReader* reader)
{
    rtps::GUID_t guid = rtps::GUID_t::unknown();
    rtps::iHandle2GUID(guid, reader->get_instance_handle());
    return guid;
}

template <typename ReqT, typename RspT>
class ServiceClientEndpoint {
public:
    bool Create(dds::DomainParticipant* participant, dds::Publisher* publisher, dds::Subscriber* subscriber,
                const std::string& requestTopicName, const std::string& replyTopicName)
    {
        req_ts_ = ibmw::internal::ros2_action_dds::MakeTypeSupport<ReqT>();
        rsp_ts_ = ibmw::internal::ros2_action_dds::MakeTypeSupport<RspT>();
        req_ts_.register_type(participant);
        rsp_ts_.register_type(participant);

        req_topic_ = participant->create_topic(requestTopicName, req_ts_.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        rsp_topic_ = participant->create_topic(replyTopicName, rsp_ts_.get_type_name(), dds::TOPIC_QOS_DEFAULT);
        if (req_topic_ == nullptr || rsp_topic_ == nullptr) {
            ActionLog(ActionLogLevel::kError, "create service topics failed: " + requestTopicName);
            return false;
        }

        dds::DataWriterQos writerQos;
        dds::DataReaderQos readerQos;
        ibmw::internal::ros2_action_dds::ApplyServiceEndpointQos(writerQos);
        ibmw::internal::ros2_action_dds::ApplyServiceEndpointQos(readerQos);

        writer_ = publisher->create_datawriter(req_topic_, writerQos);
        reader_ = subscriber->create_datareader(rsp_topic_, readerQos);
        if (writer_ == nullptr || reader_ == nullptr) {
            ActionLog(ActionLogLevel::kError, "create service client writer/reader failed: " + requestTopicName);
            return false;
        }
        reply_reader_guid_ = ReaderGuid(reader_);
        return true;
    }

    void AttachListener(std::unique_ptr<ReplyListener<RspT>> listener)
    {
        DetachListener();
        listener_ = std::move(listener);
        reader_->set_listener(listener_.get());
    }

    void DetachListener()
    {
        if (reader_ != nullptr) {
            reader_->set_listener(nullptr);
        }
        listener_.reset();
    }

    template <typename ClockT = std::chrono::steady_clock>
    bool WaitForServer(std::chrono::seconds timeout) const
    {
        const auto deadline = ClockT::now() + timeout;
        while (ClockT::now() <= deadline) {
            dds::PublicationMatchedStatus publicationStatus;
            dds::SubscriptionMatchedStatus subscriptionStatus;
            const bool publicationOk = writer_->get_publication_matched_status(publicationStatus) == kReturnOk;
            const bool subscriptionOk = reader_->get_subscription_matched_status(subscriptionStatus) == kReturnOk;
            if (publicationOk && subscriptionOk && publicationStatus.current_count > 0 &&
                subscriptionStatus.current_count > 0) {
                return true;
            }
            std::this_thread::sleep_for(MATCH_POLL_INTERVAL);
        }
        return false;
    }

    bool Send(ReqT& request, uint32_t sequence)
    {
        auto params = ibmw::internal::ros2_action_dds::MakeServiceRequestWriteParams(reply_reader_guid_, sequence);
        return writer_->write(&request, params);
    }

    const rtps::GUID_t& reply_reader_guid() const { return reply_reader_guid_; }
    dds::DataReader* reader() const { return reader_; }

private:
    static constexpr std::chrono::milliseconds MATCH_POLL_INTERVAL{50};

    dds::TypeSupport req_ts_;
    dds::TypeSupport rsp_ts_;
    dds::Topic* req_topic_ = nullptr;
    dds::Topic* rsp_topic_ = nullptr;
    dds::DataWriter* writer_ = nullptr;
    dds::DataReader* reader_ = nullptr;
    rtps::GUID_t reply_reader_guid_ = rtps::GUID_t::unknown();
    std::unique_ptr<ReplyListener<RspT>> listener_;
};

template <typename RspT>
std::optional<RspT> WaitForResponse(ReplySlot<RspT>& slot, std::chrono::seconds timeout)
{
    std::unique_lock<std::mutex> lock(slot.mutex);
    if (!slot.cv.wait_for(lock, timeout, [&slot] { return slot.response.has_value(); })) {
        return std::nullopt;
    }
    return slot.response;
}

// Synchronous service call: attach a sequence-scoped reply listener, send the
// request stamped with the reply GUID + sequence, and block until the matching
// reply arrives or the timeout elapses. The listener is always detached on
// return.
template <typename ReqT, typename RspT>
ServiceCallResult<RspT> CallService(ServiceClientEndpoint<ReqT, RspT>& endpoint, ReqT& request, uint32_t sequence,
                                    std::chrono::seconds timeout, const char* writeFailureMessage)
{
    ReplySlot<RspT> slot;
    endpoint.AttachListener(std::make_unique<ReplyListener<RspT>>(endpoint.reply_reader_guid(), sequence, slot));
    ScopeExit listenerGuard([&endpoint]() { endpoint.DetachListener(); });
    if (!endpoint.Send(request, sequence)) {
        ActionLog(ActionLogLevel::kError, writeFailureMessage);
        return ServiceCallResult<RspT>{.write_ok = false, .response = std::nullopt};
    }
    return ServiceCallResult<RspT>{.write_ok = true, .response = WaitForResponse(slot, timeout)};
}

} // namespace ibmw::action::client

#endif // IBMW_API_CPP_ACTION_CLIENT_H_
