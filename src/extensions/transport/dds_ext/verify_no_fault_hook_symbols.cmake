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

execute_process(
  COMMAND "${NM}" -D "${LIB}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE symbols
  ERROR_VARIABLE error)
if(NOT result EQUAL 0)
  message(FATAL_ERROR "nm -D failed: ${error}")
endif()
if(symbols MATCHES "Inject(Stage|Exact)DroppedForTest|RuntimeFaultHooksForTest|runtime_fault_hooks_for_test|RUNTIME_FAULT_HOOKS_FOR_TEST")
  message(FATAL_ERROR "production DDS extension exposes a runtime fault hook symbol")
endif()
