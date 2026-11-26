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

function(ibmw_resolve_iceoryx_roudi_target output_variable)
  if(TARGET iox-roudi)
    set(${output_variable} iox-roudi PARENT_SCOPE)
  elseif(TARGET iceoryx_posh::iox-roudi)
    set(${output_variable} iceoryx_posh::iox-roudi PARENT_SCOPE)
  else()
    set(${output_variable} "" PARENT_SCOPE)
  endif()
endfunction()

function(ibmw_add_iceoryx_roudi_dependency consumer)
  ibmw_resolve_iceoryx_roudi_target(_ibmw_roudi_target)
  if(NOT _ibmw_roudi_target)
    message(FATAL_ERROR "No iceoryx RouDi executable target is available")
  endif()
  get_target_property(_ibmw_roudi_imported ${_ibmw_roudi_target} IMPORTED)
  if(NOT _ibmw_roudi_imported)
    add_dependencies(${consumer} ${_ibmw_roudi_target})
  endif()
endfunction()

function(ibmw_generate_iceoryx_roudi_path output_file)
  ibmw_resolve_iceoryx_roudi_target(_ibmw_roudi_target)
  if(NOT _ibmw_roudi_target)
    message(FATAL_ERROR "No iceoryx RouDi executable target is available")
  endif()
  file(GENERATE OUTPUT "${output_file}"
    CONTENT "$<TARGET_FILE:${_ibmw_roudi_target}>\n")
endfunction()
