#!/usr/bin/env python3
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

import json
import sys
from pathlib import Path


def check(ok, message):
    """Fail with message; unlike assert this still runs under python -O."""
    if not ok:
        raise SystemExit(f"assert_metrics: {message}")


if len(sys.argv) != 3 or sys.argv[1] not in {"direct", "retained"}:
    raise SystemExit("usage: assert_metrics.py direct|retained metrics.jsonl")

records = [json.loads(line) for line in Path(sys.argv[2]).read_text().splitlines() if line]
mode = sys.argv[1]
kind = "direct_iceoryx_loan" if mode == "direct" else "retained_iceoryx_receive"
values = {r["metric"]: r["value"] for r in records if r.get("kind") == kind}

if mode == "direct":
    required = {"logical_attempt", "logical_success", "logical_fail", "internal_retry", "publish", "release"}
    check(required <= values.keys(), f"missing counters: {sorted(required - values.keys())} in {values}")
    check(values["logical_attempt"] == values["logical_success"] + values["logical_fail"],
          f"logical_attempt != logical_success + logical_fail: {values}")
    check(values["logical_success"] == values["publish"] + values["release"],
          f"logical_success != publish + release: {values}")
    check(values["logical_fail"] > 0 and values["internal_retry"] > 0,
          f"logical_fail and internal_retry must be positive: {values}")
else:
    required = {"receive_delivered", "receive_released", "outstanding_current", "outstanding_peak", "limit_drop",
                "callback_entered", "callback_completed", "callback_threw_std", "callback_threw_nonstd"}
    check(required <= values.keys(), f"missing counters: {sorted(required - values.keys())} in {values}")
    check(values["receive_delivered"] == values["receive_released"], f"receive_delivered != receive_released: {values}")
    check(values["outstanding_current"] == 0, f"outstanding_current must be 0: {values}")
    check(values["outstanding_peak"] == 1, f"outstanding_peak must be 1: {values}")
    check(values["limit_drop"] > 0, f"limit_drop must be positive: {values}")
    check(values["callback_entered"] == values["callback_completed"],
          f"callback_entered != callback_completed: {values}")
    check(values["callback_threw_std"] == values["callback_threw_nonstd"] == 0, f"callbacks threw: {values}")

print(json.dumps({"kind": kind, "counters": values}, sort_keys=True))
