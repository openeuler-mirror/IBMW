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

include(GetTomlPlusPlus)

include("${CMAKE_CURRENT_LIST_DIR}/../drivers/qdma/PrepareQdma.cmake")
ibmw_prepare_qdma(qdma_source)
set(qdma_driver "${qdma_source}/driver")
add_library(dma_broker_stream_config STATIC source/config/stream_config.cpp)
target_include_directories(dma_broker_stream_config PUBLIC include)
target_compile_features(dma_broker_stream_config PUBLIC cxx_std_17)
target_link_libraries(dma_broker_stream_config PRIVATE tomlplusplus::tomlplusplus)
add_executable(dma-data-manager source/app/main.cpp source/device/qdma_streams.cpp
  "${qdma_driver}/sdk/qdma_npu.c")
target_include_directories(dma-data-manager PRIVATE "${qdma_driver}/include" "${qdma_driver}/sdk")
target_include_directories(dma-data-manager SYSTEM PRIVATE ${DMA_BROKER_ASCENDCL_INCLUDE_DIR})
target_link_libraries(dma-data-manager PRIVATE dma_broker_stream_config dma_broker::core ${DMA_BROKER_ASCENDCL_LIBRARY})
target_compile_options(dma-data-manager PRIVATE -Wall -Wextra -Wpedantic)
if(IBMW_INSTALL OR NOT DEFINED IBMW_INSTALL)
  install(TARGETS dma-data-manager RUNTIME DESTINATION bin)
  install(DIRECTORY config/ DESTINATION share/dma_broker/fpga_publisher_manager)
  install(FILES "${tomlplusplus_SOURCE_DIR}/LICENSE" DESTINATION share/dma_broker/licenses/tomlplusplus)
  install(FILES "${qdma_driver}/LICENSE-MIT" "${qdma_driver}/Linux-syscall-note" "${qdma_source}/COPYING"
    DESTINATION share/dma_broker/licenses/qdma)
endif()
