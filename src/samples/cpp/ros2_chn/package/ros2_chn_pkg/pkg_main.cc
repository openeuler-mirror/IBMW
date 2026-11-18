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

#include <cstring>

#include "pkg/pkg_macro.h"
#include "benchmark_publisher_module/benchmark_publisher_module.h"
#include "benchmark_subscriber_module/benchmark_subscriber_module.h"
#include "normal_publisher_module/normal_publisher_module.h"
#include "normal_subscriber_module/normal_subscriber_module.h"

using namespace ibmw::examples::cpp::ros2_chn;

static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"NormalPublisherModule", []() -> ibmw::Module* {
       return new normal_publisher_module::NormalPublisherModule();
     }},
    {"NormalSubscriberModule", []() -> ibmw::Module* {
       return new normal_subscriber_module::NormalSubscriberModule();
     }},
    {"BenchmarkPublisherModule", []() -> ibmw::Module* {
       return new benchmark_publisher_module::BenchmarkPublisherModule();
     }},
    {"BenchmarkSubscriberModule", []() -> ibmw::Module* {
       return new benchmark_subscriber_module::BenchmarkSubscriberModule();
     }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
