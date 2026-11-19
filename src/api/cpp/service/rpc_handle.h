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
#include <coroutine>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>

#include "c/service/rpc_handle_base.h"
#include "cpp/co/thread_ctx_scope.h"
#include "cpp/context/details/thread_context.h"
#include "cpp/service/rpc_co_filter.h"
#include "cpp/util/function.h"
#include "cpp/util/string.h"

#define IBMW_RPC_AWAIT_SUSPEND_NOINLINE __attribute__((noinline))

namespace ibmw::rpc {

using ServiceCallback = ibmw::util::Function<ibmw_function_service_callback_ops_t>;
using ClientCallback = ibmw::util::Function<ibmw_function_client_callback_ops_t>;
using ServiceFunc = ibmw::util::Function<ibmw_function_service_func_ops_t>;

inline std::string GetFullFuncName(std::string_view rpcType, std::string_view serviceName, std::string_view funcName)
{
    // Length of the ":/" and "/" separators appended below.
    constexpr size_t separatorLength = 3;
    std::string fullName;

    fullName.reserve(rpcType.size() + serviceName.size() + funcName.size() + separatorLength);
    fullName.append(rpcType).append(":/").append(serviceName).append("/").append(funcName);

    return fullName;
}

inline std::string_view GetFuncNameWithoutPrefix(std::string_view funcName)
{
    auto pos = funcName.find(":/");
    if (pos != std::string_view::npos) {
        return funcName.substr(pos + 1);
    }

    return funcName;
}

class ServiceBase {
    friend class ServiceRef;

public:
    ServiceBase(std::string_view rpcType, std::string_view serviceName) : rpc_type_(rpcType), service_name_(serviceName)
    {}
    virtual ~ServiceBase() = default;

    ServiceBase(const ServiceBase&) = delete;
    ServiceBase& operator=(const ServiceBase&) = delete;

    void SetServiceName(std::string_view serviceName) { service_name_ = serviceName; }

    std::string_view RpcType() const { return rpc_type_; }

    std::string_view ServiceName() const { return service_name_; }

    void RegisterServiceFunc(std::string_view funcName, const void* customTypeSupportPtr,
                             const ibmw_type_support_base_t* reqTypeSupport,
                             const ibmw_type_support_base_t* rspTypeSupport, ibmw::rpc::ServiceFunc&& serviceFunc)
    {
        service_func_wrapper_vec_.emplace_back(ServiceFuncWrapper{.func_name = std::string(funcName),
                                                                  .custom_type_support_ptr = customTypeSupportPtr,
                                                                  .req_type_support = reqTypeSupport,
                                                                  .rsp_type_support = rspTypeSupport,
                                                                  .service_func = std::move(serviceFunc)});
    }

protected:
    std::string rpc_type_;
    std::string service_name_;

    struct ServiceFuncWrapper {
        std::string func_name;
        const void* custom_type_support_ptr;
        const ibmw_type_support_base_t* req_type_support;
        const ibmw_type_support_base_t* rsp_type_support;
        ibmw::rpc::ServiceFunc service_func;
    };

    std::vector<ServiceFuncWrapper> service_func_wrapper_vec_;
};

class CoServiceBase : public ServiceBase {
public:
    CoServiceBase(std::string_view rpcType, std::string_view serviceName) : ServiceBase(rpcType, serviceName) {}
    virtual ~CoServiceBase() = default;

    template <typename T>
        requires std::constructible_from<CoRpcFilter, T>
    void RegisterFilter(T&& filter)
    {
        filter_mgr_.RegisterFilter((T&&)filter);
    }

    auto& GetFilterBus() { return filter_mgr_; }

protected:
    CoFilterBus filter_mgr_;
};

class ServiceRef {
public:
    ServiceRef() = default;
    explicit ServiceRef(const ibmw_service_handle_base_t* basePtr) : base_ptr_(basePtr) {}
    ~ServiceRef() = default;

    explicit operator bool() const { return (base_ptr_ != nullptr); }

