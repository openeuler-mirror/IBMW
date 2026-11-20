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

#include "module_doctor.h"

#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "engine/runtime_graph/runtime_graph_client.h"
#include "engine/runtime_graph/runtime_registry.h"
#include "module_check.h"

namespace ibmw::cli::doctor {
namespace {
namespace graph = runtime::core::runtime_graph;

void PrintSummary(const ModuleCheckSummary& summary)
{
    std::cout << "Module lifecycle checks: " << summary.ok << " OK, " << summary.warnings << " WARN, ";
    std::cout << summary.skipped << " SKIP";
    if (summary.query_errors) {
        std::cout << "; query errors: " << summary.query_errors;
    }
    std::cout << '\n';
}
} // namespace

void AddModuleDoctorOptions(Command& command, bool root)
{
    command.AddOption("--runtime", {}, "id", "Only check module lifecycle records in this local runtime",
                      OptionValueMode::kRequired);
    if (!root) {
        command.AddOption("--registry-path", {}, "path",
                          "Local registry root (default: " + extension::DefaultRuntimeRegistryPath().string() + ")",
                          OptionValueMode::kRequired);
        command.AddOption("--report", {}, {}, "Print all recorded initialization/start results");
        command.AddOption("--report-failed", {}, {}, "Print only recorded initialization/start failures");
        command.AddOption("--include-warnings", {}, {}, "Return failure (1) for recorded module lifecycle failures");
    }
}

ModuleDoctorOptions PrepareModuleCheck(const Invocation& invocation)
{
    for (const auto* flag : {"--runtime", "--registry-path", "--report", "--report-failed", "--include-warnings"}) {
        const auto entry = invocation.options.find(flag);
        if (entry == invocation.options.end()) {
            continue;
        }
        if (entry->second.size() != 1) {
            throw std::invalid_argument(std::string(flag) + " must be specified once.");
        }
        if ((entry->first == "--runtime" || entry->first == "--registry-path") && entry->second.front().empty()) {
            throw std::invalid_argument(std::string(flag) + " requires a nonempty value.");
        }
    }
    if (invocation.HasOption("--report") && invocation.HasOption("--report-failed")) {
        throw std::invalid_argument("--report and --report-failed are mutually exclusive.");
    }
    return {
        .registry_path = invocation.OptionValue("--registry-path", extension::DefaultRuntimeRegistryPath().string()),
        .runtime = invocation.OptionValue("--runtime")};
}

namespace {
struct ModuleReportMode {
    bool report = false;
    bool failedOnly = false;
};

void ReportSkip(ModuleCheckSummary& summary, bool failedOnly, const std::string& runtimeId, const char* reason)
{
    ++summary.skipped;
    if (failedOnly) {
        return;
    }
    std::cout << "[SKIP] module";
    if (!runtimeId.empty()) {
        std::cout << " runtime=" << std::quoted(runtimeId);
    }
    std::cout << '\n' << "  " << reason << '\n';
}

void ReportQueryError(ModuleCheckSummary& summary, const std::string& runtimeId, const char* reason)
{
    ++summary.query_errors;
    std::cerr << "ibmw doctor module: error: ";
    if (!runtimeId.empty()) {
        std::cerr << "runtime " << std::quoted(runtimeId) << ": ";
    }
    std::cerr << reason << '\n';
}

const char* CountModuleResult(CheckStatus status, ModuleCheckSummary& summary)
{
    if (status == CheckStatus::kOk) {
        ++summary.ok;
        return "OK";
    }
    if (status == CheckStatus::kWarning) {
        ++summary.warnings;
        return "WARN";
    }
    ++summary.skipped;
    return "SKIP";
}

void PrintModuleResults(const graph::RuntimeRegistration& runtime, const std::vector<ModuleCheckResult>& results,
                        const ModuleReportMode& mode, ModuleCheckSummary& summary)
{
    for (const auto& result : results) {
        const char* status = CountModuleResult(result.status, summary);
        if (!mode.report && result.status != CheckStatus::kWarning &&
            (result.status != CheckStatus::kSkipped || mode.failedOnly)) {
            continue;
        }
        std::cout << '[' << status << "] module runtime=" << std::quoted(runtime.runtime_id) << " pid=" << runtime.pid;
        std::cout << " module=" << std::quoted(result.module) << " kind=" << result.kind << " phase=" << result.phase;
        if (mode.report) {
            std::cout << " updated_at_unix_ms=" << result.updated_at_unix_ms;
        }
        std::cout << '\n' << "  " << result.message << '\n';
    }
}

void CheckRuntimeModules(const graph::RuntimeRegistration& runtime, const ModuleReportMode& mode,
                         ModuleCheckSummary& summary)
{
    try {
        const auto snapshot = graph::RuntimeGraphAgentClient(runtime.control_socket).ListModuleLifecycle();
        // Validate the complete response before printing any successful result.
        const auto results = CheckModuleLifecycle(snapshot);
        if (results.empty()) {
            ReportSkip(summary, mode.failedOnly, runtime.runtime_id, "No module lifecycle records were returned.");
        }
        PrintModuleResults(runtime, results, mode, summary);
    } catch (const std::exception& failure) {
        ReportQueryError(summary, runtime.runtime_id, failure.what());
    }
}
} // namespace

ModuleCheckSummary RunModuleChecks(const ModuleDoctorOptions& options, const Invocation& invocation)
{
    ModuleCheckSummary summary;
    const ModuleReportMode mode{.report = invocation.HasOption("--report"),
                                .failedOnly = invocation.HasOption("--report-failed")};

    std::vector<graph::RuntimeRegistration> runtimes;
    try {
        runtimes = graph::RuntimeRegistry(options.registry_path).InspectLocalRuntimes();
    } catch (const std::exception& failure) {
        ReportQueryError(summary, {}, failure.what());
        PrintSummary(summary);
        return summary;
    }
    bool found = false;
    for (const auto& runtime : runtimes) {
        if (!options.runtime.empty() && runtime.runtime_id != options.runtime) {
            continue;
        }
        found = true;
        CheckRuntimeModules(runtime, mode, summary);
    }
    if (!found) {
        if (options.runtime.empty()) {
            ReportSkip(summary, mode.failedOnly, {}, "No live local runtimes were found in the selected registry.");
        } else {
            ReportQueryError(summary, options.runtime, "Runtime was not found in the selected local registry.");
        }
    }
    if (mode.report) {
        std::cout << "Module scope: recorded initialization/start outcomes only, not current business health. "
                     "Records are in memory; queries require a serving Runtime Agent.\n";
    }
    PrintSummary(summary);
    return summary;
}

int RunModuleDoctor(const Invocation& invocation)
{
    const auto summary = RunModuleChecks(PrepareModuleCheck(invocation), invocation);
    if (summary.query_errors) {
        return 2;
    }
    return summary.warnings && invocation.HasOption("--include-warnings") ? 1 : 0;
}
} // namespace ibmw::cli::doctor
