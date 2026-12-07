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
#include <uapi/dma_broker.h>
#include <cerrno>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <system_error>
#include <unistd.h>

namespace dma_broker::kernel {
// Each subscriber lease keeps its control fd alive, even if the facade dies.
class Control {
public:
    Control() : fd_(::open("/dev/dma_broker", O_RDWR | O_CLOEXEC))
    {
        if (fd_ < 0) {
            throw std::system_error(errno, std::generic_category(), "open broker");
        }
    }
    ~Control() { ::close(fd_); }
    Control(const Control&) = delete;
    Control& operator=(const Control&) = delete;
    int GetFd() const { return fd_; }
    void Call(unsigned long command, void* argument = nullptr) const
    {
        if (::ioctl(fd_, command, argument) < 0) {
            throw std::system_error(errno, std::generic_category(), "broker ioctl");
        }
    }
    DbPoolStatus Status() const
    {
        DbPoolStatus value{};
        Call(DB_QUERY, &value);
        return value;
    }

private:
    int fd_;
};
class ChunkLease {
public:
    ChunkLease(std::shared_ptr<Control> control, const DbFrame& frame) : control_(std::move(control)), frame_(frame) {}
    ~ChunkLease()
    {
        // The caller must synchronize all device users before the final release.
        // An unsuccessful return remains held/quarantined in the kernel.
        (void)::ioctl(control_->GetFd(), DB_RELEASE, &frame_.token);
    }
    ChunkLease(const ChunkLease&) = delete;
    ChunkLease& operator=(const ChunkLease&) = delete;
    const DbFrame& Frame() const { return frame_; }

private:
    std::shared_ptr<Control> control_;
    DbFrame frame_;
};
class Subscriber {
public:
    explicit Subscriber(const std::string& topic) : control_(std::make_shared<Control>())
    {
        if (topic.size() >= DB_TOPIC_BYTES) {
            throw std::invalid_argument("topic too long");
        }
        config_.version = DB_ABI;
        topic.copy(config_.topic, topic.size());
        control_->Call(DB_SUBSCRIBE, &config_);
    }
    const DbPoolConfig& Config() const { return config_; }
    std::shared_ptr<ChunkLease> Take(int timeoutMs)
    {
        pollfd wait{control_->GetFd(), POLLIN, 0};
        int ret;
        do {
            ret = ::poll(&wait, 1, timeoutMs);
        } while (ret < 0 && errno == EINTR);
        if (ret < 0) {
            throw std::system_error(errno, std::generic_category(), "broker poll");
        }
        if (!ret || !(wait.revents & POLLIN)) {
            return {};
        }
        DbFrame frame{};
        if (::ioctl(control_->GetFd(), DB_TAKE, &frame) < 0) {
            if (errno == EAGAIN) {
                return {};
            }
            throw std::system_error(errno, std::generic_category(), "broker take");
        }
        try {
            return std::make_shared<ChunkLease>(control_, frame);
        } catch (...) {
            (void)::ioctl(control_->GetFd(), DB_RELEASE, &frame.token);
            throw;
        }
    }
    DbPoolStatus Status() const { return control_->Status(); }

private:
    std::shared_ptr<Control> control_;
    DbPoolConfig config_{};
};
} // namespace dma_broker::kernel
