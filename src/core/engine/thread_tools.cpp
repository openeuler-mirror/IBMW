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

void SetNameForCurrentThread(std::string_view threadName)
{
    // Linux limits thread names to 15 characters; longer names keep the first 8
    // and the last 5 characters around "..".
    constexpr size_t maxThreadNameLength = 15;
    constexpr size_t threadNamePrefixLength = 8;
    constexpr size_t threadNameSuffixLength = 5;
    std::string name(threadName);

    if (name.size() < maxThreadNameLength) {
        pthread_setname_np(pthread_self(), name.data());
    } else {
        std::string realName = name.substr(0, threadNamePrefixLength) + ".." +
                               name.substr(name.size() - threadNameSuffixLength, name.size());
        pthread_setname_np(pthread_self(), realName.c_str());
    }
}

void BindCpuForCurrentThread(const std::vector<uint32_t>& cpuSet)
{
    if (cpuSet.empty()) {
        return;
    }

    // hardware_concurrency() may be 0 when unknown; CPU_SET must stay inside
    // cpu_set_t either way.
    static const uint32_t kMaxCpuIdx = [] {
        const uint32_t count = std::thread::hardware_concurrency();
        return (count == 0 || count > CPU_SETSIZE) ? static_cast<uint32_t>(CPU_SETSIZE) : count;
    }();
    for (auto cpuIdx : cpuSet) {
        if (cpuIdx >= kMaxCpuIdx) {
            throw ibmw::common::util::IbmwException(
                ::ibmw_fmt::format("Invalid cpu index '{}', max cpu idx is '{}'.", cpuIdx, kMaxCpuIdx));
        }
    }

    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);
    for (auto cpuIdx : cpuSet) {
        CPU_SET(cpuIdx, &cpuset);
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

namespace {

int ParseSchedPolicy(std::string_view schedPolicyStr, std::string_view sched)
{
    if (schedPolicyStr == "SCHED_FIFO") {
        return SCHED_FIFO;
    }
    if (schedPolicyStr == "SCHED_RR") {
        return SCHED_RR;
    }
    throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched parm '{}'", sched));
}

int ParseSchedPriority(std::string_view schedPriorityStr, int priorityMin, int priorityMax)
{
    int priority = 0;
    const auto* priorityEnd = schedPriorityStr.data() + schedPriorityStr.size();
    const auto [parsedEnd, parseError] = std::from_chars(schedPriorityStr.data(), priorityEnd, priority);
    if (parseError != std::errc() || parsedEnd != priorityEnd) {
        throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched priority '{}', required range {}~{}",
                                                                   schedPriorityStr, priorityMin, priorityMax));
    }
    if (priority < priorityMin || priority > priorityMax) {
        throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched priority '{}', required range {}~{}",
                                                                   priority, priorityMin, priorityMax));
    }
    return priority;
}

// Applies a "SCHED_FIFO:<priority>" or "SCHED_RR:<priority>" setting and reads it back.
void SetRealtimeSchedForCurrentThread(std::string_view sched)
{
    auto pos = sched.find_first_of(':');

    if (pos == std::string_view::npos || pos == sched.size() - 1) {
        throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Invalid sched parm '{}'", sched));
    }
    const int policy = ParseSchedPolicy(sched.substr(0, pos), sched);

    int priorityMax = sched_get_priority_max(policy);
    int priorityMin = sched_get_priority_min(policy);

    struct sched_param param;
    param.sched_priority = ParseSchedPriority(sched.substr(pos + 1), priorityMin, priorityMax);

    int ret = pthread_setschedparam(pthread_self(), policy, &param);
    if (ret) {
        throw ibmw::common::util::IbmwException(
            ::ibmw_fmt::format("Call 'pthread_setschedparam' get error, ret code '{}'", ret));
    }

    int checkPolicy = 0;
    struct sched_param checkParam;
    ret = pthread_getschedparam(pthread_self(), &checkPolicy, &checkParam);
    if (ret) {
        throw ibmw::common::util::IbmwException(
            ::ibmw_fmt::format("Call 'pthread_getschedparam' get error, ret code '{}'", ret));
    }
    if (checkPolicy != policy || checkParam.sched_priority != param.sched_priority) {
        throw ibmw::common::util::IbmwException(::ibmw_fmt::format("Set sched failed, want '{}:{}', actual '{}:{}'",
                                                                   policy, param.sched_priority, checkPolicy,
                                                                   checkParam.sched_priority));
    }
}

} // namespace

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
        SetRealtimeSchedForCurrentThread(sched);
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
