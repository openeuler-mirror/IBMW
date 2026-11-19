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

#include "c/util/buffer_base.h"

#include "rclcpp/rclcpp.hpp"
#include "rclcpp/serialization.hpp"
#include "rcutils/logging_macros.h"

namespace ibmw {

class Ros2RclSerializedMessageAdapter {
public:
    explicit Ros2RclSerializedMessageAdapter(ibmw_buffer_array_with_allocator_t* bawa)
        : serialized_msg_(rcutils_uint8_array_t{
              .buffer = nullptr,
              .buffer_length = 0,
              .buffer_capacity = 0,
              .allocator = rcutils_allocator_t{
                  .allocate = [](size_t size, void* state) -> void* {
                      auto* bawa = static_cast<ibmw_buffer_array_with_allocator_t*>(state);
                      const ibmw_buffer_array_allocator_t* allocator = bawa->allocator;
                      ibmw_buffer_t buffer = allocator->allocate(allocator->ctx, bawa->buffer_array, size);
                      return buffer.data;
                  },
                  .deallocate =
                      [](void* pointer, void* state) {
                          if (pointer == nullptr) [[unlikely]] {
                              return;
                          }

                          auto* bawa = static_cast<ibmw_buffer_array_with_allocator_t*>(state);
                          for (size_t ii = 0; ii < bawa->buffer_array->len; ++ii) {
                              if (bawa->buffer_array->data[ii].data == pointer) {
                                  bawa->buffer_array->data[ii].len = 0;
                                  return;
                              }
                          }
                          RCUTILS_LOG_ERROR_NAMED("ibmw",
                                                  "Ros2RclSerializedMessageAdapter: invalid pointer for deallocate.");
                      },
                  .reallocate = [](void* pointer, size_t size, void* state) -> void* {
                      auto* bawa = static_cast<ibmw_buffer_array_with_allocator_t*>(state);

                      if (pointer == nullptr) [[unlikely]] {
                          const ibmw_buffer_array_allocator_t* allocator = bawa->allocator;
                          ibmw_buffer_t buffer = allocator->allocate(allocator->ctx, bawa->buffer_array, size);
                          return buffer.data;
                      }

                      for (size_t ii = 0; ii < bawa->buffer_array->len; ++ii) {
                          if (bawa->buffer_array->data[ii].data == pointer) {
                              bawa->buffer_array->data[ii].len = 0;

                              const ibmw_buffer_array_allocator_t* allocator = bawa->allocator;
                              ibmw_buffer_t buffer = allocator->allocate(allocator->ctx, bawa->buffer_array, size);
                              return buffer.data;
                          }
                      }

                      RCUTILS_LOG_ERROR_NAMED("ibmw",
                                              "Ros2RclSerializedMessageAdapter: invalid pointer for reallocate.");
                      return nullptr;
                  },
                  .zero_allocate = [](size_t numberOfElements, size_t sizeOfElement, void* state) -> void* {
                      auto* bawa = static_cast<ibmw_buffer_array_with_allocator_t*>(state);
                      const ibmw_buffer_array_allocator_t* allocator = bawa->allocator;
                      ibmw_buffer_t buffer =
                          allocator->allocate(allocator->ctx, bawa->buffer_array, numberOfElements * sizeOfElement);
                      std::fill_n(static_cast<char*>(buffer.data), buffer.len, '\0');
                      return buffer.data;
                  },
                  .state = bawa}})
    {}
    ~Ros2RclSerializedMessageAdapter() = default;

    Ros2RclSerializedMessageAdapter(const Ros2RclSerializedMessageAdapter&) = delete;
    Ros2RclSerializedMessageAdapter& operator=(const Ros2RclSerializedMessageAdapter&) = delete;

    rcl_serialized_message_t* GetRclSerializedMessage() { return &serialized_msg_; }

private:
    rcl_serialized_message_t serialized_msg_;
};

} // namespace ibmw
