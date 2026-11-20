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

// Direct stable-slot Reporter V1 hot-hook benchmark used by the preregistered
// Core Metrics gate. Registration is deliberately outside timed regions.
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <ctime>

#include "extension_api/ibmw_reporter_v1.h"
#ifdef IBMW_ENABLE_CORE_METRICS
#include "observability/core_metrics.h"
#endif

namespace {
constexpr uint64_t kWarmup = 2'000'000;
constexpr uint64_t kMeasured = 20'000'000;
#if !defined(__GNUC__) && !defined(__clang__)
#error "reporter_hot_bench requires a compiler with GNU-style inline assembly"
#endif
const int kMetricsOwner = 0;
// Exit codes besides 0 (pass) and 1 (usage); the gate script tells failures apart by them.
constexpr int EXIT_CODE_METRICS_MODE_MISMATCH = 2;
constexpr int EXIT_CODE_PRECONDITION_FAILED = 3;
constexpr int EXIT_CODE_SLOT_REGISTRATION_FAILED = 4;
constexpr int EXIT_CODE_SNAPSHOT_FAILED = 5;
constexpr int EXIT_CODE_CLOCK_FAILED = 6;
constexpr int EXIT_CODE_CONSERVATION_FAILED = 7;
constexpr uint64_t NS_PER_SECOND = UINT64_C(1000000000);
// "<program> --controls <permutation>"
constexpr int CONTROLS_MODE_ARGC = 3;
constexpr int CONTROLS_VALUE_ARG = 2;
// One lane per Control value; the atomic lane bumps ATOMIC_SLOT_COUNT slots per iteration.
constexpr size_t CONTROL_LANE_COUNT = 4;
constexpr size_t ATOMIC_SLOT_COUNT = 3;

template <typename T>
inline T Opaque(T value) noexcept
{
    asm volatile("" : "+r"(value));
    return value;
}

__attribute__((noinline)) void Run(const ibmw_reporter_v1* api, ibmw_reporter_slot_v1* slot, uint64_t count)
{
    // This is the actual ABI indirect call and stable null branch used by the
    // iceoryx extension helper after binding. LoanSerializedSample itself needs
    // live IPC and is therefore covered by E2E rather than this inner loop.
    for (uint64_t i = 0; i < count; ++i) {
        const ibmw_reporter_v1* observed = Opaque(api);
        if (observed != nullptr) {
            observed->add(observed->owner, slot, 1);
        }
    }
}

enum class Control { kEmpty, kNull, kNoopAbi, kAtomic };

struct LaneResult {
    uint64_t elapsed_ns{};
    double ns_per_message{};
};

uint64_t MonotonicNowNs()
{
    timespec value{};
#ifdef CLOCK_MONOTONIC_RAW
    constexpr clockid_t clock = CLOCK_MONOTONIC_RAW;
#else
    constexpr clockid_t clock = CLOCK_MONOTONIC;
#endif
    if (clock_gettime(clock, &value) != 0) {
        std::cerr << "clock_gettime failed\n";
        std::exit(EXIT_CODE_CLOCK_FAILED);
    }
    return static_cast<uint64_t>(value.tv_sec) * NS_PER_SECOND + static_cast<uint64_t>(value.tv_nsec);
}

__attribute__((noinline)) void NoopAdd(void* owner, ibmw_reporter_slot_v1* slot, uint64_t value)
{
    asm volatile("" : : "r"(owner), "r"(slot), "r"(value) : "memory");
}

__attribute__((noinline)) void RunControl(Control control, const ibmw_reporter_v1* realApi,
                                          const std::array<ibmw_reporter_slot_v1*, ATOMIC_SLOT_COUNT>& slots,
                                          uint64_t count)
{
    static const ibmw_reporter_v1 noopApi{
        IBMW_REPORTER_ABI_VERSION_V1, sizeof(ibmw_reporter_v1), nullptr, nullptr, &NoopAdd, {0}, nullptr};
    auto* noopSlot = reinterpret_cast<ibmw_reporter_slot_v1*>(const_cast<int*>(&kMetricsOwner));
    for (uint64_t i = 0; i < count; ++i) {
        switch (control) {
            case Control::kEmpty:
                asm volatile("" : : "r"(i) : "memory");
                break;
            case Control::kNull: {
                const ibmw_reporter_v1* first = Opaque<const ibmw_reporter_v1*>(nullptr);
                if (first != nullptr) {
                    first->add(first->owner, nullptr, 1);
                }
                const ibmw_reporter_v1* second = Opaque<const ibmw_reporter_v1*>(nullptr);
                if (second != nullptr) {
                    second->add(second->owner, nullptr, 1);
                }
                const ibmw_reporter_v1* third = Opaque<const ibmw_reporter_v1*>(nullptr);
                if (third != nullptr) {
                    third->add(third->owner, nullptr, 1);
                }
                break;
            }
            case Control::kNoopAbi: {
                const ibmw_reporter_v1* api = Opaque(&noopApi);
                api->add(api->owner, noopSlot, 1);
                api->add(api->owner, noopSlot, 1);
                api->add(api->owner, noopSlot, 1);
                break;
            }
            case Control::kAtomic: {
                const ibmw_reporter_v1* api = Opaque(realApi);
                api->add(api->owner, slots[0], 1);
                api->add(api->owner, slots[1], 1);
                api->add(api->owner, slots.back(), 1);
                break;
            }
        }
    }
}

bool ParseControls(std::string_view text, std::array<Control, CONTROL_LANE_COUNT>* controls,
                   std::array<std::string_view, CONTROL_LANE_COUNT>* names)
{
    constexpr std::array<std::string_view, CONTROL_LANE_COUNT> expected{"empty", "null", "noop_abi", "atomic"};
    size_t begin = 0;
    for (size_t i = 0; i < controls->size(); ++i) {
        const size_t end = text.find(',', begin);
        if ((i != controls->size() - 1 && end == std::string_view::npos) ||
            (i == controls->size() - 1 && end != std::string_view::npos)) {
            return false;
        }
        const std::string_view name = text.substr(begin, end - begin);
        size_t index = 0;
        while (index < expected.size() && expected[index] != name) {
            ++index;
        }
        if (index == expected.size()) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if ((*names)[j] == name) {
                return false;
            }
        }
        (*controls)[i] = static_cast<Control>(index);
        (*names)[i] = name;
        begin = end + 1;
    }
    return true;
}
#ifdef IBMW_ENABLE_CORE_METRICS
// Registers one reporter slot per atomic metric; false on the first failure.
bool RegisterControlSlots(const ibmw_reporter_v1* api, std::array<ibmw_reporter_slot_v1*, ATOMIC_SLOT_COUNT>* slots)
{
    constexpr std::array<const char*, ATOMIC_SLOT_COUNT> metricNames{"micro_atomic_0", "micro_atomic_1",
                                                                     "micro_atomic_2"};
    static constexpr char kind[] = "reporter_micro_control";
    for (size_t i = 0; i < slots->size(); ++i) {
        ibmw_reporter_slot_descriptor_v1 descriptor{};
        descriptor.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
        descriptor.struct_size = sizeof(descriptor);
        descriptor.kind = {kind, sizeof(kind) - 1};
        descriptor.metric = {metricNames[i], std::strlen(metricNames[i])};
        (*slots)[i] = api->register_slot(api->owner, &descriptor);
        if ((*slots)[i] == nullptr) {
            return false;
        }
    }
    return true;
}

