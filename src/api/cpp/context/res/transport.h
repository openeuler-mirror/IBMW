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

#include "base/source_location.h"
#include "cpp/transport/transport_context.h"
#include "cpp/context/details/concepts.h"
#include "cpp/context/res/base.h"
#include "cpp/executor/executor.h"

namespace ibmw::context::res {

template <class T>
class Transport : public details::Base {
public:
    using MessageType = T;
    using details::Base::Base;
};

template <class T>
class Publisher : public Transport<T> {
public:
    void Send(const T& msg,
              ibmw::common::util::SourceLocation loc = ibmw::common::util::SourceLocation::current()) const;
    void Send(ibmw::transport::ContextRef ch_ctx, const T& msg,
              ibmw::common::util::SourceLocation loc = ibmw::common::util::SourceLocation::current()) const;
};

template <class T>
class Subscriber : public Transport<T> {
public:
    template <concepts::SupportedSubscriber<T> TCallback>
    Subscriber<T> SubscribeOn(
        const ibmw::executor::ExecutorHandle& exe, TCallback callback,
        ibmw::common::util::SourceLocation loc = ibmw::common::util::SourceLocation::current()) const;

    template <concepts::SupportedSubscriber<T> TCallback>
    Subscriber<T> SubscribeInline(TCallback callback, ibmw::common::util::SourceLocation loc =
                                                          ibmw::common::util::SourceLocation::current()) const;
};

} // namespace ibmw::context::res
