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

#include "point_publisher_module.h"

namespace ibmw::examples::ros2_point_demo {

namespace {
// The published point starts at START and moves by STEP per message.
constexpr double START_X = 1.0;
constexpr double START_Y = 2.0;
constexpr double START_Z = 3.0;
constexpr double STEP_X = 0.1;
constexpr double STEP_Y = 0.2;
constexpr double STEP_Z = 0.3;
} // namespace

bool PointPublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    // 1. 获取Publisher
    publisher_ = core_.GetTransport().GetPublisher("point_topic");

    // 2. 注册ROS2消息类型 (geometry_msgs::msg::Point - Plain类型)
    bool success =
        ibmw::ros2::transport::RegisterSendType<geometry_msgs::msg::Point>(publisher_, "geometry_msgs/msg/Point");

    if (!success) {
        MW_ERROR("Failed to register ROS2 type: geometry_msgs/msg/Point");
        return false;
    }

    MW_INFO("PointPublisherModule initialized successfully");
    MW_INFO("Publishing Plain type: geometry_msgs::msg::Point");
    return true;
}

bool PointPublisherModule::Run()
{
    running_ = true;

    // 启动发布线程
    publish_thread_ = std::thread([this]() { PublishLoop(); });

    MW_INFO("PointPublisherModule started");
    return true;
}

void PointPublisherModule::Stop()
{
    running_ = false;

    if (publish_thread_.joinable()) {
        publish_thread_.join();
    }

    MW_INFO("PointPublisherModule shutdown");
}

void PointPublisherModule::PublishLoop()
{
    while (running_) {
        // 创建ROS2 Point消息 (Plain类型)
        geometry_msgs::msg::Point msg;
        msg.x = START_X + publish_count_ * STEP_X;
        msg.y = START_Y + publish_count_ * STEP_Y;
        msg.z = START_Z + publish_count_ * STEP_Z;

        // 发布消息
        ibmw::ros2::transport::Send(publisher_, "geometry_msgs/msg/Point", msg);

        MW_INFO("Published Point [{}]: x={:.2f}, y={:.2f}, z={:.2f}", publish_count_, msg.x, msg.y, msg.z);

        publish_count_++;

        // 1Hz发布频率
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

} // namespace ibmw::examples::ros2_point_demo