void PrintControlsReport(const std::array<std::string_view, CONTROL_LANE_COUNT>& controlNames,
                         const std::array<LaneResult, CONTROL_LANE_COUNT>& results, uint64_t expectedAtomic,
                         uint64_t observedAtomic, bool conservationValid)
{
    std::cout << std::setprecision(std::numeric_limits<double>::max_digits10) << "{\"order\":[";
    for (size_t i = 0; i < controlNames.size(); ++i) {
        if (i != 0) {
            std::cout << ',';
        }
        std::cout << '\"' << controlNames[i] << '\"';
    }
    std::cout << "],\"iterations\":" << kMeasured << ",\"warmup\":" << kWarmup << ",\"lanes\":{";
    constexpr std::array<std::string_view, CONTROL_LANE_COUNT> laneNames{"empty", "null", "noop_abi", "atomic"};
    for (size_t i = 0; i < laneNames.size(); ++i) {
        if (i != 0) {
            std::cout << ',';
        }
        std::cout << '\"' << laneNames[i] << "\":{\"elapsed_ns\":" << results[i].elapsed_ns;
        std::cout << ",\"ns_per_message\":" << results[i].ns_per_message << '}';
    }
    std::cout << "},\"atomic\":{\"expected_count\":" << expectedAtomic << ",\"observed_count\":" << observedAtomic;
    std::cout << "},\"conservation_valid\":" << (conservationValid ? "true" : "false") << "}\n";
}

