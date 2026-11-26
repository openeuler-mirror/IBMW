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

"""Pytest bridge for the standalone governance fixture tests."""

import subprocess
from pathlib import Path


def _run_harness(name: str, expected_summary: str) -> None:
    repo_root = Path(__file__).resolve().parents[4]
    harness = repo_root / "scripts" / "tests" / name
    result = subprocess.run(
        ["bash", str(harness)],
        cwd=repo_root,
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )
    assert result.returncode == 0, (
        f"{name} failed (exit={result.returncode})\n"
        f"--- stdout ---\n{result.stdout}\n--- stderr ---\n{result.stderr}"
    )
    assert expected_summary in result.stdout


def test_docs_governance_harness() -> None:
    _run_harness(
        "test_docs_governance.sh",
        "PASS: docs governance authorities, links, private references, deletion, and rename fixtures",
    )


def test_commit_msg_hook_harness() -> None:
    _run_harness(
        "test_commit_msg_hook.sh",
        "PASS: commit-msg valid, exempt, missing-body, subject, and length fixtures",
    )
