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

message(STATUS "get jsoncpp ...")

set(jsoncpp_DOWNLOAD_URL
    "https://github.com/open-source-parsers/jsoncpp/archive/1.9.6.tar.gz"
    CACHE STRING "")
set(jsoncpp_DOWNLOAD_SHA256
    "f93b6dd7ce796b13d02c108bc9f79812245a82e577581c4c9aabe57075c90ea2"
    CACHE STRING "SHA256 of jsoncpp_DOWNLOAD_URL (update both together)")

if(jsoncpp_LOCAL_SOURCE)
  FetchContent_Declare(
    jsoncpp
    SOURCE_DIR ${jsoncpp_LOCAL_SOURCE}
    OVERRIDE_FIND_PACKAGE)
else()
  FetchContent_Declare(
    jsoncpp
    URL ${jsoncpp_DOWNLOAD_URL}
    URL_HASH SHA256=${jsoncpp_DOWNLOAD_SHA256}
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    OVERRIDE_FIND_PACKAGE)
endif()

# Wrap it in a function to restrict the scope of the variables
function(get_jsoncpp)
  FetchContent_GetProperties(jsoncpp)
  if(NOT jsoncpp_POPULATED)
    set(JSONCPP_WITH_TESTS OFF)

    set(JSONCPP_WITH_POST_BUILD_UNITTEST OFF)

    set(BUILD_OBJECT_LIBS OFF)

    if(BUILD_SHARED_LIBS)
      set(BUILD_SHARED_LIBS ON)
      set(BUILD_STATIC_LIBS OFF)
    else()
      set(BUILD_SHARED_LIBS OFF)
      set(BUILD_STATIC_LIBS ON)
    endif()

    FetchContent_MakeAvailable(jsoncpp)

    if(TARGET jsoncpp_static)
      add_library(jsoncpp::jsoncpp ALIAS jsoncpp_static)
    elseif(TARGET jsoncpp_lib)
      add_library(jsoncpp::jsoncpp ALIAS jsoncpp_lib)
    endif()
  endif()
endfunction()

get_jsoncpp()

# import targets:
# jsoncpp::jsoncpp
