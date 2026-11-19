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

#include "engine/executor/executor_bus.h"
#include "cpp/util/string.h"
#include "engine/executor/strand_executor.h"
#include "engine/executor/thread_pool_executor.h"
#include "engine/executor/dedicated_executor.h"
#include "engine/executor/parallel_executor.h"
#include "engine/executor/timer_executor.h"
#include "base/string_util.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::executor::ExecutorBus::Options> {
    using Options = ibmw::runtime::core::executor::ExecutorBus::Options;

    static Node encode(const Options& rhs)
    {
        Node node;

        node["executors"] = YAML::Node();
        for (const auto& executor : rhs.executors_options) {
            Node executorNode;
            executorNode["name"] = executor.name;
            executorNode["type"] = executor.type;
            executorNode["options"] = executor.options;
            node["executors"].push_back(executorNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["executors"] && node["executors"].IsSequence()) {
            for (const auto& executorNode : node["executors"]) {
                auto executorOptions = Options::ExecutorOptions{.name = executorNode["name"].as<std::string>(),
                                                                .type = executorNode["type"].as<std::string>()};

                if (executorNode["options"]) {
                    executorOptions.options = executorNode["options"];
                } else {
                    executorOptions.options = YAML::Node(YAML::NodeType::Null);
                }

                rhs.executors_options.emplace_back(std::move(executorOptions));
            }
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::executor {

void ExecutorBus::Initialize(YAML::Node optionsNode)
{
    RegisterAsioExecutorGenFunc();
    RegisterTBBExecutorGenFunc();
    RegisterSimpleThreadExecutorGenFunc();
    RegisterTimeWheelExecutorGenFunc();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Executor bus can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // Generate a executor
    for (auto& executorOptions : options_.executors_options) {
        MW_REQUIRE((executor_access_map_.find(executorOptions.name) == executor_access_map_.end()) &&
                       (used_executor_names_.find(executorOptions.name) == used_executor_names_.end()),
                   "Duplicate executor name '{}'.", executorOptions.name);

        auto finditr = executor_gen_func_map_.find(executorOptions.type);
        MW_REQUIRE(finditr != executor_gen_func_map_.end(), "Invalid executor type '{}'.", executorOptions.type);

        auto executorPtr = finditr->second();
        MW_REQUIRE(executorPtr, "Gen executor failed, executor name '{}', executor type '{}'.", executorOptions.name,
                   executorOptions.type);

        executorPtr->Initialize(executorOptions.name, executorOptions.options);

        MW_TRACE("Gen executor '{}' success.", executorPtr->Name());

        auto accessPtr = std::make_unique<ExecutorAccess>(executorPtr.get());

        {
            std::unique_lock<std::shared_mutex> lck(executor_access_mutex_);
            executor_access_map_.emplace(executorOptions.name, std::move(accessPtr));
        }

        executor_vec_.emplace_back(std::move(executorPtr));
    }

    optionsNode = options_;

    MW_INFO("[Executors] initialized");
}

void ExecutorBus::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (auto& itr : executor_vec_) {
        itr->Start();
    }

    MW_INFO("[Executors] started");
}

void ExecutorBus::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    MW_INFO("[Executors] stopped");

    // Shut down executors FIRST, before destroying access wrappers.
    // Executors may still have in-flight tasks that reference access wrappers.
    // Reverse creation order: an executor bound to another one (strand on a
    // thread pool, timer on a bound executor) is created after it, so it must
    // stop and be destroyed first. A strand outliving its io_context is a UAF.
    // Consequence: a task still draining in an earlier executor that dispatches
    // into a later one is rejected (logged), since that one is already stopped.
    for (auto itr = executor_vec_.rbegin(); itr != executor_vec_.rend(); ++itr) {
        (*itr)->Shutdown();
    }

    executor_bus_access_map_.clear();
    {
        std::unique_lock<std::shared_mutex> lck(executor_access_mutex_);
        executor_access_map_.clear();
    }
    while (!executor_vec_.empty()) {
        executor_vec_.pop_back();
    }
    executor_gen_func_map_.clear();
}

void ExecutorBus::RegisterExecutorGenFunc(std::string_view type, ExecutorGenFunc&& executorGenFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    executor_gen_func_map_.emplace(type, std::move(executorGenFunc));
}

const ExecutorBusAccess& ExecutorBus::GetExecutorAccess(const util::ModuleDetailInfo& moduleInfo)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    auto itr = executor_bus_access_map_.find(moduleInfo.module_name);
    if (itr != executor_bus_access_map_.end()) {
        return *(itr->second);
    }

    auto accessPtr = std::make_unique<ExecutorBusAccess>(executor_access_map_);
    accessPtr->SetLogger(logger_ptr_);

    auto emplaceRet = executor_bus_access_map_.emplace(moduleInfo.module_name, std::move(accessPtr));

    return *(emplaceRet.first->second);
}

ibmw::executor::ExecutorHandle ExecutorBus::GetExecutor(std::string_view executorName)
{
    {
        std::shared_lock<std::shared_mutex> lck(executor_access_mutex_);
        auto finditr = executor_access_map_.find(executorName);
        if (finditr != executor_access_map_.end()) {
            return ibmw::executor::ExecutorHandle(finditr->second->NativeHandle());
        }
    }
    if (state_.load() == State::kShutdown) {
        return ibmw::executor::ExecutorHandle();
    }

    MW_WARN("Get executor failed, executor name '{}'", executorName);

    return ibmw::executor::ExecutorHandle();
}

void ExecutorBus::RegisterAsioExecutorGenFunc()
{
    RegisterExecutorGenFunc("thread_pool", [this]() -> std::unique_ptr<ExecutorBase> {
        auto ptr = std::make_unique<ThreadPoolExecutor>();
        ptr->SetLogger(logger_ptr_);
        return ptr;
    });

    RegisterExecutorGenFunc("strand", [this]() -> std::unique_ptr<ExecutorBase> {
        auto ptr = std::make_unique<StrandExecutor>();
        ptr->SetLogger(logger_ptr_);
        ptr->RegisterGetAsioHandle([this](std::string_view name) -> asio::io_context* {
            auto itr = std::find_if(executor_vec_.begin(), executor_vec_.end(),
                                    [name](const std::unique_ptr<ExecutorBase>& executor) -> bool {
                                        return (executor->Type() == "thread_pool") && (executor->Name() == name);
                                    });

            if (itr != executor_vec_.end()) {
                return dynamic_cast<ThreadPoolExecutor*>(itr->get())->IOCTX();
            }

            return nullptr;
        });
        return ptr;
    });
}

void ExecutorBus::RegisterTBBExecutorGenFunc()
{
    RegisterExecutorGenFunc("parallel", [this]() -> std::unique_ptr<ExecutorBase> {
        auto ptr = std::make_unique<ParallelExecutor>();
        ptr->SetLogger(logger_ptr_);
        return ptr;
    });
}

void ExecutorBus::RegisterSimpleThreadExecutorGenFunc()
{
    RegisterExecutorGenFunc("dedicated", [this]() -> std::unique_ptr<ExecutorBase> {
        auto ptr = std::make_unique<DedicatedExecutor>();
        ptr->SetLogger(logger_ptr_);
        return ptr;
    });
}

void ExecutorBus::RegisterTimeWheelExecutorGenFunc()
{
    RegisterExecutorGenFunc("timer", [this]() -> std::unique_ptr<ExecutorBase> {
        auto ptr = std::make_unique<TimerExecutor>();
        ptr->SetLogger(logger_ptr_);
        ptr->RegisterGetExecutorFunc([this](std::string_view name) { return GetExecutor(name); });
        return ptr;
    });
}

std::list<std::pair<std::string, std::string>> ExecutorBus::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::string executorSummary;

    // Types line
    std::vector<std::string> executorTypeVec;
    for (const auto& itr : executor_gen_func_map_) {
        executorTypeVec.emplace_back(itr.first);
    }
    executorSummary +=
        "  types: " + (executorTypeVec.empty() ? "(none)" : ibmw::common::util::JoinVec(executorTypeVec, ", ")) + "\n";

    // Executor instances table
    if (!executor_vec_.empty()) {
        std::vector<std::vector<std::string>> executorInfoTable = {{"name", "type", "threadsafe", "timed"}};

        for (const auto& item : executor_vec_) {
            executorInfoTable.push_back({std::string(item->Name()), std::string(item->Type()),
                                         item->ThreadSafe() ? "Y" : "N", item->SupportsTimedDispatch() ? "Y" : "N"});
        }

        executorSummary += ibmw::common::util::FormatTree(executorInfoTable);
    }

    std::list<std::pair<std::string, std::string>> report{{"Executors", executorSummary}};

    for (const auto& driverPtr : executor_vec_) {
        report.splice(report.end(), driverPtr->GenInitializationReport());
    }

    return report;
}

} // namespace ibmw::runtime::core::executor
