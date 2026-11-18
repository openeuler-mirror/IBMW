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

message(STATUS "get mcap ...")

set(MCAP_VERSION
    "2.0.0"
    CACHE STRING "MCAP version to use")
set(MCAP_TAG "releases/cpp/v${MCAP_VERSION}")
set(mcap_DOWNLOAD_URL
    "https://github.com/foxglove/mcap/archive/refs/tags/${MCAP_TAG}.tar.gz"
    CACHE STRING "")
# The default hash belongs to the default version only.
if(MCAP_VERSION STREQUAL "2.0.0")
  set(_ibmw_mcap_sha256 "064ff3a99b06e93cba1fe6ed61fbada1e47b9a0b1a03b73a0864eedeaaf80f28")
else()
  set(_ibmw_mcap_sha256 "")
endif()
set(mcap_DOWNLOAD_SHA256
    "${_ibmw_mcap_sha256}"
    CACHE STRING "SHA256 of mcap_DOWNLOAD_URL (update both together)")

if(mcap_LOCAL_SOURCE)
  FetchContent_Declare(
    mcap
    SOURCE_DIR ${mcap_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  if(NOT mcap_DOWNLOAD_SHA256 AND NOT FETCHCONTENT_SOURCE_DIR_MCAP)
    message(FATAL_ERROR "Set mcap_DOWNLOAD_SHA256 to the SHA256 of ${mcap_DOWNLOAD_URL}")
  endif()
  FetchContent_Declare(
    mcap
    URL ${mcap_DOWNLOAD_URL}
    URL_HASH SHA256=${mcap_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    OVERRIDE_FIND_PACKAGE)
endif()

set(ZSTD_VERSION
    "1.5.7"
    CACHE STRING "zstd version to use")
set(zstd_DOWNLOAD_URL
    "https://github.com/facebook/zstd/releases/download/v${ZSTD_VERSION}/zstd-${ZSTD_VERSION}.tar.gz"
    CACHE STRING "")
# The default hash belongs to the default version only.
if(ZSTD_VERSION STREQUAL "1.5.7")
  set(_ibmw_zstd_sha256 "eb33e51f49a15e023950cd7825ca74a4a2b43db8354825ac24fc1b7ee09e6fa3")
else()
  set(_ibmw_zstd_sha256 "")
endif()
set(zstd_DOWNLOAD_SHA256
    "${_ibmw_zstd_sha256}"
    CACHE STRING "SHA256 of zstd_DOWNLOAD_URL (update both together)")

if(zstd_LOCAL_SOURCE)
  FetchContent_Declare(
    zstd
    SOURCE_DIR ${zstd_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  if(NOT zstd_DOWNLOAD_SHA256 AND NOT FETCHCONTENT_SOURCE_DIR_ZSTD)
    message(FATAL_ERROR "Set zstd_DOWNLOAD_SHA256 to the SHA256 of ${zstd_DOWNLOAD_URL}")
  endif()
  FetchContent_Declare(
    zstd
    URL ${zstd_DOWNLOAD_URL}
    URL_HASH SHA256=${zstd_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    OVERRIDE_FIND_PACKAGE)
endif()

function(get_zstd)
  FetchContent_GetProperties(zstd)
  if(NOT zstd_POPULATED)
    FetchContent_Populate(zstd)

    set(ZSTD_BUILD_PROGRAMS
        OFF
        CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED
        OFF
        CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_STATIC
        ON
        CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS
        OFF
        CACHE BOOL "" FORCE)

    add_subdirectory(${zstd_SOURCE_DIR}/build/cmake ${zstd_BINARY_DIR}/build/cmake EXCLUDE_FROM_ALL)
    add_library(zstd::libzstd ALIAS libzstd_static)
  endif()
endfunction()

set(LZ4_VERSION
    "1.10.0"
    CACHE STRING "lz4 version to use")
set(lz4_DOWNLOAD_URL
    "https://github.com/lz4/lz4/releases/download/v${LZ4_VERSION}/lz4-${LZ4_VERSION}.tar.gz"
    CACHE STRING "")
# The default hash belongs to the default version only.
if(LZ4_VERSION STREQUAL "1.10.0")
  set(_ibmw_lz4_sha256 "537512904744b35e232912055ccf8ec66d768639ff3abe5788d90d792ec5f48b")
else()
  set(_ibmw_lz4_sha256 "")
endif()
set(lz4_DOWNLOAD_SHA256
    "${_ibmw_lz4_sha256}"
    CACHE STRING "SHA256 of lz4_DOWNLOAD_URL (update both together)")

if(lz4_LOCAL_SOURCE)
  FetchContent_Declare(
    lz4
    SOURCE_DIR ${lz4_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  if(NOT lz4_DOWNLOAD_SHA256 AND NOT FETCHCONTENT_SOURCE_DIR_LZ4)
    message(FATAL_ERROR "Set lz4_DOWNLOAD_SHA256 to the SHA256 of ${lz4_DOWNLOAD_URL}")
  endif()
  FetchContent_Declare(
    lz4
    URL ${lz4_DOWNLOAD_URL}
    URL_HASH SHA256=${lz4_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    OVERRIDE_FIND_PACKAGE)
endif()

function(get_lz4)
  FetchContent_GetProperties(lz4)
  if(NOT lz4_POPULATED)
    FetchContent_Populate(lz4)

    set(LZ4_BUILD_CLI
        OFF
        CACHE BOOL "" FORCE)
    set(LZ4_BUILD_LEGACY_LZ4C
        OFF
        CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS
        OFF
        CACHE BOOL "" FORCE)
    set(LZ4_POSITION_INDEPENDENT_LIB
        ON
        CACHE BOOL "" FORCE)

    add_subdirectory(${lz4_SOURCE_DIR}/build/cmake ${lz4_BINARY_DIR}/build/cmake EXCLUDE_FROM_ALL)

    add_library(LZ4::lz4 ALIAS lz4_static)
  endif()
endfunction()

function(get_mcap)
  FetchContent_GetProperties(mcap)
  if(NOT mcap_POPULATED)
    FetchContent_Populate(mcap)

    if(UNIX)
      # Runs at every configure on the same (possibly user supplied) source
      # tree: patch only once, or every reconfigure adds another fsync.
      file(READ ${mcap_SOURCE_DIR}/cpp/mcap/include/mcap/writer.inl CONTENT)
      string(FIND "${CONTENT}" "::fsync(fileno(file_));" _ibmw_mcap_fsync_pos)
      if(_ibmw_mcap_fsync_pos EQUAL -1)
        string(REPLACE "std::fflush(file_);" "std::fflush(file_); ::fsync(fileno(file_));" CONTENT "${CONTENT}")
        file(WRITE ${mcap_SOURCE_DIR}/cpp/mcap/include/mcap/writer.inl "${CONTENT}")
      endif()
    endif()

    add_library(mcap INTERFACE)
    add_library(mcap::mcap ALIAS mcap)

    target_include_directories(mcap INTERFACE $<BUILD_INTERFACE:${mcap_SOURCE_DIR}/cpp/mcap/include> $<INSTALL_INTERFACE:include>)

    get_lz4()
    get_zstd()

    target_link_libraries(mcap INTERFACE LZ4::lz4 zstd::libzstd)

  endif()
endfunction()

get_mcap()

# import targets:
# mcap::mcap
