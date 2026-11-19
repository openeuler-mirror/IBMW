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

#include <cstdint>

#include "cpp/transport/transport_handle.h"

namespace ibmw::examples::cpp::record_demo::generated {

class CdrPublisher {
public:
    bool Initialize(ibmw::transport::SenderRef publisher);
    void Publish(uint64_t sequence);

private:
    ibmw::transport::SenderRef publisher_;
};

class Ros2Publisher {
public:
    bool Initialize(ibmw::transport::SenderRef publisher);
    void Publish(uint64_t sequence);

private:
    ibmw::transport::SenderRef publisher_;
};

} // namespace ibmw::examples::cpp::record_demo::generated