    const ibmw_service_handle_base_t* NativeHandle() const { return base_ptr_; }

    /**
     * @brief Register service
     *
     * @param servicePtr
     * @return Register result
     */
    bool RegisterService(ServiceBase* servicePtr)
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        MW_ASSERT(servicePtr, "Service pointer is null.");

        bool ret = true;

        for (auto& item : servicePtr->service_func_wrapper_vec_) {
            std::string fullFuncName =
                GetFullFuncName(servicePtr->rpc_type_, servicePtr->service_name_, item.func_name);

            ret &= base_ptr_->register_service_func(base_ptr_->ctx, ibmw::util::ToIbmwStringView(fullFuncName),
                                                    item.custom_type_support_ptr, item.req_type_support,
                                                    item.rsp_type_support, item.service_func.NativeHandle());
        }

        return ret;
    }

    /**
     * @brief Register service with specific name
     *
     * @param serviceName
     * @param servicePtr
     * @return Register result
     */
    bool RegisterService(std::string_view serviceName, ServiceBase* servicePtr)
    {
        MW_ASSERT(servicePtr, "Service pointer is null.");

        servicePtr->SetServiceName(serviceName);

        return RegisterService(servicePtr);
    }

    /**
     * @brief Register client func
     *
     * @param fullFuncName
     * @param customTypeSupportPtr
     * @param reqTypeSupport
     * @param rspTypeSupport
     * @return Register result
     */
    bool RegisterClientFunc(std::string_view fullFuncName, const void* customTypeSupportPtr,
                            const ibmw_type_support_base_t* reqTypeSupport,
                            const ibmw_type_support_base_t* rspTypeSupport)
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        return base_ptr_->register_client_func(base_ptr_->ctx, ibmw::util::ToIbmwStringView(fullFuncName),
                                               customTypeSupportPtr, reqTypeSupport, rspTypeSupport);
    }

    bool RegisterClientFunc(std::string_view rpcType, std::string_view serviceName, std::string_view funcName,
                            const void* customTypeSupportPtr, const ibmw_type_support_base_t* reqTypeSupport,
                            const ibmw_type_support_base_t* rspTypeSupport)
    {
        return RegisterClientFunc(GetFullFuncName(rpcType, serviceName, funcName), customTypeSupportPtr, reqTypeSupport,
                                  rspTypeSupport);
    }

    void Call(std::string_view fullFuncName, ContextRef ctxRef, const void* reqPtr, void* rspPtr,
              ibmw::rpc::ClientCallback&& callback)
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        base_ptr_->call(base_ptr_->ctx, ibmw::util::ToIbmwStringView(fullFuncName), ctxRef.NativeHandle(), reqPtr,
                        rspPtr, callback.NativeHandle());
    }

    void Call(std::string_view rpcType, std::string_view serviceName, std::string_view funcName, ContextRef ctxRef,
              const void* reqPtr, void* rspPtr, ibmw::rpc::ClientCallback&& callback)
    {
        Call(GetFullFuncName(rpcType, serviceName, funcName), ctxRef, reqPtr, rspPtr, std::move(callback));
    }

    void MergeServerContextToClientContext(const ContextRef serverCtxRef, ContextRef clientCtxRef) const
    {
        MW_ASSERT(base_ptr_, "Reference is null.");
        base_ptr_->merge_server_context_to_client_context(base_ptr_->ctx, serverCtxRef.NativeHandle(),
                                                          clientCtxRef.NativeHandle());
    }

private:
    const ibmw_service_handle_base_t* base_ptr_ = nullptr;
};

class AccessBase {
public:
    AccessBase(ServiceRef serviceRef, std::string_view rpcType, std::string_view serviceName)
        : service_ref_(serviceRef), rpc_type_(rpcType), service_name_(serviceName)
    {}
    virtual ~AccessBase() = default;

    AccessBase(const AccessBase&) = delete;
    AccessBase& operator=(const AccessBase&) = delete;

