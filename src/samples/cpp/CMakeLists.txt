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

if(IBMW_BUILD_DDS_XML_VALIDATION)
  add_subdirectory(dds_xml_validation)
endif()

if(IBMW_BUILD_EXAMPLES)
  if(CMAKE_SYSTEM_NAME STREQUAL "OHOS" AND
     (IBMW_BUILD_BENCHMARKS OR
      (IBMW_BUILD_ROS2_TYPES AND IBMW_BUILD_DDS_EXTENSION)))
    add_subdirectory(transport_benchmark)
    return()
  endif()

  add_subdirectory(quickstart)
  add_subdirectory(executor_demo)
  add_subdirectory(logging_demo)
  add_subdirectory(config_param_demo)
  add_subdirectory(engine_smoke_test)
  add_subdirectory(executor_conformance_test)

  # DDS examples (requires DDS extension)
  if(IBMW_BUILD_DDS_EXTENSION)
    add_subdirectory(dds_native_demo)
    add_subdirectory(dds_image_demo)
    add_subdirectory(context_demo)
    add_subdirectory(transport_demo)
  endif()

  # Iceoryx examples (requires Iceoryx extension; reuses dds_types for IDL
  # type registration, hence DDS extension OR Iceoryx alone is sufficient as
  # long as dds_types interface library is present).
  if(IBMW_BUILD_ICEORYX_EXTENSION)
    add_subdirectory(iceoryx_inproc_demo)
    add_subdirectory(iceoryx_interproc_demo)
  endif()

  if(IBMW_BUILD_DMA_BROKER_EXTENSION)
    add_subdirectory(dma_broker_npu_passthrough_demo)
  endif()

  # The same two demos on the self-developed shm transport (shm_ext, no
  # RouDi). They build the iceoryx demo sources and do not link iceoryx, but
  # register IDL types, so they need dds_types.
  if(IBMW_BUILD_SHM_EXTENSION AND TARGET ibmw::extensions::dds_types)
    add_subdirectory(shm_inproc_demo)
    add_subdirectory(shm_interproc_demo)
  endif()

  # Multi-transport end-to-end benchmark suite (pub/sub sample pairs comparing
  # iceoryx / self-developed shm / DDS / net_extension paths, feeding
  # docs/transport-benchmark.{md,zh.md}). Gated by IBMW_BUILD_BENCHMARKS; each
  # sample skips itself when its transport is off.
  if(IBMW_BUILD_BENCHMARKS)
    add_subdirectory(transport_benchmark)
    # r8_validation links the benchmark's bench_payload target, so load it
    # only after transport_benchmark has created that dependency.
    add_subdirectory(r8_validation)
  endif()

  # ROS2 type-only examples (rosidl build-time, no rcl runtime)
  if(IBMW_BUILD_ROS2_INTEROP_DEMO)
    add_subdirectory(ros2_interop_demo)
  endif()

  if(IBMW_BUILD_ROS2_POINT_DEMO)
    add_subdirectory(ros2_point_demo)
  endif()

  if(IBMW_BUILD_LOANED_MESSAGE_DEMO)
    add_subdirectory(loaned_message_demo)
  endif()

  # ROS2 rcl-dependent examples (need rclcpp runtime)
  if(IBMW_BUILD_WITH_ROS2)
    add_subdirectory(ros2_chn)
    add_subdirectory(ros2_rpc)
  endif()

  # Mixed-transport record/info demonstration. This sample requires the
  # complete DDS, MQTT and ROS2 recording matrix plus at least one shared-memory
  # transport (Iceoryx and/or the self-developed shm transport).
  if(IBMW_BUILD_DDS_EXTENSION AND
     IBMW_BUILD_PROTOCOLS AND
     (IBMW_BUILD_ICEORYX_EXTENSION OR IBMW_BUILD_SHM_EXTENSION) AND
     IBMW_BUILD_MQTT_EXTENSION AND
     IBMW_BUILD_RECORD_PLAYBACK_EXTENSION AND
     IBMW_BUILD_WITH_ROS2 AND
     IBMW_BUILD_ROS2_EXTENSION AND
     IBMW_BUILD_ROS2_TYPES)
    add_subdirectory(record_demo)
  endif()

  # Strict bag-record smoke coverage for every recordable transport and the
  # record CLI feature surface. The sample owns its configs and test runner.
  # Either shared-memory transport (iceoryx or the self-developed shm) is
  # enough; the suite runs the case of every one that is built.
  if(IBMW_BUILD_DDS_EXTENSION AND
     IBMW_BUILD_PROTOCOLS AND
     (IBMW_BUILD_ICEORYX_EXTENSION OR IBMW_BUILD_SHM_EXTENSION) AND
     IBMW_BUILD_MQTT_EXTENSION AND
     IBMW_BUILD_ZENOH_EXTENSION AND
     IBMW_BUILD_NET_EXTENSION AND
     IBMW_BUILD_RECORD_PLAYBACK_EXTENSION AND
     IBMW_BUILD_WITH_ROS2 AND
     IBMW_BUILD_ROS2_EXTENSION AND
     IBMW_BUILD_ROS2_TYPES)
    add_subdirectory(record_smoke_test)
  endif()

  # Pre-recorded MCAP/SQLite3 playback demonstration. It only needs DDS for
  # the external playback route and the record/playback extension for bag CLI.
  if(IBMW_BUILD_DDS_EXTENSION AND
     IBMW_BUILD_PROTOCOLS AND
     IBMW_BUILD_RECORD_PLAYBACK_EXTENSION)
    add_subdirectory(playback_demo)
  endif()

  # Strict smoke coverage for the bag info CLI. The suite owns static MCAP and
  # SQLite3 fixtures and does not depend on record_smoke_test.
  if(IBMW_BUILD_RECORD_PLAYBACK_EXTENSION)
    add_subdirectory(info_smoke_test)
  endif()

  # IBMW MCAP/SQLite3 and IBMW/rosbag2 conversion demonstration.
  if(IBMW_BUILD_RECORD_PLAYBACK_EXTENSION AND IBMW_BUILD_WITH_ROS2)
    add_subdirectory(bag_convert_demo)
  endif()

  # Strict smoke coverage for the IBMW bag convert CLI.  This is independent
  # from bag_convert_demo and owns its own fixture and storage configurations.
  if(IBMW_BUILD_RECORD_PLAYBACK_EXTENSION AND IBMW_BUILD_WITH_ROS2)
    add_subdirectory(convert_smoke_test)
  endif()

  # Strict end-to-end coverage for every bag play transport route and normal
  # CLI option.  The suite owns its fixtures, configs, subscriber and runner.
  # Either shared-memory transport (iceoryx or the self-developed shm) is
  # enough; the suite runs the case of every one that is built.
  if(IBMW_BUILD_DDS_EXTENSION AND
     IBMW_BUILD_PROTOCOLS AND
     (IBMW_BUILD_ICEORYX_EXTENSION OR IBMW_BUILD_SHM_EXTENSION) AND
     IBMW_BUILD_MQTT_EXTENSION AND
     IBMW_BUILD_ZENOH_EXTENSION AND
     IBMW_BUILD_NET_EXTENSION AND
     IBMW_BUILD_RECORD_PLAYBACK_EXTENSION AND
     IBMW_BUILD_WITH_ROS2 AND
     IBMW_BUILD_ROS2_EXTENSION AND
     IBMW_BUILD_ROS2_TYPES)
    add_subdirectory(play_smoke_test)
  endif()
