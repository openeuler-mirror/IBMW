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

#include "zenoh_ext/zenoh_rpc_driver.h"

#include <chrono>
#include <thread>

#include "cpp/service/rpc_handle.h"

namespace {
// Byte size of the uint32 package length written at the start of every package (FIXED_LEN).
constexpr size_t PKG_LEN_PREFIX_SIZE = 4;
// Byte size of the uint32 request id and of the uint32 status code in a package.
constexpr size_t REQ_ID_SIZE = 4;
constexpr size_t STATUS_CODE_SIZE = 4;
// Largest value a uint8 length/count field in the package header can hold.
constexpr size_t MAX_UINT8_FIELD_VALUE = 255;
// Context meta is a flat array of key, value strings.
constexpr size_t META_STRINGS_PER_ENTRY = 2;
// Byte size of the uint16 length prefix written before each meta string.
constexpr size_t UINT16_LEN_PREFIX_SIZE = 2;
} // namespace

namespace YAML {
template <>
struct convert<ibmw::extensions::zenoh_extension::ZenohRpcDriver::Options> {
    using Options = ibmw::extensions::zenoh_extension::ZenohRpcDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["timeout_executor"] = rhs.timeout_executor;

        node["clients"] = YAML::Node();
        for (const auto& clientOptions : rhs.clients_options) {
            Node clientOptionsNode;
            clientOptionsNode["func_name"] = clientOptions.func_name;
            clientOptionsNode["shm_enabled"] = clientOptions.shm_enabled;
            node["clients"].push_back(clientOptionsNode);
        }

        node["servers"] = YAML::Node();
        for (const auto& serverOptions : rhs.servers_options) {
            Node serverOptionsNode;
            serverOptionsNode["func_name"] = serverOptions.func_name;
            serverOptionsNode["shm_enabled"] = serverOptions.shm_enabled;
            node["servers"].push_back(serverOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (node["timeout_executor"]) {
            rhs.timeout_executor = node["timeout_executor"].as<std::string>();
        }

        if (node["clients"] && node["clients"].IsSequence()) {
            for (const auto& clientOptionsNode : node["clients"]) {
                auto clientOptions = Options::ClientOptions{
                    .func_name = clientOptionsNode["func_name"].as<std::string>(),
                    .shm_enabled = clientOptionsNode["shm_enabled"].as<bool>(),
                };

                rhs.clients_options.emplace_back(std::move(clientOptions));
            }
        }

        if (node["servers"] && node["servers"].IsSequence()) {
            for (const auto& serverOptionsNode : node["servers"]) {
                auto serverOptions = Options::ServerOptions{
                    .func_name = serverOptionsNode["func_name"].as<std::string>(),
                    .shm_enabled = serverOptionsNode["shm_enabled"].as<bool>(),
                };

                rhs.servers_options.emplace_back(std::move(serverOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::extensions::zenoh_extension {

void ZenohRpcDriver::Initialize(YAML::Node optionsNode)
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::Init) == State::PreInit,
               "Zenoh Service driver can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    client_tool_ptr_ = std::make_unique<
        runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>>>();

    if (!options_.timeout_executor.empty()) {
        MW_REQUIRE(get_executor_func_, "Get executor function is not set before initialize.");

        auto timeoutExecutor = get_executor_func_(options_.timeout_executor);

        MW_REQUIRE(timeoutExecutor, "Get timeout executor '{}' failed.", options_.timeout_executor);

        client_tool_ptr_->RegisterTimeoutExecutor(timeoutExecutor);
        client_tool_ptr_->RegisterTimeoutHandle([](auto&& clientCallWrapperPtr) {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_TIMEOUT));
        });

        MW_TRACE("zenoh service driver enable the timeout function, use '{}' as timeout executor.",
                 options_.timeout_executor);
    } else {
        MW_TRACE("zenoh service driver does not enable the timeout function.");
    }
}

void ZenohRpcDriver::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::Start) == State::Init,
               "Method can only be called when state is 'Init'.");
    zenoh_bus_ptr_->Freeze();
    zenoh_bus_ptr_->StartServiceDiscovery(limit_domain_);
}

void ZenohRpcDriver::Shutdown()
{
    if (std::atomic_exchange(&state_, State::Shutdown) == State::Shutdown) {
        return;
    }

    zenoh_bus_ptr_->StopServiceDiscovery();
    // The handlers use this driver and its client tool: none may run once they are destroyed.
    // Servers go first: one waiting for an answer still gets it. So does a client
    // of an answer already being sent; later answers are dropped, their clients time out.
    auto unregister = [this](std::string_view prefix) {
        for (const auto& keyexpr : sub_keyexprs_) {
            if (keyexpr.starts_with(prefix)) {
                zenoh_bus_ptr_->UnregisterSubscriber(keyexpr);
            }
        }
    };
    unregister("req/");
    CloseReplyGate();
    unregister("rsp/");
    // client_tool_ptr_ stays until destruction: a Call() past its state check
    // still reaches it. Calls still waiting then get their result from the destructor.
}

void ZenohRpcDriver::CloseReplyGate()
{
    reply_gate_->closed.store(true);
    // The caller of a shutdown from a bus callback keeps the driver until its answers ended.
    if (ZenohBus::InCallback()) [[unlikely]] {
        MW_WARN("Zenoh RPC shutdown from a bus callback: not waiting for running answers.");
        return;
    }
    auto warnAt = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (reply_gate_->running.load() != 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (std::chrono::steady_clock::now() >= warnAt) {
            MW_WARN("Zenoh RPC shutdown: still waiting for {} running answer(s).", reply_gate_->running.load());
            warnAt += std::chrono::seconds(5);
        }
    }
}

ZenohRpcDriver::~ZenohRpcDriver()
{
    ZenohRpcDriver::Shutdown();
    if (!client_tool_ptr_) {
        return;
    }
    client_tool_ptr_->AbandonAll([](auto&& clientCallWrapperPtr) {
        CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
    });
}

bool ZenohRpcDriver::RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::Init) {
            MW_ERROR("Service func can only be registered when state is 'Init'.");
            return false;
        }

