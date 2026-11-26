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

#include "observability/core_metrics.h"

namespace ibmw::runtime::core::observability {

void Registry::ResetReporterLocked()
{
    reporter_state_ = nullptr;
}
void Registry::DestroyReporter() noexcept
{
    reporter_state_ = nullptr;
}
void Registry::AppendReporterJsonlLocked(std::ostringstream&, uint64_t&) const {}
size_t Registry::ReporterStorageSizeLocked() const noexcept
{
    return 0;
}
Registry::ReporterSlot* Registry::RegisterReporterSlot(const ibmw_reporter_slot_descriptor_v1*)
{
    return nullptr;
}
bool Registry::PrepareReporterBatch(const ibmw_reporter_slot_descriptor_v1*, size_t, ibmw_reporter_slot_v1**,
                                    ibmw_reporter_batch_transaction_v1**)
{
    return false;
}
bool Registry::CommitReporterBatch(ibmw_reporter_batch_transaction_v1*)
{
    return false;
}
void Registry::AbortReporterBatch(ibmw_reporter_batch_transaction_v1*) noexcept {}
bool Registry::HasPendingReporterBatches() const noexcept
{
    return false;
}
uint64_t Registry::ReporterValueForTesting(const ReporterSlot*) const noexcept
{
    return 0;
}

Registry::ReporterSlot* Controller::RegisterReporterSlot(const ibmw_reporter_slot_descriptor_v1*) noexcept
{
    return nullptr;
}
bool Controller::PrepareReporterBatch(const ibmw_reporter_slot_descriptor_v1*, size_t, ibmw_reporter_slot_v1**,
                                      ibmw_reporter_batch_transaction_v1**) noexcept
{
    return false;
}
bool Controller::CommitReporterBatch(ibmw_reporter_batch_transaction_v1*) noexcept
{
    return false;
}
void Controller::AbortReporterBatch(ibmw_reporter_batch_transaction_v1*) noexcept {}

} // namespace ibmw::runtime::core::observability
