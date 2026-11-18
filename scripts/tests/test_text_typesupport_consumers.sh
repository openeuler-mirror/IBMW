#!/usr/bin/env bash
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

# Compile generated DDS codecs and optionally a ROS2 imported-service consumer.
# Usage: test_text_typesupport_consumers.sh -DCMAKE_PREFIX_PATH=<sdk> [CMake options]
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRATCH="$(mktemp -d)"
trap 'rm -rf "$SCRATCH"' EXIT
cmake -S "$SCRIPT_DIR/fixtures/text_typesupport" -B "$SCRATCH" "$@"
cmake --build "$SCRATCH" --parallel "${IBMW_TEST_JOBS:-2}"
ctest --test-dir "$SCRATCH" --output-on-failure
