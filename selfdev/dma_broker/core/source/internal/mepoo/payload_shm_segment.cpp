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

#include "dma_broker/internal/mepoo/payload_shm_segment.h"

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

PayloadShmSegment::~PayloadShmSegment() noexcept
{
    Close();
}

bool PayloadShmSegment::Create(std::string shmName, size_t size) noexcept
{
    Close();
    error_.clear();
    shmName_ = std::move(shmName);
    owner_ = true;

    ::shm_unlink(shmName_.c_str());
    fd_ = ::shm_open(shmName_.c_str(), O_CREAT | O_EXCL | O_RDWR, SHM_MODE);
    if (fd_ < 0) {
        error_ = std::strerror(errno);
        owner_ = false;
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

bool PayloadShmSegment::Open(std::string shmName, size_t expectedSize) noexcept
{
    Close();
    error_.clear();
    shmName_ = std::move(shmName);
    owner_ = false;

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
    if (static_cast<uint64_t>(st.st_size) != static_cast<uint64_t>(expectedSize)) {
        error_ = "payload shared-memory size does not match PayloadPoolState";
        Close();
        return false;
    }
    if (!MapSegment(expectedSize)) {
        Close();
        return false;
    }
    return true;
}

void PayloadShmSegment::Close() noexcept
{
    if (data_) {
        ::munmap(data_, mappedSize_);
        data_ = nullptr;
        mappedSize_ = 0U;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    if (owner_ && !shmName_.empty()) {
        ::shm_unlink(shmName_.c_str());
    }
    owner_ = false;
}

bool PayloadShmSegment::MapSegment(size_t size) noexcept
{
    if (size == 0U) {
        error_ = "payload shared-memory size must be greater than zero";
        return false;
    }
    void* memory = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (memory == MAP_FAILED) {
        error_ = std::strerror(errno);
        return false;
    }
    if (HugepageAdviceEnabled()) {
        (void)::madvise(memory, size, MADV_HUGEPAGE);
    }
    data_ = static_cast<uint8_t*>(memory);
    mappedSize_ = size;
    return true;
}

bool PayloadShmSegment::IsValid() const noexcept
{
    return data_ != nullptr && error_.empty();
}

const std::string& PayloadShmSegment::Error() const noexcept
{
    return error_;
}

uint8_t* PayloadShmSegment::Data() noexcept
{
    return data_;
}

const uint8_t* PayloadShmSegment::Data() const noexcept
{
    return data_;
}

size_t PayloadShmSegment::MappedSize() const noexcept
{
    return mappedSize_;
}

const std::string& PayloadShmSegment::Name() const noexcept
{
    return shmName_;
}

std::string PayloadShmSegment::MakeName(const std::string& controlShmName, uint32_t poolId)
{
    return controlShmName + ".payload." + std::to_string(poolId);
}

} // namespace dma_broker
