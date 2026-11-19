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
#include <string>
#include <unordered_map>
#include <vector>

#include "base/log_util.h"
#include "base/string_util.h"

namespace ibmw::runtime::core::parameter {

class ParameterHandle {
public:
    ParameterHandle() : logger_ptr_(std::make_shared<ibmw::common::util::LoggerWrapper>()) {}
    ~ParameterHandle() = default;

    ParameterHandle(const ParameterHandle&) = delete;
    ParameterHandle& operator=(const ParameterHandle&) = delete;

    void SetLogger(const std::shared_ptr<ibmw::common::util::LoggerWrapper>& logger_ptr) { logger_ptr_ = logger_ptr; }
    const ibmw::common::util::LoggerWrapper& GetLogger() const { return *logger_ptr_; }

    std::shared_ptr<const std::string> GetParameter(std::string_view key);
    void SetParameter(std::string_view key, const std::shared_ptr<std::string>& value_ptr);
    void SetParameter(std::string_view key, const std::string& value)
    {
        SetParameter(key, std::make_shared<std::string>(value));
    }
    std::vector<std::string> ListParameter() const;

    // Store a literal value, including an empty string. The legacy SetParameter
    // overloads retain their empty-value deletion behavior for existing modules.
    void SetParameterValue(std::string_view key, std::string value);

private:
    std::shared_ptr<ibmw::common::util::LoggerWrapper> logger_ptr_;

    mutable std::mutex parameter_map_mutex_;
    std::unordered_map<std::string, std::shared_ptr<std::string>, ibmw::common::util::StringHash, std::equal_to<>>
        parameter_map_;
};

} // namespace ibmw::runtime::core::parameter
