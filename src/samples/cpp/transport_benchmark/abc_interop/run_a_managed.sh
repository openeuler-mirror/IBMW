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
endpoint=${IBMW_ABC_ROS2_ENDPOINT:?set IBMW_ABC_ROS2_ENDPOINT}
artifact=${IBMW_ABC_LATENCY_JSONL:?set IBMW_ABC_LATENCY_JSONL}
topic=${IBMW_ABC_TOPIC:-/mw_perf/payload_4kb}
count=${IBMW_ABC_MESSAGE_COUNT:-3000}
warmup=${IBMW_ABC_WARMUP_MESSAGES:-50}
hz=${IBMW_ABC_HZ:-1000}
"$endpoint" --role pub --topic "$topic" --message-count "$count" --warmup-messages "$warmup" --hz "$hz" &
exec "$endpoint" --role sub --topic "$topic" --message-count "$count" --warmup-messages "$warmup" --jsonl "$artifact"
