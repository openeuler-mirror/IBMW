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

// Pkg-mode entry point for pub/sub demo.
// Registers both PublisherModule and SubscriberModule for dynamic loading.

#include "pkg/pkg_macro.h"

#include "publisher_module/publisher_module.h"
#include "subscriber_module/subscriber_module.h"

static std::tuple<std::string_view, std::function<ibmw::Module*()>>
    ibmw_module_register_array[]{
        {"PublisherModule", []() -> ibmw::Module* {
           return new my_project::PublisherModule();
         }},
        {"SubscriberModule", []() -> ibmw::Module* {
           return new my_project::SubscriberModule();
         }}};

IBMW_PKG_MAIN(ibmw_module_register_array)