    void SetServiceName(std::string_view serviceName) { service_name_ = serviceName; }

    std::string_view RpcType() const { return rpc_type_; }

    std::string_view ServiceName() const { return service_name_; }

    std::shared_ptr<Context> NewContextSharedPtr(ContextRef ctxRef = ContextRef()) const
    {
        auto resultCtx = default_ctx_ptr_ ? std::make_shared<Context>(*default_ctx_ptr_) : std::make_shared<Context>();
        if (ctxRef) {
            service_ref_.MergeServerContextToClientContext(ctxRef, resultCtx);
        }

        return resultCtx;
    }

    void SetDefaultContextSharedPtr(const std::shared_ptr<Context>& ctxPtr) { default_ctx_ptr_ = ctxPtr; }

    std::shared_ptr<Context> GetDefaultContextSharedPtr() const { return default_ctx_ptr_; }

protected:
    ServiceRef service_ref_;
    std::string rpc_type_;
    std::string service_name_;
    std::shared_ptr<Context> default_ctx_ptr_;
};

namespace details {
// Shared + set-once completion for blocking RPC calls: a provider that completes
// twice (or after the caller has returned) must neither terminate in the
// noexcept invoker nor touch a dead stack promise.
struct SyncCallResult {
    std::promise<ibmw::rpc::Status> promise;
    std::future<ibmw::rpc::Status> future = promise.get_future();
    std::atomic_flag done = ATOMIC_FLAG_INIT;

    void Set(ibmw::rpc::Status st)
    {
        if (!done.test_and_set(std::memory_order_acq_rel)) {
            promise.set_value(st);
        }
    }
    ibmw::rpc::Status Get() { return future.get(); }
};
} // namespace details

class SyncAccessBase : public AccessBase {
public:
    SyncAccessBase(ServiceRef serviceRef, std::string_view rpcType, std::string_view serviceName)
        : AccessBase(serviceRef, rpcType, serviceName)
    {}
    virtual ~SyncAccessBase() = default;

protected:
    template <class ReqType, class RspType>
    ibmw::rpc::Status Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef, const ReqType& req,
                           RspType& rsp)
    {
        auto result = std::make_shared<details::SyncCallResult>();
        auto onDone = [result](uint32_t code) { result->Set(ibmw::rpc::Status(code)); };

        if (ctxRef) {
            ctxRef.SetFunctionName(fullFuncName);
            service_ref_.Call(fullFuncName, ctxRef, &req, &rsp, std::move(onDone));
            return result->Get();
        }

        auto ctxPtr = NewContextSharedPtr();
        ctxPtr->SetFunctionName(fullFuncName);
        service_ref_.Call(fullFuncName, *ctxPtr, &req, &rsp, std::move(onDone));
        return result->Get();
    }
};

// NOTE: req/rsp are passed to the provider by address. With the reference
// overloads of AsyncAccessBase and FutureAccessBase the caller must keep both
// alive until the callback runs / the future becomes ready. The shared_ptr
// overloads keep them alive until the provider drops its completion callback;
// a null req or rsp completes with IBMW_RPC_STATUS_CLI_UNKNOWN.
class AsyncAccessBase : public AccessBase {
public:
    AsyncAccessBase(ServiceRef serviceRef, std::string_view rpcType, std::string_view serviceName)
        : AccessBase(serviceRef, rpcType, serviceName)
    {}
    virtual ~AsyncAccessBase() = default;

protected:
    template <class ReqType, class RspType>
    void Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef, const ReqType& req, RspType& rsp,
              std::function<void(ibmw::rpc::Status)>&& callback)
    {
        if (ctxRef) {
            ctxRef.SetFunctionName(fullFuncName);

            service_ref_.Call(fullFuncName, ctxRef, &req, &rsp,
                              [callback{std::move(callback)}](uint32_t code) { callback(ibmw::rpc::Status(code)); });

            return;
        }

        auto ctxPtr = NewContextSharedPtr();
        ctxPtr->SetFunctionName(fullFuncName);

        service_ref_.Call(fullFuncName, *ctxPtr, &req, &rsp, [ctxPtr, callback{std::move(callback)}](uint32_t code) {
            callback(ibmw::rpc::Status(code));
        });
    }

    template <class ReqType, class RspType>
    void Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef, std::shared_ptr<const ReqType> req,
              std::shared_ptr<RspType> rsp, std::function<void(ibmw::rpc::Status)>&& callback)
    {
        if (!req || !rsp) [[unlikely]] {
            callback(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
            return;
        }
        const ReqType& reqRef = *req;
        RspType& rspRef = *rsp;
        Call(fullFuncName, ctxRef, reqRef, rspRef,
             [req{std::move(req)}, rsp{std::move(rsp)}, callback{std::move(callback)}](ibmw::rpc::Status status) {
                 callback(status);
             });
    }
};

