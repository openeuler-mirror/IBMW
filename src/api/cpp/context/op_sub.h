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

#include <memory>
#include <string_view>

#include "cpp/transport/transport_handle.h"
#include "cpp/context/details/concepts.h"
#include "cpp/context/op_base.h"
#include "cpp/context/res/transport.h"
#include "cpp/executor/executor.h"

namespace ibmw::context {

struct TransportResource;

class OpSub : public OpBase {
public:
    using OpBase::OpBase;

    OpSub(Context& ctx, ibmw::common::util::SourceLocation loc) noexcept : OpBase(ctx, loc) {}

    template <class T>
    [[nodiscard]] res::Subscriber<T> Init(std::string_view topic_name);

    template <class T, concepts::SupportedSubscriber<T> TCallback>
    void SubscribeInline(const res::Subscriber<T>& ch, TCallback callback);

    template <class T, concepts::SupportedSubscriber<T> TCallback>
    void SubscribeOn(const res::Subscriber<T>& ch, ibmw::executor::ExecutorHandle exe, TCallback callback);

private:
    template <class T>
    std::pair<res::Subscriber<T>, TransportResource&> DoInit(std::string_view topic_name);

    template <class T>
    static typename Context::SubscribeFunction<T> CreateSubscribeFunction();

    template <class T, concepts::SupportedSubscriber<T> TCallback>
    void DoOnMessage(const res::Subscriber<T>& ch, TCallback callback, ibmw::executor::ExecutorHandle exe);

    template <class T, class F>
    static bool RawOnMessage(ibmw::transport::ReceiverRef subscriber, ibmw::executor::ExecutorHandle exe, F&& callback);

    template <class T, concepts::SupportedSubscriber<T> F>
    static auto StandardizeSubscriber(F&& cb);
};

template <class T>
res::Subscriber<T> OpSub::Init(std::string_view topic_name)
{
    auto [subscriber, transport_ctx] = DoInit<T>(topic_name);
    transport_ctx.sub_f = CreateSubscribeFunction<T>();
    return subscriber;
}

} // namespace ibmw::context
