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

function(dma_broker_add_test name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE dma_broker::core GTest::gtest_main)
  target_include_directories(${name} PRIVATE core)
  add_test(NAME ${name} COMMAND ${name})
endfunction()

dma_broker_add_test(dma_broker_mepoo_tests
  core/mepoo_free_list_test.cpp core/mepoo_mem_pool_test.cpp core/mepoo_memory_manager_test.cpp
  core/mepoo_shm_segment_test.cpp core/payload_pool_mapping_test.cpp core/payload_pool_provider_test.cpp
  core/kernel_payload_layout_test.cpp core/roudi_config_test.cpp core/popo_pool_allocation_test.cpp
  core/popo_runtime_reclaim_test.cpp core/popo_subscriber_chunk_queue_test.cpp core/popo_used_chunk_list_test.cpp
  core/popo_waitset_control_test.cpp core/popo_waitset_notifier_test.cpp)
target_compile_definitions(dma_broker_mepoo_tests PRIVATE
  SENSORHUB_BROKER_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/test_broker_kernel_qdma.toml")
dma_broker_add_test(dma_broker_rpc_tests core/popo_rpc_test.cpp)
dma_broker_add_test(dma_broker_registration_tests
  core/registration_types_test.cpp core/registration_serialization_test.cpp core/node_registry_test.cpp
  core/process_introspection_test.cpp core/port_introspection_test.cpp core/introspection_publication_test.cpp)
dma_broker_add_test(dma_broker_registration_ipc_tests core/registration_ipc_test.cpp)
target_compile_definitions(dma_broker_registration_ipc_tests PRIVATE DMA_BROKER_TEST_DAEMON_PATH="$<TARGET_FILE:dma_broker_daemon>")
add_dependencies(dma_broker_registration_ipc_tests dma_broker_daemon)
set_tests_properties(dma_broker_registration_ipc_tests PROPERTIES TIMEOUT 120)
dma_broker_add_test(dma_broker_tensor_spec_tests core/npu_tensor_spec_test.cpp)
target_compile_definitions(dma_broker_tensor_spec_tests PRIVATE
  DMA_BROKER_TENSOR_SPEC_TEST_CONFIG="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/test_npu_topics.toml")

add_executable(dma_broker_stream_config_test fpga_publisher_manager/stream_config_test.cpp)
target_link_libraries(dma_broker_stream_config_test PRIVATE dma_broker_stream_config)
add_test(NAME dma_broker_stream_config_test COMMAND dma_broker_stream_config_test)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME dma_broker_exclusive_control_socket_test COMMAND ${Python3_EXECUTABLE}
  ${CMAKE_CURRENT_SOURCE_DIR}/fpga_publisher_manager/test_control_socket.py $<TARGET_FILE:dma-data-manager>)
set_tests_properties(dma_broker_exclusive_control_socket_test PROPERTIES TIMEOUT 15)
