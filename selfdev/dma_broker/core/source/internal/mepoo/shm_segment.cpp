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

#include "dma_broker/internal/mepoo/shm_segment.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace dma_broker {
namespace {
constexpr mode_t SHM_MODE = 0666;

bool HugepageAdviceEnabled() noexcept
{
    const char* value = std::getenv("DMA_BROKER_MADVISE_HUGEPAGE");
    return value != nullptr && value[0] != '\0' && std::strcmp(value, "0") != 0;
}
} // namespace

ShmSegment::~ShmSegment() noexcept
{
    Close();
}

bool ShmSegment::Create(std::string shmName, size_t size) noexcept
{
    Close();
    error_.clear();
    shmName_ = std::move(shmName);

    ::shm_unlink(shmName_.c_str());
    fd_ = ::shm_open(shmName_.c_str(), O_CREAT | O_RDWR, SHM_MODE);
    if (fd_ < 0) {
        error_ = std::strerror(errno);
        return false;
    }
    if (::ftruncate(fd_, static_cast<off_t>(size)) != 0) {
        error_ = std::strerror(errno);
        Close();
        return false;
    }
    if (!MapSegment(size)) {
        Close();
        return false;
    }
    return true;
}

bool ShmSegment::Open(std::string shmName) noexcept
{
    Close();
    error_.clear();
    shmName_ = std::move(shmName);

    fd_ = ::shm_open(shmName_.c_str(), O_RDWR, SHM_MODE);
    if (fd_ < 0) {
        error_ = std::strerror(errno);
        return false;
    }

    struct stat st {};
    if (::fstat(fd_, &st) != 0) {
        error_ = std::strerror(errno);
        Close();
        return false;
    }
    if (!MapSegment(static_cast<size_t>(st.st_size))) {
        Close();
        return false;
    }
    return true;
}

void ShmSegment::Close() noexcept
{
    if (state_) {
        ::munmap(state_, mappedSize_);
        state_ = nullptr;
        mappedSize_ = 0U;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

bool ShmSegment::MapSegment(size_t size) noexcept
{
    void* memory = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (memory == MAP_FAILED) {
        error_ = std::strerror(errno);
        return false;
    }
    if (HugepageAdviceEnabled()) {
        // Best-effort transparent huge page hint. Failure must not prevent the
        // broker from running because THP availability is kernel-policy dependent.
        (void)::madvise(memory, size, MADV_HUGEPAGE);
    }
    state_ = static_cast<SharedState*>(memory);
    mappedSize_ = size;
    return true;
}

bool ShmSegment::IsValid() const noexcept
{
    return state_ != nullptr && error_.empty();
}

const std::string& ShmSegment::Error() const noexcept
{
    return error_;
}

SharedState* ShmSegment::State() noexcept
{
    return state_;
}

const SharedState* ShmSegment::State() const noexcept
{
    return state_;
}

size_t ShmSegment::MappedSize() const noexcept
{
    return mappedSize_;
}

} // namespace dma_broker
