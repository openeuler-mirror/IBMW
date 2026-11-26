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

if(NOT DEFINED IBMW_NM OR NOT DEFINED IBMW_EXECUTABLE)
  message(FATAL_ERROR "IBMW_NM and IBMW_EXECUTABLE are required")
endif()

execute_process(
  COMMAND "${IBMW_NM}" -D --defined-only "${IBMW_EXECUTABLE}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE symbols
  ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "Unable to inspect Reporter host exports: ${error}")
endif()
if(NOT symbols MATCHES "ibmw_reporter_query_v1")
  message(FATAL_ERROR "${IBMW_EXECUTABLE} does not export ibmw_reporter_query_v1")
endif()
