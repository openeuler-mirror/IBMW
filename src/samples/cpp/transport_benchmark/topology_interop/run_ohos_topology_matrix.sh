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

set -euo pipefail
HDC=${HDC:-hdc}
ROOT=${IBMW_TOPOLOGY_ROOT:-/data/local/tmp/ibmw-ohos-topology}
MATRIX_ID=${MATRIX_ID:-topology-ohos-$(date +%Y%m%d-%H%M%S)}
BLOCKS=${BLOCKS:-5}
COUNT=${COUNT:-3000}
for ((block=1; block<=BLOCKS; ++block)); do
  if ((block % 2)); then lanes=(A B); else lanes=(B A); fi
  for lane in "${lanes[@]}"; do
    run_id="$MATRIX_ID-block$block-$lane"
    output=$("$HDC" shell "IBMW_TOPOLOGY_ROOT='$ROOT' sh '$ROOT/run_ohos_topology_lane.sh' '$lane' '$run_id' '$COUNT'")
    printf '%s\n' "$output"
    grep -q "lane=$lane run_id=$run_id records_per_sink=$COUNT valid=true" <<<"$output" || exit 1
    sleep 15
  done
done
