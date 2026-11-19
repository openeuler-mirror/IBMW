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

#include "record_playback_ext/playback_action.h"
#include "record_playback_ext/global.h"
#include "record_playback_ext/storage/path_safety.h"
#include "record_playback_ext/time_math.h"
#include "base/string_util.h"

#include <algorithm>
#include <filesystem>

namespace YAML {

template <>
struct convert<ibmw::extensions::record_playback_extension::PlaybackAction::Options> {
    using Options = ibmw::extensions::record_playback_extension::PlaybackAction::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["bag_path"] = rhs.bag_path;

        if (rhs.mode == Options::Mode::kImd) {
            node["mode"] = "imd";
        } else if (rhs.mode == Options::Mode::kSignal) {
            node["mode"] = "signal";
        }

        node["executor"] = rhs.executor;
        node["skip_duration_s"] = rhs.skip_duration_s;
        node["play_duration_s"] = rhs.play_duration_s;

        node["topic_meta_list"] = YAML::Node();
        for (const auto& topicMeta : rhs.topic_meta_list) {
            Node topicMetaNode;
            topicMetaNode["topic"] = topicMeta.topic_name;
            topicMetaNode["msg_type"] = topicMeta.msg_type;
            node["topic_meta_list"].push_back(topicMetaNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        rhs.bag_path = node["bag_path"].as<std::string>();

        auto mode = ibmw::common::util::StrToLower(node["mode"].as<std::string>());
        if (mode == "imd") {
            rhs.mode = Options::Mode::kImd;
        } else if (mode == "signal") {
            rhs.mode = Options::Mode::kSignal;
        } else {
            throw ibmw::common::util::IbmwException("Invalid record mode: " + mode);
        }

        rhs.executor = node["executor"].as<std::string>();

        if (node["skip_duration_s"]) {
            rhs.skip_duration_s = node["skip_duration_s"].as<uint64_t>();
        }
        if (node["play_duration_s"]) {
            rhs.play_duration_s = node["play_duration_s"].as<uint64_t>();
        }

        if (node["topic_meta_list"] && node["topic_meta_list"].IsSequence()) {
            for (const auto& topicMetaNode : node["topic_meta_list"]) {
                auto topicMeta = Options::TopicMeta{.topic_name = topicMetaNode["topic"].as<std::string>(),
                                                    .msg_type = topicMetaNode["msg_type"].as<std::string>()};

                rhs.topic_meta_list.emplace_back(std::move(topicMeta));
            }
        }

        return true;
    }
};

} // namespace YAML

namespace ibmw::extensions::record_playback_extension {

PlaybackAction::~PlaybackAction() noexcept
{
    try {
        Shutdown();
    } catch (...) {
        // A destructor must not throw; shutdown is best effort.
    }
}

void PlaybackAction::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Playback action can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    MW_REQUIRE(get_type_support_func_, "Get type support function is not set before initialize.");

    options_.bag_path = std::filesystem::canonical(std::filesystem::absolute(options_.bag_path)).string();
    task_state_ = std::make_shared<TaskState>();
    task_state_->owner = this;

    // check metadata.yaml
    auto metadataYamlFilePath = std::filesystem::path(options_.bag_path) / "metadata.yaml";

    MW_REQUIRE(std::filesystem::exists(metadataYamlFilePath) && std::filesystem::is_regular_file(metadataYamlFilePath),
               "Can not find 'metadata.yaml' in bag path '{}'.", options_.bag_path);

    auto metadataRootNode = YAML::LoadFile(metadataYamlFilePath.string());
    metadata_ = metadataRootNode["ibmw_bagfile_information"].as<MetaData>();

    // check version
    MW_REQUIRE(metadata_.version == kVersion, "Version inconsistency, cur extension version: {}, bag version: {}",
               kVersion, metadata_.version);