        namespace util = ibmw::common::util;
        const auto& info = serviceFuncWrapper.info;

        bool shmEnabled = false;

        auto findOptionItr =
            std::find_if(options_.servers_options.begin(), options_.servers_options.end(),
                         [funcName = info.func_name](const Options::ServerOptions& serverOption) {
                             try {
                                 auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                                 return std::regex_match(funcName.begin(), funcName.end(),
                                                         std::regex(serverOption.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(realFuncName.begin(), realFuncName.end(),
                                                         std::regex(serverOption.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         serverOption.func_name, funcName, e.what());
                                 return false;
                             }
                         });

        if (findOptionItr != options_.servers_options.end()) {
            shmEnabled = findOptionItr->shm_enabled;
        }

        std::string pattern =
            std::string("ibmw_rpc/") + util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name)) + key_suffix_;

        auto handle = [this, &serviceFuncWrapper, pattern](const z_loaned_sample_t* message) {
            // The subscriber is live from registration on. Before Start other
            // publishers are still being registered and the answer could not be
            // looked up safely: the request is dropped, the client times out.
            if (state_.load() != State::Start) [[unlikely]] {
                return;
            }
            try {
                // create service invoke wrapper
                auto serviceInvokeWrapperPtr = std::make_shared<runtime::core::service::ServiceMessageFrame>(
                    runtime::core::service::ServiceMessageFrame{.info = serviceFuncWrapper.info});
                const auto& info = serviceInvokeWrapperPtr->info;

                // create ctx
                auto ctxPtr = std::make_shared<ibmw::rpc::Context>(ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT);
                serviceInvokeWrapperPtr->ctx_ref = ctxPtr;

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

                // deserialize type
                std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
                ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE, serializationType);

                // The answer key is the registered one: a request naming another
                // function would get its answer onto that function's answer key.
                if (bufOper.GetString(util::BufferLenType::kUInt8) != pattern) [[unlikely]] {
                    MW_WARN_INTERVAL(5000, "Drop zenoh rpc request for '{}': it names another answer key.",
                                     info.func_name);
                    return;
                }
                char reqIdBuf[REQ_ID_SIZE];
                bufOper.GetBuffer(reqIdBuf, REQ_ID_SIZE);

                size_t ctxNum = bufOper.GetUint8();
                for (size_t ii = 0; ii < ctxNum; ++ii) {
                    auto key = bufOper.GetString(util::BufferLenType::kUInt16);
                    auto val = bufOper.GetString(util::BufferLenType::kUInt16);
                    ctxPtr->SetMetaValue(key, val);
                }
                ctxPtr->SetFunctionName(info.func_name);
                ctxPtr->SetMetaValue(IBMW_RPC_CONTEXT_KEY_DRIVER, Name());

                // deserialize msg
                auto remainingBuf = bufOper.GetRemainingBuffer();
                ibmw_buffer_view_t bufferView{.data = remainingBuf.data(), .len = remainingBuf.size()};

                ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

                std::shared_ptr<void> serviceReqPtr = info.req_type_support_ref.CreateSharedPtr();
                serviceInvokeWrapperPtr->req_ptr = serviceReqPtr.get();

                bool deserializeRet =
                    info.req_type_support_ref.Deserialize(serializationType, bufferArrayView, serviceReqPtr.get());

                MW_REQUIRE(deserializeRet, "Zenoh req deserialize failed.");

                // create service rsp
                std::shared_ptr<void> serviceRspPtr = info.rsp_type_support_ref.CreateSharedPtr();
                serviceInvokeWrapperPtr->rsp_ptr = serviceRspPtr.get();

                // set callback
                serviceInvokeWrapperPtr->callback = [this, replyGate = reply_gate_, serviceInvokeWrapperPtr, ctxPtr,
                                                     serviceReqPtr, serviceRspPtr,
                                                     serializationType{std::move(serializationType)}, pattern,
                                                     reqIdBuf](ibmw::rpc::Status status) {
                    const ReplyPass pass(*replyGate);
                    if (!pass.Open()) [[unlikely]] {
                        return;
                    }

                    if (!status.OK()) [[unlikely]] {
                        ReturnRspWithStatusCode(pattern, serializationType, reqIdBuf, status.Code());
                        return;
                    }

                    std::string nodePubTopic = "rsp/" + pattern;

                    // find node's publisher with pattern
                    const auto& zenohPubCatalogPtr = zenoh_bus_ptr_->GetPublisherRegisterMap();
                    auto zNodePubIter = zenohPubCatalogPtr.find(nodePubTopic);
                    if (zNodePubIter == zenohPubCatalogPtr.end()) [[unlikely]] {
                        MW_ERROR("Can not find publisher with pattern: {}", pattern);
                        return;
                    }

                    auto zPubCtxPtr = zNodePubIter->second;

                    // shm enabled
                    if (zPubCtxPtr->shm_enabled) {
                        unsigned char* zPubLoanedShmPtr = nullptr;
                        std::shared_ptr<ibmw::util::BufferArrayView> bufferArrayCachePtr = nullptr;

                        bool isShmLoanSizeEnough = true;
                        bool isShmPoolSizeEnough = true;

                        uint64_t msgSize = 0;
                        uint64_t headerLen = 0;
                        ShmLoan loan;
                        const uint64_t poolSize = zenoh_bus_ptr_->ShmPoolSize();

                        do {
                            // loan a new size shm (a loan that was too small is dropped)
                            const uint64_t loanSize = shm_loan_sizes_.Get(nodePubTopic, shm_init_loan_size_);
                            zPubLoanedShmPtr =
                                loan.Alloc(z_loan(zenoh_bus_ptr_->shm_provider_), loanSize, zenoh_bus_ptr_->alignment_);

                            // if shm pool is not enough, use net buffer instead
                            if (zPubLoanedShmPtr == nullptr) {
                                isShmPoolSizeEnough = false;
                                break;
                            }

                            // write info pkg on loaned shm : the first FIXED_LEN bytes needs to write the length of pkg
                            util::BufferOperator bufOper(
                                reinterpret_cast<char*>(zPubLoanedShmPtr) + PKG_LEN_PREFIX_SIZE,
                                loanSize - PKG_LEN_PREFIX_SIZE);

                            // write serialization type on loaned shm
                            bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

                            // write req id on loaned shm
                            bufOper.SetBuffer(reqIdBuf, sizeof(reqIdBuf));

                            // write an zero on loaned shm
                            bufOper.SetUint32(0);

                            headerLen = 1 + serializationType.size() + REQ_ID_SIZE + STATUS_CODE_SIZE;

                            // write msg on loaned shm: should start at the (FIXED_LEN + header_len)-th byte
                            ibmw::util::ZenohBufferArrayAllocator zAllocator(
                                bufOper.GetRemainingSize(), zPubLoanedShmPtr + headerLen + PKG_LEN_PREFIX_SIZE);

                            if (bufferArrayCachePtr == nullptr) {
                                try {
                                    auto result = SerializeRspSupportedZenoh(
                                        *serviceInvokeWrapperPtr, serializationType,
                                        ibmw::util::BufferArrayAllocatorRef(zAllocator.NativeHandle()));
                                    msgSize = result.second;
                                    bufferArrayCachePtr = result.first;
                                    if (bufferArrayCachePtr == nullptr) {
                                        // in this case means no cache is set, then do nomal serialization(if size is
                                        // small will throw exception)
                                        isShmLoanSizeEnough = true;
                                    } else {
                                        if (msgSize > bufOper.GetRemainingSize()) {
                                            // in this case means the msg has serialization cache but the size is too
                                            // large, then expand suitable size
                                            isShmLoanSizeEnough = false;
                                            if (!shm_loan_sizes_.Need(
                                                    nodePubTopic, uint64_t{PKG_LEN_PREFIX_SIZE} + headerLen + msgSize,
                                                    poolSize)) {
                                                isShmPoolSizeEnough = false;
                                                break;
                                            }
                                        } else {
                                            // in this case means the msg has serialization cache and the size is
                                            // suitable, then use cachema
                                            isShmLoanSizeEnough = true;
                                        }
                                    }
                                } catch (const std::exception& e) {
                                    if (!zAllocator.IsShmEnough()) {
                                        // the shm is not enough, need to expand a double size (within the pool)
                                        isShmLoanSizeEnough = false;
                                        if (!shm_loan_sizes_.Grow(nodePubTopic, loanSize, poolSize)) {
                                            isShmPoolSizeEnough = false;
                                            break;
                                        }
                                    } else {
                                        MW_ERROR(
                                            "Msg serialization failed, serialization_type {}, pattern: {}, exception: "
                                            "{}",
                                            serializationType, pattern, e.what());
                                        return;
                                    }
                                }
                            } else {
                                // the cache was loaned its size (Need above): it fits now
                                isShmLoanSizeEnough = true;
                            }
                        } while (!isShmLoanSizeEnough);

                        // too long for its length prefix: refused by the network path below
                        if (isShmPoolSizeEnough && !FitsFrame(headerLen + msgSize)) [[unlikely]] {
                            isShmPoolSizeEnough = false;
                        }

                        if (isShmPoolSizeEnough) {
                            // if has cache, the copy it to shm to replace the serialization
                            if (bufferArrayCachePtr != nullptr) {
                                CopyBuffers(*bufferArrayCachePtr, zPubLoanedShmPtr + PKG_LEN_PREFIX_SIZE + headerLen);

                                bufferArrayCachePtr = nullptr;
                            }

                            // write the frame length (header + msg) on loaned shm, like the non-shm path
                            util::SetBufFromUint32(reinterpret_cast<char*>(zPubLoanedShmPtr), headerLen + msgSize);

                            z_owned_bytes_t zPayload;
                            loan.MoveTo(&zPayload);
                            z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload),
                                            &zenoh_bus_ptr_->z_pub_options_);

                            // collect shared memory whose reference counting is zero (defragment only when short)
                            z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));

                            MW_TRACE("Zenoh Invoke req  with '{}'", pattern);
                            return;
                        }
                        // the loan that did not fit (up to the whole pool) is collected now, not at the next shortage
                        loan.Reset();
                        z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));
                        MW_WARN_INTERVAL(5000, "Zenoh Extension shm pool is not enough, use net buffer instead.");
                    }

                    // shm disabled
                    // serivice rsp serialize
                    auto bufferArrayViewPtr = ibmw::runtime::core::service::TrySerializeRspWithCache(
                        *serviceInvokeWrapperPtr, serializationType);
                    if (!bufferArrayViewPtr) [[unlikely]] {
                        ReturnRspWithStatusCode(pattern, serializationType, reqIdBuf,
                                                IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED);

                        return;
                    }
                    const auto* bufferArrayData = bufferArrayViewPtr->Data();
                    const size_t bufferArrayLen = bufferArrayViewPtr->Size();
                    size_t rspSize = bufferArrayViewPtr->BufferSize();

                    size_t zDataSize = 1 + serializationType.size() + REQ_ID_SIZE + STATUS_CODE_SIZE + rspSize;
                    if (!FitsFrame(zDataSize)) [[unlikely]] {
                        MW_ERROR("Zenoh rpc answer of {} bytes is too long, pattern: {}", rspSize, pattern);
                        ReturnRspWithStatusCode(pattern, serializationType, reqIdBuf,
                                                IBMW_RPC_STATUS_SVR_SERIALIZATION_FAILED);
                        return;
                    }
                    size_t pkgSize = zDataSize + PKG_LEN_PREFIX_SIZE;

                    // get buf to store data
                    std::vector<char> msgBufVec(pkgSize);
                    util::BufferOperator bufOper(msgBufVec.data(), pkgSize);

                    // full data_size
                    bufOper.SetUint32(zDataSize);

                    // full serialize type
                    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

                    // full req_id
                    bufOper.SetBuffer(reqIdBuf, sizeof(reqIdBuf));

                    // full an 0
                    bufOper.SetUint32(0);

                    // full rsp_size
                    for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
                        bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
                    }

                    // server send rsp
                    z_owned_bytes_t zPayload;
                    z_bytes_from_buf(&zPayload, reinterpret_cast<uint8_t*>(msgBufVec.data()), pkgSize, nullptr,
                                     nullptr);
                    z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload), &zenoh_bus_ptr_->z_pub_options_);
                };
                // call service
                serviceFuncWrapper.service_func(serviceInvokeWrapperPtr);
            } catch (const std::exception& e) {
                MW_WARN("Handle zenoh rpc msg failed, exception info: {}", e.what());
            }
        };
        shm_loan_sizes_.Set("rsp/" + pattern, shm_init_loan_size_);
        const std::string requestKey = "req/" + pattern;
        // A function registered again keeps its first server (RegisterRpcNode
        // declares nothing then); only a node this call declares is undone below.
        // This driver is the only RPC user of its bus.
        const bool declaredHere = !sub_keyexprs_.contains(requestKey);
        if (!zenoh_bus_ptr_->RegisterRpcNode(pattern, std::move(handle), "server", shmEnabled)) {
            return false;
        }
        try {
            sub_keyexprs_.insert(requestKey);
            zenoh_bus_ptr_->RecordService(info.func_name, info.req_type_support_ref.TypeName(),
                                          info.rsp_type_support_ref.TypeName());
        } catch (...) {
            // A failed registration serves nothing: undeclare its node again. Its
            // answer publisher stays until the bus shuts down; nothing sends on it.
            if (declaredHere) {
                zenoh_bus_ptr_->UnregisterSubscriber(requestKey);
                sub_keyexprs_.erase(requestKey);
            }
            throw;
        }
        return true;
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
}

