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

message(STATUS "get nghttp2 ...")

set(nghttp2_DOWNLOAD_URL
    "https://github.com/nghttp2/nghttp2/archive/refs/tags/v1.62.1.zip"
    CACHE STRING "")
set(nghttp2_DOWNLOAD_SHA256
    "2ac4835503199ad75e7a6cf72290d31464663f7d99c3b85386d72b2c97544671"
    CACHE STRING "SHA256 of nghttp2_DOWNLOAD_URL (update both together)")

if(nghttp2_LOCAL_SOURCE)
  FetchContent_Declare(
    nghttp2
    SOURCE_DIR ${nghttp2_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  FetchContent_Declare(
    nghttp2
    URL ${nghttp2_DOWNLOAD_URL}
    URL_HASH SHA256=${nghttp2_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    OVERRIDE_FIND_PACKAGE)
endif()

# Wrap it in a function to restrict the scope of the variables
function(get_nghttp2)
  FetchContent_GetProperties(nghttp2)
  if(NOT nghttp2_POPULATED)
    FetchContent_Populate(nghttp2)

    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    set(ENABLE_LIB_ONLY ON)

    # Avoid name conflict
    set(nghttp2_CMAKE_FILE "${nghttp2_SOURCE_DIR}/CMakeLists.txt")
    file(READ ${nghttp2_CMAKE_FILE} CONTENTS)
    string(REPLACE "add_custom_target(check COMMAND \${CMAKE_CTEST_COMMAND})" "" NEW_CONTENTS "${CONTENTS}")
    file(WRITE ${nghttp2_CMAKE_FILE} "${NEW_CONTENTS}")

    add_subdirectory(${nghttp2_SOURCE_DIR} ${nghttp2_BINARY_DIR} EXCLUDE_FROM_ALL)
  endif()
endfunction()

get_nghttp2()

# import targets:
# nghttp2::nghttp2
