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

file(GLOB_RECURSE dma_broker_core_sources CONFIGURE_DEPENDS source/*.cpp)
add_library(dma_broker_core STATIC ${dma_broker_core_sources})
add_library(dma_broker::core ALIAS dma_broker_core)
add_library(ibmw::selfdev::dma_broker ALIAS dma_broker_core)

# Keep previous SDK include names available without duplicating source headers.
set(dma_broker_compat_include_dir "${CMAKE_CURRENT_BINARY_DIR}/compat_include")
file(GLOB_RECURSE dma_broker_headers CONFIGURE_DEPENDS
  RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/include/dma_broker/*.h")
foreach(header IN LISTS dma_broker_headers)
  cmake_path(REPLACE_EXTENSION header LAST_ONLY ".hpp" OUTPUT_VARIABLE legacy_header)
  file(GENERATE OUTPUT "${dma_broker_compat_include_dir}/${legacy_header}"
    CONTENT "// SPDX-License-Identifier: Apache-2.0\n#pragma once\n#include <${header}>\n")
endforeach()

target_include_directories(dma_broker_core
  PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
         $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../drivers/dma_broker/include>
         $<BUILD_INTERFACE:${dma_broker_compat_include_dir}>
         $<INSTALL_INTERFACE:include>)
target_include_directories(dma_broker_core SYSTEM PRIVATE ${DMA_BROKER_ASCENDCL_INCLUDE_DIR})
target_compile_features(dma_broker_core PUBLIC cxx_std_17)
target_compile_definitions(dma_broker_core PRIVATE DMA_BROKER_HAS_CANN=1)
target_link_libraries(dma_broker_core PUBLIC Threads::Threads PRIVATE ${DMA_BROKER_ASCENDCL_LIBRARY})
set_target_properties(dma_broker_core PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME dma_broker::core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(dma_broker_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(COMMAND ibmw_selfdev_install)
  ibmw_selfdev_install(dma_broker_core dma_broker::core)
  if(IBMW_INSTALL AND NOT IBMW_SELFDEV_STANDALONE)
    install(DIRECTORY "${dma_broker_compat_include_dir}/" DESTINATION include
      FILES_MATCHING PATTERN "*.hpp")
    install(DIRECTORY ../drivers/dma_broker/include/uapi DESTINATION include)
  endif()
else()
  install(TARGETS dma_broker_core ARCHIVE DESTINATION lib)
  install(DIRECTORY include/ DESTINATION include)
  install(DIRECTORY "${dma_broker_compat_include_dir}/" DESTINATION include
    FILES_MATCHING PATTERN "*.hpp")
  install(DIRECTORY ../drivers/dma_broker/include/uapi DESTINATION include)
endif()