    // check select topic meta
    if (!options_.topic_meta_list.empty()) {
        std::vector<TopicMeta> selectTopics;
        for (auto item : options_.topic_meta_list) {
            auto finditr =
                std::find_if(metadata_.topics.begin(), metadata_.topics.end(), [&item](const auto& topicMeta) {
                    return (item.topic_name == topicMeta.topic_name) && (item.msg_type == topicMeta.msg_type);
                });

            if (finditr == metadata_.topics.end()) [[unlikely]] {
                MW_WARN("Can not find topic '{}' with msg type '{}' in bag '{}'.", item.topic_name, item.msg_type,
                        options_.bag_path);
                continue;
            }
            selectTopics.emplace_back(*finditr);
        }

        if (metadata_.topics.size() != selectTopics.size()) {
            metadata_.topics = std::move(selectTopics); // replace topic meta with selected topics
        }
    }

    // check topic meta
    for (auto& topicMeta : metadata_.topics) {
        // check msg type
        auto typeSupportRef = get_type_support_func_(topicMeta.msg_type);
        MW_REQUIRE(typeSupportRef, "Can not find type '{}' in any type support pkg!", topicMeta.msg_type);

        // check serialization type
        bool checkRet = typeSupportRef.CheckSerializationTypeSupported(topicMeta.serialization_type);
        MW_REQUIRE(checkRet, "Msg type '{}' does not support serialization type '{}'.", topicMeta.msg_type,
                   topicMeta.serialization_type);

        topic_meta_map_.emplace(topicMeta.id, topicMeta);
    }

    // check bag files
    MW_REQUIRE(!metadata_.files.empty(), "Empty bag! bag path: {}", options_.bag_path);

    metadata_.files.erase(
        std::remove_if(metadata_.files.begin(), metadata_.files.end(),
                       [this](const auto& item) {
                           // Unsafe metadata is a malformed bag, not a missing
                           // optional shard: FindBagFilePath throws (fail closed).
                           const auto path = FindBagFilePath(options_.bag_path, item.path);
                           if (!path || !std::filesystem::is_regular_file(*path)) {
                               MW_WARN("Can not find bag file '{}' in bag path '{}', this file will be ignored.",
                                       item.path, options_.bag_path);
                               return true;
                           }
                           return false;
                       }),
        metadata_.files.end());

    MW_REQUIRE(metadata_.files.size() > 0, "Can not find useful bag file in metadata.yaml.");

    start_playback_timestamp_ =
        AddSaturated(metadata_.files[0].start_timestamp, SecondsToNsSaturated(options_.skip_duration_s));
    real_bag_path_ = std::filesystem::absolute(options_.bag_path);

    if (options_.play_duration_s == 0) {
        stop_playback_timestamp_ = 0;
    } else {
        stop_playback_timestamp_ =
            AddSaturated(start_playback_timestamp_, SecondsToNsSaturated(options_.play_duration_s));
    }

    size_t ii = 1;
    for (; ii < metadata_.files.size(); ++ii) {
        if (metadata_.files[ii].start_timestamp > start_playback_timestamp_) {
            break;
        }
    }
    cur_mcap_file_index_ = ii - 1;

    for (auto& topicMeta : metadata_.topics) {
        topic_name_to_topic_id_map_[topicMeta.topic_name] = topicMeta.id;
    }
    optionsNode = options_;
}

void PlaybackAction::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    // start imd mode
    if (options_.mode == Options::Mode::kImd) {
        uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lck(playback_state_mutex_);
            if (playback_state_ != PlayBackState::kReadyToPlay) {
                return;
            }
            playback_state_ = PlayBackState::kPlaying;
            generation = ++playback_generation_;
        }

        auto taskState = task_state_;
        PlaybackAction* action = nullptr;
        if (!taskState || !taskState->Enter(action)) {
            return;
        }
        struct Guard {
            std::shared_ptr<TaskState> state;
            ~Guard() { state->Leave(); }
        } guard{taskState};
        action->StartPlaybackImpl(options_.skip_duration_s, options_.play_duration_s, generation);
    }
}

void PlaybackAction::ClosePlayback()
{
    if (reader_) {
        reader_->close();
    }
    if (msg_reader_itr_) {
        msg_reader_itr_.reset();
    }
    if (msg_reader_ptr_) {
        msg_reader_ptr_.reset();
    }
}

