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

# Checks that a core build (preset selfdev-core) and any extra ELF files given
# depend on neither Fast DDS / Fast CDR, ROS2, IDL type support nor iceoryx:
#  - the CMake cache resolved no Fast DDS / Fast CDR / ROS2 package,
#  - no ELF file needs such a library (DT_NEEDED),
#  - no ELF file defines or references their symbols (static linking).
# Usage: scripts/audit_core_deps.sh BUILD_DIR [ELF_OR_DIR ...]
# Environment: READELF (default: readelf on PATH; it reads any ELF target).
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "usage: $0 BUILD_DIR [ELF_OR_DIR ...]" >&2
  exit 2
fi
BUILD_DIR="$1"
shift
READELF="${READELF:-readelf}"
LIB_PATTERN='fastrtps|fastdds|fastcdr|foonathan|rcl|rcutils|rmw|rosidl|iceoryx|tinyxml2'
SYM_PATTERN='eprosima|rosidl_|rmw_|rcutils_|rcl_[a-z]|iceoryx|iox::'
failures=0

cache="$BUILD_DIR/CMakeCache.txt"
if [[ ! -f "$cache" ]]; then
  echo "audit_core_deps: $cache not found" >&2
  exit 2
fi
# A package directory that was found (not <pkg>_DIR-NOTFOUND).
if found=$(grep -E '^(fastrtps|fastdds|fastcdr|foonathan_memory|rclcpp|rcl|rmw|rosidl_[a-z_]+|iceoryx_[a-z_]+)_DIR:' "$cache" |
           grep -v -- '-NOTFOUND$'); then
  echo "audit_core_deps: CMake resolved a forbidden package:" >&2
  echo "$found" >&2
  failures=$((failures + 1))
fi

roots=("$BUILD_DIR" "$@")
checked=0
while IFS= read -r -d '' file; do
  # Only ELF objects and archives of them; the magic check keeps scripts and data out.
  magic="$(head -c 7 "$file" | od -An -c | tr -d ' ')"
  if [[ "$magic" == '!<thin>' ]]; then
    echo "audit_core_deps: $file is a thin archive; its members are not audited" >&2
    failures=$((failures + 1))
    continue
  fi
  [[ "$magic" == 177ELF* || "$magic" == '!<arch>' ]] || continue
  checked=$((checked + 1))
  # The greps below hide readelf errors, so an unreadable file must fail here.
  if ! errors=$("$READELF" -d -Ws --wide "$file" 2>&1 >/dev/null) || [[ -n "$errors" ]]; then
    echo "audit_core_deps: $READELF cannot fully read $file:" >&2
    sed -n 1,3p <<<"$errors" >&2
    failures=$((failures + 1))
    continue
  fi
  if needed=$("$READELF" -d --wide "$file" 2>/dev/null | grep NEEDED | grep -Ei "$LIB_PATTERN"); then
    echo "audit_core_deps: $file needs:" >&2
    echo "$needed" >&2
    failures=$((failures + 1))
  fi
  # Read the whole table: cutting the pipe short (head) would make grep fail
  # with SIGPIPE under pipefail exactly when there are many matches.
  symbols=$("$READELF" -Ws --wide "$file" 2>/dev/null | grep -E "$SYM_PATTERN" || true)
  if [[ -n "$symbols" ]]; then
    echo "audit_core_deps: $file has $(wc -l <<<"$symbols") symbol(s) of, e.g.:" >&2
    sed -n 1,5p <<<"$symbols" >&2
    failures=$((failures + 1))
  fi
done < <(find "${roots[@]}" -type f \( -name '*.so' -o -name '*.so.*' -o -name '*.a' -o -perm -u+x \) \
           -not -path '*/CMakeFiles/*' -print0)

if [[ $checked -eq 0 ]]; then
  echo "audit_core_deps: no ELF file under ${roots[*]}" >&2
  exit 2
fi
if [[ $failures -ne 0 ]]; then
  echo "audit_core_deps: $failures finding(s) in $checked ELF file(s)" >&2
  exit 1
fi
echo "audit_core_deps: $checked ELF file(s) without Fast DDS, Fast CDR, ROS2, IDL type support or iceoryx"
