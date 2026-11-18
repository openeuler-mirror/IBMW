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

set(IBMW_TINYXML2_SOURCE_URL
    "https://github.com/leethomason/tinyxml2/archive/refs/tags/10.0.0.tar.gz"
    CACHE STRING "TinyXML2 source archive URL for IBMW source-prefix builds.")
set(IBMW_TINYXML2_SOURCE_URL_HASH
    "SHA256=3bdf15128ba16686e69bce256cc468e76c7b94ff2c7f391cc5ec09e40bff3839"
    CACHE STRING "TinyXML2 source archive hash for IBMW source-prefix builds.")
set(IBMW_TINYXML2_SOURCE_DIR
    ""
    CACHE PATH "Optional local TinyXML2 source tree for IBMW source-prefix builds.")

ibmw_add_source_prefix_external_project(ibmw_source_tinyxml2
  URL "${IBMW_TINYXML2_SOURCE_URL}"
  URL_HASH "${IBMW_TINYXML2_SOURCE_URL_HASH}"
  SOURCE_DIR "${IBMW_TINYXML2_SOURCE_DIR}"
  CMAKE_ARGS
    -Dtinyxml2_BUILD_TESTING=OFF)
