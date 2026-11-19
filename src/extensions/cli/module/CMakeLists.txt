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

add_library(ibmw_module_cli_provider SHARED
            module_command.cpp module_cli_provider.cpp list_command.cpp info_command.cpp)
# Registry queries use the existing shared runtime support, without an Engine.
target_link_libraries(ibmw_module_cli_provider
  PRIVATE ibmw::cli::command ibmw::core::extension_support)
set_target_properties(ibmw_module_cli_provider PROPERTIES OUTPUT_NAME "ibmw_module_cli")
add_werror(ibmw_module_cli_provider)

set_property(GLOBAL APPEND PROPERTY IBMW_CLI_PROVIDER_TARGETS ibmw_module_cli_provider)
if(IBMW_INSTALL)
  install(TARGETS ibmw_module_cli_provider LIBRARY DESTINATION bin)
endif()