int RunControlsMode(ibmw::runtime::core::observability::Controller& metrics, bool countersRequested,
                    const ibmw_reporter_v1* api, const std::array<Control, CONTROL_LANE_COUNT>& controls,
                    const std::array<std::string_view, CONTROL_LANE_COUNT>& controlNames)
{
    if (!countersRequested || api == nullptr) {
        std::cerr << "controls mode requires IBMW_CORE_METRICS=counters and a "
                     "real Reporter binding\n";
        metrics.FinalizeSnapshot(&kMetricsOwner);
        return EXIT_CODE_PRECONDITION_FAILED;
    }
    std::array<ibmw_reporter_slot_v1*, ATOMIC_SLOT_COUNT> slots{};
    if (!RegisterControlSlots(api, &slots)) {
        std::cerr << "Reporter control slot registration failed\n";
        metrics.FinalizeSnapshot(&kMetricsOwner);
        return EXIT_CODE_SLOT_REGISTRATION_FAILED;
    }
    metrics.Start(&kMetricsOwner);
    std::array<LaneResult, CONTROL_LANE_COUNT> results{};
    for (size_t position = 0; position < controls.size(); ++position) {
        const Control lane = controls[position];
        RunControl(lane, api, slots, kWarmup);
        const uint64_t startNs = MonotonicNowNs();
        RunControl(lane, api, slots, kMeasured);
        const uint64_t elapsedNs = MonotonicNowNs() - startNs;
        const size_t index = static_cast<size_t>(lane);
        results[index] = {elapsedNs, static_cast<double>(elapsedNs) / kMeasured};
    }
    const uint64_t expectedAtomic = ATOMIC_SLOT_COUNT * (kWarmup + kMeasured);
    uint64_t observedAtomic = 0;
    for (ibmw_reporter_slot_v1* slot : slots) {
        const auto* reporterSlot =
            reinterpret_cast<const ibmw::runtime::core::observability::Registry::ReporterSlot*>(slot);
        observedAtomic += metrics.registry().ReporterValueForTesting(reporterSlot);
    }
    const bool conservationValid = observedAtomic == expectedAtomic;
    const bool controlsSnapshotValid = metrics.FinalizeSnapshot(&kMetricsOwner);
    if (!controlsSnapshotValid) {
        std::cerr << "Core Metrics final snapshot failed\n";
        return EXIT_CODE_SNAPSHOT_FAILED;
    }
    PrintControlsReport(controlNames, results, expectedAtomic, observedAtomic, conservationValid);
    return conservationValid ? 0 : EXIT_CODE_CONSERVATION_FAILED;
}
#endif

