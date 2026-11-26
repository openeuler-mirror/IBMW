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

if(NOT NM OR NOT LIB OR NOT EXE)
  message(FATAL_ERROR "NM, LIB, and EXE are required")
endif()

set(forbidden_pattern
  "dds_comm_trace|comm_trace::|ibmw_dds_comm_trace|RuntimeFaultHooksForTest|Inject(Stage|Exact)DroppedForTest|runtime_fault_hooks_for_test|RUNTIME_FAULT_HOOKS_FOR_TEST")

foreach(artifact IN ITEMS "${LIB}" "${EXE}")
  foreach(nm_mode IN ITEMS all dynamic)
    if(nm_mode STREQUAL "all")
      set(nm_args -a -C)
    else()
      set(nm_args -D -C)
    endif()
    execute_process(
      COMMAND "${NM}" ${nm_args} "${artifact}"
      RESULT_VARIABLE nm_result
      OUTPUT_VARIABLE symbols
      ERROR_VARIABLE nm_error)
    if(NOT nm_result EQUAL 0)
      message(FATAL_ERROR "nm ${nm_args} failed for ${artifact}: ${nm_error}")
    endif()
    if(symbols MATCHES "${forbidden_pattern}")
      message(FATAL_ERROR
        "DDS communication trace source/API/hook symbol exists in OFF artifact ${artifact} (${nm_mode} symbols)")
    endif()
  endforeach()
endforeach()
