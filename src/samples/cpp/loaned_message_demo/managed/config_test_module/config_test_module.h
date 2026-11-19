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

#include "cpp/module_base.h"
#include "type_support/ros2/ros2_transport.h"
// IBMW_R1_EXEMPT_BEGIN
#include "dds_ext/dds_transport_driver.h"
#include "dds_ext/loaned_message_impl.h"
// IBMW_R1_EXEMPT_END
#include "geometry_msgs/msg/point.hpp"
#include "std_msgs/msg/string.hpp"

namespace ibmw::examples::loaned_message_demo {

class ConfigTestModule : public ibmw::Module {
public:
    ConfigTestModule() = default;
    ~ConfigTestModule() override = default;

    ModuleDescriptor Info() const override { return ModuleDescriptor{.module_name = "ConfigTestModule"}; }

    bool Setup(ibmw::Runtime core) override;
    ibmw::logger::LoggerRef GetLogger() const { return core_.GetLogger(); }
    bool Run() override;
    void Stop() override;

    void SetDdsDriver(ibmw::extensions::dds_extension::DdsTransportDriver* driver) { driver_ = driver; }

private:
    bool TestAutoModePlain();
    bool TestAutoModeNonPlain();
    bool TestStrictModePlain();
    bool TestStrictModeNonPlain();
    bool TestCompatModePlain();
    bool TestCompatModeNonPlain();

    void PrintResult(const std::string& name, bool passed);
    void PrintSummary();

    ibmw::Runtime core_;
    ibmw::extensions::dds_extension::DdsTransportDriver* driver_ = nullptr;

    int tests_passed_ = 0;
    int tests_failed_ = 0;
};

} // namespace ibmw::examples::loaned_message_demo
