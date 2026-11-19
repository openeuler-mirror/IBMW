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

#include "record_playback_ext/service.h"
#include "record_playback_ext/global.h"
#include "record_playback_ext/topic_meta.h"

#include <exception>

#include <nlohmann/json.hpp>

namespace ibmw::extensions::record_playback_extension {

void RecordPlaybackServiceImpl::ReportHandlerException(
    std::string_view funcName, ibmw::protocols::record_playback_extension::CommonRsp& rsp) noexcept
{
    try {
        try {
            throw;
        } catch (const std::exception& e) {
            MW_ERROR("Record playback service '{}' failed: {}", funcName, e.what());
        } catch (...) {
            MW_ERROR("Record playback service '{}' failed: unknown exception", funcName);
        }
        SetErrorCode(ErrorCode::kInternalError, rsp);
    } catch (...) {
        // Error reporting must not throw out of the service handler.
    }
}

void RecordPlaybackServiceImpl::HandleStartRecord(const ibmw::protocols::record_playback_extension::StartRecordReq& req,
                                                  ibmw::protocols::record_playback_extension::StartRecordRsp& rsp)
{
    auto finditr = record_action_map_ptr_->find(req.action_name);
    auto& commonRsp = rsp.common_rsp;

    if (finditr == record_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, commonRsp);
        return;
    }

    auto& actionWrapper = *(finditr->second);

    if (actionWrapper.GetOptions().mode != RecordAction::Options::Mode::kSignal) {
        SetErrorCode(ErrorCode::kInvalidActionMode, commonRsp);
        return;
    }

    uint64_t preparationDurationS = req.preparation_duration_s;
    uint64_t recordDurationS = req.record_duration_s;

    std::string filefolder;
    bool ret = actionWrapper.StartSignalRecord(preparationDurationS, recordDurationS, filefolder);
    if (!ret) {
        SetErrorCode(ErrorCode::kStartRecordFailed, commonRsp);
        return;
    }

    rsp.filefolder = filefolder;
}

void RecordPlaybackServiceImpl::HandleStopRecord(const ibmw::protocols::record_playback_extension::StopRecordReq& req,
                                                 ibmw::protocols::record_playback_extension::CommonRsp& rsp)
{
    auto finditr = record_action_map_ptr_->find(req.action_name);
    if (finditr == record_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, rsp);
        return;
    }

    auto& actionWrapper = *(finditr->second);

    if (actionWrapper.GetOptions().mode != RecordAction::Options::Mode::kSignal) {
        SetErrorCode(ErrorCode::kInvalidActionMode, rsp);
        return;
    }

    bool ret = actionWrapper.StopSignalRecord();
    if (!ret) {
        SetErrorCode(ErrorCode::kStopRecordFailed, rsp);
        return;
    }
}

void RecordPlaybackServiceImpl::HandleStartPlayback(
    const ibmw::protocols::record_playback_extension::StartPlaybackReq& req,
    ibmw::protocols::record_playback_extension::CommonRsp& rsp)
{
    auto finditr = playback_action_map_ptr_->find(req.action_name);
    if (finditr == playback_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, rsp);
        return;
    }

    auto& actionWrapper = *(finditr->second);

    if (actionWrapper.GetOptions().mode != PlaybackAction::Options::Mode::kSignal) {
        SetErrorCode(ErrorCode::kInvalidActionMode, rsp);
        return;
    }

    uint64_t skipDurationS = req.skip_duration_s;
    uint64_t playDurationS = req.play_duration_s;

    bool ret = actionWrapper.StartSignalPlayback(skipDurationS, playDurationS);
    if (!ret) {
        SetErrorCode(ErrorCode::kStartPlaybackFailed, rsp);
        return;
    }
}

void RecordPlaybackServiceImpl::HandleStopPlayback(
    const ibmw::protocols::record_playback_extension::StopPlaybackReq& req,
    ibmw::protocols::record_playback_extension::CommonRsp& rsp)
{
    auto finditr = playback_action_map_ptr_->find(req.action_name);
    if (finditr == playback_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, rsp);
        return;
    }

    auto& actionWrapper = *(finditr->second);

    if (actionWrapper.GetOptions().mode != PlaybackAction::Options::Mode::kSignal) {
        SetErrorCode(ErrorCode::kInvalidActionMode, rsp);
        return;
    }

    actionWrapper.StopSignalPlayback();
}

void RecordPlaybackServiceImpl::HandleUpdateMetadata(
    const ibmw::protocols::record_playback_extension::UpdateMetadataReq& req,
    ibmw::protocols::record_playback_extension::CommonRsp& rsp)
{
    auto finditr = record_action_map_ptr_->find(req.action_name);
    if (finditr == record_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, rsp);
        return;
    }
    if (req.kv_pairs.size() > kMaxMetadataPairs) {
        SetErrorCode(ErrorCode::kInvalidArgument, rsp);
        return;
    }
    for (const auto& [key, value] : req.kv_pairs) {
        if (key.size() > kMaxMetadataKeySize || value.size() > kMaxMetadataValueSize) {
            SetErrorCode(ErrorCode::kInvalidArgument, rsp);
            return;
        }
    }
    std::unordered_map<std::string, std::string> kvPairs;
    for (const auto& [key, value] : req.kv_pairs) {
        if (key.empty()) [[unlikely]] {
            MW_WARN("Received metadata update with empty key. Skipping.");
            continue;
        }
        kvPairs[key] = value;
    }

    auto& actionWrapper = *(finditr->second);

    actionWrapper.UpdateMetadata(std::move(kvPairs));
}

