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

#include "record_playback_ext/coordinator/recorder_coordinator.h"

#include <utility>

#include "base/exception.h"

namespace ibmw::extensions::record_playback_extension {

namespace {

std::string DescribeException(const std::exception_ptr& error)
{
    if (!error) {
        return {};
    }
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& exception) {
        return exception.what();
    } catch (...) {
        return "unknown Recorder writer failure";
    }
}

} // namespace

RecorderCoordinator::RecorderCoordinator(Options options, std::unique_ptr<Storage> storage)
    : options_(std::move(options)), storage_(std::move(storage)), queue_(options_.queue)
{
    MW_ASSERT(storage_ != nullptr, "Recorder storage cannot be null.");
}

RecorderCoordinator::~RecorderCoordinator()
{
    try {
        Close();
    } catch (...) {
        // A destructor must not throw; closing is best effort.
    }
}

void RecorderCoordinator::Initialize()
{
    State expected = State::kCreated;
    MW_ASSERT(state_.compare_exchange_strong(expected, State::kInitialized),
              "RecorderCoordinator can only be initialized once.");
    try {
        storage_->Open(options_.storage);
    } catch (...) {
        state_ = State::kClosed;
        throw;
    }
}

void RecorderCoordinator::Start()
{
    State expected = State::kInitialized;
    MW_ASSERT(state_.compare_exchange_strong(expected, State::kRunning),
              "RecorderCoordinator must be initialized before Start.");
    writer_thread_ = std::thread([this] { RunWriter(); });
}

RecordQueue::PushResult RecorderCoordinator::Accept(ibmw::transport::SerializedMessage message)
{
    if (state_.load() != State::kRunning) {
        return RecordQueue::PushResult::kClosed;
    }
    {
        std::lock_guard lock(error_mutex_);
        if (writer_error_) {
            return RecordQueue::PushResult::kClosed;
        }
    }
    message.identity.source_id.clear();
    message.identity.publisher_id.clear();
    message.source_driver.clear();
    if (!options_.snapshot_mode) {
        return queue_.Push(std::move(message));
    }
    std::lock_guard snapshotInputLock(snapshot_input_mutex_);
    return queue_.Push(std::move(message));
}

bool RecorderCoordinator::RegisterChannel(StorageChannelDescriptor channel)
{
    MW_ASSERT(state_.load() == State::kRunning, "Recorder must be running before registering a Channel.");
    std::lock_guard storageLock(storage_mutex_);
    const auto schemaId = FindOrRegisterSchema(channel.topic);
    if (!schemaId) {
        return false;
    }
    static_cast<void>(FindOrRegisterChannel(channel, *schemaId));
    return true;
}

bool RecorderCoordinator::TriggerSnapshot(std::chrono::milliseconds timeout)
{
    MW_ASSERT(options_.snapshot_mode, "Recorder is not in snapshot mode.");
    uint64_t requestId = 0;
    {
        std::lock_guard snapshotInputLock(snapshot_input_mutex_);
        MW_ASSERT(state_.load() == State::kRunning, "Recorder is not running.");
        const uint64_t queueTarget = queue_.GetStatistics().pushed;
        std::lock_guard snapshotLock(snapshot_mutex_);
        requestId = next_snapshot_id_++;
        snapshot_requests_.push_back(SnapshotRequest{.id = requestId, .queue_target = queueTarget});
    }
    queue_.WakeConsumer();

    std::unique_lock snapshotLock(snapshot_mutex_);
    if (!snapshot_cv_.wait_for(snapshotLock, timeout, [this, requestId] {
            return completed_snapshot_id_ >= requestId || snapshot_writer_finished_;
        })) {
        return false;
    }
    if (completed_snapshot_id_ >= requestId) {
        return true;
    }
    snapshotLock.unlock();
    std::exception_ptr error;
    {
        std::lock_guard errorLock(error_mutex_);
        error = writer_error_;
    }
    if (error) {
        std::rethrow_exception(error);
    }
    MW_ASSERT(false, "Recorder stopped before completing snapshot {}.", requestId);
}