endif()

# Private ROS2 Action Fibonacci proof samples. The forward DDS-only server path
# needs DDS transport plus ROS2 build-time action type availability, but its
# native ROS2 client validation peer is sample-local gated by IBMW_BUILD_WITH_ROS2.
if(IBMW_BUILD_DDS_EXTENSION AND IBMW_BUILD_ROS2_ACTION_FIBONACCI_SAMPLES)
  add_subdirectory(ros2_action_fibonacci_common)
  add_subdirectory(ros2_action_fibonacci_dds_server)
endif()

# The reverse DDS-only client path needs DDS transport plus ROS2 build-time
# action type availability; its native ROS2 server validation peer is
# sample-local gated by IBMW_BUILD_WITH_ROS2.
if(IBMW_BUILD_DDS_EXTENSION AND IBMW_BUILD_ROS2_ACTION_FIBONACCI_SAMPLES)
  add_subdirectory(ros2_action_fibonacci_dds_client)
endif()

# DDS + Iceoryx and/or DDS + self-developed shm variants (one per enabled
# second driver, see multi_driver_demo/CMakeLists.txt).
if(IBMW_BUILD_EXAMPLES AND IBMW_BUILD_DDS_EXTENSION AND
   (IBMW_BUILD_ICEORYX_EXTENSION OR IBMW_BUILD_SHM_EXTENSION))
  add_subdirectory(multi_driver_demo)
endif()

if(IBMW_BUILD_RETAINED_LOAN_E2E OR IBMW_BUILD_SHM_RETAINED_LOAN_E2E)
  add_subdirectory(retained_loan_e2e)
endif()