void PlaybackAction::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    {
        std::lock_guard<std::mutex> lck(playback_state_mutex_);
        playback_state_ = PlayBackState::kGetStopSignal;
        ++playback_generation_;
    }

    if (task_state_) {
        task_state_->StopAndWait();
    }
    std::lock_guard<std::mutex> dbLck(db_mutex_);
    ClosePlayback();
}

void PlaybackAction::InitExecutor()
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

    executor_ = get_executor_func_(options_.executor);
    MW_REQUIRE(executor_, "Can not get executor {}.", options_.executor);
    MW_REQUIRE(executor_.SupportsTimedDispatch(), "Record executor {} do not support time schedule!",
               options_.executor);
}

void PlaybackAction::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_executor_func_ = getExecutorFunc;
}

void PlaybackAction::RegisterGetTypeSupportFunc(
    const std::function<ibmw::util::TypeSupportRef(std::string_view)>& getTypeSupportFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_type_support_func_ = getTypeSupportFunc;
}

void PlaybackAction::RegisterPubRecordFunc(std::function<void(const OneRecord&)>&& func)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    pub_record_func_ = std::move(func);
}

bool PlaybackAction::StartSignalPlayback(uint64_t skipDurationS, uint64_t playDurationS)
{
    MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

    if (options_.mode != Options::Mode::kSignal) [[unlikely]] {
        MW_WARN("Cur action mode is not signal mode.");
        return false;
    }

    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lck(playback_state_mutex_);
        // A stopped or finished playback can start again.
        if (playback_state_ == PlayBackState::kPlaying) {
            MW_WARN("Playback is already running.");
            return false;
        }
        playback_state_ = PlayBackState::kPlaying;
        generation = ++playback_generation_;
    }

    auto taskState = task_state_;
    PlaybackAction* action = nullptr;
    if (!taskState || !taskState->Enter(action)) {
        EndPlayback(generation);
        return false;
    }
    struct Guard {
        std::shared_ptr<TaskState> state;
        ~Guard() { state->Leave(); }
    } guard{taskState};
    action->StartPlaybackImpl(skipDurationS, playDurationS, generation);
    return true;
}

void PlaybackAction::StopSignalPlayback()
{
    MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

    if (options_.mode != Options::Mode::kSignal) [[unlikely]] {
        MW_WARN("Cur action mode is not signal mode.");
        return;
    }

    std::lock_guard<std::mutex> lck(playback_state_mutex_);
    playback_state_ = PlayBackState::kGetStopSignal;
    // Drops queued publishes, also those of a playback that read its last record.
    ++playback_generation_;
}

void PlaybackAction::EndPlayback(uint64_t generation)
{
    std::lock_guard<std::mutex> lck(playback_state_mutex_);
    if (playback_generation_.load(std::memory_order_relaxed) == generation) {
        playback_state_ = PlayBackState::kGetStopSignal;
    }
}

void PlaybackAction::StartPlaybackImpl(uint64_t skipDurationS, uint64_t playDurationS, uint64_t generation)
{
    {
        // A previous playback may still hold the reader.
        std::lock_guard<std::mutex> dbLck(db_mutex_);
        ClosePlayback();
        start_playback_timestamp_ =
            AddSaturated(metadata_.files[0].start_timestamp, SecondsToNsSaturated(skipDurationS));
        if (playDurationS == 0) {
            stop_playback_timestamp_ = 0;
        } else {
            stop_playback_timestamp_ = AddSaturated(start_playback_timestamp_, SecondsToNsSaturated(playDurationS));
        }
        size_t ii = 1;
        for (; ii < metadata_.files.size(); ++ii) {
            if (metadata_.files[ii].start_timestamp > start_playback_timestamp_) {
                break;
            }
        }
        cur_mcap_file_index_ = ii - 1;
        start_timestamp_ = ibmw::common::util::GetCurTimestampNs();
    }

    MW_TRACE(
        "Start a new playback, skip_duration_s: {}, play_duration_s: {}, start_playback_timestamp: {}, "
        "stop_playback_timestamp: {}",
        skipDurationS, playDurationS, start_playback_timestamp_, stop_playback_timestamp_);

    auto taskState = task_state_;
    MW_ASSERT(taskState != nullptr, "Playback task state is not initialized.");
    // Double buffering (EXT-031, intended): two scheduling chains, each batch's
    // last task reads and schedules the next one. Reads are serialized by
    // db_mutex_, so the chains get consecutive batches without overlap, and one
    // batch is always queued ahead: reading never delays the next publish.
    AddPlaybackTasks(taskState, generation);
    AddPlaybackTasks(taskState, generation);
}

