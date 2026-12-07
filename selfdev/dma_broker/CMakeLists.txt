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

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.24)
  project(ibmw_dma_broker LANGUAGES C CXX)
  set(CMAKE_CXX_STANDARD 17)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  option(IBMW_BUILD_TESTS "Build dma_broker tests." OFF)
  include(CTest)
  if(IBMW_BUILD_TESTS)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake")
    include(GetGTest)
  endif()
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "dma_broker FPGA/CANN transport requires Linux.")
endif()
find_package(Threads REQUIRED)
find_path(DMA_BROKER_ASCENDCL_INCLUDE_DIR acl/acl.h
  HINTS ${ASCEND_TOOLKIT_ROOT} $ENV{ASCEND_HOME_PATH} $ENV{ASCEND_TOOLKIT_HOME}
        /usr/local/Ascend/ascend-toolkit/latest /usr/local/Ascend/latest
  PATH_SUFFIXES include aarch64-linux/include)
find_library(DMA_BROKER_ASCENDCL_LIBRARY ascendcl
  HINTS ${ASCEND_TOOLKIT_ROOT} $ENV{ASCEND_HOME_PATH} $ENV{ASCEND_TOOLKIT_HOME}
        /usr/local/Ascend/ascend-toolkit/latest /usr/local/Ascend/latest
  PATH_SUFFIXES lib64 aarch64-linux/lib64)
if(NOT EXISTS "${DMA_BROKER_ASCENDCL_INCLUDE_DIR}/acl/acl.h" OR NOT EXISTS "${DMA_BROKER_ASCENDCL_LIBRARY}")
  message(FATAL_ERROR
    "dma_broker includes FPGA and CANN/HBM support. Install CANN or set ASCEND_TOOLKIT_ROOT; no CPU-only fallback is selected.")
endif()

add_subdirectory(core)
add_subdirectory(broker_manager)
add_subdirectory(fpga_publisher_manager)
if(IBMW_BUILD_TESTS)
  add_subdirectory(tests)
endif()