void RecorderCoordinator::Close()
{
    const State previous = state_.exchange(State::kClosed);
    if (previous == State::kClosed || previous == State::kCreated) {
        return;
    }

    queue_.Close();
    if (writer_thread_.joinable()) {
        writer_thread_.join();
    }
    const auto statistics = QueueStatistics();
    std::exception_ptr error;
    {
        std::lock_guard lock(error_mutex_);
        error = writer_error_;
    }
    uint64_t abandonedMessages = 0;
    if (error) {
        abandonedMessages = statistics.queued_messages;
        abandonedMessages += options_.snapshot_mode ? snapshot_buffer_.size() : writer_failed_messages_.load();
    }
    {
        std::lock_guard storageLock(storage_mutex_);
        storage_->SetMessageStatistics(statistics.dropped + snapshot_dropped_ + external_dropped_.load() +
                                           schema_conflict_messages_.load() + abandonedMessages,
                                       0);
        storage_->SetCloseStatus(!error, DescribeException(error));
        storage_->Close();
    }

    if (error) {
        std::rethrow_exception(error);
    }
}

RecordQueue::Statistics RecorderCoordinator::QueueStatistics() const
{
    return queue_.GetStatistics();
}

void RecorderCoordinator::RunWriter()
{
    try {
        while (true) {
            auto message = options_.snapshot_mode ? queue_.PopFor(std::chrono::milliseconds(50)) : queue_.Pop();
            const auto statistics = queue_.GetStatistics();
            if (options_.snapshot_mode) {
                const uint64_t poppedBeforeMessage = statistics.popped - (message ? 1 : 0);
                FlushReadySnapshots(poppedBeforeMessage);
                if (message) {
                    BufferSnapshot(std::move(*message), statistics.popped);
                }
                FlushReadySnapshots(statistics.popped);
            } else if (message) {
                WriteMessage(*message);
            }
            if (!message && statistics.closed && statistics.queued_messages == 0) {
                break;
            }
        }
    } catch (...) {
        {
            std::lock_guard lock(error_mutex_);
            writer_error_ = std::current_exception();
        }
        queue_.Close();
    }
    {
        std::lock_guard snapshotLock(snapshot_mutex_);
        snapshot_writer_finished_ = true;
    }
    snapshot_cv_.notify_all();
}

void RecorderCoordinator::WriteMessage(const ibmw::transport::SerializedMessage& message)
{
    try {
        std::lock_guard storageLock(storage_mutex_);
        const auto schemaId = FindOrRegisterSchema(message.topic);
        if (!schemaId) [[unlikely]] {
            // Only this topic is lost; the writer keeps recording the others.
            ++schema_conflict_messages_;
            return;
        }
        const auto channelId = FindOrRegisterChannel(message, *schemaId);
        storage_->Write(channelId, message);
    } catch (...) {
        ++writer_failed_messages_;
        throw;
    }
}

void RecorderCoordinator::BufferSnapshot(ibmw::transport::SerializedMessage message, uint64_t queueSequence)
{
    const size_t payloadSize = message.PayloadSize();
    const size_t maxBytes = options_.queue.max_bytes;
    if (maxBytes > 0 && payloadSize > maxBytes) {
        ++snapshot_dropped_;
        return;
    }
    snapshot_buffer_bytes_ += payloadSize;
    snapshot_buffer_.push_back(SnapshotBufferedMessage{.queue_sequence = queueSequence, .message = std::move(message)});
    while (!snapshot_buffer_.empty() &&
           ((options_.queue.max_messages > 0 && snapshot_buffer_.size() > options_.queue.max_messages) ||
            (maxBytes > 0 && snapshot_buffer_bytes_ > maxBytes))) {
        snapshot_buffer_bytes_ -= snapshot_buffer_.front().message.PayloadSize();
        snapshot_buffer_.pop_front();
        ++snapshot_dropped_;
    }
}

