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

#include "engine/logger/rotate_file_logger_driver.h"
#include <chrono>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <regex>
#include "base/exception.h"
#include "base/string_util.h"

namespace YAML {
template <>
struct convert<ibmw::runtime::core::logger::RotateFileLoggerDriver::Options> {
    using Options = ibmw::runtime::core::logger::RotateFileLoggerDriver::Options;

    static Node encode(const Options& rhs)
    {
        Node node;
        node["path"] = rhs.path;
        node["filename"] = rhs.filename;
        node["max_file_size_m"] = rhs.max_file_size_m;
        node["max_file_num"] = rhs.max_file_num;
        node["module_filter"] = rhs.module_filter;
        node["pattern"] = rhs.pattern;
        node["enable_sync"] = rhs.enable_sync;
        node["sync_interval_ms"] = rhs.sync_interval_ms;
        node["sync_executor_name"] = rhs.sync_executor_name;
        node["suffix_with_timestamp"] = rhs.suffix_with_timestamp;

        return node;
    }

    static bool decode(const Node& node, Options& rhs)
    {
        if (!node.IsMap()) {
            return false;
        }

        if (node["path"]) {
            rhs.path = node["path"].as<std::string>();
        }
        if (node["filename"]) {
            rhs.filename = node["filename"].as<std::string>();
        }
        if (node["max_file_size_m"]) {
            rhs.max_file_size_m = node["max_file_size_m"].as<uint32_t>();
        }
        if (node["max_file_num"]) {
            rhs.max_file_num = node["max_file_num"].as<uint32_t>();
        }
        if (node["module_filter"]) {
            rhs.module_filter = node["module_filter"].as<std::string>();
        }
        if (node["pattern"]) {
            rhs.pattern = node["pattern"].as<std::string>();
        }
        if (node["sync_interval_ms"]) {
            rhs.sync_interval_ms = node["sync_interval_ms"].as<uint32_t>();
        }
        if (node["sync_executor_name"]) {
            rhs.sync_executor_name = node["sync_executor_name"].as<std::string>();
        }
        if (node["enable_sync"]) {
            rhs.enable_sync = node["enable_sync"].as<bool>();
        }
        if (node["suffix_with_timestamp"]) {
            rhs.suffix_with_timestamp = node["suffix_with_timestamp"].as<bool>();
        }

        return true;
    }
};
} // namespace YAML

