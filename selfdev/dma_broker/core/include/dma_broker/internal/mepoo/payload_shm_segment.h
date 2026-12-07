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

#ifndef DMA_BROKER_INTERNAL_MEPOO_PAYLOAD_SHM_SEGMENT_HPP
#define DMA_BROKER_INTERNAL_MEPOO_PAYLOAD_SHM_SEGMENT_HPP

#include <cstddef>
#include <cstdint>
#include <string>

namespace dma_broker {

// Owns one payload-only POSIX SHM mapping. Control objects never live here;
// PayloadPoolMappingManager maps this segment once per Runtime and resolves chunk
// payloads by pool base + chunk_id * payload stride.
class PayloadShmSegment {
public:
    PayloadShmSegment() noexcept = default;
    ~PayloadShmSegment() noexcept;

    PayloadShmSegment(const PayloadShmSegment&) = delete;
    PayloadShmSegment& operator=(const PayloadShmSegment&) = delete;
    PayloadShmSegment(PayloadShmSegment&&) = delete;
    PayloadShmSegment& operator=(PayloadShmSegment&&) = delete;

    bool Create(std::string shmName, size_t size) noexcept;
    bool Open(std::string shmName, size_t expectedSize) noexcept;
    void Close() noexcept;

    bool IsValid() const noexcept;
    const std::string& Error() const noexcept;
    uint8_t* Data() noexcept;
    const uint8_t* Data() const noexcept;
    size_t MappedSize() const noexcept;
    const std::string& Name() const noexcept;

    static std::string MakeName(const std::string& controlShmName, uint32_t poolId);

private:
    bool MapSegment(size_t size) noexcept;

    std::string shmName_;
    int fd_{-1};
    size_t mappedSize_{0U};
    uint8_t* data_{nullptr};
    bool owner_{false};
    std::string error_;
};

} // namespace dma_broker

#endif // DMA_BROKER_INTERNAL_MEPOO_PAYLOAD_SHM_SEGMENT_HPP
