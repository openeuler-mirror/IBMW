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

// COMM-038: payloads that fail to (de)serialize are dropped with a counter
// instead of throwing out of the transport receive thread.

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

#include "engine/transport/transport_driver_tools.h"

namespace ibmw::runtime::core::transport {
namespace {

struct TestPayload {
    int value = 0;
};

ibmw_string_view_t TestTypeName(void*)
{
    static constexpr char kTypeName[] = "transport_driver_tools_test/TestPayload";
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

bool FailingSerialize(void*, ibmw_string_view_t, const void*, const ibmw_buffer_array_allocator_t*,
                      ibmw_buffer_array_t*)
{
    return false;
}

bool FailingDeserialize(void*, ibmw_string_view_t, ibmw_buffer_array_view_t, void*)
{
    return false;
}

// Same type as TestTypeSupport, but every (de)serialization fails.
const ibmw_type_support_base_t* FailingTypeSupport()
{
    static const ibmw_type_support_base_t kSupport = [] {
        ibmw_type_support_base_t support = *TestTypeSupport();
        support.serialize = FailingSerialize;
        support.deserialize = FailingDeserialize;
        return support;
    }();
    return &kSupport;
}

struct Observed {
    int calls = 0;
    int value = 0;
};

MessageHandlerWrapper MakeHandler(Observed* observed, const ibmw_type_support_base_t* typeSupport)
{
    MessageHandlerWrapper handler;
    handler.info.msg_type = "transport_driver_tools_test/TestPayload";
    handler.info.topic_name = "topic";
    handler.info.pkg_path = "pkg";
    handler.info.module_name = "module";
    handler.info.msg_type_support_ref = ibmw::util::TypeSupportRef(typeSupport);
    handler.callback = [observed](auto& frame, auto&& release, const auto*) {
        ++observed->calls;
        CheckMsg(frame);
        observed->value = static_cast<const TestPayload*>(frame.msg_ptr)->value;
        release();
    };
    return handler;
}

std::shared_ptr<ibmw::transport::Context> MakeContext()
{
    return std::make_shared<ibmw::transport::Context>(ibmw_transport_context_type_t::IBMW_TRANSPORT_SUBSCRIBER_CONTEXT);
}

TEST(MessageHandlerToolTest, DeserializeFailureSkipsOnlyThatHandler)
{
    Observed badSeen;
    Observed goodSeen;
    auto bad = MakeHandler(&badSeen, FailingTypeSupport());
    auto good = MakeHandler(&goodSeen, TestTypeSupport());
    MessageHandlerTool tool;
    tool.AddMessageHandlerWrapper(&bad);
    tool.AddMessageHandlerWrapper(&good);

    TestPayload payload{.value = 7};
    EXPECT_NO_THROW(tool.DoMessageCallback(MakeContext(), "test", &payload, sizeof(payload)));
    EXPECT_EQ(badSeen.calls, 0);
    EXPECT_EQ(goodSeen.calls, 1);
    EXPECT_EQ(goodSeen.value, 7);
    EXPECT_EQ(tool.DeserializeFailureCount(), 1u);

    // A truncated payload from the peer fails for every handler.
    EXPECT_NO_THROW(tool.DoMessageCallback(MakeContext(), "test", &payload, sizeof(payload) - 1));
    EXPECT_EQ(goodSeen.calls, 1);
    EXPECT_EQ(tool.DeserializeFailureCount(), 3u);

    ibmw::util::BufferArrayView view(&payload, sizeof(payload));
    EXPECT_NO_THROW(tool.DoMessageCallback(MakeContext(), "test", view));
    EXPECT_EQ(goodSeen.calls, 2);
    EXPECT_EQ(tool.DeserializeFailureCount(), 4u);
}

TEST(MessageHandlerToolTest, FanoutSerializeFailureSkipsFollowers)
{
    Observed firstSeen;
    Observed secondSeen;
    auto first = MakeHandler(&firstSeen, FailingTypeSupport());
    auto second = MakeHandler(&secondSeen, TestTypeSupport());
    MessageHandlerTool tool;
    tool.AddMessageHandlerWrapper(&first);
    tool.AddMessageHandlerWrapper(&second);

    auto payload = std::make_shared<TestPayload>();
    payload->value = 9;
    EXPECT_NO_THROW(tool.DoMessageCallback(MakeContext(), first, payload));
    EXPECT_EQ(firstSeen.calls, 1);
    EXPECT_EQ(firstSeen.value, 9);
    EXPECT_EQ(secondSeen.calls, 0);
    EXPECT_EQ(tool.SerializeFailureCount(), 1u);
}

TEST(MessageHandlerToolTest, FanoutDeliversToAllHandlers)
{
    Observed firstSeen;
    Observed secondSeen;
    auto first = MakeHandler(&firstSeen, TestTypeSupport());
    auto second = MakeHandler(&secondSeen, TestTypeSupport());
    MessageHandlerTool tool;
    tool.AddMessageHandlerWrapper(&first);
    tool.AddMessageHandlerWrapper(&second);

    auto payload = std::make_shared<TestPayload>();
    payload->value = 11;
    tool.DoMessageCallback(MakeContext(), first, payload);
    EXPECT_EQ(firstSeen.value, 11);
    EXPECT_EQ(secondSeen.value, 11);
    EXPECT_EQ(tool.SerializeFailureCount(), 0u);
}

TEST(MessageHandlerToolTest, FanoutWithoutHandlersThrows)
{
    Observed seen;
    auto handler = MakeHandler(&seen, TestTypeSupport());
    MessageHandlerTool tool;
    EXPECT_ANY_THROW(tool.DoMessageCallback(MakeContext(), handler, std::make_shared<TestPayload>()));
    EXPECT_EQ(seen.calls, 0);
}

} // namespace
} // namespace ibmw::runtime::core::transport
