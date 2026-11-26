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

#include "logger_bench_module/logger_bench_module.h"
#include "base/string_util.h"
#include "yaml-cpp/yaml.h"

namespace ibmw::examples::cpp::logger::logger_bench_module {
namespace {
// The log payload is filled with the repeating digits 0..9.
constexpr size_t DECIMAL_DIGIT_COUNT = 10;
// Pause between two benchmark rounds so their output does not overlap.
constexpr std::chrono::seconds BENCH_ROUND_PAUSE{5};
} // namespace

bool LoggerBenchModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    auto filePath = core_.GetConfigurator().GetConfigFilePath();
    if (!filePath.empty()) {
        YAML::Node cfgNode = YAML::LoadFile(std::string(filePath));
        log_data_size_vec_ = cfgNode["log_data_size"].as<std::vector<uint32_t>>();
        log_bench_num_ = cfgNode["log_bench_num"].as<uint32_t>();
    }
    auto workExecutor = core_.GetExecutor().GetExecutor("work_executor");
    MW_REQUIRE(workExecutor, "Get executor 'work_thread_pool' failed.");
    MW_INFO("Setup succeeded.");
    return true;
}
bool LoggerBenchModule::Run()
{
    run_flag_ = true;
    MW_INFO("Run succeeded.");
    auto workExecutor = core_.GetExecutor().GetExecutor("work_executor");
    workExecutor.Dispatch([this, workExecutor]() {
        using namespace std::chrono;
        std::vector<std::vector<std::string>> resultTable = {
            {"log num", "log data size", "total duration(us)", "avg latency(ns)"}};
        size_t benchNum = log_data_size_vec_.size();
        for (size_t benchCount = 0; benchCount < benchNum; ++benchCount) {
            uint32_t logDataSize = log_data_size_vec_[benchCount];
            std::string logData;
            logData.reserve(logDataSize);
            for (size_t ii = 0; ii < logDataSize; ++ii) {
                logData += std::to_string(ii % DECIMAL_DIGIT_COUNT);
            }
            auto startTimePoint = steady_clock::now();
            for (size_t ii = 0; ii < log_bench_num_; ++ii) {
                MW_INFO("{}", logData);
            }
            auto endTimePoint = steady_clock::now();
            auto totalDuration = endTimePoint - startTimePoint;
            resultTable.emplace_back(std::vector<std::string>{
                std::to_string(log_bench_num_), std::to_string(logDataSize),
                std::to_string(duration_cast<nanoseconds>(totalDuration).count()),
                std::to_string(duration_cast<nanoseconds>(totalDuration).count() / log_bench_num_)});
            std::this_thread::sleep_for(BENCH_ROUND_PAUSE);
        }
        MW_INFO("report:\n{}", ibmw::common::util::FormatTree(resultTable));
        log_loop_stop_sig_.set_value();
    });
    return true;
}
void LoggerBenchModule::Stop()
{
    if (run_flag_) {
        run_flag_ = false;
        log_loop_stop_sig_.get_future().wait();
    }
    MW_INFO("Stop succeeded.");
}
} // namespace ibmw::examples::cpp::logger::logger_bench_module
