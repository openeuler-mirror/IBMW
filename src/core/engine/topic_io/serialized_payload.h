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

#include "extension_api/ibmw_extension_runtime.h"

namespace ibmw::runtime::core::topic_io {

enum class SerializedPayloadPolicy {
  kDisallow,
  kAllow,
};

/**
 * @brief Acquire bytes while preserving an existing native
 * serialization whenever possible.
 *
 * The returned view owns or shares storage that remains valid independently
 * of the caller's stack. Existing target-format cache entries are returned
 * unchanged. Transcoding is performed only when explicitly allowed.
 */
std::shared_ptr<ibmw::util::BufferArrayView> AcquireSerializedPayload(
    ibmw::extension::MessageView& message,
    std::string_view target_serialization_type,
    SerializedPayloadPolicy transcode_policy = SerializedPayloadPolicy::kDisallow);

}  // namespace ibmw::runtime::core::topic_io
