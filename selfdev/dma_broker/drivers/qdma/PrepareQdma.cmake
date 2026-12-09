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

function(ibmw_fetch_qdma_archive archive)
  set(partial "${archive}.partial")
  if(NOT "$ENV{IBMW_QDMA_ARCHIVE_URL}" STREQUAL "")
    message(STATUS "Downloading pinned QDMA source archive from $ENV{IBMW_QDMA_ARCHIVE_URL}")
    file(DOWNLOAD "$ENV{IBMW_QDMA_ARCHIVE_URL}" "${partial}" TLS_VERIFY ON
      TIMEOUT 180 INACTIVITY_TIMEOUT 45 STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
      file(REMOVE "${partial}")
      message(FATAL_ERROR "QDMA source download failed: ${status}")
    endif()
  else()
    find_program(QDMA_GIT_EXECUTABLE git REQUIRED)
    set(repo "${archive}.git")
    file(REMOVE_RECURSE "${repo}")
    message(STATUS "Fetching QDMA source ${QDMA_COMMIT} from ${QDMA_REPOSITORY}")
    execute_process(COMMAND "${QDMA_GIT_EXECUTABLE}" init --quiet --bare "${repo}"
      COMMAND_ERROR_IS_FATAL ANY)
    execute_process(
      COMMAND "${QDMA_GIT_EXECUTABLE}" -C "${repo}" -c transfer.fsckObjects=true fetch
        --quiet --no-tags --depth=1 "${QDMA_REPOSITORY}" "${QDMA_COMMIT}"
      TIMEOUT 180 COMMAND_ERROR_IS_FATAL ANY)
    execute_process(
      COMMAND "${QDMA_GIT_EXECUTABLE}" -C "${repo}" -c tar.umask=0022 archive
        --format=tar "${QDMA_COMMIT}"
      OUTPUT_FILE "${partial}" COMMAND_ERROR_IS_FATAL ANY)
    file(REMOVE_RECURSE "${repo}")
  endif()

  file(SHA256 "${partial}" digest)
  if(NOT digest STREQUAL QDMA_SHA256)
    file(REMOVE "${partial}")
    message(FATAL_ERROR "QDMA source archive SHA-256 mismatch: ${digest} (expected ${QDMA_SHA256})")
  endif()
  file(RENAME "${partial}" "${archive}")
  message(STATUS "Verified QDMA source archive SHA-256: ${digest}")
endfunction()

function(ibmw_prepare_qdma output)
  set(options DRIVER_BUILD)
  cmake_parse_arguments(PARSE_ARGV 1 qdma "${options}" "" "")
  include("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/source.cmake")
  set(work "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/_build")
  file(MAKE_DIRECTORY "${work}/cache")
  file(LOCK "${work}/source.lock" GUARD FUNCTION TIMEOUT 300)

  set(archive "${work}/cache/qdma-hbm-drivers-${QDMA_COMMIT}.tar")
  if(EXISTS "${archive}")
    file(SHA256 "${archive}" digest)
    if(NOT digest STREQUAL QDMA_SHA256)
      message(FATAL_ERROR "QDMA cached archive failed SHA-256 verification; remove ${archive} and rebuild")
    endif()
    message(STATUS "QDMA source cache hit: ${archive}")
  else()
    ibmw_fetch_qdma_archive("${archive}")
  endif()

  # Kernel make writes objects into its source tree; keep those away from the SDK.
  if(qdma_DRIVER_BUILD)
    set(source "${work}/kernel-source")
    file(REMOVE_RECURSE "${source}")
  else()
    set(source "${work}/source/${QDMA_COMMIT}")
  endif()
  if(NOT IS_DIRECTORY "${source}")
    set(extract "${source}.partial")
    file(REMOVE_RECURSE "${extract}")
    file(MAKE_DIRECTORY "${extract}")
    file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${extract}")
    if(NOT EXISTS "${extract}/driver/sdk/qdma_npu.c" OR NOT EXISTS "${extract}/apps/Makefile")
      message(FATAL_ERROR "Incomplete QDMA source archive: ${archive}")
    endif()
    file(RENAME "${extract}" "${source}")
  endif()
  set("${output}" "${source}" PARENT_SCOPE)
endfunction()

if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
  cmake_minimum_required(VERSION 3.20)
  ibmw_prepare_qdma(qdma_source DRIVER_BUILD)
endif()
