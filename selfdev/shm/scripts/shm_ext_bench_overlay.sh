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

# Usage: shm_ext_bench_overlay.sh <repo> <tree>
# Makes a copied source tree build ibmw_shm_ext_bench: copies the bench source of
# <repo> and, when the tree's shm_ext/CMakeLists.txt has no bench block (a baseline
# commit), appends the block of <repo>.
set -euo pipefail
ext=src/extensions/transport/shm_ext
cp "$1/${ext}/test_peer/shm_ext_bench.cpp" "$2/${ext}/test_peer/shm_ext_bench.cpp"
grep -q 'BEGIN shm_ext bench block' "$2/${ext}/CMakeLists.txt" ||
  sed -n '/BEGIN shm_ext bench block/,/END shm_ext bench block/p' "$1/${ext}/CMakeLists.txt" >>"$2/${ext}/CMakeLists.txt"
