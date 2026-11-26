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

message(STATUS "get iceoryx...")

if(IBMW_ICEORYX_USE_PACKAGE)
  find_package(iceoryx_posh CONFIG REQUIRED)
  return()
endif()

set(iceoryx_DOWNLOAD_URL
    "https://github.com/eclipse-iceoryx/iceoryx/archive/refs/tags/v2.95.4.tar.gz"
    CACHE STRING "")
set(iceoryx_DOWNLOAD_SHA256
    "82c4fe7507d1609e1275a04a3fe8278ae20620aa30e1eede63f96a9c23308ab6"
    CACHE STRING "SHA256 of iceoryx_DOWNLOAD_URL (update both together)")

set(DOWNLOAD_TOML_LIB OFF)

if(iceoryx_LOCAL_SOURCE)
  FetchContent_Declare(
    iceoryx
    SOURCE_DIR ${iceoryx_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  FetchContent_Declare(
    iceoryx
    URL ${iceoryx_DOWNLOAD_URL}
    URL_HASH SHA256=${iceoryx_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    OVERRIDE_FIND_PACKAGE)
endif()

# Wrap it in a function to restrict the scope of the variables
function(get_iceoryx)
  FetchContent_GetProperties(iceoryx)
  if(NOT iceoryx_POPULATED)

    FetchContent_Populate(iceoryx)

    set(INTROSPECTION ON)

    add_subdirectory(${iceoryx_SOURCE_DIR}/iceoryx_meta ${iceoryx_BINARY_DIR})

  endif()
endfunction()

get_iceoryx()
