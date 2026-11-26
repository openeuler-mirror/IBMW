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

# Convenience wrapper for the dds_send_tcp two-process benchmark:
#   1. launches dds_send_tcp_subscriber_app (background; started first
#      so its OnMessage handler is wired before the first publish)
#   2. launches dds_send_tcp_publisher_app (background; foreground-waited)
#   3. shuts everything down on exit.
#
# No iox-roudi: this sample disables FastDDS builtin transports and
# registers a single TCPv4TransportDescriptor. Pub listens on tcp_port
# 5100, sub listens on 5101, each side adds the other to initialPeers
# so RTPS discovery + data flow stays inside the loopback adapter.
#
# The subscriber appends a summary row to the csv_path declared in
# cfg/dds_send_tcp/subscriber.yaml (default /tmp/ibmw_bench/iox_bench_lat.csv)
# at Stop().
#
# Usage:
#   ./start_dds_send_tcp.sh               # auto-stop after duration_sec+5s
#   DURATION=15 ./start_dds_send_tcp.sh   # override stop deadline (seconds)
#   FOREVER=1 ./start_dds_send_tcp.sh     # run until Ctrl-C

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

PUB_BIN="${SCRIPT_DIR}/dds_send_tcp_publisher_app"
SUB_BIN="${SCRIPT_DIR}/dds_send_tcp_subscriber_app"
PUB_CFG="${SCRIPT_DIR}/cfg/dds_send_tcp/publisher.yaml"
SUB_CFG="${SCRIPT_DIR}/cfg/dds_send_tcp/subscriber.yaml"

# Default DURATION = duration_sec from publisher.yaml + 5s grace.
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

for f in "${PUB_BIN}" "${SUB_BIN}"; do
  if [[ ! -x "${f}" ]]; then
    echo "missing executable: ${f}" >&2
    exit 1
  fi
done

cleanup() {
  echo "[start_dds_send_tcp.sh] cleanup..."
  [[ -n "${PUB_PID:-}" ]] && kill -INT  "${PUB_PID}" 2>/dev/null || true
  [[ -n "${SUB_PID:-}" ]] && kill -INT  "${SUB_PID}" 2>/dev/null || true
  sleep 0.5
  [[ -n "${PUB_PID:-}" ]] && kill -KILL "${PUB_PID}" 2>/dev/null || true
  [[ -n "${SUB_PID:-}" ]] && kill -KILL "${SUB_PID}" 2>/dev/null || true
  wait 2>/dev/null || true
}
trap cleanup EXIT

echo "[start_dds_send_tcp.sh] launching subscriber (background)..."
"${SUB_BIN}" "${SUB_CFG}" >subscriber.log 2>&1 &
SUB_PID=$!

# Subscriber needs DDS DataReader + OnMessage handler wired before the
# publisher emits the first sample. FastDDS discovery typically takes
# 200-500ms over loopback, so a 1s grace is conservative.
sleep 1

echo "[start_dds_send_tcp.sh] launching publisher (background)..."
"${PUB_BIN}" "${PUB_CFG}" >publisher.log 2>&1 &
PUB_PID=$!

if [[ "${DURATION}" != "0" ]]; then
  echo "[start_dds_send_tcp.sh] running for ${DURATION}s ..."
  sleep "${DURATION}"
else
  echo "[start_dds_send_tcp.sh] running until Ctrl-C ..."
  wait "${PUB_PID}" || true
fi
