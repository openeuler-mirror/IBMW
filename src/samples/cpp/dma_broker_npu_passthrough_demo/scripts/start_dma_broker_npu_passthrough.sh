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

set -eo pipefail
demo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
repo=$(cd -- "$demo/../../../.." && pwd)
build="$repo/build/dma_broker_npu_passthrough_demo"
out=
dma_ctl=()
seconds=60
cold=()
while (($#)); do
  case "$1" in
    --build-dir) build=${2:?Missing build directory}; shift 2 ;;
    --out) out=${2:?Missing output directory}; shift 2 ;;
    --dma-ctl) dma_ctl=(--dma-ctl "${2:?Missing dma-ctl path}"); shift 2 ;;
    --seconds) seconds=${2:?Missing capture duration}; shift 2 ;;
    --cold-bootstrap) cold=(--cold-bootstrap); shift ;;
    --help) printf 'Usage: bash start_dma_broker_npu_passthrough.sh [--dma-ctl PATH] [--build-dir DIR] [--out DIR] [--seconds 10..60] [--cold-bootstrap]\nStarts FPGA image upload; never sends actuator commands. Requires root and exclusive hardware ownership.\n'; exit 0 ;;
    *) printf 'Unknown argument: %s\n' "$1" >&2; exit 2 ;;
  esac
done
[[ $EUID == 0 ]] || { printf 'Hardware acceptance requires root\n' >&2; exit 1; }
cann_env=${CANN_ENV_SCRIPT:-/usr/local/Ascend/ascend-toolkit/set_env.sh}
[[ -f $cann_env ]] || { printf 'Missing installed CANN environment: %s\n' "$cann_env" >&2; exit 1; }
source "$cann_env"
set -u
build=$(realpath -e -- "$build")
if [[ -z $out ]]; then
  out="$build/results/run_$(TZ=Asia/Shanghai date +%Y%m%d_%H%M%S)_$$"
fi
exec python3 -I -B "$demo/scripts/start_dma_broker_npu_passthrough.py" --run --source "$repo" \
  --build "$build" --out "$out" --seconds "$seconds" "${dma_ctl[@]}" "${cold[@]}"