class FutureAccessBase : public AccessBase {
public:
    FutureAccessBase(ServiceRef serviceRef, std::string_view rpcType, std::string_view serviceName)
        : AccessBase(serviceRef, rpcType, serviceName)
    {}
    virtual ~FutureAccessBase() = default;

protected:
    template <class ReqType, class RspType>
    std::future<ibmw::rpc::Status> Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef, const ReqType& req,
                                        RspType& rsp)
    {
        std::promise<ibmw::rpc::Status> statusPromise;
        std::future<ibmw::rpc::Status> statusFuture = statusPromise.get_future();

        if (ctxRef) {
            ctxRef.SetFunctionName(fullFuncName);

            service_ref_.Call(fullFuncName, ctxRef, &req, &rsp,
                              [statusPromise{std::move(statusPromise)}, done = false](uint32_t code) mutable {
                                  if (std::exchange(done, true)) {
                                      return; // ignore duplicate completion
                                  }
                                  statusPromise.set_value(ibmw::rpc::Status(code));
                              });

            return statusFuture;
        }

        auto ctxPtr = NewContextSharedPtr();
        ctxPtr->SetFunctionName(fullFuncName);

        service_ref_.Call(fullFuncName, *ctxPtr, &req, &rsp,
                          [ctxPtr, statusPromise{std::move(statusPromise)}, done = false](uint32_t code) mutable {
                              if (std::exchange(done, true)) {
                                  return; // ignore duplicate completion
                              }
                              statusPromise.set_value(ibmw::rpc::Status(code));
                          });

        return statusFuture;
    }

    template <class ReqType, class RspType>
    std::future<ibmw::rpc::Status> Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef,
                                        std::shared_ptr<const ReqType> req, std::shared_ptr<RspType> rsp)
    {
        std::promise<ibmw::rpc::Status> statusPromise;
        std::future<ibmw::rpc::Status> statusFuture = statusPromise.get_future();
        if (!req || !rsp) [[unlikely]] {
            statusPromise.set_value(ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_UNKNOWN));
            return statusFuture;
        }

        std::shared_ptr<Context> ctxPtr;
        if (ctxRef) {
            ctxRef.SetFunctionName(fullFuncName);
        } else {
            ctxPtr = NewContextSharedPtr();
            ctxPtr->SetFunctionName(fullFuncName);
            ctxRef = ibmw::rpc::ContextRef(*ctxPtr);
        }

        const void* reqPtr = req.get();
        void* rspPtr = rsp.get();
        service_ref_.Call(fullFuncName, ctxRef, reqPtr, rspPtr,
                          [ctxPtr{std::move(ctxPtr)}, req{std::move(req)}, rsp{std::move(rsp)},
                           statusPromise{std::move(statusPromise)}, done = false](uint32_t code) mutable {
                              if (std::exchange(done, true)) {
                                  return; // ignore duplicate completion
                              }
                              statusPromise.set_value(ibmw::rpc::Status(code));
                          });

        return statusFuture;
    }
};