void RecordPlaybackServiceImpl::HandleUpdateRecordAction(
    const ibmw::protocols::record_playback_extension::UpdateRecordActionReq& req,
    ibmw::protocols::record_playback_extension::UpdateRecordActionRsp& rsp)
{
    // Invalid UTF-8 in the request must not make dump() throw.
    MW_INFO("Received update record action request: {}",
            nlohmann::json(req).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace));
    auto finditr = record_action_map_ptr_->find(req.action_name);
    auto& commonRsp = rsp.common_rsp;
    if (finditr == record_action_map_ptr_->end()) {
        SetErrorCode(ErrorCode::kInvalidActionName, commonRsp);
        return;
    }

    auto& actionWrapper = *(finditr->second);
    std::vector<TopicMeta> topicMetas;
    topicMetas.reserve(req.topic_metas.size());
    for (const auto& topicMeta : req.topic_metas) {
        if (!RecordAction::IsValidSampleFreq(topicMeta.sample_freq.value_or(0))) {
            SetErrorCode(ErrorCode::kInvalidArgument, commonRsp);
            return;
        }
        topicMetas.emplace_back(
            TopicMeta{.topic_name = topicMeta.topic_name,
                      .msg_type = topicMeta.msg_type,
                      .record_enabled = topicMeta.record_enabled,
                      .sample_freq = topicMeta.sample_freq.has_value() ? topicMeta.sample_freq.value() : 0});
    }

    switch (actionWrapper.UpdateTopicMetaRecord(std::move(topicMetas), req.record_enabled)) {
        case RecordAction::UpdateResult::kOk:
            SetErrorCode(ErrorCode::kSuc, commonRsp);
            break;
        case RecordAction::UpdateResult::kTopicNotFound:
            SetErrorCode(ErrorCode::kTopicNotFound, commonRsp);
            break;
        case RecordAction::UpdateResult::kNotRunning:
            SetErrorCode(ErrorCode::kActionNotRunning, commonRsp);
            break;
    }
}

void RecordPlaybackServiceImpl::HandleGetRecordActionStatus(
    const ibmw::protocols::record_playback_extension::GetRecordActionStatusReq& req,
    ibmw::protocols::record_playback_extension::GetRecordActionStatusRsp& rsp)
{
    auto& commonRsp = rsp.common_rsp;

    std::vector<std::pair<std::string_view, RecordAction*>> actionVec;

    // If action_names is empty, then return all record actions' status.
    if (req.action_names.empty()) {
        actionVec.reserve(record_action_map_ptr_->size());
        for (auto& itr : *record_action_map_ptr_) {
            actionVec.emplace_back(itr.first, itr.second.get());
        }

        std::sort(actionVec.begin(), actionVec.end(),
                  [](const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
    } else {
        actionVec.reserve(req.action_names.size());
        for (const auto& actionName : req.action_names) {
            auto finditr = record_action_map_ptr_->find(actionName);
            if (finditr == record_action_map_ptr_->end()) {
                SetErrorCode(ErrorCode::kInvalidActionName, commonRsp);
                return;
            }

            actionVec.emplace_back(std::string_view(actionName), finditr->second.get());
        }
    }

    rsp.record_action_status_list.reserve(actionVec.size());

    std::vector<RecordAction::StatusSnapshot> snapshotVec(actionVec.size());

    ibmw::util::DynamicLatch latch;
    for (size_t i = 0; i < actionVec.size(); ++i) {
        actionVec[i].second->GetStatusSnapshot(snapshotVec[i], latch);
    }
    latch.CloseAndWait();

    for (size_t i = 0; i < actionVec.size(); ++i) {
        const auto& actionName = actionVec[i].first;
        const auto& snapshot = snapshotVec[i];

        rsp.record_action_status_list.emplace_back();
        auto& status = rsp.record_action_status_list.back();
        status.action_name = std::string(actionName);
        status.record_enabled = snapshot.record_enabled;

        status.topic_meta_list.reserve(snapshot.topic_meta_list.size());
        for (const auto& topicMeta : snapshot.topic_meta_list) {
            ibmw::protocols::record_playback_extension::ProtoTopicMeta protoTopicMeta;
            protoTopicMeta.topic_name = topicMeta.topic_name;
            protoTopicMeta.msg_type = topicMeta.msg_type;
            protoTopicMeta.record_enabled = topicMeta.record_enabled;
            protoTopicMeta.sample_freq = topicMeta.sample_freq;
            status.topic_meta_list.emplace_back(std::move(protoTopicMeta));
        }
    }

    SetErrorCode(ErrorCode::kSuc, commonRsp);
}

} // namespace ibmw::extensions::record_playback_extension
