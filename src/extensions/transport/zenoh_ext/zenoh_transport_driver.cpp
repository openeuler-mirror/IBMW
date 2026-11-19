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

#include "zenoh_ext/zenoh_transport_driver.h"
#include "zenoh_ext/zenoh_serialized_message.h"
#include "zenoh_ext/discovery/zenoh_discovery_protocol.h"

namespace {
// Byte size of the uint32 package length written at the start of every package (FIXED_LEN).
constexpr size_t PKG_LEN_PREFIX_SIZE = 4;
// Largest value a uint8 count field in the package header can hold.
constexpr size_t MAX_UINT8_FIELD_VALUE = 255;
// Context meta is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;
// Byte size of the uint16 length prefix written before each meta string.
constexpr size_t UINT16_LEN_PREFIX_SIZE = 2;
} // namespace

namespace YAML {
template <>
struct convert<ibmw::extensions::zenoh_extension::ZenohTransportDriver::Options> {
    using Options = ibmw::extensions::zenoh_extension::ZenohTransportDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["publishers"] = YAML::Node();
        for (const auto& pubTopicOptions : rhs.pub_topics_options) {
            Node pubTopicOptionsNode;
            pubTopicOptionsNode["topic"] = pubTopicOptions.topic_name;
            pubTopicOptionsNode["shm_enabled"] = pubTopicOptions.shm_enabled;
            node["publishers"].push_back(pubTopicOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["publishers"] && node["publishers"].IsSequence()) {
            for (const auto& pubTopicOptionsNode : node["publishers"]) {
                auto pubTopicOptions = Options::PubTopicOptions{
                    .topic_name = pubTopicOptionsNode["topic"].as<std::string>(),
                    .shm_enabled = pubTopicOptionsNode["shm_enabled"].as<bool>(),
                };

                rhs.pub_topics_options.emplace_back(std::move(pubTopicOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::zenoh_extension {

void ZenohTransportDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Zenoh transport driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    optionsNode = options_;
}

void ZenohTransportDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");
    zenoh_bus_ptr_->Freeze();
    zenoh_bus_ptr_->StartDiscovery(limit_domain_);
}

void ZenohTransportDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }
    zenoh_bus_ptr_->StopDiscovery();
    std::vector<uint64_t> handles;
    {
        std::lock_guard lock(native_mutex_);
        for (const auto& [handle, subscriber] : native_subscribers_) {
            handles.push_back(handle);
        }
    }
    for (const auto handle : handles) {
        DetachSerializedSubscriber({handle});
    }
    // The handlers use this driver: none may run once it is destroyed.
    for (const auto& [pattern, tool] : message_handler_map_) {
        zenoh_bus_ptr_->UnregisterSubscriber(pattern);
    }
}

runtime::core::transport::SerializedTransportOperationsV2 ZenohTransportDriver::SerializedOperations() noexcept
{
    using namespace runtime::core::transport;
    return {.context = this,
            .supports_topic = [](void*, const TopicDescriptor& topic) noexcept { return !topic.msg_type.empty(); },
            .attach_subscriber =
                [](void* driver, const SerializedSubscriberOptionsV2& options,
                   SerializedMessageCallback callback) noexcept {
                    return static_cast<ZenohTransportDriver*>(driver)->AttachSerializedSubscriber(options,
                                                                                                  std::move(callback));
                },
            .detach_subscriber =
                [](void* driver, SerializedSubscriberHandle handle) noexcept {
                    return static_cast<ZenohTransportDriver*>(driver)->DetachSerializedSubscriber(handle);
                }};
}

runtime::core::transport::SerializedSubscriberHandle ZenohTransportDriver::AttachSerializedSubscriber(
    const runtime::core::transport::SerializedSubscriberOptionsV2& options,
    runtime::core::transport::SerializedMessageCallback callback) noexcept
{
    try {
        std::lock_guard lock(native_mutex_);
        MW_ASSERT(state_ == State::kInit || state_ == State::kStart, "Zenoh driver is not running.");
        MW_ASSERT(callback && ibmw::discovery::zenoh_protocol::IsConcreteKey(options.wire_topic_name) &&
                      options.wire_type_name == options.topic.msg_type,
                  "Invalid native Zenoh subscription address or type.");
        auto subscriber = std::make_unique<NativeSubscriber>();
        subscriber->callback = std::make_shared<runtime::core::transport::SerializedCallback>(std::move(callback));
        const bool attached = zenoh_bus_ptr_->CreateSubscriber(
            options.wire_topic_name,
            [state = subscriber->callback, topic = options.topic,
             expectedKey = options.wire_topic_name](const z_loaned_sample_t* sample) {
                try {
                    z_view_string_t key;
                    z_keyexpr_as_view_string(z_sample_keyexpr(sample), &key);
                    if (std::string_view(z_string_data(z_loan(key)), z_string_len(z_loan(key))) != expectedKey) {
                        return;
                    }
                    const auto* wire = z_sample_payload(sample);
                    auto bytes = std::make_shared<std::string>(z_bytes_len(wire), '\0');
                    auto reader = z_bytes_get_reader(wire);
                    MW_ASSERT(z_bytes_reader_read(&reader, reinterpret_cast<uint8_t*>(bytes->data()), bytes->size()) ==
                                  bytes->size(),
                              "Cannot read Zenoh sample.");
                    const auto decoded = DecodeZenohPayload(*bytes);
                    auto descriptor = topic;
                    descriptor.serialization_type = decoded.serialization;
                    // Schemas are resolved by the consumer using the actual format.
                    if (descriptor.serialization_type != topic.serialization_type) {
                        descriptor.schema = {};
                    }
                    auto payload = std::shared_ptr<ibmw::util::BufferArrayView>(
                        new ibmw::util::BufferArrayView(decoded.payload.data(), decoded.payload.size()),
                        [bytes](auto* view) { delete view; });
                    state->Invoke({.topic = std::move(descriptor),
                                   .receive_timestamp =
                                       static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                                 std::chrono::system_clock::now().time_since_epoch())
                                                                 .count()),
                                   .source_driver = "zenoh",
                                   .payload = std::move(payload)});
                } catch (const std::exception& error) {
                    MW_ERROR_INTERVAL(1000, "Native Zenoh receive failed: {}", error.what());
                } catch (...) {
                    MW_ERROR_INTERVAL(1000, "Native Zenoh receive failed with an unknown exception.");
                }
            },
            subscriber->subscription);
        MW_ASSERT(attached, "Cannot declare native Zenoh subscriber.");
        const uint64_t handle = next_native_handle_++;
        native_subscribers_.emplace(handle, std::move(subscriber));
        return {handle};
    } catch (const std::exception& error) {
        MW_ERROR("Cannot attach native Zenoh subscriber: {}", error.what());
        return {};
    }
}

bool ZenohTransportDriver::DetachSerializedSubscriber(
    runtime::core::transport::SerializedSubscriberHandle handle) noexcept
{
    std::unique_ptr<NativeSubscriber> subscriber;
    {
        std::lock_guard lock(native_mutex_);
        const auto found = native_subscribers_.find(handle.value);
        if (found == native_subscribers_.end()) {
            return false;
        }
        subscriber = std::move(found->second);
        native_subscribers_.erase(found);
    }
    subscriber.reset();
    return true;
}

bool ZenohTransportDriver::RegisterSendType(const runtime::core::transport::SendTypeWrapper& sendTypeWrapper) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = sendTypeWrapper.info;

