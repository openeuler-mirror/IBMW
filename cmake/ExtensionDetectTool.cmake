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

# Get the names of all subdirectories in a directory
function(get_subdirectories DIR OUT_VAR)
  file(GLOB ALL_FILES_AND_DIRS "${DIR}/*")

  set(SUBDIRS "")

  foreach(FILE_OR_DIR ${ALL_FILES_AND_DIRS})
    if(IS_DIRECTORY ${FILE_OR_DIR})
      get_filename_component(DIR_NAME ${FILE_OR_DIR} NAME)
      list(APPEND SUBDIRS ${DIR_NAME})
    endif()
  endforeach()

  set(${OUT_VAR}
      ${SUBDIRS}
      PARENT_SCOPE)
endfunction()
