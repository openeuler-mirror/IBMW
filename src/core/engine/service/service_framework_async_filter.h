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

#include "base/inline_function.h"
#include "engine/service/service_message_frame.h"
#include "base/exception.h"

namespace ibmw::runtime::core::service {

using FrameworkAsyncRpcHandle = ibmw::util::InlineFunction<void(const std::shared_ptr<ServiceMessageFrame>&)>;
using FrameworkAsyncRpcFilter =
    ibmw::util::InlineFunction<void(const std::shared_ptr<ServiceMessageFrame>&, FrameworkAsyncRpcHandle&&)>;

class FrameworkAsyncRpcFilterCollector {
public:
    FrameworkAsyncRpcFilterCollector() : final_filter_(PassThrough()) {}
    ~FrameworkAsyncRpcFilterCollector() = default;

    FrameworkAsyncRpcFilterCollector(const FrameworkAsyncRpcFilterCollector&) = delete;
    FrameworkAsyncRpcFilterCollector& operator=(const FrameworkAsyncRpcFilterCollector&) = delete;

    void RegisterFilter(const FrameworkAsyncRpcFilter& filter)
    {
        final_filter_ = [final_filter{std::move(final_filter_)}, &filter](
                            const std::shared_ptr<ServiceMessageFrame>& invoke_wrapper_ptr,
                            FrameworkAsyncRpcHandle&& h) {
            filter(invoke_wrapper_ptr, [&final_filter, h{std::move(h)}](
                                           const std::shared_ptr<ServiceMessageFrame>& invoke_wrapper_ptr) mutable {
                final_filter(invoke_wrapper_ptr, std::move(h));
            });
        };
    }

    void InvokeRpc(FrameworkAsyncRpcHandle&& h, const std::shared_ptr<ServiceMessageFrame>& invoke_wrapper_ptr) const
    {
        final_filter_(invoke_wrapper_ptr, std::move(h));
    }

    // Back to the no-filter state (never an empty function: InvokeRpc() does
    // not check, to stay branch-free on the call path).
    void Clear() { final_filter_ = PassThrough(); }

private:
    static FrameworkAsyncRpcFilter PassThrough()
    {
        return [](const std::shared_ptr<ServiceMessageFrame>& invoke_wrapper_ptr, FrameworkAsyncRpcHandle&& h) {
            h(invoke_wrapper_ptr);
        };
    }

    FrameworkAsyncRpcFilter final_filter_;
};

class FrameworkAsyncRpcFilterBus {
public:
    FrameworkAsyncRpcFilterBus() = default;
    ~FrameworkAsyncRpcFilterBus() = default;

    FrameworkAsyncRpcFilterBus(const FrameworkAsyncRpcFilterBus&) = delete;
    FrameworkAsyncRpcFilterBus& operator=(const FrameworkAsyncRpcFilterBus&) = delete;

    void RegisterFilter(std::string_view name, FrameworkAsyncRpcFilter&& filter)
    {
        auto emplace_ret = filter_map_.emplace(name, std::move(filter));
        MW_ASSERT(emplace_ret.second, "Register filter {} failed.", name);
    }

    std::vector<std::string> GetAllFiltersName() const
    {
        std::vector<std::string> result;
        result.reserve(filter_map_.size());
        for (const auto& itr : filter_map_) {
            result.emplace_back(itr.first);
        }

        return result;
    }

    void CreateFilterCollector(std::string_view func_name, const std::vector<std::string>& filter_name_vec)
    {
        if (filter_name_vec.empty()) [[unlikely]] {
            return;
        }

        auto collector_ptr = std::make_unique<FrameworkAsyncRpcFilterCollector>();

        for (const auto& name : filter_name_vec) {
            auto find_itr = filter_map_.find(name);
            MW_ASSERT(find_itr != filter_map_.end(), "Can not find filter: {}", name);

            collector_ptr->RegisterFilter(find_itr->second);
        }

        auto emplace_ret = filter_collector_map_.emplace(func_name, std::move(collector_ptr));

        MW_ASSERT(emplace_ret.second, "Func {} set filter collector failed.", func_name);

        filter_names_map_.emplace(func_name, filter_name_vec);
    }

    void CreateFilterCollectorIfNotExist(std::string_view topic_name, const std::vector<std::string>& filter_name_vec)
    {
        if (filter_collector_map_.find(topic_name) == filter_collector_map_.end()) {
            CreateFilterCollector(topic_name, filter_name_vec);
        }
    }

    const FrameworkAsyncRpcFilterCollector& GetFilterCollector(std::string_view func_name) const
    {
        auto find_itr = filter_collector_map_.find(func_name);
        if (find_itr != filter_collector_map_.end()) {
            return *(find_itr->second);
        }

        return default_filter_collector_;
    }

    std::vector<std::string> GetFilterNameVec(std::string_view func_name) const
    {
        auto find_itr = filter_names_map_.find(func_name);
        if (find_itr != filter_names_map_.end()) {
            return find_itr->second;
        }

        return {};
    }

    // Collectors reference entries of filter_map_, so they go first.
    void Clear()
    {
        filter_collector_map_.clear();
        filter_names_map_.clear();
        filter_map_.clear();
    }

private:
    // filter name - filter
    std::unordered_map<std::string, FrameworkAsyncRpcFilter> filter_map_;

    // func name - filter collector
    using FilterCollectorMap = std::unordered_map<std::string, std::unique_ptr<FrameworkAsyncRpcFilterCollector>,
                                                  ibmw::common::util::StringHash, std::equal_to<>>;
    FilterCollectorMap filter_collector_map_;

    // func name - filter name vec
    using FilterNameMap =
        std::unordered_map<std::string, std::vector<std::string>, ibmw::common::util::StringHash, std::equal_to<>>;
    FilterNameMap filter_names_map_;

    FrameworkAsyncRpcFilterCollector default_filter_collector_;
};

} // namespace ibmw::runtime::core::service
