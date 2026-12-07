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

cmake_minimum_required(VERSION 3.20)
include("${CMAKE_CURRENT_LIST_DIR}/source.cmake")
find_program(GIT_EXECUTABLE git REQUIRED)

set(work "${CMAKE_CURRENT_LIST_DIR}/_build")
set(archive "${work}/cache/dma_ip_drivers-${QDMA_COMMIT}.zip")
if(EXISTS "${archive}")
  file(SHA256 "${archive}" digest)
  if(NOT digest STREQUAL QDMA_SHA256)
    message(FATAL_ERROR "QDMA cached archive failed SHA-256 verification; remove ${archive} and rebuild")
  endif()
  message(STATUS "QDMA source cache hit: ${archive}")
else()
  set(url "${QDMA_URL}")
  if(DEFINED ENV{IBMW_QDMA_ARCHIVE_URL} AND NOT "$ENV{IBMW_QDMA_ARCHIVE_URL}" STREQUAL "")
    set(url "$ENV{IBMW_QDMA_ARCHIVE_URL}")
  endif()
  file(MAKE_DIRECTORY "${work}/cache")
  message(STATUS "Downloading QDMA source ${QDMA_COMMIT} from ${url}")
  file(DOWNLOAD "${url}" "${archive}.partial" TLS_VERIFY ON
    TIMEOUT 180 INACTIVITY_TIMEOUT 45 STATUS status)
  list(GET status 0 code)
  if(NOT code EQUAL 0)
    file(REMOVE "${archive}.partial")
    message(FATAL_ERROR "QDMA source download failed: ${status}")
  endif()
  file(SHA256 "${archive}.partial" digest)
  if(NOT digest STREQUAL QDMA_SHA256)
    file(REMOVE "${archive}.partial")
    message(FATAL_ERROR "QDMA source archive SHA-256 mismatch: ${digest}")
  endif()
  file(RENAME "${archive}.partial" "${archive}")
endif()

# Start with clean upstream files even on a cache hit, so no stale patches or objects survive.
set(extract "${work}/extract")
file(REMOVE_RECURSE "${extract}")
file(MAKE_DIRECTORY "${extract}")
file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${extract}")
set(source "${extract}/dma_ip_drivers-${QDMA_COMMIT}/QDMA/linux-kernel")

set(patch_dir "${CMAKE_CURRENT_LIST_DIR}/patches")
file(STRINGS "${patch_dir}/series.txt" patches REGEX "^[0-9].*[.]patch$")
if(NOT patches)
  message(FATAL_ERROR "QDMA patch series is empty")
endif()
foreach(patch IN LISTS patches)
  message(STATUS "Applying QDMA patch: ${patch}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "GIT_CEILING_DIRECTORIES=${extract}"
      "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${patch_dir}/${patch}"
    WORKING_DIRECTORY "${source}"
    COMMAND_ERROR_IS_FATAL ANY)
endforeach()
file(COPY "${CMAKE_CURRENT_LIST_DIR}/local/" DESTINATION "${source}/driver")
file(REMOVE_RECURSE "${work}/source")
file(RENAME "${source}" "${work}/source")
file(REMOVE_RECURSE "${extract}")
message(STATUS "Prepared QDMA source ${QDMA_COMMIT} (verified SHA-256 ${digest})")
