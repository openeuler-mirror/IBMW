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

#include "engine/logger/logging_subsystem.h"
#include "engine/logger/console_logger_driver.h"
#include "engine/logger/crash_signal_handling.h"
#include "engine/logger/log_level_tool.h"
#include "engine/logger/rotate_file_logger_driver.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::logger::LoggingSubsystem::Options> {
    using Options = ibmw::runtime::core::logger::LoggingSubsystem::Options;

    static Node encode(const Options& rhs)
    {
        Node node;
        node["core_level"] = ibmw::runtime::core::logger::LogLevelTool::GetLogLevelName(rhs.core_lvl);
        node["default_module_level"] =
            ibmw::runtime::core::logger::LogLevelTool::GetLogLevelName(rhs.default_module_lvl);
        node["enable_crash_log"] = rhs.enable_crash_log;

        node["backends"] = YAML::Node();
        for (const auto& driverOptions : rhs.drivers_options) {
            Node driverOptionsNode;
            driverOptionsNode["type"] = driverOptions.type;
            driverOptionsNode["options"] = driverOptions.options;
            node["backends"].push_back(driverOptionsNode);
        }

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["core_level"]) {
            rhs.core_lvl =
                ibmw::runtime::core::logger::LogLevelTool::GetLogLevelFromName(node["core_level"].as<std::string>());
        }

        if (node["default_module_level"]) {
            rhs.default_module_lvl = ibmw::runtime::core::logger::LogLevelTool::GetLogLevelFromName(
                node["default_module_level"].as<std::string>());
        }

        if (node["enable_crash_log"]) {
            rhs.enable_crash_log = node["enable_crash_log"].as<bool>();
        }

        if (node["backends"] && node["backends"].IsSequence()) {
            for (const auto& driverOptionsNode : node["backends"]) {
                auto driverOptions = Options::DriverOptions{.type = driverOptionsNode["type"].as<std::string>()};

                if (driverOptionsNode["options"]) {
                    driverOptions.options = driverOptionsNode["options"];
                } else {
                    driverOptions.options = YAML::Node(YAML::NodeType::Null);
                }

                rhs.drivers_options.emplace_back(std::move(driverOptions));
            }
        }
        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::logger {

void LoggingSubsystem::Initialize(YAML::Node optionsNode)
{
    RegisterConsoleLoggerDriverGenFunc();
    RegisterRotateFileLoggerDriverGenFunc();

    MW_REQUIRE(std::atomic_exchange(&state_, State::kInit) == State::kPreInit,
               "Logging service can only be initialized once.");

    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    // create logger
    for (auto& driverOptions : options_.drivers_options) {
        auto finditr = logger_driver_gen_func_map_.find(driverOptions.type);
        MW_REQUIRE(finditr != logger_driver_gen_func_map_.end(), "Invalid logger driver type '{}'.",
                   driverOptions.type);

        auto loggerDriverPtr = finditr->second();
        MW_REQUIRE(loggerDriverPtr, "Gen logger driver failed, logger driver type '{}'.", driverOptions.type);

        if (!loggerDriverPtr->AllowDuplicates()) {
            MW_REQUIRE(std::find_if(logger_driver_vec_.begin(), logger_driver_vec_.end(),
                                    [type = driverOptions.type](const auto& driverPtr) -> bool {
                                        return driverPtr->Type() == type;
                                    }) == logger_driver_vec_.end(),
                       "Logger driver type'{}' do not allow duplicate.", driverOptions.type);
        }

        loggerDriverPtr->Initialize(driverOptions.options);

        logger_driver_vec_.emplace_back(std::move(loggerDriverPtr));
    }

    MW_CHECK_WARN(!logger_driver_vec_.empty(), "No log driver!");

    if (options_.enable_crash_log) {
        crash_signal_handling_.reset(); // restores what it replaced first
        crash_signal_handling_ = std::make_unique<CrashSignalHandling>();
        CrashSignalHandling::SetLogger(logger_ptr_);
        // The drivers write on their log executor: wait (bounded) for the report
        // to be written before the handler ends the process.
        CrashSignalHandling::SetCrashFlush(&crash_flush_hook_);
    } else {
        crash_signal_handling_.reset();
        // The crash flush hook is left alone: Initialize() runs once per object,
        // so this one never published its hook, and another owner's hook (an
        // earlier LoggingSubsystem whose handler and logger are still in place)
        // must stay.
    }

    optionsNode = options_;

    MW_INFO("[Logging] initialized");
}

void LoggingSubsystem::Start()
{
    MW_REQUIRE(std::atomic_exchange(&state_, State::kStart) == State::kInit,
               "Method can only be called when state is 'Init'.");

    for (auto& driver : logger_driver_vec_) {
        driver->Start();
    }

    MW_INFO("[Logging] started");
}

void LoggingSubsystem::Shutdown()
{
    if (std::atomic_exchange(&state_, State::kShutdown) == State::kShutdown) {
        return;
    }

    MW_INFO("[Logging] stopped");

    // logger_access_map_ cannot be cleared, some extensions still generate logs

    for (auto& driver : logger_driver_vec_) {
        driver->Shutdown();
    }

    // logger_driver cannot be cleared, there may be unfinished log tasks

    logger_driver_gen_func_map_.clear();

    get_executor_func_ = nullptr;
}

void LoggingSubsystem::Flush()
{
    for (auto& driver : logger_driver_vec_) {
        driver->Flush();
    }
}

bool LoggingSubsystem::FlushForCrash(std::chrono::milliseconds timeout) noexcept
{
    // One deadline for all drivers, so the total wait is bounded by timeout.
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    bool allWritten = true;
    for (auto& driver : logger_driver_vec_) {
        allWritten = driver->FlushForCrash(deadline) && allWritten;
    }
    return allWritten;
}

LoggingSubsystem::~LoggingSubsystem()
{
    // The handler stays installed after this object is gone; drop the hook
    // that points to it (if still published) and wait out a running one.
    CrashSignalHandling::ClearCrashFlush(&crash_flush_hook_);
}

void LoggingSubsystem::RegisterGetExecutorFunc(
    const std::function<executor::ExecutorHandle(std::string_view)>& getExecutorFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    get_executor_func_ = getExecutorFunc;
}

void LoggingSubsystem::RegisterLoggerDriverGenFunc(std::string_view type, LoggerDriverGenFunc&& loggerDriverGenFunc)
{
    MW_REQUIRE(state_.load() == State::kPreInit, "Method can only be called when state is 'PreInit'.");

    logger_driver_gen_func_map_.emplace(type, std::move(loggerDriverGenFunc));
}

const LoggerAccess& LoggingSubsystem::GetLoggerAccess(const util::ModuleDetailInfo& moduleInfo)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    const std::string& realModuleName = (moduleInfo.module_name.empty()) ? "core" : moduleInfo.module_name;

    auto itr = logger_access_map_.find(realModuleName);
    if (itr != logger_access_map_.end()) {
        return *(itr->second);
    }

    ibmw_log_level_t logLvl = (realModuleName == "core")
                                  ? options_.core_lvl
                                  : (moduleInfo.use_default_log_lvl ? options_.default_module_lvl : moduleInfo.log_lvl);

    auto emplaceRet = logger_access_map_.emplace(
        realModuleName, std::make_unique<LoggerAccess>(realModuleName, logLvl, logger_driver_vec_));

    return *(emplaceRet.first->second);
}

