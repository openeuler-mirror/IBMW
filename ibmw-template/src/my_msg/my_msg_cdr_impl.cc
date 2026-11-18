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

// Demo 8 — single-TU CDR wrapper for MyMsg.
//
// Compile this in EXACTLY ONE translation unit per link target. The static
// library produced by `ibmw_add_dds_messages(my_msg_cdr ... CDR_IMPLS ...)`
// owns this object so all downstream modules can simply link the named
// target — no per-module duplication required.

#include "MyMsgCdrAux.ipp"
