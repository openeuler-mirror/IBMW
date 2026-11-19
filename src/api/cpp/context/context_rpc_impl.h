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

// Implementation of the RPC client and server operations of Context. Included by cpp/context/context.h only,
// after the declarations of Context, OpCli and OpSrv; include that header instead.

#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace ibmw::context {

// Context CreateClient for service client class
template <class TServiceClient>
inline TServiceClient Context::CreateClient(std::string_view serviceName, ibmw::common::util::SourceLocation loc)
{
    TServiceClient client;
    client.Init(shared_from_this(), std::string(serviceName));
    return client;
}

template <class Q, class P, concepts::RawClient<Q, P> TClient>
res::Client<Q, P> OpCli::Init(std::string_view serviceName, TClient&& client)
{
    RpcResource rpcCtx;

    rpcCtx.call_f = Context::Client<Q, P>(
        [client = std::move(client)](ibmw::rpc::ContextRef ctx, const Q& q, P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_return co_await client(ctx, q, p);
        });

    rpcCtx.func_name = std::string(serviceName);

    const size_t idx = ctx_.rpc_resources_.emplace_back(std::move(rpcCtx));

    res::Client<Q, P> res;
    res.name_ = std::string(serviceName);
    res.idx_ = idx;
    res.context_id_ = ctx_.id_;

    return res;
}

template <class Q, class P>
co::Task<ibmw::rpc::Status> OpCli::Call(const res::Service<Q, P>& srv, const Q& q, P& p)
{
    return Call(srv, ibmw::rpc::ContextRef(), q, p);
}

template <class Q, class P>
co::Task<ibmw::rpc::Status> OpCli::Call(const res::Service<Q, P>& srv, ibmw::rpc::ContextRef ctx, const Q& q, P& p)
{
    details::GetCurrentContext(loc_)->LetMe();
    auto& rpcCtx = ctx_.GetRpcResource(srv, loc_);
    co_return co_await std::any_cast<
        std::function<ibmw::co::Task<ibmw::rpc::Status>(ibmw::rpc::ContextRef, const Q&, P&)>&>(rpcCtx.call_f)(ctx, q,
                                                                                                               p);
}

template <class TServiceServer>
std::shared_ptr<TServiceServer> Context::CreateServer(std::string_view serviceName,
                                                      ibmw::common::util::SourceLocation loc)
{
    auto server = std::make_shared<TServiceServer>();
    server->Init(shared_from_this(), std::string(serviceName));
    return server;
}

// OpSrv::Init implementation
template <class Q, class P>
res::Service<Q, P> OpSrv::Init(std::string_view serviceName)
{
    RpcResource rpcCtx;
    rpcCtx.func_name = std::string(serviceName);

    const size_t idx = ctx_.rpc_resources_.emplace_back(std::move(rpcCtx));

    res::Service<Q, P> res;
    res.name_ = std::string(serviceName);
    res.idx_ = idx;
    res.context_id_ = ctx_.id_;

    return res;
}

// OpSrv::ServeInline implementation
template <class Q, class P, concepts::SupportedServer<Q, P> TServer>
void OpSrv::ServeInline(const res::Service<Q, P>& srv, TServer server)
{
    auto& rpcCtx = ctx_.GetRpcResource(srv, loc_);

    auto standardizedServer = StandardizeServer<Q, P, TServer>(std::move(server));
    rpcCtx.serve_f =
        Context::Server<Q, P>([serverFunc = std::move(standardizedServer), ctxPtr = ctx_.weak_from_this()](
                                  ibmw::rpc::ContextRef rpcCtx, const Q& q, P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            if (auto ctx = ctxPtr.lock()) {
                ctx->LetMe();
                co_return co_await serverFunc(rpcCtx, q, p);
            }
            co_return ibmw::rpc::Status(IBMW_RPC_STATUS_SVR_NOT_READY);
        });
}

// OpSrv::ServeOn implementation
template <class Q, class P, concepts::SupportedServer<Q, P> TServer>
void OpSrv::ServeOn(const res::Service<Q, P>& srv, ibmw::executor::ExecutorHandle exe, TServer server)
{
    auto& rpcCtx = ctx_.GetRpcResource(srv, loc_);

    auto standardizedServer = StandardizeServer<Q, P, TServer>(std::move(server));
    auto ctxPtr = ctx_.shared_from_this();

    rpcCtx.serve_f =
        Context::Server<Q, P>([serverFunc = std::move(standardizedServer), exe = std::move(exe), ctxPtr](
                                  ibmw::rpc::ContextRef ctx, const Q& q, P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_await ibmw::co::Schedule(ibmw::co::IbmwExecutor(exe));
            ctxPtr->LetMe();
            co_return co_await serverFunc(ctx, q, p);
        });
}

