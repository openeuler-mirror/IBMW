#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# See the QDMA component's COPYING file for license terms and warranty disclaimer.

# Build only: does not run tests, load modules, reset devices, or start FPGA upload.
set -euo pipefail
driver_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
: "${ASCEND_HAL_INCLUDE:?Set to the installed Ascend driver kernel header directory}"
: "${ASCEND_SYMVERS:?Set to the installed Ascend driver exported symbol versions file}"
test -f "$ASCEND_HAL_INCLUDE/ascend_kernel_hal.h"
test -f "$ASCEND_SYMVERS"
grep -qw hal_kernel_p2p_get_pages "$ASCEND_SYMVERS"
grep -qw hal_kernel_p2p_put_pages "$ASCEND_SYMVERS"
make -C "$driver_root" pf QDMA_NPU=1 \
    ASCEND_HAL_INCLUDE="$ASCEND_HAL_INCLUDE" ASCEND_SYMVERS="$ASCEND_SYMVERS" "$@"
make -C "$driver_root/sdk" ASCEND_HOME="${ASCEND_HOME:-/usr/local/Ascend/ascend-toolkit/latest}"
