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

#include "benchmark_rpc_client_module/benchmark_rpc_client_module.h"

#include <algorithm>
#include <chrono>
#include <numeric>

#include "cpp/co/ibmw_context.h"
#include "cpp/co/inline_executor.h"
#include "cpp/co/on.h"
#include "cpp/co/schedule.h"
#include "cpp/co/sync_wait.h"

#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::ros2_rpc::benchmark_rpc_client_module {

namespace {
constexpr double NS_PER_US = 1000.0;
// Deadline of one RosTestRpc call.
constexpr std::chrono::seconds RPC_TIMEOUT{3};

// Report layouts of a completed fixed-frequency plan and a completed bench plan.
constexpr char FIXED_FREQ_REPORT_FORMAT[] = R"str(Benchmark plan {} completed, report:
mode: fixed-freq
freq: {}
msg size: {}
parallel: {}
msg count per co: {}
total count: {}
total time: {} ms
correct count: {}
error rate: {} %
min latency: {} us
max latency: {} us
avg latency: {} us
p90 latency: {} us
p99 latency: {} us
p999 latency: {} us
)str";
constexpr char BENCH_REPORT_FORMAT[] = R"str(Benchmark plan {} completed, report:
mode: bench
msg size: {}
parallel: {}
msg count per co: {}
total count: {}
total time: {} ms
correct count: {}
error rate: {} %
qps: {}
min latency: {} us
max latency: {} us
avg latency: {} us
p90 latency: {} us
p99 latency: {} us
p999 latency: {} us
)str";

struct PlanLatency {
    uint32_t min;
    uint32_t max;
    uint32_t avg;
    uint32_t p90;
    uint32_t p99;
    uint32_t p999;
};

// Sorts the gathered latencies and returns the reported statistics.
PlanLatency SummarizeLatency(std::vector<uint32_t>& gatherVec)
{
    uint64_t correctCount = gatherVec.size();
    std::sort(gatherVec.begin(), gatherVec.end());

    PlanLatency latency{};
    latency.min = gatherVec.front();
    latency.max = gatherVec.back();

    latency.p90 = gatherVec[static_cast<size_t>(correctCount * 0.9)];
    latency.p99 = gatherVec[static_cast<size_t>(correctCount * 0.99)];
    latency.p999 = gatherVec[static_cast<size_t>(correctCount * 0.999)];

    uint64_t sumLatency =
        std::accumulate<std::vector<uint32_t>::iterator, uint64_t>(gatherVec.begin(), gatherVec.end(), 0);
    latency.avg = sumLatency / correctCount;
    return latency;
}
} // namespace

std::vector<uint8_t> GenerateRandomString(int minLength, int maxLength)
{
    static constexpr std::string_view kChars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    srand(time(nullptr));

    int length = rand() % (maxLength - minLength + 1) + minLength;
    std::vector<uint8_t> result;
    result.reserve(length);

    for (int i = 0; i < length; ++i) {
        // Convert characters directly to uint8_t (ASCII value)
        result.push_back(static_cast<uint8_t>(kChars[rand() % kChars.length()]));
    }

    return result;
}

std::vector<uint8_t> GenerateRandomString(int length)
{
    return GenerateRandomString(length, length);
}

void BenchmarkRpcClientModule::LoadConfig()
{
    auto filePath = core_.GetConfigurator().GetConfigFilePath();
    if (filePath.empty()) {
        return;
    }
    YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
    max_parallel_ = cfgNode["max_parallel"].as<uint32_t>();

    if (cfgNode["service_name"]) {
        service_name_ = cfgNode["service_name"].as<std::string>();
    }

    if (!cfgNode["bench_plans"] || !cfgNode["bench_plans"].IsSequence()) {
        return;
    }
    for (const auto& benchPlanNode : cfgNode["bench_plans"]) {
        bench_plans_.emplace_back(ParseBenchPlan(benchPlanNode));
    }
}

BenchmarkRpcClientModule::BenchPlan BenchmarkRpcClientModule::ParseBenchPlan(const YAML::Node& benchPlanNode)
{
    BenchPlan benchPlan;

    auto perfMode = benchPlanNode["perf_mode"].as<std::string>();
    if (perfMode == "fixed-freq") {
        benchPlan.mode = BenchPlan::PerfMod::kFixedFreq;
    } else if (perfMode == "bench") {
        benchPlan.mode = BenchPlan::PerfMod::kBench;
    } else {
        throw ibmw::common::util::IbmwException("Unsupport perf mode: " + perfMode);
    }

    if (benchPlan.mode == BenchPlan::PerfMod::kFixedFreq) {
        benchPlan.freq = benchPlanNode["freq"].as<uint32_t>();
    }

    benchPlan.msg_size = benchPlanNode["msg_size"].as<uint32_t>();
    benchPlan.parallel = benchPlanNode["parallel"].as<uint32_t>();
    benchPlan.msg_count = benchPlanNode["msg_count"].as<uint32_t>();

    MW_REQUIRE(benchPlan.parallel <= max_parallel_, "Bench plan parallel({}) is greater than max parallel({})",
               benchPlan.parallel, max_parallel_);
    return benchPlan;
}

