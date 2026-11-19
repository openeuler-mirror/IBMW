# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# R8 validation sample (positive case), shm_ext counterpart of
# direct_iceoryx_publisher_ok.
#
# Link surface is intentionally minimal -- no shm_ext, no selfdev shm
# library, no private TypeSupport include path. The sample asserts at compile
# time that publisher_for<T>() reaches a fully usable SenderAccess<T> through
# the public v2 facade alone, in a build that has the shm transport and
# possibly no iceoryx. See direct_iceoryx_publisher_ok/CMakeLists.txt for the
# bench_payload rationale.

add_executable(r8_validation_direct_shm_publisher_ok
  standalone/main.cpp)

target_link_libraries(r8_validation_direct_shm_publisher_ok PRIVATE
  ibmw::api::cpp
  ibmw::core::engine
  ibmw::samples::cpp::transport_benchmark::bench_payload)
