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

#include "engine/topic_io/serialized_payload.h"

#include "base/exception.h"

namespace ibmw::runtime::core::topic_io {

std::shared_ptr<ibmw::util::BufferArrayView> AcquireSerializedPayload(ibmw::extension::MessageView& message,
                                                                      std::string_view target_serialization_type,
                                                                      SerializedPayloadPolicy transcode_policy)
{
    MW_ASSERT(!target_serialization_type.empty(), "Target serialization type cannot be empty.");

    if (message.available_serialization_types.contains(std::string(target_serialization_type)) ||
        message.has_typed_message) {
        return message.acquire_serialized(target_serialization_type);
    }

    MW_ASSERT(transcode_policy == SerializedPayloadPolicy::kAllow,
              "Message only contains serialized formats that do not match target '{}'; "
              "transcoding is disabled.",
              target_serialization_type);

    MW_ASSERT(!message.available_serialization_types.empty(),
              "Message has neither a typed object nor a serialized payload.");

    return message.acquire_serialized(target_serialization_type);
}

} // namespace ibmw::runtime::core::topic_io
