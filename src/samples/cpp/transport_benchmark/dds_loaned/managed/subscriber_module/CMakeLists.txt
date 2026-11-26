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

string(REGEX REPLACE ".*/\(.*\)" "\\1" CUR_DIR ${CMAKE_CURRENT_SOURCE_DIR})
get_namespace(CUR_SUPERIOR_NAMESPACE)
string(REPLACE "::" "_" CUR_SUPERIOR_NAMESPACE_UNDERLINE ${CUR_SUPERIOR_NAMESPACE})
set(CUR_TARGET_NAME ${CUR_SUPERIOR_NAMESPACE_UNDERLINE}_${CUR_DIR})

add_library(${CUR_TARGET_NAME} STATIC subscriber_module.cpp)

target_include_directories(${CUR_TARGET_NAME}
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..
         ${CMAKE_SOURCE_DIR}/src/extensions/transport)

# Subscriber uses the standard receive-side stack (OnMessage<PlainT>);
# no extension-specific API. We still need ibmw_dds_extension at link
# time because the static-init blob inside dds_types/bench_payload
# registers each Plain type's CDR support against the FastDDS
# Participant the dds driver builds at engine init.
target_link_libraries(${CUR_TARGET_NAME}
  PUBLIC ibmw::api::cpp
         ibmw::core::engine
         ibmw::samples::cpp::transport_benchmark::bench_payload
         ibmw::samples::cpp::transport_benchmark::bench_common
         ibmw::extensions::dds_types
         ibmw_dds_extension)
