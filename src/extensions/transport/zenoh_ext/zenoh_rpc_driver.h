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

#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <unordered_set>

#include "cpp/service/rpc_status.h"
#include "cpp/util/type_support.h"
#include "engine/service/service_driver.h"
#include "extension_api/ibmw_service_client_readiness.h"
#include "engine/service/service_driver_tools.h"
#include "engine/rpc_client_tool.h"
#include "base/buffer_util.h"
#include "base/url_encode.h"
#include "zenoh.h"
#include "zenoh_ext/key_expr.h"
#include "zenoh_ext/shm_publish.h"
#include "zenoh_ext/util.h"
#include "zenoh_ext/zenoh_buffer_array_allocator.h"
#include "zenoh_ext/zenoh_bus.h"

namespace ibmw::extensions::zenoh_extension {
class ZenohRpcDriver : public runtime::core::service::ServiceDriver, public ibmw::extension::ServiceClientReadinessV1 {
public:
    struct Options {
        std::string timeout_executor;
        struct ClientOptions {
            std::string func_name;
            bool shm_enabled = false;
        };
        std::vector<ClientOptions> clients_options;

        struct ServerOptions {
            std::string func_name;
            bool shm_enabled = false;
        };
        std::vector<ServerOptions> servers_options;
    };

public:
    ZenohRpcDriver(std::shared_ptr<ZenohBus>& zenohBusPtr, const std::string& limitDomain)
        : zenoh_bus_ptr_(zenohBusPtr),
          limit_domain_(NormalizeLimitDomain(limitDomain)),
          key_suffix_(LimitDomainKeySuffix(limit_domain_))
    {}
    ~ZenohRpcDriver();

    std::string_view Name() const noexcept override { return "zenoh"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;
    bool IsClientReady(std::string_view module, std::string_view function) const noexcept override;

    bool RegisterServiceFunc(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper) noexcept override;
    bool RegisterClientFunc(const runtime::core::service::ClientFuncWrapper& clientFuncWrapper) noexcept override;
    void Call(
        const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr) noexcept override;

    void RegisterGetExecutorFunc(const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

private:
    // What a request frame carries before the request itself.
    struct RequestHeader {
        std::string_view serialization_type;
        std::string_view pattern;
        uint32_t req_id;
        const ibmw_string_view_t* meta;
        size_t meta_len;
        size_t meta_size; // bytes of the context meta, with its count
    };

    static size_t WriteRequestHeader(ibmw::common::util::BufferOperator& bufOper, const RequestHeader& header);
    void HandleServiceRequest(const runtime::core::service::ServiceFuncWrapper& serviceFuncWrapper,
                              const std::string& pattern, const z_loaned_sample_t* message);
    void ReplyServiceResult(ibmw::rpc::Status status, runtime::core::service::ServiceMessageFrame& serviceFrame,
                            const std::string& serializationType, const std::string& pattern, const char* reqIdBuf);
    void ReplyOverNetwork(const z_owned_publisher_t& publisher,
                          runtime::core::service::ServiceMessageFrame& serviceFrame,
                          const std::string& serializationType, const std::string& pattern, const char* reqIdBuf);
    void HandleClientReply(const std::string& func, const z_loaned_sample_t* message);
    bool RecordCall(const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                    uint32_t& curReqId);
    static bool CallFieldsFit(runtime::core::service::ServiceMessageFrame& clientCall, size_t serializationTypeSize,
                              size_t metaKeyValsArrayLen);
    ShmSendResult CallFromShm(const z_owned_publisher_t& publisher, const std::string& nodePubTopic,
                              runtime::core::service::ServiceMessageFrame& clientCall, const RequestHeader& header);
    void CallOverNetwork(const z_owned_publisher_t& publisher,
                         const std::shared_ptr<runtime::core::service::ServiceMessageFrame>& clientCallWrapperPtr,
                         const RequestHeader& header);
    void ReturnRspWithStatusCode(const std::string& pattern, std::string_view serializationType, const char* reqIdBuf,
                                 uint32_t code);

    // Shared with the answer callbacks, which a service function may keep past
    // the driver: a closed gate tells them not to touch it.
    struct ReplyGate {
        std::atomic<bool> closed{false};
        std::atomic<int> running{0};
    };

    // Held while an answer uses the driver. Pairs with CloseReplyGate(): either
    // it sees this answer or the answer sees the closed flag.
    class ReplyPass {
    public:
        explicit ReplyPass(ReplyGate& gate) noexcept : gate_(gate) { gate_.running.fetch_add(1); }
        ~ReplyPass() { gate_.running.fetch_sub(1); }
        ReplyPass(const ReplyPass&) = delete;
        ReplyPass& operator=(const ReplyPass&) = delete;

        bool Open() const noexcept { return !gate_.closed.load(); }

    private:
        ReplyGate& gate_;
    };

    void CloseReplyGate();

    enum class State : uint32_t {
        PreInit,
        Init,
        Start,
        Shutdown,
    };

    Options options_;
    std::atomic<State> state_ = State::PreInit;

    std::function<executor::ExecutorHandle(std::string_view)> get_executor_func_;

    std::atomic_uint32_t req_id_{runtime::core::util::RandomReqIdStart()};

    std::shared_ptr<ZenohBus> zenoh_bus_ptr_;
    std::string limit_domain_;
    std::string key_suffix_;

    std::unique_ptr<runtime::core::util::RpcClientTool<std::shared_ptr<runtime::core::service::ServiceMessageFrame>>>
        client_tool_ptr_;

    std::shared_ptr<ReplyGate> reply_gate_ = std::make_shared<ReplyGate>();

    ShmLoanSizes shm_loan_sizes_;
    std::unordered_set<std::string> sub_keyexprs_; // bus subscribers of the handlers, removed by Shutdown

    uint64_t shm_init_loan_size_ = 1024;
};

} // namespace ibmw::extensions::zenoh_extension
