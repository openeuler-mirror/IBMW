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

#include "nonplain_publisher_module.h"

namespace ibmw::examples::loaned_message_demo {

namespace {
// Log one of every LOG_EVERY_NTH published messages.
constexpr uint64_t LOG_EVERY_NTH = 5;
constexpr std::chrono::milliseconds PUBLISH_PERIOD{100};
} // namespace

bool NonPlainPublisherModule::Setup(ibmw::Runtime core)
{
    core_ = core;

    MW_INFO("NonPlainPublisherModule initializing...");

    publisher_ = core_.GetTransport().GetPublisher("string_topic");

    bool success = ibmw::ros2::transport::RegisterSendType<std_msgs::msg::String>(publisher_, "std_msgs/msg/String");
    if (!success) {
        MW_ERROR("Failed to register String type");
        return false;
    }

    MW_INFO("String type size: {} bytes", sizeof(std_msgs::msg::String));
    MW_INFO("String is_trivially_copyable: {}", std::is_trivially_copyable_v<std_msgs::msg::String>);
    MW_INFO("NonPlainPublisherModule initialized");
    return true;
}

bool NonPlainPublisherModule::Run()
{
    if (driver_ != nullptr) {
        loanedPublisher_ = ibmw::extensions::dds_extension::create_publisher_with_driver_config<std_msgs::msg::String>(
            driver_, "string_topic", "std_msgs/msg/String");
        if (!loanedPublisher_) {
            MW_WARN("Failed to create loaned publisher for string_topic");
        } else {
            MW_INFO("Loaned publisher created for string_topic");
            MW_INFO("  can_loan_messages: {}", loanedPublisher_->can_loan_messages());
        }
    } else {
        MW_WARN("DDS Driver not set");
    }

    running_ = true;
    publishThread_ = std::thread([this]() { PublishLoop(); });
    MW_INFO("NonPlainPublisherModule started");
    return true;
}

void NonPlainPublisherModule::Stop()
{
    running_ = false;

    if (publishThread_.joinable()) {
        publishThread_.join();
    }

    PrintStatistics();
    MW_INFO("NonPlainPublisherModule shutdown - Total published: {}", publishCount_);
}

void NonPlainPublisherModule::PublishLoop()
{
    if (!loanedPublisher_) {
        MW_WARN("Loaned publisher not available, using traditional API");
        // Fallback to traditional API
        while (running_) {
            std_msgs::msg::String msg;
            msg.data = "Hello LoanedMessage #" + std::to_string(publishCount_);

            if (publishCount_ % LOG_EVERY_NTH == 0) {
                MW_INFO("[SEND] String[{}] data=\"{}\", is_plain=false (traditional API)", publishCount_, msg.data);
            }

            ibmw::ros2::transport::Send<std_msgs::msg::String>(publisher_, "std_msgs/msg/String", msg);
            publishCount_++;
            fallbackCount_++;

            std::this_thread::sleep_for(PUBLISH_PERIOD);
        }
        return;
    }

    // Use LoanedMessage API to verify fallback behavior, then publish via traditional API
    while (running_) {
        // Step 1: Verify LoanedMessage API behavior for non-Plain type
        auto loanedMsg = loanedPublisher_->borrow_loaned_message();
        if (!loanedMsg.is_valid()) {
            // Expected in STRICT mode for non-Plain types
            invalidCount_++;

            if (publishCount_ % LOG_EVERY_NTH == 0) {
                MW_INFO("[SEND] String[{}] borrow rejected (STRICT mode): {}", publishCount_,
                        loanedMsg.error_message());
            }
        } else {
            // AUTO/COMPAT mode: valid but not zero-copy
            if (loanedMsg.is_zero_copy()) {
                MW_WARN("Unexpected: non-Plain type got zero-copy!");
            }
            fallbackCount_++;

            if (publishCount_ % LOG_EVERY_NTH == 0) {
                MW_INFO("[SEND] String[{}] borrow ok: is_zero_copy={}, is_plain={}, is_valid=true", publishCount_,
                        loanedMsg.is_zero_copy(), loanedMsg.is_plain_type());
            }
            // Let loaned_msg go out of scope - don't publish via DataWriter for non-Plain
        }

        // Step 2: Actual publish via traditional API (proper serialization)
        std_msgs::msg::String msg;
        msg.data = "Hello LoanedMessage #" + std::to_string(publishCount_);

        ibmw::ros2::transport::Send<std_msgs::msg::String>(publisher_, "std_msgs/msg/String", msg);
        publishCount_++;

        std::this_thread::sleep_for(PUBLISH_PERIOD);
    }
}

void NonPlainPublisherModule::PrintStatistics()
{
    MW_INFO("========== Statistics (NonPlain) ==========");
    MW_INFO("Total published: {}", publishCount_);
    MW_INFO("Fallback (heap): {}", fallbackCount_);
    MW_INFO("Invalid (STRICT rejected): {}", invalidCount_);
    MW_INFO("===========================================");
}

} // namespace ibmw::examples::loaned_message_demo
