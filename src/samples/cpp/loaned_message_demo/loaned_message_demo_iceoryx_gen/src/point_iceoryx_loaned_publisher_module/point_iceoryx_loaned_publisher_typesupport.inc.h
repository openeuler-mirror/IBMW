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

// Public TypeSupport binding for a loaned publisher. No concrete transport
// implementation type is visible to the generated application module.

#include <chrono>
#include <cstddef>
#include <optional>
#include <type_traits>
#include <utility>

#include "cpp/transport/transport_factory.h"
#include "type_support/ros2/ros2_transport.h"
#include <geometry_msgs/msg/point.hpp>

#define IBMW_TS_LOANED_PUB_MSG_TYPE geometry_msgs::msg::Point

#define IBMW_TS_LOANED_PUB_STATIC_ASSERT                                     \
    static_assert(std::is_trivially_copyable_v<IBMW_TS_LOANED_PUB_MSG_TYPE>, \
                  "loaned_publisher requires a trivially_copyable "          \
                  "message type (geometry_msgs::msg::Point)")

#define IBMW_TS_LOANED_PUB_MEMBER std::optional<ibmw::transport::SenderAccess<IBMW_TS_LOANED_PUB_MSG_TYPE>> publisher_

// Whole PublishLoop while-body: Borrow + strict mode counter +
// populate user-code marker pair + Publish + sleep.
// Single macro is mandatory — see plan §3.a.
#define IBMW_TS_LOANED_PUB_HOT_LOOP_BODY(loop_var)                                                      \
    do {                                                                                                \
        auto loop_var = publisher_->Loan();                                                             \
        if (!loop_var.is_valid()) {                                                                     \
            /* Strict mode: failed Borrow IS the failure mode (no copy */                               \
            /* fallback). Log and back off briefly. */                                                  \
            ++fallback_count_;                                                                          \
            MW_ERROR("PointIceoryxLoanedPublisher: LoanedSample::Borrow failed (topic='point_topic')"); \
            std::this_thread::sleep_for(std::chrono::milliseconds(100));                                \
            break;                                                                                      \
        }                                                                                               \
        ++zero_copy_count_;                                                                             \
        /* IBMW_PUBSUB_LOANED_PUBLISHER_BODY_BEGIN */                                                   \
        /* IBMW: user code begin (populate_loaned_message) */                                           \
        /* Written directly into the iceoryx SHM chunk (zero-copy). */                                  \
        loop_var->x = static_cast<double>(publish_count_);                                              \
        loop_var->y = loop_var->x * 2.0;                                                                \
        loop_var->z = loop_var->x * 3.0;                                                                \
        /* IBMW: user code end (populate_loaned_message) */                                             \
        /* IBMW_PUBSUB_LOANED_PUBLISHER_BODY_END */                                                     \
        if ((publish_count_ % 50) == 0) {                                                               \
            MW_INFO("[SEND] {} #{} zero_copy=true (iceoryx SHM)", "point_topic", publish_count_);       \
        }                                                                                               \
        bool _ibmw_pub_ok = publisher_->Publish(std::move(loop_var));                                   \
        if (_ibmw_pub_ok) {                                                                             \
            ++publish_count_;                                                                           \
        } else {                                                                                        \
            MW_ERROR("PointIceoryxLoanedPublisher: LoanedSample::Publish failed");                      \
        }                                                                                               \
        std::this_thread::sleep_for(std::chrono::milliseconds(100));                                    \
    } while (0)
