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

#include "echo_command.h"

#include <charconv>
#include <deque>
#include <exception>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include "echo_formatter.h"
#include "observation_command.h"

namespace ibmw::cli::topic {
namespace {

int RunTopicEchoCommandImpl(const Invocation& invocation)
{
    auto options = ParseObservationOptions(invocation, "echo");
    const auto queueSizeText = OptionValue(invocation, "--queue-size", "100");
    size_t queueSize = 0;
    const auto [end, parseError] =
        std::from_chars(queueSizeText.data(), queueSizeText.data() + queueSizeText.size(), queueSize);
    if (parseError != std::errc{} || end != queueSizeText.data() + queueSizeText.size() || queueSize == 0) {
        throw std::invalid_argument("--queue-size requires a positive integer.");
    }
    const bool raw = invocation.HasOption("--raw");
    const bool once = invocation.HasOption("--once");
    const auto format = OptionValue(invocation, "--format", "yaml");
    if (raw && (invocation.HasOption("--field") || invocation.HasOption("--format"))) {
        throw std::invalid_argument("--raw cannot be combined with --field or --format.");
    }
    EchoFormatter formatter(format, OptionValue(invocation, "--field"), raw);
    const auto packages = invocation.options.find("--type-support");
    if (packages != invocation.options.end()) {
        for (const auto& path : packages->second) {
            formatter.LoadPackage(path);
        }
    }
    formatter.LoadConfiguration(options.subscription.config_file);
    options.subscription.prepare_registry = [&formatter](const auto& publisher) { formatter.Remember(publisher); };

    std::mutex mutex;
    std::deque<ibmw::transport::SerializedMessage> pending;
    std::exception_ptr error;
    bool acceptedOnce = false;
    size_t printed = 0;
    const int result = RunObservation(
        std::move(options),
        [&mutex, &error, &once, &acceptedOnce, &pending, &queueSize](ibmw::transport::SerializedMessage&& message) {
            std::lock_guard lock(mutex);
            if (error || (once && acceptedOnce)) {
                return;
            }
            try {
                if (pending.size() >= queueSize) {
                    throw std::runtime_error("Echo output queue is full (" + std::to_string(queueSize) +
                                             " messages); output cannot keep up with reception.");
                }
                // Queued samples can outlive the observer Engine during final drain
                // or error cleanup. Release transport-owned storage while its DSO is
                // still loaded and keep a CLI-owned copy for decoding and output.
                if (message.payload) {
                    message.payload = ibmw::transport::CopySerializedPayload(*message.payload);
                }
                pending.push_back(std::move(message));
                acceptedOnce = true;
            } catch (...) {
                error = std::current_exception();
            }
        },
        {},
        [&mutex, &error, &pending, &formatter, &format, &raw, &printed, &once] {
            std::deque<ibmw::transport::SerializedMessage> batch;
            {
                std::lock_guard lock(mutex);
                if (error) {
                    std::rethrow_exception(error);
                }
                batch.swap(pending);
            }
            for (const auto& message : batch) {
                std::cout << formatter.Format(message) << (format == "json" && !raw ? "\n" : "\n---\n");
                std::cout.flush();
                if (!std::cout) {
                    throw std::runtime_error("Cannot write echo output.");
                }
                ++printed;
            }
            return once && printed != 0;
        });
    if (printed == 0) {
        std::cerr << "ibmw topic echo: no messages received.\n";
    }
    return result;
}

} // namespace

void AddEchoCommand(Command& topic)
{
    using Mode = OptionValueMode;
    auto& echo = topic.AddSubcommand("echo", "Print received topic messages");
    echo.SetHandler(RunTopicEchoCommandImpl);
    AddObservationOptions(echo);
    echo.AddOption("--once", {}, {}, "Print one message and exit");
    echo.AddOption("--queue-size", {}, "messages",
                   "Maximum messages waiting for output, positive integer (default: 100)", Mode::kRequired);
    echo.AddOption("--field", {}, "path", "Print a dot-separated field path (numeric segments index arrays)",
                   Mode::kRequired);
    echo.AddOption("--format", {}, "format", "yaml (default) or json (one JSON value per line)", Mode::kRequired);
    echo.AddOption("--type-support", {}, "path", "Local TypeSupport package for binary-to-text decoding; repeatable",
                   Mode::kRequired);
    echo.AddOption("--raw", {}, {}, "Print serialized bytes as hexadecimal without decoding");
}

} // namespace ibmw::cli::topic
