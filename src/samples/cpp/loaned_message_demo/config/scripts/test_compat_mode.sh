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

# test_compat_mode.sh - 测试 COMPAT 模式
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CFG_DIR="$SCRIPT_DIR/../cfg"
BUILD_DIR="${BUILD_DIR:-$(cd "$SCRIPT_DIR/../../../../build" 2>/dev/null && pwd)}"

source "/opt/ros/${ROS_DISTRO:-humble}/setup.bash" 2>/dev/null ||
  echo "warning: /opt/ros/${ROS_DISTRO:-humble}/setup.bash not sourced" >&2
export LD_LIBRARY_PATH=$BUILD_DIR:$LD_LIBRARY_PATH

echo "=========================================="
echo "Testing COMPAT Mode (30 seconds)"
echo "=========================================="
echo "Expected:"
echo "  Plain (Point): is_zero_copy=false (forced heap)"
echo "  NonPlain (String): is_zero_copy=false (heap)"
echo "  Zero-copy ratio: 0%"
echo "=========================================="

timeout 30 $BUILD_DIR/loaned_message_app $CFG_DIR/compat_mode_cfg.yaml 2>&1 || true

echo ""
echo "=========================================="
echo "COMPAT Mode Test Complete"
echo "=========================================="
