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
#include "executor_co_loop_module/executor_co_loop_module.h"
#include "executor_co_module/executor_co_module.h"
#include "executor_module/executor_module.h"
#include "real_time_module/real_time_module.h"
#include "timer_module/timer_module.h"

using namespace ibmw::examples::cpp::executor;
static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"ExecutorModule", []() -> ibmw::Module* { return new executor_module::ExecutorModule(); }},
    {"ExecutorCoModule", []() -> ibmw::Module* { return new executor_co_module::ExecutorCoModule(); }},
    {"ExecutorCoLoopModule", []() -> ibmw::Module* { return new executor_co_loop_module::ExecutorCoLoopModule(); }},
    {"RealTimeModule", []() -> ibmw::Module* { return new real_time_module::RealTimeModule(); }},
    {"TimerModule", []() -> ibmw::Module* { return new timer_module::TimerModule(); }}};
IBMW_PKG_MAIN(ibmw_module_register_array)
