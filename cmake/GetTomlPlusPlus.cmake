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

set(tomlplusplus_DOWNLOAD_URL
    "https://codeload.github.com/marzer/tomlplusplus/tar.gz/refs/tags/v3.4.0"
    CACHE STRING "Archive URL for the pinned toml++ release")
set(tomlplusplus_LOCAL_SOURCE "" CACHE PATH "Path to an unpacked toml++ v3.4.0 source tree")

if(tomlplusplus_LOCAL_SOURCE)
  FetchContent_Declare(tomlplusplus SOURCE_DIR "${tomlplusplus_LOCAL_SOURCE}")
else()
  FetchContent_Declare(
    tomlplusplus
    URL "${tomlplusplus_DOWNLOAD_URL}"
    URL_HASH SHA256=8517f65938a4faae9ccf8ebb36631a38c1cadfb5efa85d9a72e15b9e97d25155
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
endif()

FetchContent_MakeAvailable(tomlplusplus)