bool PlaybackAction::OpenNewMcaptoPlayBack()
{
    ClosePlayback();
    if (cur_mcap_file_index_ >= metadata_.files.size()) [[unlikely]] {
        MW_INFO("cur_mcap_file_index_: {}, ALL files : {}, there is no more record file", cur_mcap_file_index_,
                metadata_.files.size());
        return false;
    }
    const auto& mcapFileMeta = metadata_.files[cur_mcap_file_index_];
    const auto mcapFilePath = SafeBagFilePath(real_bag_path_, mcapFileMeta.path);
    ++cur_mcap_file_index_;
    uint64_t curMcapStartTimestamp = mcapFileMeta.start_timestamp;

    if (stop_playback_timestamp_ && curMcapStartTimestamp > stop_playback_timestamp_) [[unlikely]] {
        MW_INFO("cur_mcap_start_timestamp: {}, stop_playback_timestamp: {}", curMcapStartTimestamp,
                stop_playback_timestamp_);
        return false;
    }
    reader_ = std::make_unique<mcap::McapReader>();
    auto ret = reader_->open(mcapFilePath.string());
    if (!ret.ok()) [[unlikely]] {
        MW_ERROR("open mcap file {} failed, error: {}", mcapFilePath.string(), ret.message);
        return false;
    }
    auto summary = reader_->readSummary(mcap::ReadSummaryMethod::AllowFallbackScan);
    const auto& channels = reader_->channels();

    if (channels.empty()) [[unlikely]] {
        MW_ERROR("No channels found in mcap file: {}", mcapFilePath.string());
        return false;
    }

    // Channel ids are per file.
    channel_id_to_topic_id_map_.clear();
    unknown_channel_warned_ = false;
    for (auto& [channelId, channel] : reader_->channels()) {
        auto iter = topic_name_to_topic_id_map_.find(channel->topic);
        if (iter == topic_name_to_topic_id_map_.end()) {
            continue;
        }
        channel_id_to_topic_id_map_[channelId] = iter->second;
    }

    mcap::ReadMessageOptions options;

    options.startTime = start_playback_timestamp_;
    if (stop_playback_timestamp_ > 0) {
        options.endTime = stop_playback_timestamp_;
    } else {
        options.endTime = mcap::MaxTime;
    }
    options.topicFilter = [this](std::string_view topicName) {
        if (topic_name_to_topic_id_map_.find(std::string(topicName)) != topic_name_to_topic_id_map_.end()) {
            return true;
        }
        return false;
    };

    msg_reader_ptr_ = std::make_unique<mcap::LinearMessageView>(reader_->readMessages(
        [](const mcap::Status& status) { MW_INFO("mcap readMessages failed : {}", status.message); }, options));
    msg_reader_itr_ = std::make_unique<mcap::LinearMessageView::Iterator>(msg_reader_ptr_->begin());
    return true;
}

