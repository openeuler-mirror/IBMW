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

macro(add_werror target)
  if(IBMW_BUILD_WITH_WERROR)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU")
      target_compile_options(
        ${target}
        PRIVATE -Wall
                -Wextra
                -Wno-unused-parameter
                -Wno-missing-field-initializers
                -Wno-implicit-fallthrough
                -Werror)
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      if(CMAKE_CROSSCOMPILING AND DEFINED OHOS_PLATFORM AND NOT "${OHOS_PLATFORM}" STREQUAL "")
        target_compile_options(
          ${target}
          PRIVATE -Wall
                  -Wextra
                  -Wno-unused-parameter
                  -Wno-missing-field-initializers
                  -Wno-implicit-fallthrough
                  -Wno-unused-command-line-argument
                  -Werror)
      else()
        target_compile_options(
          ${target}
          PRIVATE -Wall
                  -Wextra
                  -Wno-unused-parameter
                  -Wno-missing-field-initializers
                  -Wno-implicit-fallthrough
                  -Werror)
      endif()
    endif()
  endif()
endmacro()
