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

#include <cstdio>
#include <unordered_set>

#include "c/service/rpc_handle_base.h"
#include "engine/service/service_driver_dispatcher.h"

namespace ibmw::runtime::core::service {

class ServiceAccess {
public:
    ServiceAccess(std::string_view pkgPath, std::string_view moduleName, ServiceDriverDispatcher& rpcDriverBus,
                  const std::unordered_set<std::string>& passedContextMetaKeys)
        : pkg_path_(pkgPath),
          module_name_(moduleName),
          service_driver_dispatcher_(rpcDriverBus),
          passed_context_meta_keys_(passedContextMetaKeys),
          base_(GenBase(this))
    {}

    ~ServiceAccess() = default;

    ServiceAccess(const ServiceAccess&) = delete;
    ServiceAccess& operator=(const ServiceAccess&) = delete;

    const ibmw_service_handle_base_t* NativeHandle() const { return &base_; }

private:
    bool RegisterServiceFunc(ibmw_string_view_t funcName, const void* customTypeSupportPtr,
                             const ibmw_type_support_base_t* reqTypeSupport,
                             const ibmw_type_support_base_t* rspTypeSupport, ibmw_function_base_t* serviceFunc) noexcept
    {
        return service_driver_dispatcher_.RegisterServiceFunc(
            RegisterServiceFuncAccessInfoWrapper{.pkg_path = pkg_path_,
                                                 .module_name = module_name_,
                                                 .func_name = funcName,
                                                 .custom_type_support_ptr = customTypeSupportPtr,
                                                 .req_type_support = reqTypeSupport,
                                                 .rsp_type_support = rspTypeSupport,
                                                 .service_func = serviceFunc});
    }

    bool RegisterClientFunc(ibmw_string_view_t funcName, const void* customTypeSupportPtr,
                            const ibmw_type_support_base_t* reqTypeSupport,
                            const ibmw_type_support_base_t* rspTypeSupport) noexcept
    {
        return service_driver_dispatcher_.RegisterClientFunc(
            RegisterClientFuncAccessInfoWrapper{.pkg_path = pkg_path_,
                                                .module_name = module_name_,
                                                .func_name = funcName,
                                                .custom_type_support_ptr = customTypeSupportPtr,
                                                .req_type_support = reqTypeSupport,
                                                .rsp_type_support = rspTypeSupport});
    }

    void Call(ibmw_string_view_t funcName, const ibmw_service_context_base_t* ctxPtr, const void* reqPtr, void* rspPtr,
              ibmw_function_base_t* callback) noexcept
    {
        // The dispatcher reports failures through the callback; this only guards
        // against allocation failure before it could take the callback over.
        try {
            service_driver_dispatcher_.Call(CallAccessInfoWrapper{.pkg_path = pkg_path_,
                                                                  .module_name = module_name_,
                                                                  .func_name = funcName,
                                                                  .ctx_ptr = ctxPtr,
                                                                  .req_ptr = reqPtr,
                                                                  .rsp_ptr = rspPtr,
                                                                  .callback = callback});
        } catch (...) {
            // Best effort: a failed write to stderr is not reported further.
            static_cast<void>(std::fprintf(stderr, "IBMW: service call setup failed before dispatch.\n"));
        }
    }

    void MergeServerContextToClientContext(const ibmw_service_context_base_t* serverCtxPtr,
                                           const ibmw_service_context_base_t* clientCtxPtr)
    {
        ibmw::rpc::ContextRef serverCtxRef(serverCtxPtr);
        ibmw::rpc::ContextRef clientCtxRef(clientCtxPtr);

        if (serverCtxRef.GetType() != ibmw_rpc_context_type_t::IBMW_RPC_SERVER_CONTEXT ||
            clientCtxRef.GetType() != ibmw_rpc_context_type_t::IBMW_RPC_CLIENT_CONTEXT) [[unlikely]] {
            MW_LOG_INTERVAL(1000, service_driver_dispatcher_.GetLogger(), ibmw::common::util::kLogLevelWarn,
                            "Service context merge skipped: expected server and client contexts, got types {} and {}.",
                            static_cast<int>(serverCtxRef.GetType()), static_cast<int>(clientCtxRef.GetType()));
            return;
        }

        for (const auto& key : passed_context_meta_keys_) {
            auto val = serverCtxRef.GetMetaValue(key);
            if (!val.empty()) {
                clientCtxRef.SetMetaValue(key, val);
            }
        }
    }

    static ibmw_service_handle_base_t GenBase(void* ctx)
    {
        return ibmw_service_handle_base_t{
            .struct_size = sizeof(ibmw_service_handle_base_t),
            .register_service_func = [](void* ctx, ibmw_string_view_t funcName, const void* customTypeSupportPtr,
                                        const ibmw_type_support_base_t* reqTypeSupport,
                                        const ibmw_type_support_base_t* rspTypeSupport,
                                        ibmw_function_base_t* serviceFunc) -> bool {
                return static_cast<ServiceAccess*>(ctx)->RegisterServiceFunc(
                    funcName, customTypeSupportPtr, reqTypeSupport, rspTypeSupport, serviceFunc);
            },
            .register_client_func = [](void* ctx, ibmw_string_view_t funcName, const void* customTypeSupportPtr,
                                       const ibmw_type_support_base_t* reqTypeSupport,
                                       const ibmw_type_support_base_t* rspTypeSupport) -> bool {
                return static_cast<ServiceAccess*>(ctx)->RegisterClientFunc(funcName, customTypeSupportPtr,
                                                                            reqTypeSupport, rspTypeSupport);
            },
            .call =
                [](void* ctx, ibmw_string_view_t funcName, const ibmw_service_context_base_t* ctxPtr,
                   const void* reqPtr, void* rspPtr, ibmw_function_base_t* callback) {
                    static_cast<ServiceAccess*>(ctx)->Call(funcName, ctxPtr, reqPtr, rspPtr, callback); //
                },
            .merge_server_context_to_client_context =
                [](void* ctx,                                         //
                   const ibmw_service_context_base_t* serverCtxPtr,   //
                   const ibmw_service_context_base_t* clientCtxPtr) { //
                    static_cast<ServiceAccess*>(ctx)->MergeServerContextToClientContext(serverCtxPtr, clientCtxPtr);
                },
            .ctx = ctx};
    }

private:
    const std::string pkg_path_;
    const std::string module_name_;

    ServiceDriverDispatcher& service_driver_dispatcher_;

    const std::unordered_set<std::string>& passed_context_meta_keys_;

    const ibmw_service_handle_base_t base_;
};

} // namespace ibmw::runtime::core::service
