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

# Get the current folder name
string(REGEX REPLACE ".*/\(.*\)" "\\1" CUR_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# Get namespace
get_namespace(CUR_SUPERIOR_NAMESPACE)
string(REPLACE "::" "_" CUR_SUPERIOR_NAMESPACE_UNDERLINE ${CUR_SUPERIOR_NAMESPACE})

# Set target name
#
# CMake target:  ibmw_extensions_dma_broker_ext   (SHARED)
# Alias        :  ibmw::extensions::dma_broker_ext
#
# Like iceoryx_ext, one SHARED target is both the engine plugin and the
# direct-link target for modules that use DmaBrokerTransportDriver's
# extension API (AttachDeviceFrames, stats).
set(CUR_TARGET_NAME ${CUR_SUPERIOR_NAMESPACE_UNDERLINE}_${CUR_DIR})
set(CUR_TARGET_ALIAS_NAME ${CUR_SUPERIOR_NAMESPACE}::${CUR_DIR})

if(NOT TARGET dma_broker::core)
  message(FATAL_ERROR "dma_broker_ext requires the in-tree selfdev/dma_broker target.")
endif()

# Set file collection
file(GLOB_RECURSE src ${CMAKE_CURRENT_SOURCE_DIR}/*.cpp)
file(GLOB_RECURSE test_files ${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp)
list(REMOVE_ITEM src ${test_files})

file(GLOB dma_broker_ext_public_headers ${CMAKE_CURRENT_SOURCE_DIR}/*.h)

# Add target
add_library(${CUR_TARGET_NAME} SHARED)
add_library(${CUR_TARGET_ALIAS_NAME} ALIAS ${CUR_TARGET_NAME})
target_link_options(${CUR_TARGET_NAME} PRIVATE "LINKER:-z,nodelete")  # late lease releases may outlive dlclose

# Set source file of target
target_sources(${CUR_TARGET_NAME} PRIVATE ${src})
target_sources(${CUR_TARGET_NAME}
  PUBLIC FILE_SET HEADERS
  BASE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/..
  FILES ${dma_broker_ext_public_headers}
)

# Set include path of target
target_include_directories(
  ${CUR_TARGET_NAME}
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/..>
    $<INSTALL_INTERFACE:include/ibmw>)

# Set link libraries of target
#
# dma_broker::core is a static archive linked PRIVATE: public headers of
# this extension do not expose dma_broker types.
target_link_libraries(
  ${CUR_TARGET_NAME}
  PRIVATE ibmw::core::extension_api
          dma_broker::core
  PUBLIC  ibmw::api::cpp
          ibmw::core::engine)

# Add -Werror option
include(AddWerror)
add_werror(${CUR_TARGET_NAME})

# Set installation of target
if(IBMW_INSTALL)
  set_property(TARGET ${CUR_TARGET_NAME}
    PROPERTY EXPORT_NAME ${CUR_TARGET_ALIAS_NAME})
  install(TARGETS ${CUR_TARGET_NAME}
    EXPORT ${INSTALL_CONFIG_NAME}
    LIBRARY DESTINATION bin
    ARCHIVE DESTINATION bin
    FILE_SET HEADERS DESTINATION include/ibmw)
endif()

# Set test of target
if(IBMW_BUILD_TESTS AND test_files)
  add_gtest_target(TEST_TARGET ${CUR_TARGET_NAME} TEST_SRC ${test_files})
  if(TARGET ${CUR_TARGET_NAME}_test)
    target_link_libraries(${CUR_TARGET_NAME}_test PRIVATE dma_broker::core)
    target_compile_definitions(${CUR_TARGET_NAME}_test PRIVATE
      "IBMW_DMA_BROKER_DAEMON=\"$<TARGET_FILE:dma_broker_daemon>\"")
    add_dependencies(${CUR_TARGET_NAME}_test dma_broker_daemon)
  endif()
endif()

# Set misc of target
set_target_properties(${CUR_TARGET_NAME} PROPERTIES OUTPUT_NAME "ibmw_dma_broker_transport")
