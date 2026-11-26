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

#include <engine/transport/loaned_sample_handle.h>
#include <engine/transport/message_frame.h>
#include <engine/transport/transport_driver.h>
#include <engine/transport/transport_driver_capabilities.h>
#include <engine/transport/transport_driver_dispatcher.h>

#include <cstddef>
#include <iostream>

using namespace ibmw::runtime::core::transport;

static_assert(sizeof(TransportDriverCapabilitiesV1) == 3 * sizeof(void*));
static_assert(sizeof(MessageFrame) == 96);
static_assert(sizeof(TransportDriverDispatcher) == 488);
static_assert(offsetof(MessageFrame, info) == 0);
static_assert(offsetof(MessageFrame, msg_ptr) == 8);
static_assert(offsetof(MessageFrame, ctx_ref) == 16);
static_assert(offsetof(MessageFrame, serialization_cache) == 24);
static_assert(offsetof(MessageFrame, msg_cache_ptr) == 80);
static_assert(sizeof(LoanedSampleHandle) == 40);
static_assert(offsetof(LoanedSampleHandle, user_payload_ptr) == 0);
static_assert(offsetof(LoanedSampleHandle, user_payload_size) == 8);
static_assert(offsetof(LoanedSampleHandle, mode) == 16);
static_assert(offsetof(LoanedSampleHandle, driver_token) == 24);
static_assert(offsetof(LoanedSampleHandle, source_driver) == 32);

int main()
{
    std::cout << "ABI sizeof MessageFrame=" << sizeof(MessageFrame);
    std::cout << " Dispatcher=" << sizeof(TransportDriverDispatcher) << '\n';
}