class CoAccessBase : public AccessBase {
public:
    CoAccessBase(ServiceRef serviceRef, std::string_view rpcType, std::string_view serviceName)
        : AccessBase(serviceRef, rpcType, serviceName)
    {}
    virtual ~CoAccessBase() = default;

    template <typename T>
        requires std::constructible_from<CoRpcFilter, T>
    void RegisterFilter(T&& filter)
    {
        filter_mgr_.RegisterFilter((T&&)filter);
    }

    auto& GetFilterBus() { return filter_mgr_; }

protected:
    // Deliberately not an aggregate. GCC 11/12 destroy the members of an
    // aggregate-initialized temporary twice when it is the operand of co_await
    // (`co_await CallAwaitable{.x = ...}`): the shared_ptr members were released
    // twice, a heap use-after-free on every coroutine RPC call. A user-declared
    // constructor makes `co_await CallAwaitable(...)` / `{...}` safe on every
    // compiler (see selfdev/coro/README.md, "Rules for awaiters").
    struct CallAwaitable {
        CallAwaitable(ibmw::rpc::ServiceRef serviceRefIn, std::shared_ptr<const std::string> fullFuncNameIn,
                      ibmw::rpc::ContextRef ctxRefIn, std::shared_ptr<Context> ctxOwnerIn,
                      ibmw::executor::ExecutorHandle resumeExeIn, const void* reqPtrIn, void* rspPtrIn)
            : service_ref(std::move(serviceRefIn)),
              full_func_name(std::move(fullFuncNameIn)),
              ctx_ref(ctxRefIn),
              ctx_owner(std::move(ctxOwnerIn)),
              resume_exe(std::move(resumeExeIn)),
              req_ptr(reqPtrIn),
              rsp_ptr(rspPtrIn)
        {}

        ibmw::rpc::ServiceRef service_ref;
        std::shared_ptr<const std::string> full_func_name;
        ibmw::rpc::ContextRef ctx_ref;
        std::shared_ptr<Context> ctx_owner;
        ibmw::executor::ExecutorHandle resume_exe;
        const void* req_ptr;
        void* rsp_ptr;

        ibmw::rpc::Status status;

        // Owned by the completion callback. Resumes the caller exactly once: with
        // the provider's code, or with CLI_DRIVER_INTERNAL_ERROR when every copy
        // of the callback is destroyed without being called (a lost answer would
        // otherwise leak the suspended coroutine frame).
        struct Resumer {
            Resumer(CallAwaitable* awaitableIn, std::coroutine_handle<> handleIn,
                    ibmw::executor::ExecutorHandle resumeExeIn)
                : awaitable(awaitableIn), handle(handleIn), resume_exe(std::move(resumeExeIn))
            {}

            CallAwaitable* awaitable;
            std::coroutine_handle<> handle;
            ibmw::executor::ExecutorHandle resume_exe;
            std::atomic<bool> completed{false};

            void Complete(uint32_t code)
            {
                if (completed.exchange(true, std::memory_order_acq_rel)) {
                    return;
                }
                // The coroutine is suspended until the dispatched task resumes it.
                awaitable->status = ibmw::rpc::Status(code);
                resume_exe.Dispatch([handle{handle}, exe{resume_exe}]() {
                    // Resume with g_thread_ctx.exe set to the calling executor, as
                    // co::IbmwExecutor's resumers do, so code after co_await (for
                    // example the next RPC call, which takes its resume executor from
                    // there) sees it; the worker's own context is restored afterwards.
                    ibmw::co::details::ThreadCtxScope scope(exe);
                    handle.resume();
                });
            }

            ~Resumer()
            {
                try {
                    Complete(IBMW_RPC_STATUS_CLI_DRIVER_INTERNAL_ERROR);
                } catch (...) {
                    // A destructor must not throw; the call is left without a result.
                }
            }
        };

        // Off an executor thread there is nowhere to resume: fail without suspending.
        bool await_ready() noexcept
        {
            if (resume_exe) [[likely]] {
                return false;
            }
            status = ibmw::rpc::Status(IBMW_RPC_STATUS_CLI_INVALID_CONTEXT);
            return true;
        }

