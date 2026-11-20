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

#include "wide_publisher_module.h"

#include <chrono>
#include <iostream>
#include <type_traits>

#include "type_support/ros2/ros2_transport.h"

namespace ibmw::samples::dds_xml_wide {

using namespace std::chrono_literals;

bool PublisherModule::Passed() const
{
    return registrations_ok_.load() && matrix_sent_.load() && service_ok_.load();
}

uint32_t PublisherModule::SentTopicCount() const
{
    return registrations_ok_.load() && matrix_sent_.load() ? WIDE_TOPIC_COUNT : 0;
}

void PublisherModule::RequestShutdown()
{
    bool expected = false;
    if (shutdown_requested_.compare_exchange_strong(expected, true) && shutdown_) {
        shutdown_();
    }
}

bool PublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;
    auto transport = core_.GetTransport();

    // Registers the topic for one message type; stops at the first failure.
    auto registerSender = [&transport](ibmw::transport::SenderRef& field, auto typeTag, auto topic) {
        field = transport.GetPublisher(topic);
        return ibmw::ros2::transport::RegisterSendType<typename decltype(typeTag)::type>(field);
    };
    bool registered =
        registerSender(image_, std::type_identity<sensor_msgs::msg::Image>{}, kImageTopic) &&
        registerSender(compressed_, std::type_identity<sensor_msgs::msg::CompressedImage>{}, kCompressedImageTopic) &&
        registerSender(imu_, std::type_identity<sensor_msgs::msg::Imu>{}, kImuTopic) &&
        registerSender(scan_, std::type_identity<sensor_msgs::msg::LaserScan>{}, kLaserScanTopic) &&
        registerSender(cloud_, std::type_identity<sensor_msgs::msg::PointCloud2>{}, kPointCloudTopic) &&
        registerSender(camera_, std::type_identity<sensor_msgs::msg::CameraInfo>{}, kCameraInfoTopic) &&
        registerSender(odom_, std::type_identity<nav_msgs::msg::Odometry>{}, kOdometryTopic) &&
        registerSender(path_, std::type_identity<nav_msgs::msg::Path>{}, kPathTopic) &&
        registerSender(grid_, std::type_identity<nav_msgs::msg::OccupancyGrid>{}, kOccupancyGridTopic) &&
        registerSender(metadata_, std::type_identity<nav_msgs::msg::MapMetaData>{}, kMapMetaDataTopic) &&
        registerSender(tf_, std::type_identity<tf2_msgs::msg::TFMessage>{}, kTfTopic) &&
        registerSender(marker_, std::type_identity<visualization_msgs::msg::MarkerArray>{}, kMarkerTopic) &&
        registerSender(diagnostic_, std::type_identity<diagnostic_msgs::msg::DiagnosticArray>{}, kDiagnosticTopic);
    if (!registered) {
        return false;
    }

    registrations_ok_ = true;
    auto service = core_.GetService();
    return slam_toolbox::srv::RegisterSerializePoseGraphClientFunc(service);
}

bool PublisherModule::Run()
{
    running_ = true;
    thread_ = std::thread(&PublisherModule::Loop, this);
    return true;
}

void PublisherModule::Stop()
{
    running_ = false;
    if (thread_.joinable()) {
        thread_.join();
    }
    std::cout << "IBMW_XML_WIDE_RESULT role=publisher status=" << (Passed() ? "PASS" : "FAIL");
    std::cout << " topics=" << SentTopicCount() << " service=" << (service_ok_ ? "PASS" : "FAIL") << std::endl;
}

void PublisherModule::Loop()
{
    auto access = slam_toolbox::srv::SerializePoseGraphSyncAccess(core_.GetService());
    const auto deadline = std::chrono::steady_clock::now() + 20s;

    while (running_ && !service_ok_ && std::chrono::steady_clock::now() < deadline) {
        ibmw::ros2::transport::Send(image_, Image());
        ibmw::ros2::transport::Send(compressed_, CompressedImage());
        ibmw::ros2::transport::Send(imu_, Imu());
        ibmw::ros2::transport::Send(scan_, LaserScan());
        ibmw::ros2::transport::Send(cloud_, PointCloud2());
        ibmw::ros2::transport::Send(camera_, CameraInfo());
        ibmw::ros2::transport::Send(odom_, Odometry());
        ibmw::ros2::transport::Send(path_, Path());
        ibmw::ros2::transport::Send(grid_, OccupancyGrid());
        ibmw::ros2::transport::Send(metadata_, MapMetaData());
        ibmw::ros2::transport::Send(tf_, TFMessage());
        ibmw::ros2::transport::Send(marker_, MarkerArray());
        ibmw::ros2::transport::Send(diagnostic_, DiagnosticArray());
        matrix_sent_ = true;

        slam_toolbox::srv::SerializePoseGraph_Request request;
        slam_toolbox::srv::SerializePoseGraph_Response response;
        request.filename = "ibmw_xml_pose_graph";
        auto context = access.NewContextSharedPtr();
        context->SetTimeout(3s);
        const auto status = access.SerializePoseGraph(context, request, response);
        if (status.OK() && response.result == slam_toolbox::srv::SerializePoseGraph_Response::RESULT_SUCCESS) {
            service_ok_ = true;
            RequestShutdown();
            return;
        }
        std::this_thread::sleep_for(100ms);
    }

    RequestShutdown();
}

} // namespace ibmw::samples::dds_xml_wide
