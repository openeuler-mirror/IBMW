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
if [[ ${1:-} == --help ]]; then
    printf 'Usage: JOBS=2 bash selfdev/dma_broker/drivers/build_drivers.sh\n'
    printf 'Builds the two kernel modules and dma-ctl from pinned QDMA sources; runs driver model tests.\n'
    printf 'Does not install or load modules or start FPGA upload.\n'
    exit 0
fi
(($# == 0)) || { printf 'Unexpected driver build arguments\n' >&2; exit 2; }
cann_env=${CANN_ENV_SCRIPT:-/usr/local/Ascend/ascend-toolkit/set_env.sh}
[[ -f $cann_env ]] || { printf 'Missing installed CANN environment: %s\n' "$cann_env" >&2; exit 1; }
source "$cann_env"
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
qdma="$ROOT/drivers/qdma"
qdma_work="$qdma/_build"
mkdir -p "$qdma_work"
exec 9>"$qdma_work/build.lock"
flock 9
cmake -P "$qdma/PrepareQdma.cmake"
qdma_source="$qdma_work/kernel-source"
kernel=$(uname -r)
module=${ASCEND_MODULE:-$(modinfo -n drv_devmm_host)}
[[ -f "$module" && -r "$module" ]] || { echo "Cannot read Ascend module: $module" >&2; exit 1; }
[[ $(modinfo -F name "$module") == drv_devmm_host ]] || { echo 'Unexpected Ascend module name' >&2; exit 1; }
vermagic=$(modinfo -F vermagic "$module")
[[ ${vermagic%% *} == "$kernel" ]] || { echo 'Ascend module does not match running kernel' >&2; exit 1; }
export ASCEND_HAL_INCLUDE="${ASCEND_HAL_INCLUDE:-/usr/local/Ascend/driver/kernel/inc/driver}"
[[ -f "$ASCEND_HAL_INCLUDE/ascend_kernel_hal.h" ]] || { echo 'Missing ascend_kernel_hal.h' >&2; exit 1; }
export KDIR="${KDIR:-/lib/modules/$kernel/build}"
[[ -d "$KDIR" ]] || { echo "Missing kernel build directory: $KDIR" >&2; exit 1; }
mkdir -p "$ROOT/generated"
work=$(mktemp -d "$ROOT/generated/ascend-symbols.XXXXXX")
trap 'rm -rf -- "$work"' EXIT
modprobe --show-exports "$module" > "$work/exports.txt"
python3 - "$work/exports.txt" "$work/ascend.symvers" <<'PY_ASCEND_SYMBOLS'
"""Extract the two required P2P CRCs from kmod --show-exports output."""
import argparse
from pathlib import Path
import re

SYMBOLS = ('hal_kernel_p2p_get_pages', 'hal_kernel_p2p_put_pages')


def extract(text):
    found = {}
    for line in text.splitlines():
        fields = line.split()
        if len(fields) < 2 or fields[1] not in SYMBOLS:
            continue
        crc, symbol = fields[:2]
        if len(fields) != 2 or not re.fullmatch(r'0x[0-9a-fA-F]{8}', crc):
            raise ValueError('invalid CRC export for ' + symbol)
        if symbol in found:
            raise ValueError('duplicate export for ' + symbol)
        found[symbol] = crc.lower()
    missing = set(SYMBOLS) - found.keys()
    if missing:
        raise ValueError('missing Ascend P2P exports: ' + ', '.join(sorted(missing)))
    # These two supported Ascend P2P APIs are GPL exports, without a namespace.
    return ''.join(f'{found[symbol]}\t{symbol}\tdrv_devmm_host\tEXPORT_SYMBOL_GPL\t\n'
                   for symbol in SYMBOLS)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('exports', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        result = extract(args.exports.read_text())
    except ValueError as error:
        parser.exit(1, str(error) + '\n')
    args.output.write_text(result)


if __name__ == '__main__':
    main()
PY_ASCEND_SYMBOLS
export ASCEND_SYMVERS="$work/ascend.symvers"
printf 'Ascend symbols extracted from %s (kernel %s)\n' "$module" "$kernel"
cat "$ASCEND_SYMVERS"
export BROKER_ROOT="$ROOT/drivers/dma_broker" QDMA_BROKER=1
make -C "$BROKER_ROOT" DB_ASCEND_P2P=1 -j"${JOBS:-2}"
bash "$qdma_source/driver/scripts/build_npu.sh" -j"${JOBS:-2}"
make -B -C "$qdma_source/driver/tests" test
make -C "$qdma_source/apps" dma-ctl

mkdir -p "$qdma_work/bin"
install -m 0644 "$qdma_source/driver/src/qdma-pf.ko" "$qdma_work/bin/qdma-pf.ko"
install -m 0755 "$qdma_source/bin/dma-ctl" "$qdma_work/bin/dma-ctl"
sha256sum "$BROKER_ROOT/dma_broker.ko" "$qdma_work/bin/qdma-pf.ko" "$qdma_work/bin/dma-ctl"
# Deliberately no module installation, loading, unloading or FPGA control.