        // Once Call() has the callback, the coroutine may be resumed and its
        // frame (which holds *this) destroyed on another thread. So everything
        // used from there on is a local copy, and the function is kept out of
        // line: Clang (before 19) may otherwise place the locals of an inlined
        // await_suspend in the coroutine frame, where their destructors would
        // run on freed memory.
        IBMW_RPC_AWAIT_SUSPEND_NOINLINE void await_suspend(std::coroutine_handle<> h)
        {
            auto serviceRefCopy = service_ref;
            auto fullFuncNameCopy = full_func_name;
            auto ctxRefCopy = ctx_ref;
            auto reqPtrCopy = req_ptr;
            auto rspPtrCopy = rsp_ptr;

            auto resumer = std::make_shared<Resumer>(this, h, resume_exe);
            serviceRefCopy.Call(*fullFuncNameCopy, ctxRefCopy, reqPtrCopy, rspPtrCopy,
                                [resumer{std::move(resumer)}](uint32_t code) { resumer->Complete(code); });
        }

        auto await_resume() noexcept { return status; }
    };
    // Regression guard for the GCC 11/12 double destruction above: removing the
    // constructor (making it an aggregate again) must not compile.
    static_assert(!std::is_aggregate_v<CallAwaitable>,
                  "CallAwaitable must not be an aggregate (GCC co_await double-destroy)");

    struct CallHandle {
        ibmw::rpc::ServiceRef service_ref;
        std::shared_ptr<const std::string> full_func_name;
        std::shared_ptr<Context> ctx_owner;
        ibmw::executor::ExecutorHandle resume_exe;

        ibmw::co::Task<ibmw::rpc::Status> operator()(ibmw::rpc::ContextRef ctxRef, const void* reqPtr, void* rspPtr)
        {
            auto serviceRefKeep = service_ref;
            auto fullFuncNameKeep = full_func_name;
            auto ctxOwnerKeep = ctx_owner;
            auto resumeExeKeep = resume_exe;

            co_return co_await CallAwaitable(serviceRefKeep, fullFuncNameKeep, ctxRef, ctxOwnerKeep, resumeExeKeep,
                                             reqPtr, rspPtr);
        }
    };

    template <class ReqType, class RspType>
    ibmw::co::Task<ibmw::rpc::Status> Call(std::string_view fullFuncName, ibmw::rpc::ContextRef ctxRef,
                                           const ReqType& req, RspType& rsp)
    {
        auto ownedFullFuncName = std::make_shared<const std::string>(fullFuncName);
        std::shared_ptr<Context> ctxOwner;
        ibmw::rpc::ContextRef effectiveCtxRef = ctxRef;

        if (effectiveCtxRef) {
            effectiveCtxRef.SetFunctionName(fullFuncName);
        } else {
            ctxOwner = NewContextSharedPtr();
            ctxOwner->SetFunctionName(fullFuncName);
            effectiveCtxRef = *ctxOwner;
        }

        auto h = std::make_shared<ibmw::rpc::CoRpcHandle>(
            CallHandle{.service_ref = service_ref_,
                       .full_func_name = ownedFullFuncName,
                       .ctx_owner = ctxOwner,
                       .resume_exe = ibmw::context::details::g_thread_ctx.exe});

        co_return co_await filter_mgr_.InvokeRpc(std::move(h), effectiveCtxRef, static_cast<const void*>(&req),
                                                 static_cast<void*>(&rsp));
    }

protected:
    CoFilterBus filter_mgr_;
};

template <class AccessType>
bool RegisterClientFunc(ServiceRef serviceRef)
{
    return AccessType::RegisterClientFunc(serviceRef);
}

template <class AccessType>
bool RegisterClientFunc(ServiceRef serviceRef, std::string_view serviceName)
{
    return AccessType::RegisterClientFunc(serviceRef, serviceName);
}

} // namespace ibmw::rpc
