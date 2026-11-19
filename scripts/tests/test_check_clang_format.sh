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

# scripts/check_clang_format.sh passes clean files and fails on unformatted
# or missing ones, a missing tool, or another clang-format version (HYG-028).
# A stub stands in for clang-format, so the real tool is not needed.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="$SCRIPT_DIR/../check_clang_format.sh"
SCRATCH="$(mktemp -d)"
trap 'rm -rf "$SCRATCH"' EXIT

fail() {
  echo "FAIL: $1" >&2
  exit 1
}

# The stub reports clang-format $STUB_VERSION and rejects files containing "BAD".
cat > "$SCRATCH/clang-format" <<'STUB'
#!/usr/bin/env bash
if [[ "$1" == "--version" ]]; then
  echo "clang-format version ${STUB_VERSION:-18.1.8}"
  exit 0
fi
! grep -q BAD "${@: -1}"
STUB
chmod +x "$SCRATCH/clang-format"

repo="$SCRATCH/repo"
mkdir -p "$repo/scripts" "$repo/src"
echo "int a;" > "$repo/src/good.cpp"
echo "BAD" > "$repo/src/bad.cpp"
run() {
  printf '# comment\n\n%s\n' "$@" > "$repo/scripts/clang_format_files.txt"
  CLANG_FORMAT="$SCRATCH/clang-format" bash "$CHECK" --repo-root "$repo" >/dev/null 2>&1
}

run src/good.cpp || fail "clean file rejected"
rc=0; run src/good.cpp src/bad.cpp || rc=$?
[[ "$rc" == 1 ]] || fail "unformatted file not rejected (rc=$rc)"
rc=0; run src/missing.cpp || rc=$?
[[ "$rc" == 1 ]] || fail "missing file not rejected (rc=$rc)"
rc=0; STUB_VERSION=17.0.6 run src/good.cpp || rc=$?
[[ "$rc" == 2 ]] || fail "other version accepted (rc=$rc)"
rc=0; printf 'src/good.cpp\n' > "$repo/scripts/clang_format_files.txt"
CLANG_FORMAT="$SCRATCH/none" bash "$CHECK" --repo-root "$repo" >/dev/null 2>&1 || rc=$?
[[ "$rc" == 2 ]] || fail "missing tool not reported (rc=$rc)"

echo "PASS: check_clang_format clean, unformatted, missing file, version, and missing tool fixtures"