namespace ibmw::runtime::core::logger {

namespace {
constexpr int64_t BYTES_PER_MEGABYTE = 1024 * 1024;
// Length of the "_YYYYMMDD_hhmmss" rename suffix.
constexpr size_t TIMESTAMP_SUFFIX_LENGTH = 16;
} // namespace

RotateFileLoggerDriver::~RotateFileLoggerDriver()
{
    if (options_.enable_sync) {
        // file_ stays null if Initialize() failed or was never called.
        if (file_ != nullptr) {
            (void)fflush(file_);
            (void)fclose(file_);
            file_ = nullptr;
        }
        return;
    }
    if (ofs_.is_open()) {
        ofs_.flush();
        ofs_.clear();
        ofs_.close();
    }
}

void RotateFileLoggerDriver::Initialize(YAML::Node optionsNode)
{
    if (optionsNode && !optionsNode.IsNull()) {
        options_ = optionsNode.as<Options>();
    }

    std::filesystem::path logPath(options_.path);
    base_file_name_ = (logPath / options_.filename).string();
    max_file_size_bytes_ = static_cast<int64_t>(options_.max_file_size_m) * BYTES_PER_MEGABYTE;

    if (!(std::filesystem::exists(logPath) && std::filesystem::is_directory(logPath))) {
        std::filesystem::create_directories(logPath);
    }

    log_executor_ = get_executor_func_(""); // if input an  empty string , use watchdog_executor
    MW_ASSERT(log_executor_, "Watchdog_executor is invalid.");

    // Pre-compile the module filter regex once.
    try {
        compiled_module_filter_ = std::regex(options_.module_filter, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::exception& e) {
        // Best effort: a failed write to stderr is not reported further.
        static_cast<void>(
            fprintf(stderr, "Invalid module_filter regex '%s': %s\n", options_.module_filter.c_str(), e.what()));
        compiled_module_filter_ = std::regex("(.*)", std::regex::ECMAScript | std::regex::optimize);
    }

    if (!options_.pattern.empty()) {
        pattern_ = options_.pattern;
    }
    formatter_.SetPattern(pattern_);

    // if enable_sync, set sync timer
    if (options_.enable_sync) {
        // if enable_sync, sync_executor_name must be set
        MW_ASSERT(!options_.sync_executor_name.empty(), "Sync executor name is empty.");

        timer_executor_ = get_executor_func_(options_.sync_executor_name);
        MW_ASSERT(timer_executor_, "Invalid sync executor name: {}", options_.sync_executor_name);
        MW_ASSERT(timer_executor_.SupportsTimedDispatch(), "Sync executor {} must support timer schedule.",
                  options_.sync_executor_name);

        // define a timer task to put sync work into log executor
        auto timerTask = [this]() {
            auto syncWork = [this]() {
                (void)fflush(file_);
                if (!logger::Fsync(file_)) {
                    (void)fprintf(stderr, "sync log file:  %s failed.\n", base_file_name_.c_str());
                }
            };
            log_executor_.Dispatch(std::move(syncWork));
        };
        sync_timer_ = executor::CreateTimer(timer_executor_, std::chrono::milliseconds(options_.sync_interval_ms),
                                            std::move(timerTask));
    }

    optionsNode = options_;

    run_flag_.store(true);
}

void RotateFileLoggerDriver::Log(const LogDataWrapper& logDataWrapper) noexcept
{
    try {
        if (!run_flag_.load()) [[unlikely]] {
            return;
        }

        if (!CheckLog(logDataWrapper)) [[unlikely]] {
            return;
        }

        std::string logDataStr = formatter_.Format(logDataWrapper);

        if (!options_.enable_sync) { // disable sync and use C++ API
            auto logWork = [this, logDataStr{std::move(logDataStr)}]() {
                if (!ofs_.is_open() || ofs_.tellp() > max_file_size_bytes_) {
                    if (!OpenNewFile()) {
                        return;
                    }
                }
                ofs_.write(logDataStr.data(), logDataStr.size()) << '\n';
            };

            log_executor_.Dispatch(std::move(logWork));
        } else { // enable sync and use C API
            auto logWork = [this, logDataStr{std::move(logDataStr)}]() {
                if (!file_ || ftell(file_) > max_file_size_bytes_) {
                    if (!OpenNewFile()) {
                        return;
                    }
                }
                (void)fwrite(logDataStr.data(), 1, logDataStr.size(), file_);
                (void)fputc('\n', file_);
                (void)fflush(file_);
            };

            log_executor_.Dispatch(std::move(logWork));
        }
    } catch (const std::exception& e) {
        (void)fprintf(stderr, "Log get exception: %s\n", e.what());
    }
}

void RotateFileLoggerDriver::Flush() noexcept
{
    try {
        if (!log_executor_) {
            return;
        }
        if (log_executor_.IsInCurrentExecutor()) {
            FlushStreams();
            return;
        }
        auto done = std::make_shared<std::promise<void>>();
        auto flushed = done->get_future();
        log_executor_.Dispatch([this, done] {
            FlushStreams();
            done->set_value();
        });
        // A stalled log executor must not hold up the shutdown.
        (void)flushed.wait_for(std::chrono::seconds(1));
    } catch (...) {
        // Shutdown flushing is best effort and must not throw.
    }
}

void RotateFileLoggerDriver::FlushStreams() noexcept
{
    if (ofs_.is_open()) {
        ofs_.flush();
    }
    if (file_ != nullptr) {
        (void)fflush(file_);
    }
}

bool RotateFileLoggerDriver::OpenNewFile()
{
    bool renameFlag = false;

    if (!options_.enable_sync) { // disable sync
        // if log file exceed max size, close it
        if (ofs_.is_open()) {
            renameFlag = (ofs_.tellp() > max_file_size_bytes_);
            ofs_.flush();
            ofs_.clear();
            ofs_.close();
        }

        // rename old log file if needed
        if (renameFlag && (std::filesystem::status(base_file_name_).type() == std::filesystem::file_type::regular)) {
            Rename();
        }

        // create and open new log file
        ofs_.open(base_file_name_, std::ios::app);
        if (!ofs_.is_open()) {
            (void)fprintf(stderr, "open log file %s failed.\n", base_file_name_.c_str());
            return false;
        }
    } else { // ensable sync
        // if log file exceed max size, close it
        if (file_ != NULL) {
            (void)fseek(file_, 0, SEEK_END);
            renameFlag = (ftell(file_) > max_file_size_bytes_);
            (void)fflush(file_);
            (void)fclose(file_);
            file_ = nullptr;
        }

        // rename old log file if needed
        if (renameFlag && (std::filesystem::status(base_file_name_).type() == std::filesystem::file_type::regular)) {
            Rename();
        }

        // create and open new log file
        file_ = fopen(base_file_name_.c_str(), "a");
        if (file_ == NULL) {
            (void)fprintf(stderr, "open log file %s failed.\n", base_file_name_.c_str());
            return false;
        }
    }

    // make sure number of log files not exceed max_file_num
    CleanLogFile();

    return true;
}

void RotateFileLoggerDriver::Rename()
{
    std::string suffix = std::to_string(GetNextIndex());

    if (options_.suffix_with_timestamp) {
        auto tm = ibmw::common::util::GetCurTm();
        char buf[TIMESTAMP_SUFFIX_LENGTH + 1];
        // Fits: every field is limited to its printed width.
        static_cast<void>(snprintf(buf, sizeof(buf), "_%04d%02d%02d_%02d%02d%02d",
                                   (tm.tm_year + ibmw::common::util::TM_YEAR_BASE) % 10000u, (tm.tm_mon + 1) % 100u,
                                   (tm.tm_mday) % 100u, (tm.tm_hour) % 100u, (tm.tm_min) % 100u, (tm.tm_sec) % 100u));
        suffix.append(buf, TIMESTAMP_SUFFIX_LENGTH);
    }

    std::filesystem::rename(base_file_name_, base_file_name_ + "_" + suffix);
}

void RotateFileLoggerDriver::CleanLogFile()
{
    if (options_.max_file_num == 0) {
        return;
    }

    std::filesystem::path logDir = std::filesystem::path(base_file_name_).parent_path();

    std::map<uint32_t, std::string> logFiles;

    const std::filesystem::directory_iterator endItr;
    for (std::filesystem::directory_iterator itr(logDir); itr != endItr; ++itr) {
        const std::string& curLogFileName = itr->path().string();

        if (curLogFileName.size() <= base_file_name_.size() + 1) {
            continue;
        }
        if (curLogFileName.substr(0, base_file_name_.size() + 1) != (base_file_name_ + "_")) {
            continue;
        }

        std::string curLogFileNameSuffix = curLogFileName.substr(base_file_name_.size() + 1);
        curLogFileNameSuffix = curLogFileNameSuffix.substr(0, curLogFileNameSuffix.find('_'));

        if (!ibmw::common::util::IsDigitStr(curLogFileNameSuffix)) {
            continue;
        }

        uint32_t curIdx = atoi(curLogFileNameSuffix.c_str());
        logFiles.emplace(curIdx, curLogFileName);
    }

    if (logFiles.size() <= options_.max_file_num) {
        return;
    }

    uint32_t delNum = logFiles.size() - options_.max_file_num;
    for (auto& itr : logFiles) {
        if (delNum == 0) {
            break;
        }
        std::filesystem::remove(itr.second);
        --delNum;
    }
}

uint32_t RotateFileLoggerDriver::GetNextIndex()
{
    uint32_t idx = 1;
    std::filesystem::path logDir = std::filesystem::path(base_file_name_).parent_path();

    const std::filesystem::directory_iterator endItr;
    for (std::filesystem::directory_iterator itr(logDir); itr != endItr; ++itr) {
        const std::string& curLogFileName = itr->path().string();
        if (curLogFileName.size() <= base_file_name_.size() + 1) {
            continue;
        }
        if (curLogFileName.substr(0, base_file_name_.size() + 1) != (base_file_name_ + "_")) {
            continue;
        }

        std::string curLogFileNameSuffix = curLogFileName.substr(base_file_name_.size() + 1);
        curLogFileNameSuffix = curLogFileNameSuffix.substr(0, curLogFileNameSuffix.find('_'));

        if (!ibmw::common::util::IsDigitStr(curLogFileNameSuffix)) {
            continue;
        }
        uint32_t curIdx = atoi(curLogFileNameSuffix.c_str());
        if (curIdx >= idx) {
            idx = curIdx + 1;
        }
    }

    return idx;
}

bool RotateFileLoggerDriver::CheckLog(const LogDataWrapper& logDataWrapper)
{
    {
        std::shared_lock lock(module_filter_map_mutex_);
        auto findItr = module_filter_map_.find(logDataWrapper.module_name);
        if (findItr != module_filter_map_.end()) {
            return findItr->second;
        }
    }

    bool ifLog = false;

    try {
        if (std::regex_match(logDataWrapper.module_name.begin(), logDataWrapper.module_name.end(),
                             compiled_module_filter_)) {
            ifLog = true;
        }
    } catch (const std::exception& e) {
        (void)fprintf(stderr, "Regex get exception, expr: %s, string: %s, exception info: %s\n",
                      options_.module_filter.c_str(), logDataWrapper.module_name.data(), e.what());
    }

    std::unique_lock lock(module_filter_map_mutex_);
    module_filter_map_.emplace(logDataWrapper.module_name, ifLog);

    return ifLog;
}
} // namespace ibmw::runtime::core::logger
