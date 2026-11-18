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

include(FetchContent)

message(STATUS "get TBB ...")

set(tbb_DOWNLOAD_URL
    "https://github.com/oneapi-src/oneTBB/archive/v2021.13.0.tar.gz"
    CACHE STRING "")
set(tbb_DOWNLOAD_SHA256
    "3ad5dd08954b39d113dc5b3f8a8dc6dc1fd5250032b7c491eb07aed5c94133e1"
    CACHE STRING "SHA256 of tbb_DOWNLOAD_URL (update both together)")

if(tbb_LOCAL_SOURCE)
  FetchContent_Declare(
    tbb
    SOURCE_DIR ${tbb_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  FetchContent_Declare(
    tbb
    URL ${tbb_DOWNLOAD_URL}
    URL_HASH SHA256=${tbb_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    OVERRIDE_FIND_PACKAGE)
endif()

# Wrap it in a function to restrict the scope of the variables
function(get_tbb)
  FetchContent_GetProperties(tbb)
  if(NOT tbb_POPULATED)
    set(TBB_TEST OFF)

    set(TBB_DIR "")

    set(TBB_INSTALL ${IBMW_INSTALL})

    set(TBB_STRICT OFF)

    FetchContent_MakeAvailable(tbb)

    # Build-tree export: same pattern as GetYamlCpp.cmake. Upstream oneTBB
    # owns its install(EXPORT TBBTargets) when TBB_INSTALL=ON, but does NOT
    # call export() — so a build-tree find_package(TBB) cannot resolve targets.
    # We add export() here plus copy upstream-generated TBBConfig(.Version).cmake
    # into build-tree-config so find_package(TBB CONFIG) works against a pure
    # build tree. See docs/contributing/testing.md.
    if(IBMW_INSTALL AND TARGET tbb)
      export(
        EXPORT TBBTargets
        NAMESPACE TBB::
        FILE "${CMAKE_BINARY_DIR}/build-tree-config/lib/cmake/TBB/TBBTargets.cmake")
      configure_file(
        "${tbb_BINARY_DIR}/TBBConfig.cmake"
        "${CMAKE_BINARY_DIR}/build-tree-config/lib/cmake/TBB/TBBConfig.cmake"
        COPYONLY)
      configure_file(
        "${tbb_BINARY_DIR}/TBBConfigVersion.cmake"
        "${CMAKE_BINARY_DIR}/build-tree-config/lib/cmake/TBB/TBBConfigVersion.cmake"
        COPYONLY)
    endif()
  endif()
endfunction()

get_tbb()

# import targets:
# TBB::tbb
