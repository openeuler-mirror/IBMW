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

# Reuse topic discovery argument semantics without linking another CLI provider.
set(doctor_cli_sources doctor_command.cc doctor_cli_provider.cc topic_check.cc qos_check.cc log_check.cc log_doctor.cc
    module_check.cc module_doctor.cc
    ../topic/discovery_options.cc)
add_library(ibmw_doctor_cli_provider SHARED ${doctor_cli_sources})
target_include_directories(ibmw_doctor_cli_provider PRIVATE ../topic)
target_link_libraries(ibmw_doctor_cli_provider
  PRIVATE ibmw::cli::command ibmw::core::extension_support ibmw_cli_log_client)
set_target_properties(ibmw_doctor_cli_provider PROPERTIES OUTPUT_NAME "ibmw_doctor_cli"
  INSTALL_RPATH "$ORIGIN;$ORIGIN/../lib")
add_werror(ibmw_doctor_cli_provider)
set_property(GLOBAL APPEND PROPERTY IBMW_CLI_PROVIDER_TARGETS ibmw_doctor_cli_provider)
if(IBMW_INSTALL)
  install(TARGETS ibmw_doctor_cli_provider LIBRARY DESTINATION bin)
endif()
