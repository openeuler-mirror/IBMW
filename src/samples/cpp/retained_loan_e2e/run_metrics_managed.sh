#!/bin/sh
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

set -eu

if [ "$#" -lt 3 ] || [ "$#" -gt 4 ]; then
  echo "usage: $0 direct|retained BUILD_DIR METRICS_DIR [ROUDI_BIN]" >&2
  exit 2
fi

MODE=$1
BUILD_DIR=$2
METRICS_DIR=$3
ROUDI_BIN=${4:-${IBMW_ROUDI_BIN:-}}
if [ -z "$ROUDI_BIN" ] && [ -r "$BUILD_DIR/retained_loan_e2e_roudi_path.txt" ]; then
  IFS= read -r ROUDI_BIN < "$BUILD_DIR/retained_loan_e2e_roudi_path.txt"
fi
if [ -z "$ROUDI_BIN" ]; then
  ROUDI_BIN="$BUILD_DIR/iox-roudi"
fi
if [ ! -x "$ROUDI_BIN" ]; then
  echo "iox-roudi is not executable: $ROUDI_BIN (pass ROUDI_BIN or set IBMW_ROUDI_BIN)" >&2
  exit 2
fi
E2E="$BUILD_DIR/retained_loan_e2e"
mkdir -p "$METRICS_DIR"
# Keep the previous inode allocated until this run creates its artifact. This
# makes same-valued deterministic counter snapshots distinguishable from stale
# files without weakening content-based stale checks.
rm -f "$METRICS_DIR/metrics.previous.jsonl"
if [ -f "$METRICS_DIR/metrics.jsonl" ]; then
  mv "$METRICS_DIR/metrics.jsonl" "$METRICS_DIR/metrics.previous.jsonl"
fi
children=""

cleanup() {
  trap - TERM INT EXIT
  for pid in $children; do kill -TERM "$pid" 2>/dev/null || true; done
  for pid in $children; do wait "$pid" 2>/dev/null || true; done
  rm -f "$METRICS_DIR/metrics.previous.jsonl"
  exit 0
}
trap cleanup TERM INT EXIT

"$ROUDI_BIN" >"$METRICS_DIR/roudi.log" 2>&1 &
children="$!"
sleep 1

if [ "$MODE" = direct ]; then
  IBMW_CORE_METRICS=counters IBMW_OBSERVABILITY_OUTPUT_DIR="$METRICS_DIR" \
    MW_PERF_MANAGED=1 "$E2E" direct &
  work=$!
  children="$work $children"
elif [ "$MODE" = retained ]; then
  # The subscriber is the sole metrics owner. Publisher and RouDi never write
  # the exclusive artifact directory.
  IBMW_CORE_METRICS=counters IBMW_OBSERVABILITY_OUTPUT_DIR="$METRICS_DIR" \
    MW_PERF_MANAGED=1 "$E2E" subscriber >"$METRICS_DIR/subscriber.log" 2>&1 &
  sub=$!
  children="$sub $children"
  sleep 1
  IBMW_CORE_METRICS=off "$E2E" publisher >"$METRICS_DIR/publisher.log" 2>&1
  # The subscriber remains live until collector TERM so /proc observations and
  # the reporter's final snapshot share one controlled shutdown boundary.
else
  echo "unknown mode: $MODE" >&2
  exit 2
fi

# mw-perf-collect owns this managed leader and sends TERM after sampling. Keep
# the leader alive so collector shutdown is the graceful finalization boundary.
while :; do sleep 1; done
