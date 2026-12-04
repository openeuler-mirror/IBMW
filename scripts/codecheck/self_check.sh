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

set -eu
script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
if ! command -v python3 >/dev/null 2>&1; then
    printf '%s\n' 'FAIL dependencies: python3 is required (1 finding)' >&2
    exit 2
fi
export PYTHONDONTWRITEBYTECODE=1 GIT_OPTIONAL_LOCKS=0
# Run every check at the lowest CPU and I/O priority: the machine may be shared.
# Each wrapper is probed first, because it may exist but be refused (containers, other systems).
checker=(python3 -B "$script_dir/self_check.py" "$@")
if ionice -c3 true >/dev/null 2>&1; then
    checker=(ionice -c3 "${checker[@]}")
fi
if nice -n 19 true >/dev/null 2>&1; then
    checker=(nice -n 19 "${checker[@]}")
fi
exec "${checker[@]}"
