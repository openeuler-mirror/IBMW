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

#include "generated/record_smoke_transport.h"

#include <memory>
#include <utility>

#include "cpp/util/json_serialization.h"
#include "record_smoke_message.h"

namespace ibmw::examples::cpp::record_smoke_test::generated {

bool RegisterJsonPublisher(ibmw::transport::SenderRef publisher) {
  return ibmw::json::transport::RegisterSendType<JsonSmokeMessage>(publisher);
}

bool RegisterJsonSubscriber(
    ibmw::transport::ReceiverRef subscriber,
    SequenceCallback callback) {
  return ibmw::json::transport::OnMessage<JsonSmokeMessage>(
      subscriber,
      [callback = std::move(callback)](
          const std::shared_ptr<const JsonSmokeMessage>& message) {
        callback(message->sequence);
      });
}

void PublishJson(ibmw::transport::SenderRef publisher, uint64_t sequence) {
  JsonSmokeMessage message{
      .sequence = sequence,
      .payload = "record-smoke-" + std::to_string(sequence)};
  ibmw::json::transport::Send(publisher, message);
}

}  // namespace ibmw::examples::cpp::record_smoke_test::generated
