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
#include <ros2_ext/ros2_rpc_driver.h>

namespace ibmw::extensions::ros2_extension {

// Test the GetRemappedFuncName function
TEST(ROS2_RPC_DRIVER_TEST, GetRemappedFuncName_test)
{
    std::string inputStringPb = "pb:/test_pb_service/test_pb_func";
    std::string inputStringRos2 = "ros2:/test_ros2_service/test_ros2_func";

    // Test cases with wildcard matching with msg_type
    std::string matchingRule1 = "(.*)/(.*)/(.*)";
    std::string remappingRule1 = "{1}/{3}";
    std::string retPb1 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule1, remappingRule1);
    std::string retRos21 = Ros2RpcDriver::GetRemappedFuncName(inputStringRos2, matchingRule1, remappingRule1);
    EXPECT_EQ(retPb1, "pb:/test_pb_func");
    EXPECT_EQ(retRos21, "ros2:/test_ros2_func");

    // Test cases with wildcard matching without msg_type
    std::string matchingRule2 = "(.*)/(.*)/(.*)";
    std::string remappingRule2 = "/{3}";
    std::string retPb2 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule2, remappingRule2);
    std::string retRos22 = Ros2RpcDriver::GetRemappedFuncName(inputStringRos2, matchingRule2, remappingRule2);
    EXPECT_EQ(retPb2, "pb:/test_pb_func");
    EXPECT_EQ(retRos22, "ros2:/test_ros2_func");

    // Test cases with specific matching
    std::string matchingRule3 = "(.*)/(test_pb_service)/(.*)";
    std::string remappingRule3 = "/{2}/test_pb_func_new";
    std::string retPb3 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule3, remappingRule3);
    EXPECT_EQ(retPb3, "pb:/test_pb_service/test_pb_func_new");

    // Test cases with empty matching
    std::string matchingRule4;
    std::string retPb4 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule4, remappingRule3);
    EXPECT_EQ(retPb4, "pb:/test_pb_service/test_pb_func");

    // Test cases with empty remapping
    std::string remappingRule5;
    std::string retPb5 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule3, remappingRule5);
    EXPECT_EQ(retPb5, "pb:/test_pb_service/test_pb_func");

    // Test cases with non-matching regex
    std::string matchingRule6 = "abcdefg";
    std::string remappingRule6 = "{1}/{2}/{3}";
    std::string retPb6 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule6, remappingRule6);
    EXPECT_EQ(retPb6, "pb:/test_pb_service/test_pb_func");

    // Test cases out of range index in remapping rule
    std::string matchingRule7 = "(.*)/(.*)/(.*)";
    std::string remappingRule7 = "{4}";
    std::string retPb7 = Ros2RpcDriver::GetRemappedFuncName(inputStringPb, matchingRule7, remappingRule7);
    EXPECT_EQ(retPb7, "pb:/test_pb_service/test_pb_func");
}

} // namespace ibmw::extensions::ros2_extension
