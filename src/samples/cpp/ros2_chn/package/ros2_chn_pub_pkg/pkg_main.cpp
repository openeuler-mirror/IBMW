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
#include "normal_publisher_module/normal_publisher_module.h"

static ibmw::Module* NewNormalPublisherModule()
{
    return new ibmw::examples::cpp::ros2_chn::normal_publisher_module::NormalPublisherModule();
}

static ibmw::Module* NewBenchmarkPublisherModule()
{
    return new ibmw::examples::cpp::ros2_chn::benchmark_publisher_module::BenchmarkPublisherModule();
}

static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"NormalPublisherModule", NewNormalPublisherModule}, {"BenchmarkPublisherModule", NewBenchmarkPublisherModule}};

IBMW_PKG_MAIN(ibmw_module_register_array)
