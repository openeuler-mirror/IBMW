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

#include <mutex>

#include "engine/transport/serialized_subscriber.h"

namespace ibmw::runtime::core::transport {

// The native transport may retain queued callbacks after unsubscribing. Stop
// drains the current callback and prevents those queued callbacks from entering
// the consumer. The lifecycle owner must not call Stop from the callback.
class SerializedCallback {
public:
    explicit SerializedCallback(SerializedMessageCallback callback) : callback_(std::move(callback)) {}

    void Invoke(SerializedMessage message)
    {
        std::lock_guard lock(mutex_);
        if (callback_) {
            callback_(std::move(message));
        }
    }

    void Stop()
    {
        std::lock_guard lock(mutex_);
        callback_ = {};
    }

private:
    std::mutex mutex_;
    SerializedMessageCallback callback_;
};

} // namespace ibmw::runtime::core::transport
