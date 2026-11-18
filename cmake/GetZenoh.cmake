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

message(STATUS "Getting zenohc...")

if(TARGET zenohc::lib)
  message(STATUS "Using pre-defined zenohc::lib target")
  return()
endif()

if(IBMW_ZENOH_USE_PACKAGE)
  find_package(zenohc CONFIG REQUIRED)
  if(NOT TARGET zenohc::lib)
    message(FATAL_ERROR "zenohc package was found, but it did not define zenohc::lib")
  endif()
  message(STATUS "Using zenohc package target zenohc::lib")
  return()
endif()

set(zenohc_DOWNLOAD_URL
    "https://github.com/eclipse-zenoh/zenoh-c/archive/refs/tags/1.0.0.tar.gz"
    CACHE STRING "")

if(zenohc_LOCAL_SOURCE)
  FetchContent_Declare(
    zenohc
    SOURCE_DIR ${zenohc_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  FetchContent_Declare(
    zenohc
    URL ${zenohc_DOWNLOAD_URL}
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    OVERRIDE_FIND_PACKAGE)
endif()

# Wrap it in a function to restrict the scope of the variables
function(get_zenohc)
  FetchContent_GetProperties(zenohc)
  if(NOT zenohc_POPULATED)
    set(ZENOHC_BUILD_WITH_UNSTABLE_API
        TRUE
        CACHE BOOL "Enable unstable API")
    set(ZENOHC_BUILD_WITH_SHARED_MEMORY
        TRUE
        CACHE BOOL "Enable shared memory")
    FetchContent_MakeAvailable(zenohc)
  endif()
endfunction()

get_zenohc()
