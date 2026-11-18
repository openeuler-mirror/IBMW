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

set_namespace()

# DDS IDL RPC code generation tool
add_subdirectory(dds_idl_gen_rpc)

# ROS2 RPC code generation tool
if(IBMW_BUILD_WITH_ROS2)
  add_subdirectory(ros2_gen_rpc)
endif()

# ibmw CLI tool
if(IBMW_BUILD_CLI_TOOLS)
  add_subdirectory(ibmw_cli)
endif()

# Standalone regression suite; independent of the Python CLI packaging option.
if(IBMW_BUILD_TESTS AND IBMW_BUILD_RUNTIME)
  add_subdirectory(ibmw_diag)
endif()
