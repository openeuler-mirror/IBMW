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

#include "normal_rpc_async_server_module/global.h"

namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_async_server_module {

ibmw::logger::LoggerRef global_logger;
void SetLogger(ibmw::logger::LoggerRef logger)
{
    global_logger = logger;
}
ibmw::logger::LoggerRef GetLogger()
{
    return global_logger ? global_logger : ibmw::logger::GetSimpleLoggerRef();
}

} // namespace ibmw::examples::cpp::ros2_rpc::normal_rpc_async_server_module
