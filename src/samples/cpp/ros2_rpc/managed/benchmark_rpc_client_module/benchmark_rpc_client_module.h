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

#include <atomic>
#include <memory>

#include "cpp/co/async_scope.h"
#include "cpp/co/task.h"
#include "cpp/module_base.h"

#include "RosTestRpc.ibmw_rpc.srv.h"

namespace YAML {
class Node;
} // namespace YAML

namespace ibmw::examples::cpp::ros2_rpc::benchmark_rpc_client_module {

class BenchmarkRpcClientModule : public ibmw::Module {
public:
    BenchmarkRpcClientModule() = default;
    ~BenchmarkRpcClientModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "BenchmarkRpcClientModule"}; }

    bool Setup(ibmw::Runtime core) override;

    bool Run() override;

    void Stop() override;

private:
    auto GetLogger() { return core_.GetLogger(); }

    co::Task<void> MainLoop();

    co::Task<void> WaitForServiceServer();

    struct BenchPlan {
        enum class PerfMod : uint8_t { kBench, kFixedFreq };

        PerfMod mode = PerfMod::kBench;

        uint32_t freq;
        uint32_t msg_size;
        uint32_t parallel;
        uint32_t msg_count;
    };

    void LoadConfig();
    BenchPlan ParseBenchPlan(const YAML::Node& benchPlanNode);
    void ReportPlan(uint32_t planId, const BenchPlan& plan, const std::vector<std::vector<uint32_t>>& perfDatas,
                    uint64_t totalTimeMs);
    co::Task<void> StartSinglePlan(uint32_t planId, BenchPlan plan);
    co::Task<void> StartFixedFreqPlan(uint32_t parallelId, BenchPlan plan, std::vector<uint32_t>& perfData);
    co::Task<void> StartBenchPlan(uint32_t parallelId, BenchPlan plan, std::vector<uint32_t>& perfData);

private:
    ibmw::Runtime core_;

    co::AsyncScope scope_;
    std::atomic_bool run_flag_ = true;

    std::shared_ptr<example_ros2::srv::RosTestRpcCoAccess> access_;

    ibmw::executor::ExecutorHandle client_statistics_executor_; // name: client_statistics_executor
    std::vector<ibmw::executor::ExecutorHandle> executor_vec_;  // name: client_executor_x

    // cfg
    uint32_t max_parallel_;
    std::vector<BenchPlan> bench_plans_;
    std::string service_name_;
};

} // namespace ibmw::examples::cpp::ros2_rpc::benchmark_rpc_client_module
