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

# Sets result_var to ON if Python3_EXECUTABLE can import module_name. Checks the
# import name, so it works without pip and for distribution packages whose
# package name differs (python3-yaml provides "yaml") (TOOL-047).
function(check_python_package module_name result_var)
  execute_process(
    COMMAND ${Python3_EXECUTABLE} -c "import importlib.util, sys; sys.exit(importlib.util.find_spec(sys.argv[1]) is None)" ${module_name}
    RESULT_VARIABLE result
    OUTPUT_QUIET ERROR_QUIET)
  if(NOT ${result} EQUAL 0)
    set(${result_var}
        OFF
        PARENT_SCOPE)
    message(WARNING "Cannot import ${module_name} in your Python environment!")
  else()
    set(${result_var}
        ON
        PARENT_SCOPE)
  endif()
endfunction()
