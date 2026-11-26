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

set(topic_cli_sources
    topic_command.cpp
    topic_cli_provider.cpp
    discovery_options.cpp
    observation_command.cpp
    echo_formatter.cpp
    message_text.cpp
    pub_options.cpp
    discovery_query.cpp
    list_command.cpp
    type_command.cpp
    find_command.cpp
    info_command.cpp
    hz_command.cpp
    bw_command.cpp
    echo_command.cpp
    pub_command.cpp)
# Active topic commands own a temporary Engine; discovery-only commands do not
# initialize it or load any transport plugins.
add_library(ibmw_topic_cli_provider SHARED ${topic_cli_sources})
target_link_libraries(ibmw_topic_cli_provider
  PRIVATE ibmw::cli::command ibmw::core::engine)
set_target_properties(ibmw_topic_cli_provider PROPERTIES OUTPUT_NAME "ibmw_topic_cli")
add_werror(ibmw_topic_cli_provider)

set_property(GLOBAL APPEND PROPERTY IBMW_CLI_PROVIDER_TARGETS ibmw_topic_cli_provider)
if(IBMW_INSTALL)
  install(TARGETS ibmw_topic_cli_provider LIBRARY DESTINATION bin)
endif()

if(IBMW_BUILD_TESTS)
  add_library(ibmw_topic_pub_type_support_fixture MODULE test/pub_type_support_fixture.cpp)
  target_link_libraries(ibmw_topic_pub_type_support_fixture PRIVATE ibmw::api::cpp ibmw::api::type_support)
  add_werror(ibmw_topic_pub_type_support_fixture)
  add_library(ibmw_topic_echo_type_support_fixture MODULE test/echo_type_support_fixture.cpp)
  target_link_libraries(ibmw_topic_echo_type_support_fixture
    PRIVATE ibmw::api::cpp ibmw::api::type_support nlohmann_json::nlohmann_json)
  add_werror(ibmw_topic_echo_type_support_fixture)
  add_library(ibmw_topic_echo_native_decoder_fixture MODULE test/echo_type_support_fixture.cpp)
  target_link_libraries(ibmw_topic_echo_native_decoder_fixture
    PRIVATE ibmw::api::cpp ibmw::api::type_support nlohmann_json::nlohmann_json)
  target_compile_definitions(ibmw_topic_echo_native_decoder_fixture PRIVATE ECHO_NATIVE_DECODER_FIXTURE)
  add_werror(ibmw_topic_echo_native_decoder_fixture)
  add_executable(ibmw_topic_cli_test topic_command_test.cpp discovery_options_test.cpp
                 hz_command_test.cpp bw_command_test.cpp echo_command_test.cpp pub_command_test.cpp
                 ${topic_cli_sources})
  target_link_libraries(ibmw_topic_cli_test
    PRIVATE ibmw::cli::command ibmw::core::engine GTest::gtest_main)
  add_werror(ibmw_topic_cli_test)
  add_dependencies(ibmw_topic_cli_test ibmw_topic_pub_type_support_fixture ibmw_topic_echo_type_support_fixture ibmw_topic_echo_native_decoder_fixture)
  target_compile_definitions(ibmw_topic_cli_test PRIVATE
    PUB_TYPE_SUPPORT_FIXTURE_PATH="$<TARGET_FILE:ibmw_topic_pub_type_support_fixture>"
    ECHO_TYPE_SUPPORT_FIXTURE_PATH="$<TARGET_FILE:ibmw_topic_echo_type_support_fixture>"
    ECHO_NATIVE_DECODER_FIXTURE_PATH="$<TARGET_FILE:ibmw_topic_echo_native_decoder_fixture>")
  add_test(NAME ibmw_topic_cli_test COMMAND ibmw_topic_cli_test)
  set_tests_properties(ibmw_topic_cli_test PROPERTIES TIMEOUT 30)
endif()
