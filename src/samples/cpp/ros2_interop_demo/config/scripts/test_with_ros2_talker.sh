#!/bin/bash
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

echo "=========================================="
echo "ROS2-Ibmw Interop Test"
echo "Ibmw Subscriber + ROS2 Talker"
echo "=========================================="

# 检查ROS2环境
if [ -z "$ROS_DISTRO" ]; then
  echo "Error: ROS2 not sourced. Please run:"
  echo "  source /opt/ros/${ROS_DISTRO:-humble}/setup.bash"
  exit 1
fi

echo "ROS2 Distribution: $ROS_DISTRO"
echo ""

# 启动Ibmw订阅者
echo "Starting Ibmw Subscriber..."
./ros2_interop_app ./cfg/ros2_interop_cfg.yaml &
IBMW_PID=$!

sleep 2

# 启动ROS2发布者
echo "Starting ROS2 Talker..."
ros2 run demo_nodes_cpp talker &
ROS2_PID=$!

echo ""
echo "=========================================="
echo "Both nodes started successfully"
echo "Ibmw PID: $IBMW_PID"
echo "ROS2 PID: $ROS2_PID"
echo ""
echo "You should see:"
echo "  - ROS2 Talker publishing messages"
echo "  - Ibmw Subscriber receiving messages"
echo ""
echo "Press Ctrl+C to stop"
echo "=========================================="
echo ""

# 等待用户中断
trap "echo ''; echo 'Stopping...'; kill $IBMW_PID $ROS2_PID 2>/dev/null; exit" SIGINT SIGTERM

wait
