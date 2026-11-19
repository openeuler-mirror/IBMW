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

#include <functional>
#include <list>
#include <regex>
#include <string>
#include <string_view>

namespace ibmw::common::net {

/**
 * @brief Http dispatcher
 * @note Use regular expression matching to return the first matching handle according to the order of Register.
 * @tparam HttpHandleFuncType
 */
template <typename HttpHandleFuncType>
class HttpDispatcher {
public:
    using HttpHandle = std::function<HttpHandleFuncType>;

public:
    HttpDispatcher() = default;
    ~HttpDispatcher() = default;

    template <typename... Args>
        requires std::constructible_from<HttpHandle, Args...>
    void RegisterHttpHandle(std::string_view pattern, Args&&... args)
    {
        http_handle_list_.emplace_back(std::regex(std::string(pattern), std::regex::ECMAScript | std::regex::icase),
                                       std::forward<Args>(args)...);
    }

    const HttpHandle& GetHttpHandle(std::string_view path) const
    {
        for (const auto& itr : http_handle_list_) {
            if (std::regex_match(path.begin(), path.end(), itr.first) && itr.second) {
                return itr.second;
            }
        }

        static HttpHandle empty_handle;
        return empty_handle;
    }

private:
    std::list<std::pair<std::regex, HttpHandle>> http_handle_list_;
};

} // namespace ibmw::common::net