// OpSrv::Serving implementation
template <class Q, class P>
ibmw::co::Task<ibmw::rpc::Status> OpSrv::Serving(const res::Service<Q, P>& srv, ibmw::rpc::ContextRef ctx, const Q& q,
                                                 P& p)
{
    details::GetCurrentContext(loc_)->LetMe();
    auto& rpcCtx = ctx_.GetRpcResource(srv, loc_);

    if (!rpcCtx.serve_f.has_value()) {
        co_return ibmw::rpc::Status(IBMW_RPC_STATUS_SVR_NOT_IMPLEMENTED);
    }

    if (!ctx_.Running() || ctx_.GetSrvState() != context::RpcState::kOn) [[unlikely]] {
        ctx_.log().Trace("Server is not ready to serve.");
        co_return ibmw::rpc::Status(IBMW_RPC_STATUS_SVR_NOT_READY);
    }

    co_return co_await std::any_cast<Context::Server<Q, P>&>(rpcCtx.serve_f)(ctx, q, p);
}

namespace details {

template <class Q, class P>
using StandardServerFunc = std::function<ibmw::co::Task<ibmw::rpc::Status>(ibmw::rpc::ContextRef, const Q&, P&)>;

// Server callbacks that are coroutines returning Task<Status>.
template <class Q, class P, class Func>
auto WrapStatusCoroutineServer(Func&& cb)
{
    using ServerFunc = StandardServerFunc<Q, P>;
    if constexpr (concepts::ServerCoroutineWithCtx<decltype(cb), Q, P>) {
        return ServerFunc(std::forward<Func>(cb));
    } else {
        return ServerFunc(
            [callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef, const Q& q,
                                                P& p) -> ibmw::co::Task<ibmw::rpc::Status> { return callback(q, p); });
    }
}

// Server callbacks that are coroutines returning Task<void>.
template <class Q, class P, class Func>
auto WrapVoidCoroutineServer(Func&& cb)
{
    using ServerFunc = StandardServerFunc<Q, P>;
    if constexpr (concepts::ServerCoroutineReturnVoidWithCtx<decltype(cb), Q, P>) {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef ctx, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_await callback(ctx, q, p);
            co_return ibmw::rpc::Status();
        });
    } else {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_await callback(q, p);
            co_return ibmw::rpc::Status();
        });
    }
}

// Synchronous server callbacks taking the RPC context (wrapped in a coroutine).
template <class Q, class P, class Func>
auto WrapFunctionServerWithCtx(Func&& cb)
{
    using ServerFunc = StandardServerFunc<Q, P>;
    if constexpr (concepts::ServerFunctionWithCtx<decltype(cb), Q, P>) {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef ctx, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_return callback(ctx, q, p);
        });
    } else {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef ctx, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            callback(ctx, q, p);
            co_return ibmw::rpc::Status();
        });
    }
}

// Synchronous server callbacks without the RPC context (wrapped in a coroutine).
template <class Q, class P, class Func>
auto WrapFunctionServer(Func&& cb)
{
    using ServerFunc = StandardServerFunc<Q, P>;
    if constexpr (concepts::ServerFunction<decltype(cb), Q, P>) {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            co_return callback(q, p);
        });
    } else if constexpr (concepts::ServerFunctionReturnVoid<decltype(cb), Q, P>) {
        return ServerFunc([callback = std::forward<Func>(cb)](ibmw::rpc::ContextRef, const Q& q,
                                                              P& p) -> ibmw::co::Task<ibmw::rpc::Status> {
            callback(q, p);
            co_return ibmw::rpc::Status();
        });
    } else {
        static_assert(sizeof(decltype(cb)) == 0, "Unsupported server callback type.");
    }
}

} // namespace details

// OpSrv::StandardizeServer implementation. The checks keep the original priority: coroutines first (with context,
// without, returning void with context, returning void without), then synchronous functions in the same order.
template <class Q, class P, concepts::SupportedServer<Q, P> Func>
constexpr auto OpSrv::StandardizeServer(Func&& cb)
{
    using namespace concepts;
    using Cb = decltype(cb);
    if constexpr (ServerCoroutineWithCtx<Cb, Q, P> || ServerCoroutine<Cb, Q, P>) {
        return details::WrapStatusCoroutineServer<Q, P>(std::forward<Func>(cb));
    } else if constexpr (ServerCoroutineReturnVoidWithCtx<Cb, Q, P> || ServerCoroutineReturnVoid<Cb, Q, P>) {
        return details::WrapVoidCoroutineServer<Q, P>(std::forward<Func>(cb));
    } else if constexpr (ServerFunctionWithCtx<Cb, Q, P> || ServerFunctionReturnVoidWithCtx<Cb, Q, P>) {
        return details::WrapFunctionServerWithCtx<Q, P>(std::forward<Func>(cb));
    } else {
        return details::WrapFunctionServer<Q, P>(std::forward<Func>(cb));
    }
}

} // namespace ibmw::context
