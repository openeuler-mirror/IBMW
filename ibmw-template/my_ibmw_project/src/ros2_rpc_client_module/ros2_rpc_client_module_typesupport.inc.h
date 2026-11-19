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
#include <chrono>
#include <memory>
#include <thread>

#include "RosTestRpc.ibmw_rpc.srv.h"

// Thread-form client loop uses std::this_thread::sleep_for in the
// transport-owned helper emitted in the companion inc.cpp.

#define IBMW_TS_RPC_CLIENT_LOOP_DECL                                  \
    void RpcLoop();                                                   \
                                                                      \
private:                                                              \
    template <typename SelfT>                                         \
    friend void _ibmw_ros2_rpc_client_loop_body_impl(SelfT*);         \
    auto GetLogger()                                                  \
    {                                                                 \
        return core_.GetLogger();                                     \
    }                                                                 \
    std::shared_ptr<example_ros2::srv::RosTestRpcSyncAccess> access_; \
    std::thread loop_thread_;                                         \
    std::atomic_bool run_flag_{true};                                 \
    double rpc_frq_{1.0};

#define IBMW_TS_RPC_CLIENT_LOOP_IMPL(name)          \
    void name::RpcLoop()                            \
    {                                               \
        _ibmw_ros2_rpc_client_loop_body_impl(this); \
    }
