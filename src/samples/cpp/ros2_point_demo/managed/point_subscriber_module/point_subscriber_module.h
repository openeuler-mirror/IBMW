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

#pragma once

#include <atomic>

#include "cpp/module_base.h"
#include "type_support/ros2/ros2_transport.h"
#include "geometry_msgs/msg/point.hpp"

namespace ibmw::examples::ros2_point_demo {

class PointSubscriberModule : public ibmw::Module {
 public:
  PointSubscriberModule() = default;
  ~PointSubscriberModule() override = default;

  ModuleDescriptor Info() const override {
    return ModuleDescriptor{.module_name = "PointSubscriberModule"};
  }

  bool Setup(ibmw::Runtime core) override;

  bool Run() override { return true; }

  ibmw::logger::LoggerRef GetLogger() const { return core_.GetLogger(); }
  void Stop() override;

 private:
  void OnMessage(ibmw::transport::ContextRef ctx,
                 const std::shared_ptr<const geometry_msgs::msg::Point>& msg);

  ibmw::Runtime core_;
  std::atomic<uint64_t> receive_count_{0};
};

}  // namespace ibmw::examples::ros2_point_demo