bool BenchmarkRpcClientModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    try {
        // Read cfg
        LoadConfig();

        // Get service handle
        auto rpcHandle = core_.GetService();
        MW_REQUIRE(rpcHandle, "Get service handle failed.");

        // Register rpc client
        bool ret = false;
        if (service_name_.empty()) {
            ret = example_ros2::srv::RegisterRosTestRpcClientFunc(rpcHandle);
        } else {
            ret = example_ros2::srv::RegisterRosTestRpcClientFunc(rpcHandle, service_name_);
        }

        MW_REQUIRE(ret, "Register client failed.");

        // Create rpc access
        access_ = std::make_shared<example_ros2::srv::RosTestRpcCoAccess>(rpcHandle);

        if (!service_name_.empty()) {
            access_->SetServiceName(service_name_);
        }

        // Check executor
        client_statistics_executor_ = core_.GetExecutor().GetExecutor("client_statistics_executor");
        MW_REQUIRE(client_statistics_executor_ && client_statistics_executor_.SupportsTimedDispatch(),
                   "Get executor 'client_statistics_executor' failed.");

        for (uint32_t ii = 0; ii < max_parallel_; ++ii) {
            auto executorName = "client_executor_" + std::to_string(ii);
            auto executor = core_.GetExecutor().GetExecutor(executorName);
            MW_REQUIRE(executor && executor.SupportsTimedDispatch(), "Get executor '{}' failed.", executorName);

            executor_vec_.emplace_back(executor);
        }
    } catch (const std::exception& e) {
        MW_ERROR("Init failed, {}", e.what());
        return false;
    }

    MW_INFO("Setup succeeded.");

    return true;
}

bool BenchmarkRpcClientModule::Run()
{
    try {
        scope_.spawn(co::On(co::InlineExecutor(), MainLoop()));
    } catch (const std::exception& e) {
        MW_ERROR("Start failed, {}", e.what());
        return false;
    }

    MW_INFO("Run succeeded.");
    return true;
}

void BenchmarkRpcClientModule::Stop()
{
    try {
        run_flag_ = false;
        co::SyncWait(scope_.complete());
    } catch (const std::exception& e) {
        MW_ERROR("Shutdown failed, {}", e.what());
        return;
    }

    MW_INFO("Stop succeeded.");
}

co::Task<void> BenchmarkRpcClientModule::MainLoop()
{
    try {
        MW_INFO("Start Bench.");

        auto statisticsExecutor = co::IbmwExecutor(client_statistics_executor_);
        co_await co::Schedule(statisticsExecutor);

        co_await WaitForServiceServer();

        for (size_t ii = 0; ii < bench_plans_.size(); ++ii) {
            if (!run_flag_.load()) {
                break;
            }

            co_await StartSinglePlan(ii, bench_plans_[ii]);

            co_await co::ScheduleAfter(statisticsExecutor, std::chrono::seconds(1));
        }

        MW_INFO("Bench completed.");
    } catch (const std::exception& e) {
        MW_ERROR("Exit MainLoop with exception, {}", e.what());
    }

    co_return;
}

co::Task<void> BenchmarkRpcClientModule::WaitForServiceServer()
{
    MW_DEBUG("wait for service server...");

    auto statisticsExecutor = co::IbmwExecutor(client_statistics_executor_);
    co_await co::Schedule(statisticsExecutor);

    example_ros2::srv::RosTestRpc_Request req;
    example_ros2::srv::RosTestRpc_Response rsp;

    req.data = {'a', 'b', 'c'};

    while (run_flag_) {
        co_await co::ScheduleAfter(statisticsExecutor, std::chrono::seconds(1));

        // call rpc
        auto ctxPtr = access_->NewContextSharedPtr();
        ctxPtr->SetTimeout(RPC_TIMEOUT);

        auto status = co_await access_->RosTestRpc(ctxPtr, req, rsp);

        if (!status.OK()) {
            MW_WARN("Server is not available!!!");
        } else {
            break;
        }
    }

    MW_DEBUG("Server is available!!!");

    co_return;
}

void BenchmarkRpcClientModule::ReportPlan(uint32_t planId, const BenchPlan& plan,
                                          const std::vector<std::vector<uint32_t>>& perfDatas, uint64_t totalTimeMs)
{
    std::vector<uint32_t> gatherVec;
    for (auto& vec : perfDatas) {
        gatherVec.insert(gatherVec.begin(), vec.begin(), vec.end());
    }

    uint64_t correctCount = gatherVec.size();
    uint64_t totalCount = plan.msg_count * plan.parallel;

    double errorRate = static_cast<double>(totalCount - correctCount) / totalCount * 100;
    double qps = (totalCount * 1000.0) / totalTimeMs;

    const PlanLatency latency = SummarizeLatency(gatherVec);

    if (plan.mode == BenchPlan::PerfMod::kFixedFreq) {
        MW_INFO(FIXED_FREQ_REPORT_FORMAT, planId, plan.freq, plan.msg_size, plan.parallel, plan.msg_count, totalCount,
                totalTimeMs, correctCount, errorRate, latency.min / NS_PER_US, latency.max / NS_PER_US,
                latency.avg / NS_PER_US, latency.p90 / NS_PER_US, latency.p99 / NS_PER_US, latency.p999 / NS_PER_US);
    } else {
        MW_INFO(BENCH_REPORT_FORMAT, planId, plan.msg_size, plan.parallel, plan.msg_count, totalCount, totalTimeMs,
                correctCount, errorRate, qps, latency.min / NS_PER_US, latency.max / NS_PER_US, latency.avg / NS_PER_US,
                latency.p90 / NS_PER_US, latency.p99 / NS_PER_US, latency.p999 / NS_PER_US);
    }
}

