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

#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "engine/transport/transport_bus.h"

namespace ibmw::runtime::core::transport {
namespace {

struct ShutdownState {
    bool canShutdown = false;
    bool canPrepare = false;
    int startCalls = 0;
    int prepareCalls = 0;
    int shutdownCalls = 0;
    int destructorCalls = 0;
    std::vector<std::string> events;
};

class ShutdownVetoDriver final : public TransportDriver, public TransportShutdownCapabilityV1 {
public:
    explicit ShutdownVetoDriver(std::shared_ptr<ShutdownState> state) : state_(std::move(state)) {}
    ~ShutdownVetoDriver() override { ++state_->destructorCalls; }

    std::string_view Name() const noexcept override { return "shutdown-veto"; }
    IBMW_DECLARE_DRIVER_SLOT("shutdown-veto")

    void Initialize(YAML::Node) override {}
    void Start() override { ++state_->startCalls; }
    bool CanShutdownFromCurrentThread() const noexcept override { return state_->canShutdown; }
    bool TryPrepareShutdown(std::chrono::milliseconds) noexcept override
    {
        ++state_->prepareCalls;
        state_->events.emplace_back("prepare");
        return state_->canPrepare;
    }
    void Shutdown() override
    {
        ++state_->shutdownCalls;
        state_->events.emplace_back("shutdown");
    }
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return false; }
    bool OnMessage(const MessageHandlerWrapper&) noexcept override { return false; }
    void Send(MessageFrame&) noexcept override {}

private:
    std::shared_ptr<ShutdownState> state_;
};

class ThrowingShutdownDriver final : public TransportDriver {
public:
    ThrowingShutdownDriver(std::string name, bool shouldThrow, std::vector<std::string>* events)
        : name_(std::move(name)), shouldThrow_(shouldThrow), events_(events)
    {}

    std::string_view Name() const noexcept override { return name_; }
    IBMW_DECLARE_DRIVER_SLOT("throwing-shutdown")
    void Initialize(YAML::Node) override {}
    void Start() override {}
    void Shutdown() override
    {
        events_->push_back(name_);
        if (shouldThrow_) {
            throw std::runtime_error(name_ + " failed");
        }
    }
    bool RegisterSendType(const SendTypeWrapper&) noexcept override { return false; }
    bool OnMessage(const MessageHandlerWrapper&) noexcept override { return false; }
    void Send(MessageFrame&) noexcept override {}

private:
    std::string name_;
    bool shouldThrow_;
    std::vector<std::string>* events_;
};

TEST(TransportBusShutdown, VetoLeavesBusIntactForSuccessfulRetry)
{
    auto state = std::make_shared<ShutdownState>();
    TransportBus bus;
    auto concreteDriver = std::make_unique<ShutdownVetoDriver>(state);
    auto* concretePtr = concreteDriver.get();
    std::unique_ptr<TransportDriver> driver = std::move(concreteDriver);
    bus.RegisterTransportDriver(
        std::move(driver),
        TransportDriverCapabilitiesV1{.shutdown_v1 = static_cast<TransportShutdownCapabilityV1*>(concretePtr)});
    bus.Initialize(YAML::Load(R"(
drivers:
  - type: shutdown-veto
)"));
    bus.Start();
    ASSERT_EQ(state->startCalls, 1);

    EXPECT_FALSE(bus.CanShutdownFromCurrentThread());
    EXPECT_FALSE(bus.TryShutdown());
    EXPECT_THROW(bus.Shutdown(), std::exception);
    EXPECT_EQ(state->shutdownCalls, 0);
    EXPECT_EQ(state->prepareCalls, 0);
    EXPECT_EQ(state->destructorCalls, 0);

    state->canShutdown = true;
    EXPECT_TRUE(bus.CanShutdownFromCurrentThread());
    EXPECT_FALSE(bus.TryPrepareShutdown());
    EXPECT_EQ(state->prepareCalls, 1);
    EXPECT_EQ(state->shutdownCalls, 0);
    EXPECT_EQ(state->destructorCalls, 0);

    state->canPrepare = true;
    EXPECT_TRUE(bus.TryPrepareShutdown());
    EXPECT_EQ(state->prepareCalls, 2);
    EXPECT_EQ(state->shutdownCalls, 0);
    EXPECT_EQ(state->destructorCalls, 0);

    EXPECT_TRUE(bus.TryPrepareShutdown());
    EXPECT_EQ(state->prepareCalls, 2);

    EXPECT_TRUE(bus.TryShutdown());
    EXPECT_EQ(state->prepareCalls, 2);
    EXPECT_EQ(state->shutdownCalls, 1);
    EXPECT_EQ(state->destructorCalls, 1);
    EXPECT_EQ(state->events, (std::vector<std::string>{"prepare", "prepare", "shutdown"}));

    EXPECT_TRUE(bus.TryShutdown());
    EXPECT_EQ(state->shutdownCalls, 1);
    EXPECT_EQ(state->destructorCalls, 1);
}

TEST(TransportBusShutdown, ThrowingDriverDoesNotSkipLaterDriverOrBusCleanup)
{
    std::vector<std::string> events;
    TransportBus bus;
    bus.RegisterTransportDriver(std::make_unique<ThrowingShutdownDriver>("throws", true, &events));
    bus.RegisterTransportDriver(std::make_unique<ThrowingShutdownDriver>("later", false, &events));
    bus.Initialize(YAML::Load(R"(
drivers:
  - type: throws
  - type: later
)"));
    bus.Start();

    EXPECT_TRUE(bus.TryShutdown());
    EXPECT_EQ(events, (std::vector<std::string>{"throws", "later"}));
    EXPECT_EQ(bus.GetState(), ISubsystem::State::kShutdown);
    EXPECT_TRUE(bus.TryShutdown());
    EXPECT_EQ(events, (std::vector<std::string>{"throws", "later"}));
}

TEST(TransportBusShutdown, LoanReleaseAfterShutdownIsNoOp)
{
    // A LoanedSample owned by user code may outlive bus Shutdown and release
    // through the sender C ABI ctx afterwards. That ctx must stay valid and the
    // already-destroyed source driver must not be called.
    auto state = std::make_shared<ShutdownState>();
    state->canShutdown = true;
    state->canPrepare = true;
    TransportBus bus;
    auto concreteDriver = std::make_unique<ShutdownVetoDriver>(state);
    auto* concretePtr = concreteDriver.get();
    std::unique_ptr<TransportDriver> driver = std::move(concreteDriver);
    bus.RegisterTransportDriver(
        std::move(driver),
        TransportDriverCapabilitiesV1{.shutdown_v1 = static_cast<TransportShutdownCapabilityV1*>(concretePtr)});
    bus.Initialize(YAML::Load(R"(
drivers:
  - type: shutdown-veto
)"));
    const auto* access = bus.GetBusAccess("loan_module").NativeHandle();
    const auto* sender = access->get_sender(access->ctx, ibmw_string_view_t{"camera", 6});
    ASSERT_NE(sender, nullptr);
    bus.Start();

    EXPECT_TRUE(bus.TryShutdown());
    ASSERT_EQ(state->destructorCalls, 1);

    ibmw_loaned_sample_handle_t handle{};
    handle.source_driver = concretePtr;
    sender->release_loaned(sender->ctx, &handle);
    EXPECT_EQ(handle.source_driver, nullptr);
}

} // namespace
} // namespace ibmw::runtime::core::transport
