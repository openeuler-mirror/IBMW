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

# DDS Extension Protocol - GenericMsg IDL for DDS extension generic message transport

if(NOT IBMW_BUILD_DDS_EXTENSION)
  return()
endif()

# Generate C++ code from DDS GenericMsg IDL
add_dds_idl_gencode_target(
  TARGET_NAME dds_ext_proto
  IDL_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/DdsGenericMsg.idl
  GENCODE_PATH ${CMAKE_CURRENT_BINARY_DIR}/gencode
)

# Install
if(IBMW_INSTALL)
  install(
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    DESTINATION "share"
    FILES_MATCHING
    PATTERN "*.idl")

  install(
    TARGETS dds_ext_proto
    EXPORT ${INSTALL_CONFIG_NAME}
    ARCHIVE DESTINATION lib
            FILE_SET HEADERS
            DESTINATION include/dds_ext_proto)
endif()
