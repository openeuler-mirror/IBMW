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

#include "generated/record_demo_publishers.h"

#include <chrono>

#include "Header.hpp"
#include "HeaderCdrAux.ipp"
#include "type_support/dds/dds_transport.h"

IBMW_DDS_TYPE_NAME(
    ibmw::protocols::common::Header,
    "ibmw::protocols::common::Header")

namespace ibmw::examples::cpp::record_demo::generated {

using Header = ibmw::protocols::common::Header;

bool CdrPublisher::Initialize(ibmw::transport::SenderRef publisher) {
  publisher_ = publisher;
  return ibmw::transport::RegisterSendType<Header>(publisher_);
}

void CdrPublisher::Publish(uint64_t sequence) {
  Header message;
  message.time_stamp(static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count()));
  message.frame_id("record_demo");
  message.sequence_num(sequence);
  ibmw::transport::Send(publisher_, message);
}

}  // namespace ibmw::examples::cpp::record_demo::generated
