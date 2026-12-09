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

#include <array>
#include <cstdint>
#include <memory>

#include "cpp/module_base.h"

namespace dma_broker_npu_passthrough_demo {

inline constexpr char SUMMARY_FILE[] = "dma_broker_npu_passthrough_summary.json";

struct ReceiverOptions {
    uint32_t deviceId = 0;
};

class SubscriberModule final : public ibmw::Module {
public:
    explicit SubscriberModule(ReceiverOptions options = {});
    ~SubscriberModule() override;
    ibmw::ModuleDescriptor Info() const override;
    bool Setup(ibmw::Runtime core) override;
    bool Run() override;
    void Stop() override;

    bool HasErrors() const;
    std::array<uint64_t, 3> Counts() const;
    // Call after Engine shutdown/destruction, before writing the final report.
    bool ReleaseResources();
    bool WriteSummary() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace dma_broker_npu_passthrough_demo
