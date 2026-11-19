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
#include "logger_bench_module/logger_bench_module.h"
#include "logger_module/logger_module.h"

using namespace ibmw::examples::cpp::logger;
static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{
    {"LoggerModule", []() -> ibmw::Module* { return new logger_module::LoggerModule(); }},
    {"LoggerBenchModule", []() -> ibmw::Module* { return new logger_bench_module::LoggerBenchModule(); }}};
IBMW_PKG_MAIN(ibmw_module_register_array)
