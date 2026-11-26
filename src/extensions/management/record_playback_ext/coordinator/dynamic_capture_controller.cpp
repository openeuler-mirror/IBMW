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

#include "record_playback_ext/coordinator/dynamic_capture_controller.h"

#include <algorithm>
#include <exception>

#include "base/exception.h"

namespace ibmw::extensions::record_playback_extension {

DynamicCaptureController::DynamicCaptureController(ibmw::transport::SerializedMessageCallback callback,
                                                   EventCallback eventCallback)
    : callback_(std::move(callback)), event_callback_(std::move(eventCallback))
{
    MW_ASSERT(callback_, "Dynamic capture callback cannot be empty.");
}

DynamicCaptureController::~DynamicCaptureController()
{
    try {
        StopAll();
    } catch (...) {
        // A destructor must not throw; stopping is best effort.
    }
}

void DynamicCaptureController::Reconcile(const std::set<std::string>& selectedTopics, const CaptureGraph& graph,
                                         const PlanBuilder& buildPlan, const RegistrySubscriptionFilter& available)
{
    for (auto& [topic, entry] : entries_) {
        if (entry.active && (!selectedTopics.contains(topic) || !SourceStillAvailable(*entry.plan, graph, available))) {
            Stop(topic, entry);
        }
    }

    for (const auto& topic : selectedTopics) {
        if (graph.Find(topic).empty()) {
            continue;
        }
        auto existing = entries_.find(topic);
        if (existing != entries_.end() && existing->second.active) {
            continue;
        }
        if (existing != entries_.end() && SourceStillAvailable(*existing->second.plan, graph, available)) {
            Start(topic, existing->second);
            continue;
        }

        auto plan = buildPlan(topic);
        MW_ASSERT(!plan.Entries().empty(), "Capture planner returned an empty plan for topic '{}'.", topic);
        Entry replacement{.plan = std::make_unique<CapturePlan>(std::move(plan))};
        if (existing == entries_.end()) {
            existing = entries_.emplace(topic, std::move(replacement)).first;
        } else {
            existing->second = std::move(replacement);
        }
        Start(topic, existing->second);
    }
}

void DynamicCaptureController::StopAll()
{
    std::exception_ptr firstError;
    for (auto& [topic, entry] : entries_) {
        if (!entry.active) {
            continue;
        }
        try {
            Stop(topic, entry);
        } catch (...) {
            if (!firstError) {
                firstError = std::current_exception();
            }
        }
    }
    if (firstError) {
        std::rethrow_exception(firstError);
    }
}

size_t DynamicCaptureController::ActiveCount() const noexcept
{
    size_t count = 0;
    for (const auto& [topic, entry] : entries_) {
        static_cast<void>(topic);
        count += entry.active ? 1 : 0;
    }
    return count;
}

bool DynamicCaptureController::SourceStillAvailable(const CapturePlan& plan, const CaptureGraph& graph,
                                                    const RegistrySubscriptionFilter& available)
{
    if (plan.Entries().empty()) {
        return false;
    }
    const auto current = graph.Subscriptions(plan.Entries().front().endpoint.topic.topic, available);
    const auto& entries = plan.Entries();
    auto stillSubscribed = [&current](const auto& entry) {
        return std::any_of(current.begin(), current.end(),
                           [&entry](const auto& endpoint) { return entry.endpoint.SameSubscription(endpoint); });
    };
    return entries.size() == current.size() && std::all_of(entries.begin(), entries.end(), stillSubscribed);
}

void DynamicCaptureController::Start(std::string_view topic, Entry& entry)
{
    MW_ASSERT(entry.plan != nullptr && !entry.active, "Invalid capture state.");
    entry.plan->StartAll(callback_);
    entry.active = true;
    if (event_callback_) {
        for (const auto& source : entry.plan->Entries()) {
            event_callback_(topic, source.description, true);
        }
    }
}

void DynamicCaptureController::Stop(std::string_view topic, Entry& entry)
{
    MW_ASSERT(entry.plan != nullptr && entry.active, "Invalid capture state.");
    entry.active = false;
    entry.plan->StopAll();
    if (event_callback_) {
        for (const auto& source : entry.plan->Entries()) {
            event_callback_(topic, source.description, false);
        }
    }
}

} // namespace ibmw::extensions::record_playback_extension
