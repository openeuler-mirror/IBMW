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
import re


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


_CPP_REFERENCE = re.compile(r"(?<![\w./-])[\w./-]+\.cpp(?![\w.])")


def src_ext() -> str:
    """Return the suffix of generated C++ source files.

    Generators always name sources ".cpp"; legacy_source_path() and
    legacy_source_references() map a name to ".cc" where a project generated
    before the switch still holds that file as ".cc".
    """
    return ".cpp"


def legacy_source_path(output_dir: str, rel_path: str) -> str:
    """Return the name a generated C++ source has in output_dir.

    A source "<stem>.cpp" keeps the legacy name "<stem>.cc" when output_dir
    already holds "<stem>.cc" and no "<stem>.cpp", so re-generating a project
    created before the switch to ".cpp" updates its sources in place. Every
    other source, including one next to a hand-written ".cc" file, is ".cpp".
    """
    if not rel_path.endswith(".cpp"):
        return rel_path
    legacy = rel_path[:-len(".cpp")] + ".cc"
    if os.path.isfile(os.path.join(output_dir, legacy)) and not os.path.exists(os.path.join(output_dir, rel_path)):
        return legacy
    return rel_path


def _legacy_reference(output_dir: str, reference: str) -> str:
    name = reference.lstrip("./")
    rel_path = name if name.startswith("src/") else "src/" + name
    if legacy_source_path(output_dir, rel_path) == rel_path:
        return reference
    return reference[:-len(".cpp")] + ".cc"


def legacy_source_references(output_dir: str, content: str) -> str:
    """Point the ".cpp" names in generated content (CMake lists, #include) at
    the sources legacy_source_path() keeps as ".cc" in output_dir.

    A name is taken relative to the project directory when it starts with
    "src/", otherwise relative to src/ (the include root of generated code).
    """
    return _CPP_REFERENCE.sub(lambda match: _legacy_reference(output_dir, match.group(0)), content)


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


def _pack(first: str, cont: str, args: list, tail: str, limit: int) -> list:
    """Pack ``args`` into lines: the first line starts with ``first``, the others with ``cont``."""
    lines = []
    cur = first
    fresh = True
    for i, arg in enumerate(args):
        piece = arg + ("," if i < len(args) - 1 else f"){tail}")
        if fresh or len(cur) + 1 + len(piece) <= limit:
            cur += ("" if fresh else " ") + piece
        else:
            lines.append(cur)
            cur = cont + piece
        fresh = False
    lines.append(cur)
    return lines


def wrap_call(indent: str, head: str, args: list, tail: str = "", limit: int = 120, align: bool = False) -> str:
    """Lay out ``head(args...)tail`` the way clang-format (repo style) does.

    The call stays on one line when it fits. Otherwise the arguments are
    packed up to the column limit, either on lines after a break behind "("
    (indented 4 more), or - with ``align`` - starting behind "(" and aligned
    to it when no line then overflows. A template head that does not fit
    itself is broken behind its first "<".
    """
    one = f"{indent}{head}({', '.join(args)}){tail}"
    if len(one) <= limit:
        return one
    opening = f"{indent}{head}("
    if "<" in head and len(opening if args else one) > limit:
        prefix, rest = head.split("<", 1)
        head = f"{prefix}<\n{indent}    {rest}"
        if not args:
            return f"{indent}{head}(){tail}"
        return "\n".join([f"{indent}{head}("] + _pack(indent + "    ", indent + "    ", args, tail, limit))
    if not args:
        return one
    if align:
        aligned = _pack(opening, " " * len(opening), args, tail, limit)
        if all(len(line) <= limit for line in aligned):
            return "\n".join(aligned)
    return "\n".join([opening] + _pack(indent + "    ", indent + "    ", args, tail, limit))


def wrap_assign(indent: str, lhs: str, rhs: str, limit: int = 120) -> str:
    """Lay out ``lhs = rhs;``; clang-format breaks after "=" when it is too long."""
    one = f"{indent}{lhs} = {rhs};"
    if len(one) <= limit:
        return one
    return f"{indent}{lhs} =\n{indent}    {rhs};"
