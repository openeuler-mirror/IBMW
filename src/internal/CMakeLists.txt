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

# Internal helpers are build-only. No target or header in this directory is
# installed or exported as public API.
file(GLOB ros2_action_dds_head_files
     ${CMAKE_CURRENT_SOURCE_DIR}/ros2_action_dds/*.h)

add_library(ibmw_internal_ros2_action_dds INTERFACE)
add_library(ibmw::internal::ros2_action_dds ALIAS
            ibmw_internal_ros2_action_dds)
target_include_directories(
  ibmw_internal_ros2_action_dds
  INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/..>)
target_sources(
  ibmw_internal_ros2_action_dds
  INTERFACE ${ros2_action_dds_head_files})