        bool shmEnabled = false;

        auto findOptionItr =
            std::find_if(options_.pub_topics_options.begin(), options_.pub_topics_options.end(),
                         [topicName = info.topic_name](const Options::PubTopicOptions& pubOption) {
                             try {
                                 return std::regex_match(topicName.begin(), topicName.end(),
                                                         std::regex(pubOption.topic_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         pubOption.topic_name, topicName, e.what());
                                 return false;
                             }
                         });

        if (findOptionItr != options_.pub_topics_options.end()) {
            shmEnabled = findOptionItr->shm_enabled;
        }

        namespace util = ibmw::common::util;
        std::string pattern = std::string("transport/") + util::UrlEncode(info.topic_name) + "/" +
                              util::UrlEncode(info.msg_type) + key_suffix_;

        if (!zenoh_bus_ptr_->RegisterPublisher(pattern, shmEnabled)) {
            return false;
        }
        zenoh_bus_ptr_->RecordDiscoveryEndpoint(ibmw::discovery::EndpointRole::kPublisher, info.topic_name,
                                                info.msg_type, pattern);

        shm_loan_sizes_.Set(pattern, shm_init_loan_size_);

        MW_INFO("Register publish type to zenoh transport, url: {}, shm_enabled: {}", pattern, shmEnabled);

        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool ZenohTransportDriver::OnMessage(const runtime::core::transport::MessageHandlerWrapper& messageHandler) noexcept
{
    try {
        MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

        const auto& info = messageHandler.info;
        namespace util = ibmw::common::util;

        std::string pattern = std::string("transport/") + util::UrlEncode(info.topic_name) + "/" +
                              util::UrlEncode(info.msg_type) + key_suffix_;

        auto findItr = message_handler_map_.find(pattern);
        if (findItr != message_handler_map_.end()) {
            findItr->second->AddMessageHandlerWrapper(&messageHandler);
            return true;
        }

        auto msgHandlerToolUniquePtr = std::make_unique<ibmw::runtime::core::transport::MessageHandlerTool>();
        msgHandlerToolUniquePtr->AddMessageHandlerWrapper(&messageHandler);

        auto* msgHandlerToolPtr = msgHandlerToolUniquePtr.get();

        auto handle = [this, topicName = info.topic_name, msgHandlerToolPtr](const z_loaned_sample_t* message) {
            try {
                auto ctxPtr = std::make_shared<ibmw::transport::Context>(
                    ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

                // todo(hj): avoid copy when use shm
                const z_loaned_bytes_t* payload = z_sample_payload(message);
                size_t serializedSize = z_bytes_len(payload);
                z_bytes_reader_t reader = z_bytes_get_reader(payload);
                std::vector<char> serializedData(serializedSize);

                // read data from payload
                serializedData.resize(
                    z_bytes_reader_read(&reader, reinterpret_cast<uint8_t*>(serializedData.data()), serializedSize));

                // The length prefix comes from the peer: validate it against the bytes actually received.
                auto frame = util::GetLengthPrefixedPayload(serializedData.data(), serializedData.size());
                util::ConstBufferOperator bufOper(frame.data(), frame.size());

                // get serialization type
                std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
                ctxPtr->SetSerializationType(serializationType);

                // get context meta
                size_t ctxNum = bufOper.GetUint8();
                for (size_t ii = 0; ii < ctxNum; ++ii) {
                    auto key = bufOper.GetString(util::BufferLenType::kUInt16);
                    auto val = bufOper.GetString(util::BufferLenType::kUInt16);
                    ctxPtr->SetMetaValue(key, val);
                }
                ctxPtr->SetMetaValue(IBMW_TRANSPORT_CONTEXT_KEY_DRIVER, Name());

                // get msg
                auto remainingBuf = bufOper.GetRemainingBuffer();

                msgHandlerToolPtr->DoMessageCallback(
                    ctxPtr, serializationType, static_cast<const void*>(remainingBuf.data()), remainingBuf.size());
            } catch (const std::exception& e) {
                MW_WARN_INTERVAL(1000, "Handle Zenoh transport msg failed, exception info: {}", e.what());
            } catch (...) {
                MW_WARN_INTERVAL(1000, "Handle Zenoh transport msg failed with an unknown exception.");
            }
        };

        if (!zenoh_bus_ptr_->RegisterSubscriber(pattern, std::move(handle))) {
            return false;
        }
        message_handler_map_.emplace(pattern, std::move(msgHandlerToolUniquePtr));
        zenoh_bus_ptr_->RecordDiscoveryEndpoint(ibmw::discovery::EndpointRole::kSubscriber, info.topic_name,
                                                info.msg_type, pattern);
        MW_INFO("Register subscribe type to zenoh transport, url: {}", pattern);
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

void ZenohTransportDriver::Send(runtime::core::transport::MessageFrame& msgWrapper) noexcept
{
    try {
        // checkout state
        MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

        namespace util = ibmw::common::util;
        const auto& info = msgWrapper.info;

        std::string zenohPubTopic = std::string("transport/") + util::UrlEncode(info.topic_name) + "/" +
                                    util::UrlEncode(info.msg_type) + key_suffix_;

        // find publisher with zenoh_pub_topic
        const auto& zenohPubCatalogPtr = zenoh_bus_ptr_->GetPublisherRegisterMap();
        auto zPubIter = zenohPubCatalogPtr.find(zenohPubTopic);
        if (zPubIter == zenohPubCatalogPtr.end()) {
            MW_ERROR("Url: {} is not registered!", zenohPubTopic);
            return;
        }

        // get serialization type
        auto publishTypeSupportRef = info.msg_type_support_ref;

        auto serializationType = msgWrapper.ctx_ref.GetSerializationType();
        if (serializationType.empty()) {
            serializationType = publishTypeSupportRef.DefaultSerializationType();
        }

        // get meta data
        auto [metaKeyValsArray, metaKeyValsArrayLen] = msgWrapper.ctx_ref.GetMetaKeyValsArray();
        MW_REQUIRE(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY <= MAX_UINT8_FIELD_VALUE,
                   "Too much context meta, require less than {}, but actually {}.", MAX_UINT8_FIELD_VALUE,
                   metaKeyValsArrayLen / META_STRINGS_PER_ENTRY);

        size_t contextMetaKvSize = 1;
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            contextMetaKvSize += (UINT16_LEN_PREFIX_SIZE + metaKeyValsArray[ii].len);
        }

        auto zPubCtxPtr = zPubIter->second;
        // shm_enabled
        if (zPubCtxPtr->shm_enabled) {
            unsigned char* zPubLoanedShmPtr = nullptr;
            std::shared_ptr<ibmw::util::BufferArrayView> bufferArrayCachePtr = nullptr;

            bool isShmLoanSizeEnough = true;
            bool isShmPoolSizeEnough = true;

            uint64_t msgSize = 0;
            ShmLoan loan;
            const uint64_t poolSize = zenoh_bus_ptr_->ShmPoolSize();

            do {
                // loan a new size shm (a loan that was too small is dropped)
                const uint64_t loanSize = shm_loan_sizes_.Get(zenohPubTopic, shm_init_loan_size_);
                zPubLoanedShmPtr =
                    loan.Alloc(z_loan(zenoh_bus_ptr_->shm_provider_), loanSize, zenoh_bus_ptr_->alignment_);

                // if shm pool is not enough, use net buffer instead
                if (zPubLoanedShmPtr == nullptr) {
                    isShmPoolSizeEnough = false;
                    break;
                }

                // write info pkg on loaned shm : the first FIXED_LEN bytes needs to write the length of pkg
                util::BufferOperator bufOper(reinterpret_cast<char*>(zPubLoanedShmPtr) + PKG_LEN_PREFIX_SIZE,
                                             loanSize - PKG_LEN_PREFIX_SIZE);

                // write serialization type on loaned shm
                bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

                // write context meta on loaned shm
                bufOper.SetUint8(static_cast<uint8_t>(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY));
                for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
                    bufOper.SetString(ibmw::util::ToStdStringView(metaKeyValsArray[ii]), util::BufferLenType::kUInt16);
                }
                auto typeAndCtxLen = 1 + serializationType.size() + contextMetaKvSize;

                // write msg on loaned shm: should start at the (FIXED_LEN + type_and_ctx_len)-th byte
                ibmw::util::ZenohBufferArrayAllocator zAllocator(
                    bufOper.GetRemainingSize(), zPubLoanedShmPtr + typeAndCtxLen + PKG_LEN_PREFIX_SIZE);
                if (bufferArrayCachePtr == nullptr) {
                    try {
                        auto result =
                            SerializeMsgSupportedZenoh(msgWrapper, serializationType,
                                                       ibmw::util::BufferArrayAllocatorRef(zAllocator.NativeHandle()));
                        msgSize = result.second;
                        bufferArrayCachePtr = result.first;
                        if (bufferArrayCachePtr == nullptr) {
                            // in this case means no cache is set, then do nomal serialization(if size is small will
                            // throw exception)
                            isShmLoanSizeEnough = true;
                        } else {
                            if (msgSize > bufOper.GetRemainingSize()) {
                                // in this case means the msg has serialization cache but the size is too large, then
                                // expand suitable size
                                isShmLoanSizeEnough = false;
                                if (!shm_loan_sizes_.Need(zenohPubTopic, msgSize + typeAndCtxLen + PKG_LEN_PREFIX_SIZE,
                                                          poolSize)) {
                                    isShmPoolSizeEnough = false;
                                    break;
                                }
                            } else {
                                // in this case means the msg has serialization cache and the size is suitable, then use
                                // cachema
                                isShmLoanSizeEnough = true;
                            }
                        }
                    } catch (const std::exception& e) {
                        if (!zAllocator.IsShmEnough()) {
                            // the shm is not enough, need to expand a double size (within the pool)
                            isShmLoanSizeEnough = false;
                            if (!shm_loan_sizes_.Grow(zenohPubTopic, loanSize, poolSize)) {
                                isShmPoolSizeEnough = false;
                                break;
                            }
                        } else {
                            MW_ERROR(
                                "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, "
                                "topic_name: {}, msg_type: {}, exception: {}",
                                serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type,
                                e.what());
                            return;
                        }
                    }
                } else {
                    // the cache was loaned its size (Need above): it fits now
                    isShmLoanSizeEnough = true;
                }
            } while (!isShmLoanSizeEnough);

            // too long for its length prefix: refused by the network path below
            const uint64_t dataSize = 1 + serializationType.size() + contextMetaKvSize + msgSize;
            if (isShmPoolSizeEnough && !FitsFrame(dataSize)) [[unlikely]] {
                isShmPoolSizeEnough = false;
            }

            if (isShmPoolSizeEnough) {
                // if has cache, the copy it to shm to replace the serialization
                if (bufferArrayCachePtr != nullptr) {
                    CopyBuffers(*bufferArrayCachePtr, zPubLoanedShmPtr + PKG_LEN_PREFIX_SIZE + contextMetaKvSize +
                                                          serializationType.size() + 1);

                    bufferArrayCachePtr = nullptr;
                }
                // write info pkg length on loaned shm
                util::SetBufFromUint32(reinterpret_cast<char*>(zPubLoanedShmPtr), dataSize);

                z_owned_bytes_t zPayload;
                loan.MoveTo(&zPayload);
                z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload), &zenoh_bus_ptr_->z_pub_options_);

                // collect shared memory whose reference counting is zero (defragment only when short)
                z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));

                MW_TRACE("Zenoh publish to '{}'", zenohPubTopic);

                return;
            }
            // the loan that did not fit (up to the whole pool) is collected now, not at the next shortage
            loan.Reset();
            z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));
            MW_WARN_INTERVAL(5000, "Zenoh Extension shm pool is not enough, use net buffer instead.");
        }

        // shm disabled
        // serialize msg
        auto bufferArrayViewPtr = ibmw::runtime::core::transport::SerializeMsgWithCache(msgWrapper, serializationType);
        MW_REQUIRE(bufferArrayViewPtr,
                   "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, topic_name: {}, "
                   "msg_type: {}",
                   serializationType, info.pkg_path, info.module_name, info.topic_name, info.msg_type);

        const auto* bufferArrayData = bufferArrayViewPtr->Data();
        const size_t bufferArrayLen = bufferArrayViewPtr->Size();
        size_t msgSize = bufferArrayViewPtr->BufferSize();

        const size_t dataSize = 1 + serializationType.size() + contextMetaKvSize + msgSize;
        MW_REQUIRE(FitsFrame(dataSize), "Zenoh message of {} bytes is too long, topic_name: {}", msgSize,
                   info.topic_name);
        const size_t pkgSize = dataSize + PKG_LEN_PREFIX_SIZE;

        // create buffer for serialization
        std::vector<char> serializedData(pkgSize);
        util::BufferOperator bufOper(serializedData.data(), pkgSize);

        // full data_size
        bufOper.SetUint32(dataSize);

        // full serialization_type
        bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

        // full context meta
        bufOper.SetUint8(static_cast<uint8_t>(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY));
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            bufOper.SetString(ibmw::util::ToStdStringView(metaKeyValsArray[ii]), util::BufferLenType::kUInt16);
        }

        // full msg
        for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
            bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
        }

        // publish
        z_owned_bytes_t zPayload;
        z_bytes_from_buf(&zPayload, reinterpret_cast<uint8_t*>(serializedData.data()), pkgSize, nullptr, nullptr);
        z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload), &zenoh_bus_ptr_->z_pub_options_);

        MW_TRACE("Zenoh publish to '{}'", zenohPubTopic);

        return;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

} // namespace ibmw::extensions::zenoh_extension
