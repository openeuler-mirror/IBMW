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

#include <string>

#include "engine/transport/serialized_subscriber.h"

namespace ibmw::runtime::core::topic_io {

class SerializedMessageSource {
public:
    SerializedMessageSource() = default;
    virtual ~SerializedMessageSource() = default;

    SerializedMessageSource(const SerializedMessageSource&) = delete;
    SerializedMessageSource& operator=(const SerializedMessageSource&) = delete;

    virtual void Start(ibmw::transport::SerializedMessageCallback callback) = 0;
    virtual void Stop() = 0;
    virtual std::string Description() const = 0;
};

} // namespace ibmw::runtime::core::topic_io
