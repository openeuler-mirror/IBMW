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

# Get the current folder name
string(REGEX REPLACE ".*/\(.*\)" "\\1" CUR_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# Set namespace
set_namespace()

# module
add_subdirectory(managed/normal_rpc_co_client_module)
add_subdirectory(managed/normal_rpc_sync_client_module)
add_subdirectory(managed/normal_rpc_async_client_module)
add_subdirectory(managed/normal_rpc_future_client_module)
add_subdirectory(managed/normal_rpc_co_server_module)
add_subdirectory(managed/normal_rpc_sync_server_module)
add_subdirectory(managed/normal_rpc_async_server_module)
add_subdirectory(managed/benchmark_rpc_client_module)

# pkg
add_subdirectory(package/ros2_rpc_pkg)
add_subdirectory(package/ros2_rpc_client_pkg)
add_subdirectory(package/ros2_rpc_server_pkg)

# app
add_subdirectory(standalone/normal_ros2_rpc_client_app)
add_subdirectory(standalone/normal_ros2_rpc_server_app)

# install
if(CMAKE_SYSTEM_NAME MATCHES "Linux")
  set(CUR_INSTALL_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/config/linux)
else()
  message(FATAL_ERROR "Unsupport os")
endif()

# build all
get_namespace(CUR_SUPERIOR_NAMESPACE)
string(REPLACE "::" "_" CUR_SUPERIOR_NAMESPACE_UNDERLINE ${CUR_SUPERIOR_NAMESPACE})
add_custom_target(
  ${CUR_SUPERIOR_NAMESPACE_UNDERLINE}_${CUR_DIR}_build_all ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory ${CUR_INSTALL_SOURCE_DIR}/bin ${CMAKE_BINARY_DIR}
  DEPENDS ibmw::core::main
          ${CUR_SUPERIOR_NAMESPACE}::${CUR_DIR}::ros2_rpc_pkg
          ${CUR_SUPERIOR_NAMESPACE}::${CUR_DIR}::ros2_rpc_client_pkg
          ${CUR_SUPERIOR_NAMESPACE}::${CUR_DIR}::ros2_rpc_server_pkg)
