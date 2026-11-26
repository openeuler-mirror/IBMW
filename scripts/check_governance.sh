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

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

python3 "$SCRIPT_DIR/check_docs_governance.py" --check --repo-root "$REPO_ROOT"
python3 "$SCRIPT_DIR/check_release_hygiene.py" --repo-root "$REPO_ROOT"
bash "$SCRIPT_DIR/tests/test_docs_governance.sh"
bash "$SCRIPT_DIR/tests/test_release_hygiene.sh"
bash "$SCRIPT_DIR/tests/test_commit_msg_hook.sh"

echo "PASS: governance checks and fixtures"
