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
#include <optional>
#include <unordered_set>

#include "engine/service/service_driver.h"
#include "engine/rpc_client_tool.h"
#include "base/log_util.h"

namespace ibmw::runtime::core::service {

class InProcessServiceDriver : public ServiceDriver {
public:
    struct Options {
        std::string timeout_executor;
    };

    enum class State : uint32_t {
        kPreInit,
        kInit,
        kStart,
        kShutdown,
    };

public:
    InProcessServiceDriver() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~InProcessServiceDriver() override = default;

    std::string_view Name() const noexcept override { return "local"; }

    void Initialize(YAML::Node optionsNode) override;
    void Start() override;
    void Shutdown() override;

    const Options& GetOptions() const { return options_; }
    State GetState() const { return state_.load(); }

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& loggerPtr) { logger_ptr_ = loggerPtr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    void SetServiceCatalog(const ServiceCatalog* serviceCatalogPtr) noexcept override
    {
        service_catalog_ptr_ = serviceCatalogPtr;
    }

    bool RegisterServiceFunc(const ServiceFuncWrapper& serviceFuncWrapper) noexcept override;
    bool RegisterClientFunc(const ClientFuncWrapper& clientFuncWrapper) noexcept override;
    void Call(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr) noexcept override;

    void RegisterGetExecutorFunc(const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc);

private:
    Options options_;
    std::atomic<State> state_ = State::kPreInit;
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    const ServiceCatalog* service_catalog_ptr_ = nullptr;

    std::function<executor::ExecutorHandle(std::string_view)> get_executor_func_;

    std::atomic_uint32_t req_id_ = 0;

    // What the server-side result callbacks need. Shared by the driver and every
    // pending callback (instead of capturing `this`), so a server that answers
    // after Shutdown() or after the driver is destroyed touches no freed memory.
    struct CallbackContext {
        std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr;
        util::RpcClientTool<std::shared_ptr<ServiceMessageFrame>> client_tool;

        const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr; }

        void OnDirectResult(uint32_t reqId, ibmw::rpc::Status status);
        void OnSerializedResult(uint32_t curReqId, const std::weak_ptr<ServiceMessageFrame>& serviceInvokeWeak,
                                const std::string& serializationType, ibmw::rpc::Status status);
    };
    std::shared_ptr<CallbackContext> cb_ctx_ptr_;

    using ServiceFuncIndexMap =
        std::unordered_map<std::string_view,                                          // func_name
                           std::unordered_map<std::string_view,                       // lib_path
                                              std::unordered_set<std::string_view>>>; // module_name
    ServiceFuncIndexMap service_func_register_index_;

    // Each returns the failure status, or nothing when the target was found.
    std::optional<uint32_t> ResolveServiceTarget(const ServiceMessageFrame& clientCall,
                                                 std::string_view& servicePkgPath, std::string_view& serviceModuleName);
    std::optional<uint32_t> SelectServiceModule(const ServiceFuncIndexMap::mapped_type& pkgIndex,
                                                std::string_view funcName, std::string_view toAddr,
                                                std::string_view& servicePkgPath, std::string_view& serviceModuleName);
    std::optional<uint32_t> CheckServicePkg(const ServiceFuncIndexMap::mapped_type& pkgIndex, std::string_view funcName,
                                            std::string_view toAddr, std::string_view servicePkgPath,
                                            std::string_view& serviceModuleName);
    // Logs a warning when nothing matches.
    const ServiceFuncWrapper* FindServiceFunc(std::string_view funcName, std::string_view servicePkgPath,
                                              std::string_view serviceModuleName) const;
    std::shared_ptr<ServiceMessageFrame> CreateServerFrame(const ServiceFuncWrapper& serviceFuncWrapper,
                                                           const ServiceMessageFrame& clientCall,
                                                           std::shared_ptr<ibmw::rpc::Context>& ctxPtr);
    // Reports the failure to the client itself when the call cannot be recorded.
    bool RecordCall(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                    std::optional<uint32_t>& recordedReqId);
    void InvokeDirect(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                      const ServiceFuncWrapper& serviceFuncWrapper,
                      const std::shared_ptr<ServiceMessageFrame>& serviceInvokeWrapperPtr,
                      const std::shared_ptr<ibmw::rpc::Context>& ctxPtr, std::optional<uint32_t>& recordedReqId);
    // Fails the call; once it is recorded, only if this claims the record first.
    void FailCall(ServiceMessageFrame& clientCall, const std::optional<uint32_t>& recordedReqId,
                  uint32_t code) noexcept;
    // Returns the status to fail the recorded call with.
    std::optional<uint32_t> InvokeSerialized(const std::shared_ptr<ServiceMessageFrame>& clientCallWrapperPtr,
                                             const ServiceFuncWrapper& serviceFuncWrapper,
                                             const std::shared_ptr<ServiceMessageFrame>& serviceInvokeWrapperPtr,
                                             const std::shared_ptr<ibmw::rpc::Context>& ctxPtr,
                                             std::optional<uint32_t>& recordedReqId);
};

} // namespace ibmw::runtime::core::service
