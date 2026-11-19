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

# bench_common: header-only helpers for parsing the unified `bench_options`
# yaml block + thread-safe CSV summary writer.

set_namespace()

string(REGEX REPLACE ".*/\(.*\)" "\\1" CUR_DIR ${CMAKE_CURRENT_SOURCE_DIR})
get_namespace(CUR_SUPERIOR_NAMESPACE)
string(REPLACE "::" "_" CUR_SUPERIOR_NAMESPACE_UNDERLINE ${CUR_SUPERIOR_NAMESPACE})

set(CUR_TARGET_NAME ${CUR_SUPERIOR_NAMESPACE_UNDERLINE}_${CUR_DIR})
set(CUR_TARGET_ALIAS_NAME ${CUR_SUPERIOR_NAMESPACE}::${CUR_DIR})

add_library(${CUR_TARGET_NAME} INTERFACE)
add_library(${CUR_TARGET_ALIAS_NAME} ALIAS ${CUR_TARGET_NAME})

target_include_directories(${CUR_TARGET_NAME}
  INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

# yaml-cpp is PUBLIC because BenchOptions parser uses YAML::LoadFile in
# the inline header; samples linking bench_common will compile yaml-cpp
# headers directly.
target_link_libraries(${CUR_TARGET_NAME}
  INTERFACE ibmw::base
            yaml-cpp::yaml-cpp)

if(IBMW_BUILD_TESTS)
  file(GLOB test_files ${CMAKE_CURRENT_SOURCE_DIR}/*_test.cpp)
  if(test_files)
    add_gtest_target(TEST_TARGET ${CUR_TARGET_NAME} TEST_SRC ${test_files})
  endif()
endif()