const LoggerAccess& LoggingSubsystem::GetLoggerAccess(std::string_view loggerName)
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    const std::string& realLoggerName = (loggerName.empty()) ? "core" : std::string(loggerName);

    auto itr = logger_access_map_.find(realLoggerName);
    if (itr != logger_access_map_.end()) {
        return *(itr->second);
    }

    // use core_lvl
    auto emplaceRet = logger_access_map_.emplace(
        realLoggerName, std::make_unique<LoggerAccess>(realLoggerName, options_.core_lvl, logger_driver_vec_));

    return *(emplaceRet.first->second);
}

std::unordered_map<std::string, ibmw_log_level_t> LoggingSubsystem::GetAllLoggerLevels() const
{
    MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

    std::unordered_map<std::string, ibmw_log_level_t> result;
    for (const auto& itr : logger_access_map_) {
        result.emplace(itr.first, itr.second->LogLevel());
    }
    return result;
}

void LoggingSubsystem::SetLoggerLevels(const std::unordered_map<std::string, ibmw_log_level_t>& loggerLvls)
{
    MW_REQUIRE(state_.load() == State::kStart, "Method can only be called when state is 'Start'.");

    for (const auto& itr : loggerLvls) {
        auto findItr = logger_access_map_.find(itr.first);
        if (findItr == logger_access_map_.end()) {
            continue;
        }

        findItr->second->SetLogLevel(itr.second);
    }
}

void LoggingSubsystem::RegisterConsoleLoggerDriverGenFunc()
{
    RegisterLoggerDriverGenFunc("console", [this]() -> std::unique_ptr<LoggerDriverBase> {
        auto ptr = std::make_unique<ConsoleLoggerDriver>();
        ptr->RegisterGetExecutorFunc(get_executor_func_);
        return ptr;
    });
}

void LoggingSubsystem::RegisterRotateFileLoggerDriverGenFunc()
{
    RegisterLoggerDriverGenFunc("rotate_file", [this]() -> std::unique_ptr<LoggerDriverBase> {
        auto ptr = std::make_unique<RotateFileLoggerDriver>();
        ptr->RegisterGetExecutorFunc(get_executor_func_);
        return ptr;
    });
}

std::list<std::pair<std::string, std::string>> LoggingSubsystem::GenInitializationReport() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");

    std::vector<std::string> loggerDriverTypeVec;
    loggerDriverTypeVec.reserve(logger_driver_vec_.size());
    for (const auto& loggerDriver : logger_driver_vec_) {
        loggerDriverTypeVec.emplace_back(loggerDriver->Type());
    }

    std::string logDriverSummary =
        "  drivers: " +
        (loggerDriverTypeVec.empty() ? "(none)" : ibmw::common::util::JoinVec(loggerDriverTypeVec, ", ")) + "\n";

    std::list<std::pair<std::string, std::string>> report{{"Logging", logDriverSummary}};

    for (const auto& driverPtr : logger_driver_vec_) {
        report.splice(report.end(), driverPtr->GenInitializationReport());
    }

    return report;
}

const std::vector<std::unique_ptr<LoggerDriverBase>>& LoggingSubsystem::GetUsedLoggerDriver() const
{
    MW_REQUIRE(state_.load() == State::kInit, "Method can only be called when state is 'Init'.");
    return logger_driver_vec_;
}
} // namespace ibmw::runtime::core::logger
