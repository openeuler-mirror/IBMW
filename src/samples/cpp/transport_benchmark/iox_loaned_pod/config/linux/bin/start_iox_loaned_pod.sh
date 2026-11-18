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

# Convenience wrapper for the iox_loaned_pod two-process benchmark:
#   1. launches iox-roudi (background)
#   2. launches iox_loaned_pod_subscriber_app (background; started first
#      so its Listener is wired before the first publish)
#   3. launches iox_loaned_pod_publisher_app (background; foreground-waited)
#   4. shuts everything down on exit.
#
# The subscriber appends a summary row to the csv_path declared in
# cfg/iox_loaned_pod/subscriber.yaml (default /tmp/ibmw_bench/iox_bench_lat.csv) at Stop().
#
# Usage:
#   ./start_iox_loaned_pod.sh               # auto-stop after duration_sec+5s
#   DURATION=15 ./start_iox_loaned_pod.sh   # override stop deadline (seconds)
#   FOREVER=1 ./start_iox_loaned_pod.sh     # run until Ctrl-C

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

ROUDI_BIN="${SCRIPT_DIR}/iox-roudi"
PUB_BIN="${SCRIPT_DIR}/iox_loaned_pod_publisher_app"
SUB_BIN="${SCRIPT_DIR}/iox_loaned_pod_subscriber_app"
PUB_CFG="${SCRIPT_DIR}/cfg/iox_loaned_pod/publisher.yaml"
SUB_CFG="${SCRIPT_DIR}/cfg/iox_loaned_pod/subscriber.yaml"

# Default DURATION = duration_sec from publisher.yaml + 5s grace.
# duration_sec lives under the per-module subtree (e.g.
# IoxLoanedPodPublisherModule.bench_options.duration_sec); a relaxed grep
# tolerates any indent.
if [[ -z "${DURATION:-}" ]]; then
  DUR_FROM_YAML=$(grep -E '^\s*duration_sec:' "${PUB_CFG}" | head -1 \
                  | awk '{print $2}' || true)
  if [[ -n "${DUR_FROM_YAML}" ]]; then
    DURATION=$((DUR_FROM_YAML + 5))
  else
    DURATION=35
  fi
fi
[[ "${FOREVER:-0}" == "1" ]] && DURATION=0

# csv_path side-effect: ensure parent dir exists for the subscriber's append.
CSV_PATH=$(grep -E '^\s*csv_path:' "${SUB_CFG}" | head -1 \
           | awk '{print $2}' || true)
if [[ -n "${CSV_PATH}" ]]; then
  mkdir -p "$(dirname "${CSV_PATH}")"
fi

for f in "${ROUDI_BIN}" "${PUB_BIN}" "${SUB_BIN}"; do
  if [[ ! -x "${f}" ]]; then
    echo "missing executable: ${f}" >&2
    exit 1
  fi
done

echo "[start_iox_loaned_pod.sh] launching iox-roudi (background)..."
"${ROUDI_BIN}" >roudi.log 2>&1 &
ROUDI_PID=$!

cleanup() {
  echo "[start_iox_loaned_pod.sh] cleanup..."
  [[ -n "${PUB_PID:-}" ]] && kill -INT  "${PUB_PID}" 2>/dev/null || true
  [[ -n "${SUB_PID:-}" ]] && kill -INT  "${SUB_PID}" 2>/dev/null || true
  sleep 0.5
  [[ -n "${PUB_PID:-}" ]] && kill -KILL "${PUB_PID}" 2>/dev/null || true
  [[ -n "${SUB_PID:-}" ]] && kill -KILL "${SUB_PID}" 2>/dev/null || true
  kill "${ROUDI_PID}" 2>/dev/null || true
  wait 2>/dev/null || true
}
trap cleanup EXIT

# Poll <file> every 0.1 s until it matches the ERE <pattern>. Fail loudly
# (log tail, non-zero exit) if <pid> dies first or READY_TIMEOUT_SEC elapses.
READY_TIMEOUT_SEC="${READY_TIMEOUT_SEC:-15}"
wait_for_log() {
  local file="$1" pattern="$2" pid="$3" what="$4"
  local deadline=$((SECONDS + READY_TIMEOUT_SEC))
  until grep -Eq -- "${pattern}" "${file}" 2>/dev/null; do
    if ! kill -0 "${pid}" 2>/dev/null; then
      echo "[start_iox_loaned_pod.sh] ${what} exited before it was ready; tail of ${file}:" >&2
      tail -n 20 "${file}" >&2 || true
      exit 1
    fi
    if (( SECONDS >= deadline )); then
      echo "[start_iox_loaned_pod.sh] ${what} not ready after ${READY_TIMEOUT_SEC}s; tail of ${file}:" >&2
      tail -n 20 "${file}" >&2 || true
      exit 1
    fi
    sleep 0.1
  done
}

# Wait until RouDi has set up shared memory and IPC channels.
wait_for_log roudi.log 'RouDi is ready for clients' "${ROUDI_PID}" RouDi

echo "[start_iox_loaned_pod.sh] launching subscriber (background)..."
"${SUB_BIN}" "${SUB_CFG}" >subscriber.log 2>&1 &
SUB_PID=$!

# Subscriber needs to call PoshRuntime::initRuntime and wire its Listener
# callback before the publisher emits the first sample.
# The engine logs "Running..." once Start() has wired every subscription.
wait_for_log subscriber.log 'Running( \(async\))?\. Waiting for shutdown signal\.' "${SUB_PID}" subscriber

echo "[start_iox_loaned_pod.sh] launching publisher (background)..."
"${PUB_BIN}" "${PUB_CFG}" >publisher.log 2>&1 &
PUB_PID=$!

if [[ "${DURATION}" != "0" ]]; then
  echo "[start_iox_loaned_pod.sh] running for ${DURATION}s ..."
  sleep "${DURATION}"
else
  echo "[start_iox_loaned_pod.sh] running until Ctrl-C ..."
  wait "${PUB_PID}" || true
fi
