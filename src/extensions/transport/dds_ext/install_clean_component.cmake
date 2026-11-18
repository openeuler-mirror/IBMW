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

if(NOT DEFINED BUILD_DIR OR NOT IS_ABSOLUTE "${BUILD_DIR}")
  message(FATAL_ERROR "BUILD_DIR must be an absolute path")
endif()
if(NOT DEFINED INSTALL_PREFIX OR NOT IS_ABSOLUTE "${INSTALL_PREFIX}")
  message(FATAL_ERROR "INSTALL_PREFIX must be an absolute path")
endif()
if(NOT DEFINED COMPONENT OR COMPONENT STREQUAL "")
  message(FATAL_ERROR "COMPONENT is required")
endif()

file(REMOVE_RECURSE "${INSTALL_PREFIX}")
if(EXISTS "${INSTALL_PREFIX}")
  message(FATAL_ERROR "failed to remove stale install prefix: ${INSTALL_PREFIX}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}"
    --prefix "${INSTALL_PREFIX}" --component "${COMPONENT}"
  RESULT_VARIABLE install_result)
if(NOT install_result EQUAL 0)
  message(FATAL_ERROR "component install failed with exit code ${install_result}")
endif()
