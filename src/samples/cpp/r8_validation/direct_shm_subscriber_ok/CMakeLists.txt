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

# R8 validation sample (positive case, subscriber side), shm_ext counterpart
# of direct_iceoryx_subscriber_ok.
# See direct_shm_publisher_ok/CMakeLists.txt for the link-surface rationale.

add_executable(r8_validation_direct_shm_subscriber_ok
  standalone/main.cpp)

target_link_libraries(r8_validation_direct_shm_subscriber_ok PRIVATE
  ibmw::api::cpp
  ibmw::core::engine
  ibmw::samples::cpp::transport_benchmark::bench_payload)
