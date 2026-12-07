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

#ifndef DMA_BROKER_INTERNAL_MEPOO_SHM_SEGMENT_HPP
#define DMA_BROKER_INTERNAL_MEPOO_SHM_SEGMENT_HPP

#include "dma_broker/internal/roudi/shared_state.h"

#include <cstddef>
#include <string>

namespace dma_broker {

// Owns the POSIX shared-memory object and its mmap. MemoryManager lays out
// SharedState and chunk pools inside this mapped segment.
class ShmSegment {
public:
    ShmSegment() noexcept = default;
    ~ShmSegment() noexcept;

    ShmSegment(const ShmSegment&) = delete;
    ShmSegment& operator=(const ShmSegment&) = delete;
    ShmSegment(ShmSegment&&) = delete;
    ShmSegment& operator=(ShmSegment&&) = delete;

    bool Create(std::string shmName, size_t size) noexcept;
    bool Open(std::string shmName) noexcept;
    void Close() noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;

    SharedState* State() noexcept;
    const SharedState* State() const noexcept;
    size_t MappedSize() const noexcept;

private:
    bool MapSegment(size_t size) noexcept;

    std::string shmName_;
    int fd_{-1};
    size_t mappedSize_{0U};
    SharedState* state_{nullptr};
    std::string error_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_SHM_SEGMENT_HPP
