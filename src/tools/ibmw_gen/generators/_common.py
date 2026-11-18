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

# Shared helpers used by ibmw_gen code generators and transport plugins.
#
# Extracted from module_gen.py during W4.x deepening so transport
# plugins (transports/<name>.py) can use them without circular
# imports back into module_gen.

"""Common helpers: snake_case conversion + copyright header."""

import os


def output_file_path(output_dir: str, rel_path: str) -> str:
    """Join a generated file's relative path to the output directory.

    Names from the yaml file are part of rel_path: a path that leads out of
    output_dir (e.g. "../x" or an absolute path) is refused.
    """
    abs_path = os.path.join(output_dir, rel_path)
    real_dir = os.path.realpath(output_dir)
    if os.path.commonpath([real_dir, os.path.realpath(abs_path)]) != real_dir:
        raise ValueError(
            f"generated file {rel_path!r} is outside of the output directory "
            f"{output_dir!r}, check the names in your yaml file")
    return abs_path


def _snake(name: str) -> str:
    """Convert PascalCase to snake_case."""
    result = []
    for i, ch in enumerate(name):
        if ch.isupper() and i > 0:
            prev = name[i - 1]
            if prev.islower() or prev.isdigit():
                result.append("_")
            elif i + 1 < len(name) and name[i + 1].islower():
                result.append("_")
        result.append(ch.lower())
    return "".join(result)


_COPYRIGHT = """\
/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
"""

_LICENSE_TEXT = [line[3:] for line in _COPYRIGHT.splitlines()[1:-1]]
_HASH_SUFFIXES = (".yaml", ".yml", ".txt", ".cmake", ".py", ".sh", ".msg", ".srv", ".action")
_BLOCK_SUFFIXES = (".h", ".hpp", ".c", ".cc", ".cpp", ".idl")


def with_license_header(rel_path: str, content: str) -> str:
    """Put the Apache-2.0 file header on a generated file that has none.

    C/C++ and IDL files get a block comment, CMake/YAML/script files "#"
    lines; a shebang stays first. Other file types are returned unchanged.
    """
    if "Licensed under the Apache License" in "\n".join(content.splitlines()[:20]):
        return content
    if rel_path.endswith(_BLOCK_SUFFIXES):
        header = _COPYRIGHT.rstrip("\n").splitlines()
    elif rel_path.endswith(_HASH_SUFFIXES):
        header = [("# " + line).rstrip() for line in _LICENSE_TEXT]
    else:
        return content
    lines = content.split("\n")
    keep = lines[:1] if lines and lines[0].startswith("#!") else []
    rest = lines[len(keep):]
    while len(rest) > 1 and not rest[0].strip():
        rest = rest[1:]
    out = keep + header
    out += [""] + rest if rest != [""] else [""]
    return "\n".join(out)
