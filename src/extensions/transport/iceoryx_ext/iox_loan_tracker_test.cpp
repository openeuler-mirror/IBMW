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

#include <gtest/gtest.h>

#include <chrono>
#include <future>

#include "iceoryx_ext/iceoryx_bus.h"

namespace ibmw::extensions::iceoryx_extension {
namespace {

class ScopedTrackedLoanRelease {
public:
    ScopedTrackedLoanRelease(IoxLoanTracker& tracker, int& releases) : tracker_(tracker), releases_(releases) {}
    ~ScopedTrackedLoanRelease()
    {
        tracker_.CompleteTrackedLoan([this] { ++releases_; });
    }

private:
    IoxLoanTracker& tracker_;
    int& releases_;
};

TEST(IoxLoanTracker, ClosingRejectsNewLoansAndAllowsRetryAfterRelease)
{
    IoxLoanTracker tracker;
    int loanAttempts = 0;

    ASSERT_TRUE(tracker.TryTrackLoan([&loanAttempts] {
        ++loanAttempts;
        return true;
    }));
    EXPECT_EQ(tracker.Outstanding(), 1U);

    tracker.BeginShutdown();
    EXPECT_TRUE(tracker.IsClosing());
    EXPECT_FALSE(tracker.TryTrackLoan([&loanAttempts] {
        ++loanAttempts;
        return true;
    }));
    EXPECT_EQ(loanAttempts, 1);
    EXPECT_FALSE(tracker.WaitForLoans(std::chrono::milliseconds(1)));

    int releases = 0;
    tracker.CompleteTrackedLoan([&releases] { ++releases; });
    EXPECT_EQ(releases, 1);
    EXPECT_EQ(tracker.Outstanding(), 0U);
    EXPECT_TRUE(tracker.WaitForLoans(std::chrono::milliseconds(0)));
}

TEST(IoxLoanTracker, FailedLoanIsNotOutstanding)
{
    IoxLoanTracker tracker;
    EXPECT_FALSE(tracker.TryTrackLoan([] { return false; }));
    EXPECT_EQ(tracker.Outstanding(), 0U);
    tracker.BeginShutdown();
    EXPECT_TRUE(tracker.WaitForLoans(std::chrono::milliseconds(0)));
}

TEST(IoxLoanTracker, FailedGrowthKeepsOldLoanOutstandingUntilRaiiRelease)
{
    IoxLoanTracker tracker;
    ASSERT_TRUE(tracker.TryTrackLoan([] { return true; }));
    int releases = 0;
    {
        ScopedTrackedLoanRelease raiiRelease(tracker, releases);
        const size_t oversized = static_cast<size_t>(std::numeric_limits<uint32_t>::max()) + 1U;

        EXPECT_FALSE(tracker.ReplaceTrackedLoan([] { return NextIoxShmSize(64U, oversized).has_value(); }));
        EXPECT_EQ(tracker.Outstanding(), 1U);

        tracker.BeginShutdown();
        EXPECT_FALSE(tracker.WaitForLoans(std::chrono::milliseconds(1)));
    }

    EXPECT_EQ(releases, 1);
    EXPECT_EQ(tracker.Outstanding(), 0U);
    EXPECT_TRUE(tracker.WaitForLoans(std::chrono::milliseconds(0)));
}

TEST(IoxLoanTracker, SuccessfulReplacementKeepsOneOutstandingLoan)
{
    IoxLoanTracker tracker;
    ASSERT_TRUE(tracker.TryTrackLoan([] { return true; }));

    EXPECT_TRUE(tracker.ReplaceTrackedLoan([] { return true; }));
    EXPECT_EQ(tracker.Outstanding(), 1U);

    tracker.CompleteTrackedLoan([] {});
    EXPECT_EQ(tracker.Outstanding(), 0U);
}

TEST(IoxLoanTracker, PublisherStopAndTimeoutRemainBoundedDuringBlockedPublish)
{
    IoxLoanTracker tracker;
    ASSERT_TRUE(tracker.TryTrackLoan([] { return true; }));
    std::promise<void> publishEnteredPromise;
    auto publishEntered = publishEnteredPromise.get_future();
    std::promise<void> consumerUnblocksPromise;
    auto consumerUnblocks = consumerUnblocksPromise.get_future().share();
    auto publish = std::async(std::launch::async, [&tracker, &publishEnteredPromise, &consumerUnblocks] {
        tracker.CompleteTrackedLoan([&publishEnteredPromise, &consumerUnblocks] {
            publishEnteredPromise.set_value();
            consumerUnblocks.wait();
        });
    });
    ASSERT_EQ(publishEntered.wait_for(std::chrono::seconds(1)), std::future_status::ready);

    const auto begin = std::chrono::steady_clock::now();
    tracker.BeginShutdown();
    EXPECT_FALSE(tracker.WaitForLoans(std::chrono::milliseconds(10)));
    EXPECT_LT(std::chrono::steady_clock::now() - begin, std::chrono::milliseconds(200));
    EXPECT_TRUE(tracker.IsClosing());

    consumerUnblocksPromise.set_value();
    EXPECT_EQ(publish.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_TRUE(tracker.WaitForLoans(std::chrono::milliseconds(10)));
}

TEST(IoxOperationGate, CloseIsIrreversibleAndDrainsEstablishedLease)
{
    IoxOperationGate gate;
    auto lease = gate.TryAcquire();
    ASSERT_TRUE(lease);
    EXPECT_EQ(gate.Active(), 1U);

    gate.Close();
    EXPECT_FALSE(gate.Accepting());
    EXPECT_FALSE(gate.TryAcquire());
    EXPECT_FALSE(gate.WaitForQuiescence(std::chrono::milliseconds(0)));

    lease = {};
    EXPECT_TRUE(gate.WaitForQuiescence(std::chrono::milliseconds(0)));
    gate.Close();
    EXPECT_FALSE(gate.TryAcquire());
}

TEST(IoxOperationGate, PostCloseAdmissionIsRejectedWithoutSleep)
{
    IoxOperationGate gate;
    std::promise<void> closedPromise;
    auto closed = closedPromise.get_future().share();
    auto admission = std::async(std::launch::async, [&closed, &gate] {
        closed.wait();
        return gate.TryAcquire();
    });

    gate.Close();
    closedPromise.set_value();
    EXPECT_FALSE(admission.get());
    EXPECT_TRUE(gate.WaitForQuiescence(std::chrono::milliseconds(0)));
}

TEST(IoxOperationGate, EstablishedLoanCompletesAfterAdmissionCloses)
{
    IoxOperationGate gate;
    IoxLoanTracker tracker;
    {
        auto operation = gate.TryAcquire();
        ASSERT_TRUE(operation);
        ASSERT_TRUE(tracker.TryTrackLoan([] { return true; }));
    }

    gate.Close();
    EXPECT_TRUE(gate.WaitForQuiescence(std::chrono::milliseconds(0)));
    EXPECT_FALSE(gate.TryAcquire());
    EXPECT_EQ(tracker.Outstanding(), 1U);

    int completions = 0;
    tracker.CompleteTrackedLoan([&completions] { ++completions; });
    EXPECT_EQ(completions, 1);
    EXPECT_TRUE(tracker.WaitForLoans(std::chrono::milliseconds(0)));
}

TEST(IoxOperationGate, LookupBeforeCloseCannotLoanAfterPublisherShutdownBegins)
{
    IoxOperationGate gate;
    IoxLoanTracker tracker;
    std::promise<void> lookupCompletePromise;
    auto lookupComplete = lookupCompletePromise.get_future();
    std::promise<void> publisherClosingPromise;
    auto publisherClosing = publisherClosingPromise.get_future().share();

    auto operation = std::async(std::launch::async, [&gate, &lookupCompletePromise, &publisherClosing, &tracker] {
        auto lease = gate.TryAcquire();
        if (!lease) {
            return true;
        }
        lookupCompletePromise.set_value();
        publisherClosing.wait();
        return !tracker.TryTrackLoan([] { return true; });
    });

    ASSERT_EQ(lookupComplete.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    gate.Close();
    tracker.BeginShutdown();
    publisherClosingPromise.set_value();

    EXPECT_TRUE(operation.get());
    EXPECT_TRUE(gate.WaitForQuiescence(std::chrono::milliseconds(0)));
    EXPECT_EQ(tracker.Outstanding(), 0U);
}

TEST(IoxCallbackContextRegistry, FailedRetriesDoNotAccumulateContexts)
{
    IoxBusControl control;
    constexpr size_t kRetries = 8;

    for (size_t i = 0; i < kRetries; ++i) {
        auto context = std::make_shared<IoxSubscriptionCallbackContext>(std::weak_ptr<IoxSubscriptionState>{});
        std::lock_guard<std::mutex> lock(control.mutex);
        control.callback_contexts.Add(context);
        ASSERT_EQ(control.callback_contexts.Size(), 1U);
        EXPECT_TRUE(control.callback_contexts.Remove(context.get()));
        EXPECT_EQ(control.callback_contexts.Size(), 0U);
    }
}

TEST(IoxRegistrationGuard, SharedControlOutlivesOwnerAndNotifiesCompletion)
{
    auto owner = std::make_shared<IoxBusControl>();
    std::weak_ptr<IoxBusControl> weakControl = owner;
    auto guard = std::make_unique<IoxRegistrationGuard>(owner);
    {
        std::lock_guard<std::mutex> lock(owner->mutex);
        guard->StartLocked();
        ASSERT_EQ(owner->registrations_in_flight, 1U);
    }

    auto waiterControl = owner;
    auto completion = std::async(std::launch::async, [waiterControl] {
        std::unique_lock<std::mutex> lock(waiterControl->mutex);
        waiterControl->registration_cv.wait(lock,
                                            [&waiterControl] { return waiterControl->registrations_in_flight == 0; });
        return true;
    });
    owner.reset();
    ASSERT_FALSE(weakControl.expired());

    guard.reset();
    EXPECT_EQ(completion.wait_for(std::chrono::milliseconds(100)), std::future_status::ready);
    EXPECT_TRUE(completion.get());

    waiterControl.reset();
    EXPECT_TRUE(weakControl.expired());
}

} // namespace
} // namespace ibmw::extensions::iceoryx_extension
