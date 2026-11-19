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

#include "wide_subscriber_module.h"

#include <chrono>
#include <iostream>
#include <type_traits>

#include "type_support/ros2/ros2_transport.h"

namespace ibmw::samples::dds_xml_wide {
namespace {
// Time the service adapter gets to publish and acknowledge its response.
constexpr std::chrono::milliseconds SHUTDOWN_GRACE_PERIOD{500};
constexpr std::chrono::milliseconds PASS_POLL_INTERVAL{100};

constexpr uint16_t kAllTopicsMask = (1u << 13) - 1;

class SerializePoseGraphServiceImpl final : public slam_toolbox::srv::SerializePoseGraphSyncService {
public:
    explicit SerializePoseGraphServiceImpl(SubscriberModule& owner) : owner_(owner) {}

    ibmw::rpc::Status SerializePoseGraph(ibmw::rpc::ContextRef,
                                         const slam_toolbox::srv::SerializePoseGraph_Request& request,
                                         slam_toolbox::srv::SerializePoseGraph_Response& response) override
    {
        const bool ready = request.filename == "ibmw_xml_pose_graph" && owner_.TopicsComplete();
        response.result = ready ? slam_toolbox::srv::SerializePoseGraph_Response::RESULT_SUCCESS
                                : slam_toolbox::srv::SerializePoseGraph_Response::RESULT_FAILED_TO_WRITE_FILE;
        owner_.OnServiceRequest(ready);
        // Native ROS2 .srv replies carry application failure in the response.
        // Returning an IBMW RPC error would suppress the DDS reply and prevent a
        // stock ROS2 client from observing the result and retrying.
        return ibmw::rpc::Status();
    }

private:
    SubscriberModule& owner_;
};

} // namespace

bool SubscriberModule::Passed() const
{
    return TopicsComplete() && service_ok_.load();
}

bool SubscriberModule::TopicsComplete() const
{
    return mask_.load() == kAllTopicsMask;
}

uint32_t SubscriberModule::ReceivedTopicCount() const
{
    uint16_t mask = mask_.load();
    uint32_t count = 0;
    while (mask != 0) {
        count += mask & 1u;
        mask >>= 1;
    }
    return count;
}

void SubscriberModule::OnServiceRequest(bool valid)
{
    if (valid) {
        service_ok_ = true;
    }
}

void SubscriberModule::RequestShutdown()
{
    bool expected = false;
    if (shutdown_requested_.compare_exchange_strong(expected, true) && shutdown_) {
        shutdown_();
    }
}

bool SubscriberModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    // Sets mask bit `bit` once a message equal to the fixture arrives;
    // stops at the first registration failure.
    auto onMessage = [this](auto topic, auto typeTag, auto fixture, unsigned bit) {
        using MsgT = typename decltype(typeTag)::type;
        return ibmw::ros2::transport::OnMessage<MsgT>(core_.GetTransport().GetSubscriber(topic),
                                                      [this, fixture, bit](const std::shared_ptr<const MsgT>& message) {
                                                          if (message && *message == fixture()) {
                                                              mask_.fetch_or(1u << bit);
                                                          }
                                                      });
    };
    bool registered =
        onMessage(kImageTopic, std::type_identity<sensor_msgs::msg::Image>{}, &Image, 0) &&
        onMessage(kCompressedImageTopic, std::type_identity<sensor_msgs::msg::CompressedImage>{}, &CompressedImage,
                  1) &&
        onMessage(kImuTopic, std::type_identity<sensor_msgs::msg::Imu>{}, &Imu, 2) &&
        onMessage(kLaserScanTopic, std::type_identity<sensor_msgs::msg::LaserScan>{}, &LaserScan, 3) &&
        onMessage(kPointCloudTopic, std::type_identity<sensor_msgs::msg::PointCloud2>{}, &PointCloud2, 4) &&
        onMessage(kCameraInfoTopic, std::type_identity<sensor_msgs::msg::CameraInfo>{}, &CameraInfo, 5) &&
        onMessage(kOdometryTopic, std::type_identity<nav_msgs::msg::Odometry>{}, &Odometry, 6) &&
        onMessage(kPathTopic, std::type_identity<nav_msgs::msg::Path>{}, &Path, 7) &&
        onMessage(kOccupancyGridTopic, std::type_identity<nav_msgs::msg::OccupancyGrid>{}, &OccupancyGrid, 8) &&
        onMessage(kMapMetaDataTopic, std::type_identity<nav_msgs::msg::MapMetaData>{}, &MapMetaData, 9) &&
        onMessage(kTfTopic, std::type_identity<tf2_msgs::msg::TFMessage>{}, &TFMessage, 10) &&
        onMessage(kMarkerTopic, std::type_identity<visualization_msgs::msg::MarkerArray>{}, &MarkerArray, 11) &&
        onMessage(kDiagnosticTopic, std::type_identity<diagnostic_msgs::msg::DiagnosticArray>{}, &DiagnosticArray, 12);
    if (!registered) {
        return false;
    }

    service_ = std::make_shared<SerializePoseGraphServiceImpl>(*this);
    return core_.GetService().RegisterService(service_.get());
}

bool SubscriberModule::Run()
{
    running_ = true;
    timeout_thread_ = std::thread([this] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (running_ && std::chrono::steady_clock::now() < deadline) {
            if (Passed()) {
                // Let the service adapter publish and acknowledge its response before
                // this validation process tears down the DDS endpoints.
                std::this_thread::sleep_for(SHUTDOWN_GRACE_PERIOD);
                if (running_) {
                    RequestShutdown();
                }
                return;
            }
            std::this_thread::sleep_for(PASS_POLL_INTERVAL);
        }
        if (running_) {
            RequestShutdown();
        }
    });
    return true;
}

void SubscriberModule::Stop()
{
    running_ = false;
    if (timeout_thread_.joinable()) {
        timeout_thread_.join();
    }
    std::cout << "IBMW_XML_WIDE_RESULT role=subscriber status=" << (Passed() ? "PASS" : "FAIL")
              << " topics=" << ReceivedTopicCount() << " service=" << (service_ok_ ? "PASS" : "FAIL") << std::endl;
}

} // namespace ibmw::samples::dds_xml_wide