bool ZenohRpcDriver::RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept
{
    try {
        if (state_.load() != State::Init) {
            MW_ERROR("Client func can only be registered when state is 'Init'.");
            return false;
        }

        namespace util = ibmw::common::util;

        const auto& info = clientFuncWrapper.info;

        bool shmEnabled = false;
        auto findOptionItr =
            std::find_if(options_.clients_options.begin(), options_.clients_options.end(),
                         [funcName = info.func_name](const Options::ClientOptions& clientOption) {
                             try {
                                 auto realFuncName = std::string(rpc::GetFuncNameWithoutPrefix(funcName));
                                 return std::regex_match(funcName.begin(), funcName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript)) ||
                                        std::regex_match(realFuncName.begin(), realFuncName.end(),
                                                         std::regex(clientOption.func_name, std::regex::ECMAScript));
                             } catch (const std::exception& e) {
                                 MW_WARN("Regex get exception, expr: {}, string: {}, exception info: {}",
                                         clientOption.func_name, funcName, e.what());
                                 return false;
                             }
                         });

        if (findOptionItr != options_.clients_options.end()) {
            shmEnabled = findOptionItr->shm_enabled;
        }

        std::string pattern =
            std::string("ibmw_rpc/") + util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name)) + key_suffix_;
        auto handle = [this, func = std::string(rpc::GetFuncNameWithoutPrefix(info.func_name))](
                          const z_loaned_sample_t* message) {
            std::shared_ptr<runtime::core::service::ServiceMessageFrame> clientCallWrapperPtr;
            try {
                // read data
                const z_loaned_bytes_t* payload = z_sample_payload(message);
                size_t serializedSize = z_bytes_len(payload);
                z_bytes_reader_t reader = z_bytes_get_reader(payload);
                std::vector<char> serializedData(serializedSize);

                serializedData.resize(
                    z_bytes_reader_read(&reader, reinterpret_cast<uint8_t*>(serializedData.data()), serializedSize));

                // The length prefix comes from the peer: validate it against the bytes actually received.
                auto frame = util::GetLengthPrefixedPayload(serializedData.data(), serializedData.size());
                util::ConstBufferOperator bufOper(frame.data(), frame.size());

                std::string serializationType(bufOper.GetString(util::BufferLenType::kUInt8));
                uint32_t reqId = bufOper.GetUint32();
                uint32_t code = bufOper.GetUint32();

                // Only an answer on the key of the called function completes the call.
                auto msgRecorder = client_tool_ptr_->GetRecordIf(reqId, [&func](const auto& record) {
                    return rpc::GetFuncNameWithoutPrefix(record->info.func_name) == func;
                });
                if (!msgRecorder) [[unlikely]] {
                    // can't find recorder, which means timeout
                    MW_TRACE("Can not get req id {} from recorder.", reqId);
                    return;
                }

                // find record
                clientCallWrapperPtr = std::move(*msgRecorder);

                if (code) [[unlikely]] {
                    CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(code));
                    return;
                }

                const auto& info = clientCallWrapperPtr->info;

                // client rsp deserialize
                auto remainingBuf = bufOper.GetRemainingBuffer();
                ibmw_buffer_view_t bufferView{.data = remainingBuf.data(), .len = remainingBuf.size()};

                ibmw_buffer_array_view_t bufferArrayView{.data = &bufferView, .len = 1};

                bool deserializeRet = info.rsp_type_support_ref.Deserialize(serializationType, bufferArrayView,
                                                                            clientCallWrapperPtr->rsp_ptr);

                if (!deserializeRet) {
                    // deserialize failed
                    CallResultCallback(*clientCallWrapperPtr,
                                       ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DESERIALIZATION_FAILED));
                    return;
                }

                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_OK));
                return;
            } catch (const std::exception& e) {
                MW_WARN("Handle zenoh rpc msg failed, exception info: {}", e.what());
            }

            if (clientCallWrapperPtr) {
                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            }
        };

        shm_loan_sizes_.Set("req/" + pattern, shm_init_loan_size_);
        if (!zenoh_bus_ptr_->RegisterRpcNode(pattern, std::move(handle), "client", shmEnabled)) {
            return false;
        }
        sub_keyexprs_.insert("rsp/" + pattern);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
        return false;
    }
    return true;
}

