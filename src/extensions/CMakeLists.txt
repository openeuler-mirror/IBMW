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

# ── Transport extensions ─────────────────────────────────────────────

if(IBMW_BUILD_ROS2_TYPES)
  add_subdirectory(transport/ros2_types)
endif()

if(IBMW_BUILD_NET_EXTENSION OR IBMW_BUILD_GRPC_EXTENSION)
  add_subdirectory(transport/net_base)
endif()

if(IBMW_BUILD_NET_EXTENSION)
  add_subdirectory(transport/net_ext)
endif()

if(IBMW_BUILD_ROS2_EXTENSION)
  add_subdirectory(transport/ros2_ext)
endif()

if(IBMW_BUILD_MQTT_EXTENSION)
  add_subdirectory(transport/mqtt_ext)
endif()

if(IBMW_BUILD_ZENOH_EXTENSION)
  add_subdirectory(transport/zenoh_ext)
endif()

if(IBMW_BUILD_ICEORYX_EXTENSION)
  add_subdirectory(transport/iceoryx_ext)
endif()

if(IBMW_BUILD_SHM_EXTENSION)
  add_subdirectory(transport/shm_ext)
endif()

if(IBMW_BUILD_DMA_BROKER_EXTENSION)
  add_subdirectory(transport/dma_broker_ext)
endif()

# dds_types provides IDL-based type registration (IBMW_DDS_TYPE_NAME) and
# FastCDR serialization helpers used by both the DDS extension and the
# Iceoryx extension (Iceoryx pubsub demos register IDL-generated types
# through this header-only interface library). The benchmark payloads use it
# too. The shm extension itself does not: its IDL demos get dds_types when
# Fast DDS is there anyway (protocols), and are skipped in a core build
# without it (src/samples/cpp/CMakeLists.txt).
if(IBMW_BUILD_DDS_EXTENSION OR IBMW_BUILD_ICEORYX_EXTENSION OR
   IBMW_BUILD_BENCHMARKS OR
   (IBMW_BUILD_SHM_EXTENSION AND IBMW_BUILD_PROTOCOLS))
  add_subdirectory(transport/dds_types)
endif()

if(IBMW_BUILD_DDS_EXTENSION)
  add_subdirectory(transport/dds_ext)
endif()

# ── RPC extensions ───────────────────────────────────────────────────

if(IBMW_BUILD_GRPC_EXTENSION)
  add_subdirectory(rpc/grpc_ext)
endif()

# ── Observability extensions ─────────────────────────────────────────

# Log protocol types are also needed by the CLI when the server is disabled.
add_subdirectory(observability/log_control_ext)

if(IBMW_BUILD_TOPIC_LOGGER_EXTENSION)
  add_subdirectory(observability/topic_logger_ext)
endif()

if(IBMW_BUILD_OPENTELEMETRY_EXTENSION)
  add_subdirectory(observability/opentelemetry_ext)
endif()

# ── Management extensions ────────────────────────────────────────────

if(IBMW_BUILD_RECORD_PLAYBACK_EXTENSION)
  add_subdirectory(management/record_playback_ext)
endif()

if(IBMW_BUILD_TIME_MANIPULATOR_EXTENSION)
  add_subdirectory(management/time_manipulator_ext)
endif()

# Parameter protocol types are also needed by the CLI when the server is disabled.
add_subdirectory(management/parameter_ext)

if(IBMW_BUILD_SERVICE_INTROSPECTION_EXTENSION)
  add_subdirectory(management/service_introspection_ext)
endif()

# ── Utility extensions ───────────────────────────────────────────────

if(IBMW_BUILD_ECHO_EXTENSION)
  add_subdirectory(utility/echo_ext)
endif()

if(IBMW_BUILD_PROXY_EXTENSION)
  add_subdirectory(utility/proxy_ext)
endif()

# CLI providers are built after their runtime dependencies.
add_subdirectory(cli/topic)
add_subdirectory(cli/module)
add_subdirectory(cli/service)
add_subdirectory(cli/param)
add_subdirectory(cli/log)
add_subdirectory(cli/doctor)
if(IBMW_BUILD_RECORD_PLAYBACK_EXTENSION)
  add_subdirectory(cli/bag)
endif()
