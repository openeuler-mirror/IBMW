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

#include <memory>

#include "cpp/ibmw_sdk.h"
#include "ExampleRpc.ibmw_rpc.dds.h"

#define IBMW_TS_RPC_SERVER_HANDLER_DECL                                                                           \
    ibmw::rpc::Status OnGetFooData(ibmw::rpc::ContextRef ctx, const ibmw::protocols::example::GetFooDataReq& req, \
                                   ibmw::protocols::example::GetFooDataRsp& rsp);                                 \
    ibmw::rpc::Status OnGetBarData(ibmw::rpc::ContextRef ctx, const ibmw::protocols::example::GetBarDataReq& req, \
                                   ibmw::protocols::example::GetBarDataRsp& rsp)
