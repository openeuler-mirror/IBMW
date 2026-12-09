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

if(NOT IBMW_BUILD_DMA_BROKER_EXTENSION)
  return()
endif()

set_namespace()

if(NOT TARGET dma_broker::core OR NOT DMA_BROKER_ASCENDCL_INCLUDE_DIR OR NOT DMA_BROKER_ASCENDCL_LIBRARY)
  message(FATAL_ERROR "dma_broker_npu_passthrough_demo requires the complete in-tree FPGA/CANN backend.")
endif()
set(DMA_BROKER_DEMO_ACL_INCLUDE ${DMA_BROKER_ASCENDCL_INCLUDE_DIR})
set(DMA_BROKER_DEMO_ACL_LIBRARY ${DMA_BROKER_ASCENDCL_LIBRARY})

add_library(dma_broker_npu_passthrough_subscriber_module STATIC
  managed/subscriber_module/subscriber_module.cpp)
target_compile_features(dma_broker_npu_passthrough_subscriber_module PUBLIC cxx_std_20)
target_include_directories(dma_broker_npu_passthrough_subscriber_module
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/managed
  PRIVATE ${DMA_BROKER_DEMO_ACL_INCLUDE})
target_link_libraries(dma_broker_npu_passthrough_subscriber_module
  PUBLIC ibmw::api::cpp ibmw::extensions::dma_broker_ext
  PRIVATE ${DMA_BROKER_DEMO_ACL_LIBRARY} nlohmann_json::nlohmann_json)

add_executable(dma_broker_npu_passthrough_app standalone/subscriber_app/main.cpp)
target_link_libraries(dma_broker_npu_passthrough_app
  PRIVATE ibmw::core::engine dma_broker_npu_passthrough_subscriber_module)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/cfg)
foreach(config broker.toml fpga_publisher_manager.toml dma_broker_npu_passthrough_cfg.yaml)
  configure_file(config/linux/bin/cfg/${config} ${CMAKE_BINARY_DIR}/cfg/${config} COPYONLY)
endforeach()
