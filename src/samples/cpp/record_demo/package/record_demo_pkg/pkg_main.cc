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

#include "pkg/pkg_macro.h"
#include "cdr_publisher_module/cdr_publisher_module.h"
#include "ros2_publisher_module/ros2_publisher_module.h"

using CdrPublisherModule =
    ibmw::examples::cpp::record_demo::cdr_publisher_module::CdrPublisherModule;
using Ros2PublisherModule =
    ibmw::examples::cpp::record_demo::ros2_publisher_module::Ros2PublisherModule;

static std::tuple<std::string_view, std::function<ibmw::Module*()>>
    ibmw_module_register_array[]{
        {"CdrPublisherModule", []() -> ibmw::Module* {
           return new CdrPublisherModule();
         }},
        {"Ros2PublisherModule", []() -> ibmw::Module* {
           return new Ros2PublisherModule();
         }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
