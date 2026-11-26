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

#include <algorithm>
#include <cstring>
#include <memory>

#include "dds_ext/dds_loan_bus.h"
#include "engine/transport/transport_driver_tools.h"

namespace ibmw::extensions::dds_extension {
namespace {

using ibmw::runtime::core::transport::MessageHandlerTool;
using ibmw::runtime::core::transport::MessageHandlerWrapper;

struct TestPayload {
    int value = 0;
};

ibmw_string_view_t TestTypeName(void*)
{
    static constexpr char kTypeName[] = "dds_loan_mode_test/TestPayload";
    return {kTypeName, sizeof(kTypeName) - 1};
}

void* TestCreate(void*)
{
    return new TestPayload();
}
void TestDestroy(void*, void* msg)
{
    delete static_cast<TestPayload*>(msg);
}
void TestCopy(void*, const void* from, void* to)
{
    *static_cast<TestPayload*>(to) = *static_cast<const TestPayload*>(from);
}
void TestMove(void*, void* from, void* to)
{
    TestCopy(nullptr, from, to);
}

bool TestSerialize(void*, ibmw_string_view_t, const void* msg, const ibmw_buffer_array_allocator_t* allocator,
                   ibmw_buffer_array_t* bufferArray)
{
    auto buffer = allocator->allocate(allocator->ctx, bufferArray, sizeof(TestPayload));
    if (buffer.data == nullptr || buffer.len != sizeof(TestPayload)) {
        return false;
    }
    std::copy_n(static_cast<const char*>(msg), sizeof(TestPayload), static_cast<char*>(buffer.data));
    return true;
}

bool TestDeserialize(void*, ibmw_string_view_t, ibmw_buffer_array_view_t bufferArrayView, void* msg)
{
    if (bufferArrayView.len == 0 || bufferArrayView.data[0].data == nullptr ||
        bufferArrayView.data[0].len != sizeof(TestPayload)) {
        return false;
    }
    std::copy_n(static_cast<const char*>(bufferArrayView.data[0].data), sizeof(TestPayload), static_cast<char*>(msg));
    return true;
}

size_t TestSerializationTypesSupportedNum(void*)
{
    return 1;
}
const ibmw_string_view_t* TestSerializationTypesSupportedList(void*)
{
    static constexpr char kSerializationType[] = "test";
    static const ibmw_string_view_t kTypes[] = {{kSerializationType, sizeof(kSerializationType) - 1}};
    return kTypes;
}
const void* TestCustomTypeSupportPtr(void*)
{
    return nullptr;
}

const ibmw_type_support_base_t* TestTypeSupport()
{
    static const ibmw_type_support_base_t kSupport{
        .type_name = TestTypeName,
        .create = TestCreate,
        .destroy = TestDestroy,
        .copy = TestCopy,
        .move = TestMove,
        .serialize = TestSerialize,
        .deserialize = TestDeserialize,
        .serialization_types_supported_num = TestSerializationTypesSupportedNum,
        .serialization_types_supported_list = TestSerializationTypesSupportedList,
        .custom_type_support_ptr = TestCustomTypeSupportPtr,
        .ctx = nullptr,
    };
    return &kSupport;
}

MessageHandlerWrapper MakeHandler(std::string moduleName, int* observedValue, bool* sawDirectPointer, int* calls)
{
    MessageHandlerWrapper handler;
    handler.info.msg_type = "dds_loan_mode_test/TestPayload";
    handler.info.topic_name = "fanout";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = std::move(moduleName);
    handler.info.msg_type_support_ref = ibmw::util::TypeSupportRef(TestTypeSupport());
    handler.callback = [observedValue, sawDirectPointer, calls](auto& frame, auto&& release, const auto*) {
        ++(*calls);
        *sawDirectPointer = (frame.msg_ptr != nullptr);
        ibmw::runtime::core::transport::CheckMsg(frame);
        *observedValue = static_cast<const TestPayload*>(frame.msg_ptr)->value;
        release();
    };
    return handler;
}

TEST(DdsLoanModeTest, ParseLoanModeRecognizesExplicitModes)
{
    EXPECT_EQ(ParseLoanMode("sync"), LoanMode::SYNC);
    EXPECT_EQ(ParseLoanMode("async"), LoanMode::ASYNC);
}

TEST(DdsLoanModeTest, ParseLoanModeDefaultsToAuto)
{
    EXPECT_EQ(ParseLoanMode(""), LoanMode::AUTO);
    EXPECT_EQ(ParseLoanMode("unknown"), LoanMode::AUTO);
}

TEST(DdsLoanModeTest, ResolveEffectiveLoanModeChoosesByExecutorForAuto)
{
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::AUTO, false), LoanMode::SYNC);
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::AUTO, true), LoanMode::ASYNC);
}

TEST(DdsLoanModeTest, ResolveEffectiveLoanModeKeepsExplicitModes)
{
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::SYNC, false), LoanMode::SYNC);
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::SYNC, true), LoanMode::SYNC);
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::ASYNC, false), LoanMode::ASYNC);
    EXPECT_EQ(ResolveEffectiveLoanMode(LoanMode::ASYNC, true), LoanMode::ASYNC);
}

TEST(DdsLoanModeTest, LoanModeToStringReturnsUppercaseNames)
{
    EXPECT_STREQ(LoanModeToString(LoanMode::SYNC), "SYNC");
    EXPECT_STREQ(LoanModeToString(LoanMode::ASYNC), "ASYNC");
    EXPECT_STREQ(LoanModeToString(LoanMode::AUTO), "AUTO");
}

TEST(DdsMessageHandlerToolTest, SharedPtrFanoutDeliversFirstHandlerDirectlyAndSerializesFollowers)
{
    int firstValue = 0;
    int secondValue = 0;
    bool firstDirect = false;
    bool secondDirect = true;
    int firstCalls = 0;
    int secondCalls = 0;

    auto first = MakeHandler("first", &firstValue, &firstDirect, &firstCalls);
    auto second = MakeHandler("second", &secondValue, &secondDirect, &secondCalls);

    MessageHandlerTool tool;
    tool.AddMessageHandlerWrapper(&first);
    tool.AddMessageHandlerWrapper(&second);

    auto payload = std::make_shared<TestPayload>();
    payload->value = 42;
    auto ctx =
        std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);

    tool.DoMessageCallback(ctx, first, payload);

    EXPECT_EQ(firstCalls, 1);
    EXPECT_EQ(secondCalls, 1);
    EXPECT_EQ(firstValue, 42);
    EXPECT_EQ(secondValue, 42);
    EXPECT_TRUE(firstDirect);
    EXPECT_FALSE(secondDirect);
}

} // namespace
} // namespace ibmw::extensions::dds_extension