bool ZenohRpcDriver::IsClientReady(std::string_view, std::string_view function) const noexcept
{
    try {
        if (state_.load() != State::Start) {
            return false;
        }
        const auto key =
            "req/ibmw_rpc/" + common::util::UrlEncode(rpc::GetFuncNameWithoutPrefix(function)) + key_suffix_;
        const auto& publishers = zenoh_bus_ptr_->GetPublisherRegisterMap();
        const auto publisher = publishers.find(key);
        if (publisher == publishers.end()) {
            return false;
        }
        zc_matching_status_t status{};
        return zc_publisher_get_matching_status(z_loan(publisher->second->z_pub), &status) == 0 && status.matching;
    } catch (...) {
        return false;
    }
}

void ZenohRpcDriver::Call(
    const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept
{
    try {
        if (state_.load() != State::Start) [[unlikely]] {
            MW_WARN("Method can only be called when state is 'Start'.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        namespace util = ibmw::common::util;
        const auto& info = clientCallWrapperPtr->info;

        std::string pattern =
            std::string("ibmw_rpc/") + util::UrlEncode(rpc::GetFuncNameWithoutPrefix(info.func_name)) + key_suffix_;

        std::string nodePubTopic = "req/" + pattern;

        // find node's publisher with pattern
        const auto& zenohPubCatalogPtr = zenoh_bus_ptr_->GetPublisherRegisterMap();
        auto zNodePubIter = zenohPubCatalogPtr.find(nodePubTopic);
        if (zNodePubIter == zenohPubCatalogPtr.end()) [[unlikely]] {
            MW_ERROR("Can not find publisher with pattern: {}", pattern);
            return;
        }

        auto zPubCtxPtr = zNodePubIter->second;

        // get req id
        uint32_t curReqId = req_id_++;

        // get serialization type
        auto serializationType = clientCallWrapperPtr->ctx_ref.GetMetaValue(IBMW_RPC_CONTEXT_KEY_SERIALIZATION_TYPE);

        if (serializationType.size() > MAX_UINT8_FIELD_VALUE) [[unlikely]] {
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
            return;
        }

        // get meta data
        auto [metaKeyValsArray, metaKeyValsArrayLen] = clientCallWrapperPtr->ctx_ref.GetMetaKeyValsArray();
        if (metaKeyValsArrayLen / META_STRINGS_PER_ENTRY > MAX_UINT8_FIELD_VALUE) [[unlikely]] {
            MW_WARN("Too much context meta, require less than {}, but actually {}.", MAX_UINT8_FIELD_VALUE,
                    metaKeyValsArrayLen / META_STRINGS_PER_ENTRY);
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        size_t contextMetaKvSize = 1;
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            contextMetaKvSize += (UINT16_LEN_PREFIX_SIZE + metaKeyValsArray[ii].len);
        }

        auto timeout = clientCallWrapperPtr->ctx_ref.Timeout();
        auto recordPtr = clientCallWrapperPtr;

        // record this req with timeout
        bool ret = client_tool_ptr_->Record(curReqId, timeout, std::move(recordPtr));
        if (!ret) [[unlikely]] {
            ret = client_tool_ptr_->RetryRecord(curReqId, timeout, clientCallWrapperPtr, [this] { return req_id_++; });
        }

        if (!ret) [[unlikely]] {
            MW_ERROR("Failed to record msg.");
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR));
            return;
        }

        // shm enabled
        if (zPubCtxPtr->shm_enabled) {
            unsigned char* zPubLoanedShmPtr = nullptr;
            std::shared_ptr<ibmw::util::BufferArrayView> bufferArrayCachePtr = nullptr;

            bool isShmLoanSizeEnough = true;
            bool isShmPoolSizeEnough = true;

            uint64_t msgSize = 0;
            uint64_t headerLen = 0;
            ShmLoan loan;
            const uint64_t poolSize = zenoh_bus_ptr_->ShmPoolSize();

            do {
                // loan a new size shm (a loan that was too small is dropped)
                const uint64_t loanSize = shm_loan_sizes_.Get(nodePubTopic, shm_init_loan_size_);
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

                // write pattern on loaned shm
                bufOper.SetString(pattern, util::BufferLenType::kUInt8);

                // write req id on loaned shm
                bufOper.SetUint32(curReqId);

                // write context meta on loaned shm
                bufOper.SetUint8(static_cast<uint8_t>(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY));
                for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
                    bufOper.SetString(ibmw::util::ToStdStringView(metaKeyValsArray[ii]), util::BufferLenType::kUInt16);
                }

                headerLen = 1 + serializationType.size() + 1 + pattern.size() + REQ_ID_SIZE + contextMetaKvSize;

                // write msg on loaned shm: should start at the (FIXED_LEN + header_len)-th byte
                ibmw::util::ZenohBufferArrayAllocator zAllocator(bufOper.GetRemainingSize(),
                                                                 zPubLoanedShmPtr + headerLen + PKG_LEN_PREFIX_SIZE);

                if (bufferArrayCachePtr == nullptr) {
                    try {
                        auto result =
                            SerializeReqSupportedZenoh(*clientCallWrapperPtr, serializationType,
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
                                if (!shm_loan_sizes_.Need(
                                        nodePubTopic, uint64_t{PKG_LEN_PREFIX_SIZE} + headerLen + msgSize, poolSize)) {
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
                            if (!shm_loan_sizes_.Grow(nodePubTopic, loanSize, poolSize)) {
                                isShmPoolSizeEnough = false;
                                break;
                            }
                        } else {
                            MW_ERROR(
                                "Msg serialization failed, serialization_type {}, pkg_path: {}, module_name: {}, "
                                "func_name: {}, exception: {}",
                                serializationType, info.pkg_path, info.module_name, info.func_name, e.what());
                            return;
                        }
                    }
                } else {
                    // the cache was loaned its size (Need above): it fits now
                    isShmLoanSizeEnough = true;
                }
            } while (!isShmLoanSizeEnough);

            // too long for its length prefix: refused by the network path below
            if (isShmPoolSizeEnough && !FitsFrame(headerLen + msgSize)) [[unlikely]] {
                isShmPoolSizeEnough = false;
            }

            if (isShmPoolSizeEnough) {
                // if has cache, the copy it to shm to replace the serialization
                if (bufferArrayCachePtr != nullptr) {
                    CopyBuffers(*bufferArrayCachePtr, zPubLoanedShmPtr + PKG_LEN_PREFIX_SIZE + headerLen);

                    bufferArrayCachePtr = nullptr;
                }

                // write the frame length (header + msg) on loaned shm, like the non-shm path
                util::SetBufFromUint32(reinterpret_cast<char*>(zPubLoanedShmPtr), headerLen + msgSize);

                z_owned_bytes_t zPayload;
                loan.MoveTo(&zPayload);
                z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload), &zenoh_bus_ptr_->z_pub_options_);

                // collect shared memory whose reference counting is zero (defragment only when short)
                z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));

                MW_TRACE("Zenoh Invoke req  with '{}'", pattern);
                return;
            }
            // the loan that did not fit (up to the whole pool) is collected now, not at the next shortage
            loan.Reset();
            z_shm_provider_garbage_collect(z_loan(zenoh_bus_ptr_->shm_provider_));
            MW_WARN_INTERVAL(5000, "Zenoh Extension shm pool is not enough, use net buffer instead.");
        }

        // shm disabled
        // client req serialize
        auto bufferArrayViewPtr =
            ibmw::runtime::core::service::TrySerializeReqWithCache(*clientCallWrapperPtr, serializationType);
        if (!bufferArrayViewPtr) [[unlikely]] {
            // serialize failed
            CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
            return;
        }

        const auto* bufferArrayData = bufferArrayViewPtr->Data();
        const size_t bufferArrayLen = bufferArrayViewPtr->Size();
        size_t reqSize = bufferArrayViewPtr->BufferSize();

        // padding zenoh pkg (serialization_type + pattern +  req_id + context_meta + req)
        size_t zDataSize =
            1 + serializationType.size() + 1 + pattern.size() + REQ_ID_SIZE + contextMetaKvSize + reqSize;
        if (!FitsFrame(zDataSize)) [[unlikely]] {
            MW_ERROR("Zenoh rpc request of {} bytes is too long, func_name: {}", reqSize, info.func_name);
            // Taking the record releases the cached request and races no timeout.
            if (client_tool_ptr_->GetRecord(curReqId)) {
                CallResultCallback(*clientCallWrapperPtr, ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_SERIALIZATION_FAILED));
            }
            return;
        }

        size_t pkgSize = zDataSize + PKG_LEN_PREFIX_SIZE;
        // create buffer for serialization
        std::vector<char> msgBufVec(pkgSize);
        util::BufferOperator bufOper(msgBufVec.data(), pkgSize);

        // full data_size
        bufOper.SetUint32(zDataSize);

        // full serialization_type
        bufOper.SetString(serializationType, util::BufferLenType::kUInt8);

        // full pattern
        bufOper.SetString(pattern, util::BufferLenType::kUInt8);

        // full req id
        bufOper.SetUint32(curReqId);

        // full context meta
        bufOper.SetUint8(static_cast<uint8_t>(metaKeyValsArrayLen / META_STRINGS_PER_ENTRY));
        for (size_t ii = 0; ii < metaKeyValsArrayLen; ++ii) {
            bufOper.SetString(ibmw::util::ToStdStringView(metaKeyValsArray[ii]), util::BufferLenType::kUInt16);
        }

        // full client req
        for (size_t ii = 0; ii < bufferArrayLen; ++ii) {
            bufOper.SetBuffer(static_cast<const char*>(bufferArrayData[ii].data), bufferArrayData[ii].len);
        }

        // send req
        z_owned_bytes_t zPayload;
        z_bytes_from_buf(&zPayload, reinterpret_cast<uint8_t*>(msgBufVec.data()), pkgSize, nullptr, nullptr);
        z_publisher_put(z_loan(zPubCtxPtr->z_pub), z_move(zPayload), &zenoh_bus_ptr_->z_pub_options_);
    } catch (const std::exception& e) {
        MW_ERROR("{}", e.what());
    }
}

void ZenohRpcDriver::RegisterGetExecutorFunc(
    const std::function<ibmw::executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::PreInit, "Method can only be called when state is 'PreInit'.");
    get_executor_func_ = getExecutorFunc;
}

void ZenohRpcDriver::ReturnRspWithStatusCode(const std::string& pattern, std::string_view serializationType,
                                             const char* reqIdBuf, uint32_t code)
{
    namespace util = ibmw::common::util;

    const uint32_t dataSize = 1 + serializationType.size() + REQ_ID_SIZE + STATUS_CODE_SIZE;
    const size_t pkgSize = PKG_LEN_PREFIX_SIZE + dataSize;
    std::vector<char> msgBufVec(pkgSize);
    util::BufferOperator bufOper(msgBufVec.data(), msgBufVec.size());

    // Error responses use the same length-prefixed frame as successful replies.
    bufOper.SetUint32(dataSize);
    bufOper.SetString(serializationType, util::BufferLenType::kUInt8);
    bufOper.SetBuffer(reqIdBuf, REQ_ID_SIZE);
    bufOper.SetUint32(code);

    zenoh_bus_ptr_->Send("rsp/" + pattern, msgBufVec.data(), pkgSize);
}

} // namespace ibmw::extensions::zenoh_extension
