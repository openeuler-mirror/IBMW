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

// R8 validation sample: v2 subscriber_for<T>() factory API only, built
// with the self-developed shm transport (shm_ext).
// Symmetric counterpart to direct_shm_publisher_ok; see
// direct_iceoryx_publisher_ok for the full rationale (type reuse, R1/R2
// contract, non-movable storage note).

#include <string_view>
#include <utility>

#include "cpp/core.h"
#include "cpp/transport/transport_factory.h"

#include "bench_plain_payloads.h"

namespace {
using R8ValidationMsg =
    ::ibmw::samples::transport_benchmark::BenchPlainPayload1KB;
}

class SubscriberOkModule {
 public:
  using v2_driver_slot_marker =
      decltype(ibmw::transport::subscriber_for<R8ValidationMsg>(
          std::declval<ibmw::Runtime&>(), std::string_view{}));

  void Setup(ibmw::Runtime& rt) {
    auto receiver =
        ibmw::transport::subscriber_for<R8ValidationMsg>(rt, "/r8_topic");
    (void)receiver;
  }
};

int main() { return 0; }