void RecorderCoordinator::FlushSnapshot(uint64_t queueTarget)
{
    while (!snapshot_buffer_.empty() && snapshot_buffer_.front().queue_sequence <= queueTarget) {
        WriteMessage(snapshot_buffer_.front().message);
        snapshot_buffer_bytes_ -= snapshot_buffer_.front().message.PayloadSize();
        snapshot_buffer_.pop_front();
    }
}

void RecorderCoordinator::FlushReadySnapshots(uint64_t poppedMessages)
{
    while (true) {
        SnapshotRequest request;
        {
            std::lock_guard snapshotLock(snapshot_mutex_);
            if (snapshot_requests_.empty() || snapshot_requests_.front().queue_target > poppedMessages) {
                return;
            }
            request = snapshot_requests_.front();
            snapshot_requests_.pop_front();
        }

        FlushSnapshot(request.queue_target);
        {
            std::lock_guard storageLock(storage_mutex_);
            storage_->Flush();
        }

        {
            std::lock_guard snapshotLock(snapshot_mutex_);
            completed_snapshot_id_ = request.id;
        }
        snapshot_cv_.notify_all();
    }
}

std::optional<StorageSchemaId> RecorderCoordinator::FindOrRegisterSchema(const ibmw::transport::TopicDescriptor& topic)
{
    const std::string key = SchemaKey(topic);
    const auto existing = schema_ids_.find(key);
    if (existing != schema_ids_.end()) {
        const auto descriptor = schemas_by_key_.find(key);
        MW_ASSERT(descriptor != schemas_by_key_.end(), "Recorder Schema index is inconsistent for type '{}'.",
                  topic.msg_type);
        // A bag keeps one Schema per type and serialization: a publisher with
        // another version of the type (a rolling upgrade) is not recorded.
        if (descriptor->second.schema_hash != topic.schema.schema_hash ||
            descriptor->second.schema_name != topic.schema.schema_name ||
            descriptor->second.schema_encoding != topic.schema.schema_encoding) {
            return std::nullopt;
        }
        return existing->second;
    }

    MW_ASSERT(topic.schema.type_name == topic.msg_type && topic.schema.serialization_type == topic.serialization_type &&
                  !topic.schema.schema_name.empty() && !topic.schema.schema_encoding.empty() &&
                  !topic.schema.schema_data.empty() &&
                  topic.schema.schema_hash == ibmw::util::ComputeSchemaHash(topic.schema.schema_data),
              "Topic '{}' contains an invalid Schema descriptor.", topic.topic);
    const auto id = storage_->RegisterSchema(topic.schema);
    schema_ids_.emplace(key, id);
    schemas_by_key_.emplace(key, topic.schema);
    return id;
}

StorageChannelId RecorderCoordinator::FindOrRegisterChannel(const ibmw::transport::SerializedMessage& message,
                                                            StorageSchemaId schemaId)
{
    return FindOrRegisterChannel(StorageChannelDescriptor{.topic = message.topic}, schemaId);
}

StorageChannelId RecorderCoordinator::FindOrRegisterChannel(const StorageChannelDescriptor& descriptor,
                                                            StorageSchemaId schemaId)
{
    const std::string key = ChannelKey(descriptor.topic);
    const auto existing = channel_ids_.find(key);
    if (existing != channel_ids_.end()) {
        return existing->second;
    }

    const auto id = storage_->RegisterChannel(descriptor, schemaId);
    channel_ids_.emplace(key, id);
    return id;
}

std::string RecorderCoordinator::SchemaKey(const ibmw::transport::TopicDescriptor& topic)
{
    return topic.msg_type + '\0' + topic.serialization_type;
}

std::string RecorderCoordinator::ChannelKey(const ibmw::transport::TopicDescriptor& topic)
{
    return topic.topic + '\0' + topic.msg_type + '\0' + topic.serialization_type + '\0' + topic.schema.schema_hash;
}

} // namespace ibmw::extensions::record_playback_extension
