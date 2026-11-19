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

// Cross-process latency measurement utilities for IBMW benchmarks.
//
// Why a dedicated header (instead of reusing time_util.h)?
//   - time_util.h templates default to std::chrono::system_clock, which is
//     wall-clock and may jump backwards on NTP correction.
//   - For latency micro-benchmarks across processes we want a monotonic clock
//     that is *coherent across processes on the same host*. On Linux, both
//     CLOCK_MONOTONIC and the libstdc++ std::chrono::steady_clock satisfy that.
//   - We expose the raw clock_gettime(CLOCK_MONOTONIC) wrapper so the timestamp
//     embedded in a payload by process A can be subtracted from process B's
//     read on the exact same clock source. CLOCK_MONOTONIC_RAW is intentionally
//     NOT used (no NTP slewing => coherent across CPUs without further work).
//
// Provides:
//   ibmw::common::util::MonotonicNs()       - uint64_t ns since arbitrary epoch
//   ibmw::common::util::LatencyStats        - online sample collector with
//                                             min/avg/p50/p90/p99/p99.9/max
//                                             + jitter (stddev) + CSV export.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace ibmw::common::util {

// Returns CLOCK_MONOTONIC nanoseconds. Suitable for cross-process latency
// measurement on the same host.
inline uint64_t MonotonicNs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1'000'000'000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

// Online latency-sample collector for benchmarks.
// Stores all samples in-memory (typical bench: 30s * 100Hz = 3000 samples,
// 24KB). Use Reserve() if a larger run is planned.
class LatencyStats {
public:
    struct Summary {
        size_t count{0};
        double min_ns{0};
        double max_ns{0};
        double avg_ns{0};
        double stddev_ns{0}; // jitter
        double p50_ns{0};
        double p90_ns{0};
        double p99_ns{0};
        double p999_ns{0};
    };

    LatencyStats() = default;
    explicit LatencyStats(std::string label) : label_(std::move(label)) {}

    void Reserve(size_t n) { samples_.reserve(n); }
    void Add(uint64_t latencyNs) { samples_.push_back(latencyNs); }
    size_t Count() const { return samples_.size(); }
    const std::string& Label() const { return label_; }
    const std::vector<uint64_t>& Samples() const { return samples_; }

    // Computes summary. Sorts samples internally (mutable view via Compute()
    // after which Samples() is sorted ascending).
    Summary Compute()
    {
        Summary s;
        s.count = samples_.size();
        if (s.count == 0) {
            return s;
        }

        std::sort(samples_.begin(), samples_.end());
        s.min_ns = static_cast<double>(samples_.front());
        s.max_ns = static_cast<double>(samples_.back());

        long double sum = 0.0L;
        for (auto v : samples_) {
            sum += static_cast<long double>(v);
        }
        s.avg_ns = static_cast<double>(sum / static_cast<long double>(s.count));

        long double var = 0.0L;
        for (auto v : samples_) {
            long double d = static_cast<long double>(v) - s.avg_ns;
            var += d * d;
        }
        s.stddev_ns = static_cast<double>(std::sqrt(var / static_cast<long double>(s.count)));

        s.p50_ns = Percentile(QUANTILE_P50);
        s.p90_ns = Percentile(QUANTILE_P90);
        s.p99_ns = Percentile(QUANTILE_P99);
        s.p999_ns = Percentile(QUANTILE_P999);
        return s;
    }

    // CSV header for AppendCsvRow(). Caller writes once per file.
    static constexpr std::string_view kCsvHeader =
        "label,count,min_us,avg_us,stddev_us,p50_us,p90_us,p99_us,p999_us,max_us\n";

    // Appends one CSV row to `out` using us (microsecond) units.
    void AppendCsvRow(std::ostream& out)
    {
        auto s = Compute();
        auto toUs = [](double ns) { return ns / NS_PER_US; };
        out << label_ << ',' << s.count << ',' << toUs(s.min_ns) << ',' << toUs(s.avg_ns) << ',' << toUs(s.stddev_ns)
            << ',' << toUs(s.p50_ns) << ',' << toUs(s.p90_ns) << ',' << toUs(s.p99_ns) << ',' << toUs(s.p999_ns) << ','
            << toUs(s.max_ns) << '\n';
    }

    // Human-readable single-line summary (us units).
    std::string ToHumanString()
    {
        auto s = Compute();
        char buf[512];
        // A truncated summary (very long label) is still readable.
        static_cast<void>(snprintf(buf, sizeof(buf),
                                   "[%s] n=%zu min=%.2fus avg=%.2fus p50=%.2fus p90=%.2fus "
                                   "p99=%.2fus p99.9=%.2fus max=%.2fus stddev=%.2fus",
                                   label_.c_str(), s.count, s.min_ns / NS_PER_US, s.avg_ns / NS_PER_US,
                                   s.p50_ns / NS_PER_US, s.p90_ns / NS_PER_US, s.p99_ns / NS_PER_US,
                                   s.p999_ns / NS_PER_US, s.max_ns / NS_PER_US, s.stddev_ns / NS_PER_US));
        return std::string(buf);
    }

private:
    static constexpr double NS_PER_US = 1000.0;
    static constexpr double QUANTILE_P50 = 0.50;
    static constexpr double QUANTILE_P90 = 0.90;
    static constexpr double QUANTILE_P99 = 0.99;
    static constexpr double QUANTILE_P999 = 0.999;

    // Nearest-rank percentile. Requires samples_ already sorted ascending.
    double Percentile(double q) const
    {
        if (samples_.empty()) {
            return 0.0;
        }
        // index = ceil(q * n) - 1, clamped to [0, n-1]
        size_t n = samples_.size();
        size_t idx = static_cast<size_t>(std::ceil(q * static_cast<double>(n)));
        if (idx == 0) {
            idx = 1;
        }
        if (idx > n) {
            idx = n;
        }
        return static_cast<double>(samples_[idx - 1]);
    }

    std::string label_;
    std::vector<uint64_t> samples_;
};

} // namespace ibmw::common::util
