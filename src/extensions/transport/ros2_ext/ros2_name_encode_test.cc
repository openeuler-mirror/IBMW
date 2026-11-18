/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>

#include "ros2_ext/ros2_name_encode.h"

namespace ibmw::extensions::ros2_extension {

TEST(ROS2_ENCODE_TEST, Ros2NameEncode_test) {
  struct TestCase {
    std::string name;

    std::string str;
    bool up;

    std::string want_result;
  };
  std::vector<TestCase> test_cases;

  test_cases.emplace_back(
      TestCase{
          .name = "case 1",
          .str = "",
          .up = true,
          .want_result = ""});
  test_cases.emplace_back(
      TestCase{
          .name = "case 2",
          .str = "aaa.bbb.ccc/ddd",
          .up = true,
          .want_result = "aaa_2Ebbb_2Eccc/ddd"});

  for (size_t ii = 0; ii < test_cases.size(); ++ii) {
    TestCase& cur_test_case = test_cases[ii];
    auto ret = Ros2NameEncode(cur_test_case.str, cur_test_case.up);
    EXPECT_STREQ(ret.c_str(), cur_test_case.want_result.c_str())
        << "Test " << cur_test_case.name << " failed, index " << ii;
  }
}

TEST(ROS2_ENCODE_TEST, Ros2NameDecode_test) {
  struct TestCase {
    std::string name;

    std::string str;

    std::string want_result;
  };
  std::vector<TestCase> test_cases;

  test_cases.emplace_back(
      TestCase{
          .name = "case 1",
          .str = "",
          .want_result = ""});
  test_cases.emplace_back(
      TestCase{
          .name = "case 2",
          .str = "aaa_2Ebbb_2Eccc/ddd",
          .want_result = "aaa.bbb.ccc/ddd"});

  for (size_t ii = 0; ii < test_cases.size(); ++ii) {
    TestCase& cur_test_case = test_cases[ii];
    auto ret = Ros2NameDecode(cur_test_case.str);
    EXPECT_STREQ(ret.c_str(), cur_test_case.want_result.c_str())
        << "Test " << cur_test_case.name << " failed, index " << ii;
  }
}

}  // namespace ibmw::extensions::ros2_extension