// Reads the slot kind override from IBMW_REPORTER_HOT_KIND; false when it is invalid.
bool ReadHotKind(std::string_view* hotKind)
{
    if (const char* requestedKind = std::getenv("IBMW_REPORTER_HOT_KIND")) {
        *hotKind = requestedKind;
        if (*hotKind != "direct_iceoryx_loan" && *hotKind != "direct_shm_loan") {
            std::cerr << "IBMW_REPORTER_HOT_KIND must be direct_iceoryx_loan or "
                         "direct_shm_loan\n";
            return false;
        }
    }
    return true;
}
// Times the hot hook against one slot of the requested kind (or the unbound
// null path) and prints the result as JSON.
int RunHotMode(const ibmw_reporter_v1* api, std::string_view hotKind)
{
#ifdef IBMW_ENABLE_CORE_METRICS
    auto& metrics = ibmw::runtime::core::observability::CoreMetricsController();
#endif
    ibmw_reporter_slot_v1* slot = nullptr;
    if (api != nullptr) {
        static constexpr char metric[] = "hot_hook";
        ibmw_reporter_slot_descriptor_v1 d{};
        d.abi_version = IBMW_REPORTER_ABI_VERSION_V1;
        d.struct_size = sizeof(d);
        d.kind = {hotKind.data(), hotKind.size()};
        d.metric = {metric, sizeof(metric) - 1};
        slot = api->register_slot(api->owner, &d);
        if (slot == nullptr) {
            std::cerr << "Reporter slot registration failed\n";
#ifdef IBMW_ENABLE_CORE_METRICS
            metrics.FinalizeSnapshot(&kMetricsOwner);
#endif
            return EXIT_CODE_SLOT_REGISTRATION_FAILED;
        }
    }
#ifdef IBMW_ENABLE_CORE_METRICS
    metrics.Start(&kMetricsOwner);
#endif
    Run(api, slot, kWarmup);
    const auto begin = std::chrono::steady_clock::now();
    Run(api, slot, kMeasured);
    const auto end = std::chrono::steady_clock::now();
#ifdef IBMW_ENABLE_CORE_METRICS
    if (!metrics.FinalizeSnapshot(&kMetricsOwner)) {
        std::cerr << "Core Metrics final snapshot failed\n";
        return EXIT_CODE_SNAPSHOT_FAILED;
    }
#endif
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count();
    std::cout << "{\"iterations\":" << kMeasured << ",\"elapsed_ns\":" << ns;
    std::cout << ",\"ns_per_op\":" << (static_cast<double>(ns) / kMeasured);
    std::cout << ",\"reporter_bound\":" << (api ? "true" : "false") << "}\n";
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    const bool controlsMode = argc == CONTROLS_MODE_ARGC && std::strcmp(argv[1], "--controls") == 0;
    if (argc != 1 && !controlsMode) {
        std::cerr << "usage: " << argv[0] << " [--controls empty,null,noop_abi,atomic]\n";
        return 1;
    }
    std::array<Control, CONTROL_LANE_COUNT> controls{};
    std::array<std::string_view, CONTROL_LANE_COUNT> controlNames{};
    if (controlsMode && !ParseControls(argv[CONTROLS_VALUE_ARG], &controls, &controlNames)) {
        std::cerr << "--controls requires exactly one permutation of "
                     "empty,null,noop_abi,atomic\n";
        return 1;
    }
    // The slot kind names the gate this run belongs to; the hook itself is the
    // same ABI call for every transport.
    std::string_view hotKind = "direct_iceoryx_loan";
    if (!ReadHotKind(&hotKind)) {
        return 1;
    }
#ifdef IBMW_ENABLE_CORE_METRICS
    auto& metrics = ibmw::runtime::core::observability::CoreMetricsController();
    metrics.Initialize(&kMetricsOwner);
    const char* mode = std::getenv("IBMW_CORE_METRICS");
    const bool countersRequested = mode != nullptr && std::string_view(mode) == "counters";
    if (metrics.Enabled() != countersRequested) {
        std::cerr << "Core Metrics initialization did not select the requested mode\n";
        return EXIT_CODE_METRICS_MODE_MISMATCH;
    }
#endif
    // A counters run is meaningful only when the reporter ABI is actually
    // bound; an off/null run is the compile-out baseline, not instrumentation.
    const ibmw_reporter_v1* api = ibmw_reporter_query_v1();
#ifdef IBMW_ENABLE_CORE_METRICS
    if ((api != nullptr) != countersRequested) {
        std::cerr << "Reporter binding does not match the Core Metrics mode\n";
        metrics.FinalizeSnapshot(&kMetricsOwner);
        return EXIT_CODE_PRECONDITION_FAILED;
    }
#endif
    if (controlsMode) {
#ifndef IBMW_ENABLE_CORE_METRICS
        std::cerr << "controls mode requires instrumented Core Metrics\n";
        return EXIT_CODE_PRECONDITION_FAILED;
#else
        return RunControlsMode(metrics, countersRequested, api, controls, controlNames);
#endif
    }
    return RunHotMode(api, hotKind);
}
