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

set_property(GLOBAL PROPERTY ROS2_IBMW_RPC_GEN_CODE_TOOL_PATH_PROPERTY "${CMAKE_CURRENT_SOURCE_DIR}")
include(${CMAKE_CURRENT_SOURCE_DIR}/Ros2IbmwRpcGenCode.cmake)
if(IBMW_INSTALL)
  install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/Ros2IbmwRpcGenCode.cmake DESTINATION cmake)
  install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/ros2_gen_ibmw_cpp_rpc.py DESTINATION bin)
endif()
