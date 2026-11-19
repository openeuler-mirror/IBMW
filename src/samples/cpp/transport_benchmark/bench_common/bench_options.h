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

// Unified yaml options block parsed by all six transport_benchmark samples.
// Every sample's pub/sub yaml MUST contain a top-level `bench_options`
// node with the schema documented in BenchOptions below. The publisher and
// subscriber side may diverge on `csv_path` (publisher usually has none),
// but `payload_bytes`, `hz`, `duration_sec`, `message_count`, `label` MUST agree -- the
// subscriber uses them to size its sample reservation and label the CSV
// row, the publisher uses them to drive the send loop.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>

#include "yaml-cpp/yaml.h"

#include "base/benchmark_util.h"

namespace ibmw::samples::transport_benchmark {

struct BenchOptions {
    // Total user-payload bytes per message (must be >= 16 = sizeof header).
    size_t payload_bytes{1024};
    // Publish rate in Hz (publisher-side only). Subscriber ignores.
    uint32_t hz{100};
    // Run duration in seconds. Both sides shut down after this.
    uint32_t duration_sec{30};
    // Fixed-count mode. 0 keeps the historical duration-based loop; >0 makes
    // publishers stop after exactly this many messages so external harnesses can
    // compare against fixed-count competitors such as native ROS2 executors.
    uint32_t message_count{0};
    // Optional publisher-side delay after all writers are registered and the
    // engine has started. Fixed-count comparison harnesses use this as the IBMW
    // equivalent of a native ROS2 wait-for-match window.
    uint32_t start_delay_ms{0};
    // Free-form label written into the CSV `label` column. Convention:
    //   "<sample>_<size>"  e.g. "iox_loaned_pod_1KB"
    std::string label{"unlabeled"};
    // Subscriber-side: where the CSV summary row is appended after the run.
    // Empty string => no CSV output (just stdout summary).
    std::string csv_path;
    // Publisher-side warmup messages NOT included in latency stats.
    // Helps avoid first-publish JIT/COW penalties skewing percentiles.
    uint32_t warmup_messages{50};
    // New options remain appended to preserve positional aggregate initializers.
    // Transport topic. Existing samples retain their historical defaults.
    std::string topic;
    std::string status_path;
    std::string publisher_status_path;
    // Performance-gate mode: publish in fixed batches.  A zero target rate is
    // an explicitly unpaced capacity run; otherwise pacing occurs once per
    // batch (never once per message).
    uint32_t batch_size{1};
    // Optional wall-clock measurement window used by the performance gate.
    // Zero measured_sec preserves the historical sequence-based warmup mode.
    uint32_t warmup_sec{0};
    uint32_t measured_sec{0};
    uint64_t measure_begin_monotonic_ns{0};
    uint64_t measure_end_monotonic_ns{0};
};

namespace bench_options_detail {

// Assigns node[key] to field when the key is present; keeps the default otherwise.
template <typename T>
void ReadOptional(const YAML::Node& node, const char* key, T& field)
{
    if (node[key]) {
        field = node[key].as<T>();
    }
}

// Returns the top-level `bench_options` node, or the first one nested one
// level below the root. Throws when neither exists.
inline YAML::Node FindBenchOptionsNode(const YAML::Node& root, std::string_view yamlFilePath)
{
    YAML::Node bo = root["bench_options"];
    if (!bo && root.IsMap()) {
        for (const auto& entry : root) {
            if (entry.second.IsMap() && entry.second["bench_options"]) {
                bo = entry.second["bench_options"];
                break;
            }
        }
    }
    if (!bo) {
        throw std::runtime_error(std::string("LoadBenchOptions: missing top-level 'bench_options' in ") +
                                 std::string(yamlFilePath));
    }
    return bo;
}

// Checks that the optional monotonic measurement window is consistent.
inline void ValidateMeasureWindow(const BenchOptions& opt)
{
    const uint64_t begin = opt.measure_begin_monotonic_ns;
    const uint64_t end = opt.measure_end_monotonic_ns;
    if ((begin == 0) != (end == 0)) {
        throw std::runtime_error("LoadBenchOptions: monotonic boundaries must both be zero or nonzero");
    }
    if (begin != 0 && (end <= begin || end - begin != static_cast<uint64_t>(opt.measured_sec) * 1'000'000'000ULL)) {
        throw std::runtime_error("LoadBenchOptions: monotonic interval must equal measured_sec");
    }
    if (begin != 0 && opt.duration_sec < opt.warmup_sec + opt.measured_sec) {
        throw std::runtime_error("LoadBenchOptions: duration_sec must cover warmup_sec + measured_sec");
    }
}

} // namespace bench_options_detail

// Parse the `bench_options` block from a yaml file path (typically
// returned by core.GetConfigurator().GetConfigFilePath()). Throws on
// malformed yaml; returns defaults for missing optional fields.
inline BenchOptions LoadBenchOptions(std::string_view yamlFilePath)
{
    BenchOptions opt;
    YAML::Node root = YAML::LoadFile(std::string(yamlFilePath));
    YAML::Node bo = bench_options_detail::FindBenchOptionsNode(root, yamlFilePath);
    bench_options_detail::ReadOptional(bo, "payload_bytes", opt.payload_bytes);
    bench_options_detail::ReadOptional(bo, "topic", opt.topic);
    bench_options_detail::ReadOptional(bo, "hz", opt.hz);
    bench_options_detail::ReadOptional(bo, "duration_sec", opt.duration_sec);
    bench_options_detail::ReadOptional(bo, "message_count", opt.message_count);
    bench_options_detail::ReadOptional(bo, "start_delay_ms", opt.start_delay_ms);
    bench_options_detail::ReadOptional(bo, "label", opt.label);
    bench_options_detail::ReadOptional(bo, "csv_path", opt.csv_path);
    bench_options_detail::ReadOptional(bo, "status_path", opt.status_path);
    bench_options_detail::ReadOptional(bo, "publisher_status_path", opt.publisher_status_path);
    bench_options_detail::ReadOptional(bo, "warmup_messages", opt.warmup_messages);
    if (bo["batch_size"]) {
        opt.batch_size = std::max<uint32_t>(1, bo["batch_size"].as<uint32_t>());
    }
    bench_options_detail::ReadOptional(bo, "warmup_sec", opt.warmup_sec);
    bench_options_detail::ReadOptional(bo, "measured_sec", opt.measured_sec);
    bench_options_detail::ReadOptional(bo, "measure_begin_monotonic_ns", opt.measure_begin_monotonic_ns);
    bench_options_detail::ReadOptional(bo, "measure_end_monotonic_ns", opt.measure_end_monotonic_ns);
    bench_options_detail::ValidateMeasureWindow(opt);
    return opt;
}

// Thread-safe CSV writer for benchmark summaries. First write to a
// previously-empty file emits the LatencyStats::kCsvHeader line; later
// writes (or writes to an existing non-empty file) only append the row.
// Safe to call FinalizeAndAppend() from a single thread that owns the
// LatencyStats; the mutex protects against concurrent writes from
// independent benchmark instances pointed at the same csv_path.
class BenchCsvWriter {
public:
    // Appends one row for `stats` labelled with `stats.Label()` to
    // `csv_path`. If the file is empty / does not exist, writes
    // LatencyStats::kCsvHeader first. No-op if `csv_path` is empty.
    static bool FinalizeAndAppend(std::string_view csvPath, ibmw::common::util::LatencyStats& stats)
    {
        if (csvPath.empty()) {
            return true;
        }
        static std::mutex mu;
        std::lock_guard<std::mutex> lk(mu);

        bool needHeader = false;
        {
            std::ifstream peek(std::string(csvPath), std::ios::binary | std::ios::ate);
            if (!peek.is_open() || peek.tellg() == std::streampos(0)) {
                needHeader = true;
            }
        }

        std::ofstream out(std::string(csvPath), std::ios::binary | std::ios::app);
        if (!out.is_open()) {
            std::cerr << "BenchCsvWriter: failed to open " << csvPath << " for append\n";
            return false;
        }
        if (needHeader) {
            out << ibmw::common::util::LatencyStats::kCsvHeader;
        }
        stats.AppendCsvRow(out);
        return true;
    }
};

} // namespace ibmw::samples::transport_benchmark
