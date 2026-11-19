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

#include "engine/thread_tools.h"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <thread>

#include "base/exception.h"
#include "base/format.h"

#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>

namespace ibmw::runtime::core::util {

void SetNameForCurrentThread(std::string_view thread_name)
{
    // Linux limits thread names to 15 characters; longer names keep the first 8
    // and the last 5 characters around "..".
    constexpr size_t MAX_THREAD_NAME_LENGTH = 15;
    constexpr size_t THREAD_NAME_PREFIX_LENGTH = 8;
    constexpr size_t THREAD_NAME_SUFFIX_LENGTH = 5;
    std::string name(thread_name);

    if (name.size() < MAX_THREAD_NAME_LENGTH) {
        pthread_setname_np(pthread_self(), name.data());
    } else {
        std::string real_name = name.substr(0, THREAD_NAME_PREFIX_LENGTH) + ".." +
                                name.substr(name.size() - THREAD_NAME_SUFFIX_LENGTH, name.size());
        pthread_setname_np(pthread_self(), real_name.c_str());
    }
}

void BindCpuForCurrentThread(const std::vector<uint32_t>& cpu_set)
{
    if (cpu_set.empty()) {
        return;
    }

    // hardware_concurrency() may be 0 when unknown; CPU_SET must stay inside
    // cpu_set_t either way.
    static const uint32_t kMaxCpuIdx = [] {
        const uint32_t count = std::thread::hardware_concurrency();
        return (count == 0 || count > CPU_SETSIZE) ? static_cast<uint32_t>(CPU_SETSIZE) : count;
    }();
    for (auto cpu_idx : cpu_set) {
        if (cpu_idx >= kMaxCpuIdx) {
            throw ibmw::common::util::IbmwException(
                ::ibmw_fmt::format("Invalid cpu index '{}', max cpu idx is '{}'.", cpu_idx, kMaxCpuIdx));
        }
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    for (auto cpu_idx : cpu_set) {
        CPU_SET(cpu_idx, &cpuset);
    }

#if defined(__GLIBC__)
    auto ret = pthread_setaffinity_np(pthread_self(), sizeof(cpu_set_t), &cpuset);
    if (ret) {
        throw ibmw::common::util::IbmwException(
            ::ibmw_fmt::format("Call 'pthread_setaffinity_np' get error, ret code '{}'", ret));
    }
#else
    auto ret = sched_setaffinity(0, sizeof(cpu_set_t), &cpuset);
    if (ret) {
        throw ibmw::common::util::IbmwException(
            ::ibmw_fmt::format("Call 'sched_setaffinity' get error, ret code '{}'", ret));
    }
#endif
}

void SetCpuSchedForCurrentThread(std::string_view sched)
{
    if (sched.empty()) {
        return;
    }

    if (sched == "SCHED_OTHER") {
        sched_param param;
        param.sched_priority = 0;
        int ret = pthread_setschedparam(pthread_self(), SCHED_OTHER, &param);
        if (ret) {
            throw ibmw::common::util::IbmwException(
                ::ibmw_fmt::format("Call 'pthread_setschedparam' get error, ret code '{}'", ret));
        }

    } else {
        auto pos = sched.find_first_of(':');

        if (pos == std::string_view::npos || pos == sched.size() - 1) {
            throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched parm '{}'", sched));
        }
        auto sched_policy_str = sched.substr(0, pos);

        int policy = 0;

        if (sched_policy_str == "SCHED_FIFO") {
            policy = SCHED_FIFO;
        } else if (sched_policy_str == "SCHED_RR") {
            policy = SCHED_RR;
        } else {
            throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched parm '{}'", sched));
        }

        int priority_max = sched_get_priority_max(policy);
        int priority_min = sched_get_priority_min(policy);

        struct sched_param param;
        auto sched_priority_str = sched.substr(pos + 1);
        const auto* priority_end = sched_priority_str.data() + sched_priority_str.size();
        const auto [parsed_end, parse_error] =
            std::from_chars(sched_priority_str.data(), priority_end, param.sched_priority);
        if (parse_error != std::errc() || parsed_end != priority_end) {
            throw ibmw::common::util::IbmwException(::ibmw_fmt::format(
                "Invalid sched priority '{}', required range {}~{}", sched_priority_str, priority_min, priority_max));
        }
        if (param.sched_priority < priority_min || param.sched_priority > priority_max) {
            throw ibmw::common::util::IbmwException(::ibmw_fmt::format(
                "Invalid sched priority '{}', required range {}~{}", param.sched_priority, priority_min, priority_max));
        }

        int ret = pthread_setschedparam(pthread_self(), policy, &param);
        if (ret) {
            throw ibmw::common::util::IbmwException(
                ::ibmw_fmt::format("Call 'pthread_setschedparam' get error, ret code '{}'", ret));
        }

        int check_policy = 0;
        struct sched_param check_param;
        ret = pthread_getschedparam(pthread_self(), &check_policy, &check_param);
        if (ret) {
            throw ibmw::common::util::IbmwException(
                ::ibmw_fmt::format("Call 'pthread_getschedparam' get error, ret code '{}'", ret));
        }
        if (check_policy != policy || check_param.sched_priority != param.sched_priority) {
            throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Set sched failed, want '{}:{}', actual '{}:{}'",
                                                                       policy, param.sched_priority, check_policy,
                                                                       check_param.sched_priority));
        }
    }
}

namespace {
std::atomic<bool> alt_signal_stacks_enabled{false};

struct ThreadAltSignalStack {
    void* base = nullptr;

    ~ThreadAltSignalStack()
    {
        if (base == nullptr) {
            return;
        }
        stack_t current{};
        if (sigaltstack(nullptr, &current) == 0 && current.ss_sp == base) {
            stack_t disable{};
            disable.ss_flags = SS_DISABLE;
            if (sigaltstack(&disable, nullptr) != 0) {
                return; // still in use: keep it
            }
        }
        munmap(base, kCrashAltStackSize);
    }
};

thread_local ThreadAltSignalStack tl_alt_signal_stack;
} // namespace

void EnableAltSignalStacks(bool enable)
{
    alt_signal_stacks_enabled.store(enable, std::memory_order_relaxed);
}

void EnsureAltSignalStackForCurrentThread()
{
    if (!alt_signal_stacks_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    stack_t current{};
    if (sigaltstack(nullptr, &current) != 0 || (current.ss_flags & SS_DISABLE) == 0) {
        return;
    }
    void* base =
        mmap(nullptr, kCrashAltStackSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (base == MAP_FAILED) {
        return;
    }
    stack_t stack{};
    stack.ss_sp = base;
    stack.ss_size = kCrashAltStackSize;
    if (sigaltstack(&stack, nullptr) != 0) {
        munmap(base, kCrashAltStackSize);
        return;
    }
    tl_alt_signal_stack.base = base;
}

} // namespace ibmw::runtime::core::util
