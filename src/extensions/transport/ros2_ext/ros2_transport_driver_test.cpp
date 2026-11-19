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

#include "ros2_ext/ros2_transport_driver.h"

#include <algorithm>
#include <future>
#include <thread>
#include <unistd.h>

#include "gtest/gtest.h"

namespace ibmw::extensions::ros2_extension {
namespace {
using namespace std::chrono_literals;

// A DDS domain of its own, apart from other tests on the host.
constexpr size_t TEST_DOMAIN_ID = 83;
constexpr auto SPIN_INTERVAL = 2ms;
// How long the subscription is given to receive a first sample, and how often one is published meanwhile.
constexpr auto FIRST_SAMPLE_TIMEOUT = 5s;
constexpr auto REPUBLISH_INTERVAL = 30ms;

std::shared_ptr<rclcpp::Context> StartTestContext()
{
    auto context = std::make_shared<rclcpp::Context>();
    rclcpp::InitOptions init;
    init.set_domain_id(TEST_DOMAIN_ID);
    init.shutdown_on_signal = false;
    context->init(0, nullptr, init);
    return context;
}

rclcpp::ExecutorOptions ExecutorOptionsOf(const std::shared_ptr<rclcpp::Context>& context)
{
    rclcpp::ExecutorOptions executorOptions;
    executorOptions.context = context;
    return executorOptions;
}

void StartDriver(Ros2TransportDriver& driver, const std::shared_ptr<rclcpp::Node>& node)
{
    driver.SetNodePtr(node);
    driver.Initialize(YAML::Node(YAML::NodeType::Map));
    driver.Start();
}

runtime::core::transport::SerializedSubscriberOptionsV2 StringSubscriberOptions(const std::string& topic)
{
    return {.topic = {.topic = topic, .msg_type = "ros2:std_msgs/msg/String", .serialization_type = "ros2"},
            .requested_qos = {.policies = {{"reliability", "reliable"}, {"durability", "volatile"}}},
            .wire_topic_name = topic,
            .wire_type_name = "std_msgs/msg/String"};
}

std::jthread StartSpinner(rclcpp::executors::SingleThreadedExecutor& executor)
{
    return std::jthread([&executor](std::stop_token stop) {
        while (!stop.stop_requested()) {
            executor.spin_some();
            std::this_thread::sleep_for(SPIN_INTERVAL);
        }
    });
}

rclcpp::SerializedMessage SerializedMessageOf(const uint8_t* bytes, size_t size)
{
    rclcpp::SerializedMessage message(size);
    auto& buffer = message.get_rcl_serialized_message();
    std::copy_n(bytes, size, buffer.buffer);
    buffer.buffer_length = size;
    return message;
}

// Publishes `message` until `ready` is set or the timeout passes; tells whether it was set.
bool PublishUntilReady(rclcpp::GenericPublisher& publisher, const rclcpp::SerializedMessage& message,
                       const std::future<void>& ready)
{
    const auto deadline = std::chrono::steady_clock::now() + FIRST_SAMPLE_TIMEOUT;
    while (ready.wait_for(REPUBLISH_INTERVAL) != std::future_status::ready &&
           std::chrono::steady_clock::now() < deadline) {
        publisher.publish(message);
    }
    return ready.wait_for(0ms) == std::future_status::ready;
}

TEST(Ros2SerializedCaptureTest, DynamicSubscriptionRetainsPayloadAndDrainsBeforeDetach)
{
    auto context = StartTestContext();
    auto node = std::make_shared<rclcpp::Node>("ibmw_capture_test", rclcpp::NodeOptions().context(context));
    rclcpp::executors::SingleThreadedExecutor executor(ExecutorOptionsOf(context));
    executor.add_node(node);
    Ros2TransportDriver driver;
    StartDriver(driver, node);
    const std::string topic = "/ibmw_capture_" + std::to_string(::getpid());
    auto publisher = node->create_generic_publisher(topic, "std_msgs/msg/String", rclcpp::QoS(10));
    std::promise<void> entered;
    std::promise<void> release;
    auto ready = entered.get_future();
    auto released = release.get_future().share();
    std::atomic<unsigned> count = 0;
    std::shared_ptr<ibmw::util::BufferArrayView> retained;
    const auto handle = driver.AttachSerializedSubscriber(StringSubscriberOptions(topic),
                                                          [&count, &retained, &entered, &released](auto&& message) {
                                                              if (++count == 1) {
                                                                  retained = message.payload;
                                                                  EXPECT_EQ(message.topic.serialization_type, "ros2");
                                                                  EXPECT_FALSE(message.identity.IsValid());
                                                                  entered.set_value();
                                                                  released.wait();
                                                              }
                                                          });
    ASSERT_TRUE(handle);
    std::jthread spinner = StartSpinner(executor);
    // CDR-LE std_msgs/String("hello"), including the string terminator.
    const uint8_t bytes[] = {0, 1, 0, 0, 6, 0, 0, 0, 'h', 'e', 'l', 'l', 'o', 0};
    const auto message = SerializedMessageOf(bytes, sizeof(bytes));
    if (!PublishUntilReady(*publisher, message, ready)) {
        release.set_value();
        FAIL() << "Native ROS2 subscription received no samples";
    }
    auto detached =
        std::async(std::launch::async, [&driver, &handle] { return driver.DetachSerializedSubscriber(handle); });
    EXPECT_EQ(detached.wait_for(50ms), std::future_status::timeout);
    release.set_value();
    EXPECT_TRUE(detached.get());
    const auto stoppedCount = count.load();
    publisher->publish(message);
    std::this_thread::sleep_for(100ms);
    EXPECT_EQ(count.load(), stoppedCount);
    spinner.request_stop();
    spinner.join();
    driver.Shutdown();
    context->shutdown("test complete");
    ASSERT_TRUE(retained);
    EXPECT_EQ(retained->JoinToString(), std::string(reinterpret_cast<const char*>(bytes), sizeof(bytes)));
}

} // namespace
} // namespace ibmw::extensions::ros2_extension