co::Task<void> BenchmarkRpcClientModule::StartSinglePlan(uint32_t planId, BenchPlan plan)
{
    co::AsyncScope benchScope;

    std::vector<std::vector<uint32_t>> perfDatas;
    perfDatas.resize(plan.parallel);
    for (uint32_t ii = 0; ii < plan.parallel; ii++) {
        perfDatas[ii].reserve(plan.msg_count);
    }

    auto startTime = std::chrono::steady_clock::now();

    // start coro
    for (uint32_t ii = 0; ii < plan.parallel; ii++) {
        if (plan.mode == BenchPlan::PerfMod::kFixedFreq) {
            benchScope.spawn(co::On(co::InlineExecutor(), StartFixedFreqPlan(ii, plan, perfDatas[ii])));
        } else {
            benchScope.spawn(co::On(co::InlineExecutor(), StartBenchPlan(ii, plan, perfDatas[ii])));
        }
    }

    auto statisticsExecutor = co::IbmwExecutor(client_statistics_executor_);
    co_await co::On(statisticsExecutor, benchScope.complete());

    auto endTime = std::chrono::steady_clock::now();

    // statistics
    uint64_t totalTimeMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

    ReportPlan(planId, plan, perfDatas, totalTimeMs);

    co_return;
}

co::Task<void> BenchmarkRpcClientModule::StartFixedFreqPlan(uint32_t parallelId, BenchPlan plan,
                                                            std::vector<uint32_t>& perfData)
{
    auto executor = executor_vec_[parallelId];
    auto ibmwExecutor = co::IbmwExecutor(executor);

    co_await co::Schedule(ibmwExecutor);

    example_ros2::srv::RosTestRpc_Request req;
    example_ros2::srv::RosTestRpc_Response rsp;
    req.set__data(GenerateRandomString(plan.msg_size));

    uint32_t sendCount = 0;

    uint32_t sleepNs = static_cast<uint32_t>(1000000000 / plan.freq);
    auto curTp = executor.Now();

    for (; sendCount < plan.msg_count; ++sendCount) {
        if (!run_flag_.load()) [[unlikely]] {
            break;
        }

        auto ctxPtr = access_->NewContextSharedPtr();
        ctxPtr->SetTimeout(RPC_TIMEOUT);

        auto taskStartTime = std::chrono::steady_clock::now();
        auto status = co_await access_->RosTestRpc(ctxPtr, req, rsp);
        auto taskEndTime = std::chrono::steady_clock::now();

        if (status.OK()) {
            if (taskEndTime > taskStartTime) {
                perfData.emplace_back(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(taskEndTime - taskStartTime).count());
            } else {
                perfData.emplace_back(0);
            }
        }

        curTp += std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::nanoseconds(sleepNs));
        co_await co::ScheduleAt(ibmwExecutor, curTp);
    }

    co_return;
}

co::Task<void> BenchmarkRpcClientModule::StartBenchPlan(uint32_t parallelId, BenchPlan plan,
                                                        std::vector<uint32_t>& perfData)
{
    auto executor = executor_vec_[parallelId];
    auto ibmwExecutor = co::IbmwExecutor(executor);

    co_await co::Schedule(ibmwExecutor);

    example_ros2::srv::RosTestRpc_Request req;
    example_ros2::srv::RosTestRpc_Response rsp;
    req.set__data(GenerateRandomString(plan.msg_size));

    uint32_t sendCount = 0;

    for (; sendCount < plan.msg_count; ++sendCount) {
        if (!run_flag_.load()) [[unlikely]] {
            break;
        }

        auto ctxPtr = access_->NewContextSharedPtr();
        ctxPtr->SetTimeout(RPC_TIMEOUT);

        auto taskStartTime = std::chrono::steady_clock::now();
        auto status = co_await access_->RosTestRpc(ctxPtr, req, rsp);
        auto taskEndTime = std::chrono::steady_clock::now();

        if (status.OK()) {
            if (taskEndTime > taskStartTime) {
                perfData.emplace_back(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(taskEndTime - taskStartTime).count());
            } else {
                perfData.emplace_back(0);
            }
        }

        co_await co::Schedule(ibmwExecutor);
    }

    co_return;
}

} // namespace ibmw::examples::cpp::ros2_rpc::benchmark_rpc_client_module
