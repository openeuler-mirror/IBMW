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

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace ibmw::extensions::grpc_extension::http2 {

class SimpleBuffer {
public:
    explicit SimpleBuffer(size_t capacity) { data_.reserve(capacity); }
    ~SimpleBuffer() = default;

    void Write(const uint8_t* data, size_t len) { data_.append(reinterpret_cast<const char*>(data), len); }

    // Consumes at most the readable bytes.
    void Consume(size_t len) { read_pos_ += std::min(len, GetReadableSize()); }

    // Copies at most the readable bytes and returns how many it copied.
    size_t Read(uint8_t* data, size_t len)
    {
        len = std::min(len, GetReadableSize());
        std::copy_n(reinterpret_cast<const uint8_t*>(data_.data() + read_pos_), len, data);
        return len;
    }

    [[nodiscard]] std::string_view GetStringView() const
    {
        return {data_.data() + read_pos_, data_.size() - read_pos_};
    }

    [[nodiscard]] size_t GetReadableSize() const { return data_.size() - read_pos_; }

    [[nodiscard]] bool Empty() const { return GetReadableSize() == 0; }

private:
    std::string data_;
    size_t read_pos_ = 0;
};

} // namespace ibmw::extensions::grpc_extension::http2