void PlaybackAction::AddPlaybackTasks(const std::shared_ptr<TaskState>& taskState, uint64_t generation)
{
    if (!taskState) {
        return;
    }
    {
        std::lock_guard<std::mutex> lck(playback_state_mutex_);
        if (playback_state_ == PlayBackState::kGetStopSignal ||
            playback_generation_.load(std::memory_order_relaxed) != generation) [[unlikely]] {
            return;
        }
    }

    // Output up to 1s of data or up to 1000 records at a time
    constexpr size_t kMaxRecordSize = 1000;
    constexpr uint64_t maxBatchSpanNs = 1000000000;
    std::vector<OneRecord> records;
    records.reserve(kMaxRecordSize);

    uint64_t startTimestamp = 0;
    {
        std::lock_guard<std::mutex> dbLck(db_mutex_);
        // A newer playback may have taken over the reader meanwhile.
        if (playback_generation_.load(std::memory_order_relaxed) != generation) [[unlikely]] {
            return;
        }
        startTimestamp = start_timestamp_;
        uint64_t curStartTimestamp = 0;

        while (true) {
            if (!msg_reader_itr_ || *msg_reader_itr_ == msg_reader_ptr_->end()) {
                if (!OpenNewMcaptoPlayBack()) {
                    break;
                }
            }
            const auto& message = (**msg_reader_itr_).message;
            auto topicItr = channel_id_to_topic_id_map_.find(message.channelId);
            if (topicItr == channel_id_to_topic_id_map_.end()) [[unlikely]] {
                // A channel missing from the file summary: never published as
                // another topic.
                if (!unknown_channel_warned_) {
                    MW_WARN("Skip messages of unknown channel {} (not in the file summary).", message.channelId);
                    unknown_channel_warned_ = true;
                }
                (*msg_reader_itr_)++;
                continue;
            }
            uint64_t topicId = topicItr->second;
            uint64_t timestamp = message.logTime;
            // Bounded by the record the reader already holds in memory.
            size_t size = message.dataSize;
            std::unique_ptr<char[]> data = std::make_unique<char[]>(size);
            std::copy_n(reinterpret_cast<const char*>(message.data), size, data.get());
            (*msg_reader_itr_)++;

            if (stop_playback_timestamp_ > 0 && timestamp > stop_playback_timestamp_) {
                MW_INFO("Stop playback");
                EndPlayback(generation);
                break;
            }

            ibmw_buffer_view_t bufferView{.data = data.get(), .len = size};

            ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};
            records.emplace_back(OneRecord{.topic_index = static_cast<uint64_t>(topicId),
                                           .dt = timestamp - start_playback_timestamp_,
                                           .buffer_view_ptr = std::shared_ptr<ibmw::util::BufferArrayView>(
                                               new ibmw::util::BufferArrayView(bufferArrayView),
                                               [dataPtr = std::move(data)](const auto* ptr) { delete ptr; })});

            if (curStartTimestamp == 0) [[unlikely]] {
                curStartTimestamp = timestamp;
            } else if ((timestamp - curStartTimestamp) >= maxBatchSpanNs || records.size() >= kMaxRecordSize)
                [[unlikely]] {
                break;
            }
        }
    }

    MW_TRACE("Get {} record.", records.size());

    if (records.empty()) [[unlikely]] {
        EndPlayback(generation);
        return;
    }

    size_t len = records.size();
    for (size_t ii = 0; ii < len; ++ii) {
        // add publish task
        auto& record = records[ii];
        auto tp = ibmw::common::util::GetTimePointFromTimestampNs(startTimestamp + record.dt);

        if (ii < len - 1) {
            executor_.DispatchAt(tp, [taskState, generation, record{std::move(record)}]() {
                PlaybackAction* action = nullptr;
                if (!taskState->Enter(action)) {
                    return;
                }
                struct Guard {
                    std::shared_ptr<TaskState> state;
                    ~Guard() { state->Leave(); }
                } guard{taskState};
                if (action->playback_generation_.load(std::memory_order_relaxed) != generation) [[unlikely]] {
                    return;
                }
                action->pub_record_func_(record);
            });
        } else {
            executor_.DispatchAt(tp, [taskState, generation, record{std::move(record)}]() {
                PlaybackAction* action = nullptr;
                if (!taskState->Enter(action)) {
                    return;
                }
                struct Guard {
                    std::shared_ptr<TaskState> state;
                    ~Guard() { state->Leave(); }
                } guard{taskState};
                if (action->playback_generation_.load(std::memory_order_relaxed) != generation) [[unlikely]] {
                    return;
                }
                action->pub_record_func_(record);

                // add new playback tasks to last publish task
                action->AddPlaybackTasks(taskState, generation);
            });
        }
    }
}

} // namespace ibmw::extensions::record_playback_extension
