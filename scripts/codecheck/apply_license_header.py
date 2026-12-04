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

"""Put the Apache-2.0 file header on every tracked text file of an IBMW checkout.

Old header lines (copyright, "All rights reserved.", Mulan PSL, earlier Apache
text) at the top of a file are replaced; a shebang, coding line or XML
declaration stays first. Files listed in EXCLUDE are left alone and must be
covered by a filter in OAT.xml instead.

Usage: apply_license_header.py [--repo DIR] [--write] [PATH...]
  --repo DIR  repository root (default: this checkout); a bare first argument
              that is a directory is also taken as the repository, as before
  --write     rewrite the files; without it nothing is written and the files
              that would change are listed (--check is accepted for the same)
  PATH...     files relative to the repository (default: all tracked files)
Exit status: 0 clean or fixed with --write, 1 without --write when a file would change.
"""
import argparse
import fnmatch
import os
import pathlib
import re
import subprocess
import sys

COPYRIGHT = ("Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & "
             "openharmony-robot sig_RoboFrame.")
LICENSE_LINES = [
    'Licensed under the Apache License, Version 2.0 (the "License");',
    "you may not use this file except in compliance with the License.",
    "You may obtain a copy of the License at",
    "",
    "    http://www.apache.org/licenses/LICENSE-2.0",
    "",
    "Unless required by applicable law or agreed to in writing, software",
    'distributed under the License is distributed on an "AS IS" BASIS,',
    "WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.",
    "See the License for the specific language governing permissions and",
    "limitations under the License.",
]
BODY = [COPYRIGHT] + LICENSE_LINES

# Not given a header; each pattern needs a matching filter in OAT.xml.
EXCLUDE = [
    "LICENSE", "NOTICE", "VERSION", ".gitignore", ".gitattributes", ".editorconfig",
    "*.md", "*.json", "*.jsonl", "*.golden", "*.mcap", "*.db3", "*.lz4", "*.patch", "*.diff",
    "*.html", "*.info", "*/MANIFEST.in", "scripts/baseline_red_lines.txt",
    "selfdev/coro/test/dso/dso_module.map",
]


def block_style(lines):
    """C block comment."""
    return ["/*"] + [(" * " + line).rstrip() for line in lines] + [" */"]


def hash_style(lines):
    """`#` line comments."""
    return [("# " + line).rstrip() for line in lines]


def slash_style(lines):
    """`//` line comments."""
    return [("// " + line).rstrip() for line in lines]


def xml_style(lines):
    """XML comment."""
    return ["<!--"] + [("    " + line).rstrip() for line in lines] + ["-->"]


def jinja_style(lines):
    """Jinja comment, not copied into the rendered output."""
    return ["{#"] + [("  " + line).rstrip() for line in lines] + ["-#}"]


STYLE_BY_SUFFIX = {
    ".h": block_style, ".hh": block_style, ".hpp": block_style, ".hxx": block_style, ".c": block_style,
    ".cc": block_style, ".cpp": block_style, ".cxx": block_style, ".inc": block_style, ".ipp": block_style,
    ".idl": block_style, ".map": block_style,
    ".js": block_style, ".stg": slash_style,
    ".py": hash_style, ".sh": hash_style, ".bash": hash_style, ".yaml": hash_style, ".yml": hash_style,
    ".cmake": hash_style, ".txt": hash_style, ".msg": hash_style, ".srv": hash_style, ".action": hash_style,
    ".spec": hash_style, ".cfg": hash_style, ".toml": hash_style, ".ini": hash_style,
    ".xml": xml_style, ".launch": xml_style,
    ".jinja2": jinja_style, ".j2": jinja_style,
}

OLD_HEADER = re.compile(
    r"copyright|all rights reserved|mulan|licensed under|apache license|"
    r"you may not use this file|you may obtain a copy|licenses/license-2\.0|"
    r"unless required by applicable law|distributed under the license|"
    r"without warranties or conditions|see the license for the specific|"
    r"limitations under the license|you can use this software according|"
    r"see the mulan|license\.coscl|http://license\.coscl",
    re.I)
COMMENT_LINE = re.compile(r"^\s*(//|#(?!include|define|if|endif|else|elif|pragma|undef|error)|/\*|\*|<!--|\{#)")
COMMENT_ONLY = re.compile(r"^\s*(//+|#+|/\*+|\*+/?|\*/|<!--|-->|\{#-?|-?#\}|REM)?\s*$")


def style_for(path, text=""):
    """Return the comment style for a file, or None if it gets no header."""
    name = os.path.basename(path)
    if name == ".clang-format" or text.startswith("#!"):
        return hash_style
    if name.endswith(".in"):
        name = name[:-3]
    if name == "CMakeLists.txt":
        return hash_style
    _, suffix = os.path.splitext(name)
    if suffix in STYLE_BY_SUFFIX:
        return STYLE_BY_SUFFIX[suffix]
    return None


def is_excluded(path):
    """Tell whether a file is excluded from the header."""
    return any(fnmatch.fnmatch(path, pat) or fnmatch.fnmatch(os.path.basename(path), pat) for pat in EXCLUDE)


def strip_old_header(lines):
    """Drop the old header from the leading comment area; keep other leading comments."""
    start = None
    for idx, text in enumerate(lines[:20]):
        if OLD_HEADER.search(text):
            start = idx
            break
        if text.strip() and not COMMENT_LINE.match(text):
            break
    if start is None:
        return lines
    prefix = [text for text in lines[:start] if text.strip()]
    i = start
    while i < len(lines):
        text = lines[i]
        if OLD_HEADER.search(text) or (COMMENT_ONLY.match(text) and text.strip()):
            # Header text, or a separator such as "//", "#", " *" or "*/" inside it.
            i += 1
        else:
            break
    removed = "\n".join(lines[start:i])
    rest = lines[i:]
    # A block comment opened by the old header and closed later must not be left dangling.
    while rest and rest[0].strip() in ("*/", "*", "-->", "#}"):
        removed += "\n" + rest[0]
        rest = rest[1:]
    if removed.count("/*") > removed.count("*/"):
        rest = ["/*"] + rest
    while rest and not rest[0].strip():
        rest = rest[1:]
    if prefix:
        rest = prefix + ([""] if rest else []) + rest
    return rest


def leading_keep(lines, style):
    """Lines that must stay above the header (shebang, coding, XML declarations, jinja whitespace control)."""
    keep = []
    i = 0
    while i < len(lines):
        text = lines[i]
        if (i == 0 and text.startswith("#!")) or re.match(r"#.*-\*-.*coding", text) or \
                (style is xml_style and text.startswith("<?")):
            keep.append(text)
            i += 1
        else:
            break
    return keep, lines[i:]


def render(path, text):
    """Return the text with the current header."""
    style = style_for(path, text)
    lines = text.split("\n")
    keep, rest = leading_keep(lines, style)
    header = style(BODY)
    if rest[:len(header)] == header:
        return text
    # The old header may sit right after a preserved line or after a jinja comment.
    rest = strip_old_header(rest)
    if style is block_style and rest and rest[0].startswith("/*") and OLD_HEADER.search(rest[0]):
        rest = strip_old_header(rest)
    while rest and rest[0].strip() == "" and len(rest) > 1:
        rest = rest[1:]
    out = keep + header
    if rest and rest != [""]:
        out += [""] + rest
    else:
        out += [""]
    return "\n".join(out)


def tracked(repo):
    """Return the tracked files of the repository."""
    out = subprocess.check_output(["git", "-C", repo, "ls-files", "-z"])
    return [p for p in out.decode().split("\0") if p]


def parse_args(argv):
    """Parse the command line; keep the old positional REPO form working."""
    parser = argparse.ArgumentParser(description="Put the Apache-2.0 header on source files.")
    parser.add_argument("--repo", help="repository root (default: this checkout)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--write", action="store_true", help="rewrite the files that need the header")
    mode.add_argument("--check", action="store_true", help="only list the files that would change (the default)")
    parser.add_argument("paths", nargs="*", help="files relative to the repository (default: all tracked files)")
    args = parser.parse_args(argv)
    if args.repo is None:
        if args.paths and os.path.isdir(args.paths[0]):
            args.repo = args.paths.pop(0)
        else:
            args.repo = str(pathlib.Path(__file__).resolve().parents[2])
    return args


def fix_file(full, path, check):
    """Return "changed", "skipped" or None for one file; write the new header unless check is set."""
    if not os.path.isfile(full) or os.path.islink(full) or is_excluded(path):
        return None
    try:
        with open(full, encoding="utf-8") as handle:
            text = handle.read()
    except UnicodeDecodeError:
        return "skipped"
    if style_for(path, text) is None:
        return "skipped"
    new = render(path, text)
    if new == text:
        return None
    if not check:
        mode = os.stat(full).st_mode
        with open(full, "w", encoding="utf-8", newline="") as handle:
            handle.write(new)
        os.chmod(full, mode)
    return "changed"


def main():
    """Command line entry point."""
    args = parse_args(sys.argv[1:])
    repo = args.repo
    paths = args.paths or tracked(repo)
    changed, skipped = [], []
    for path in paths:
        result = fix_file(os.path.join(repo, path), path, not args.write)
        if result == "changed":
            changed.append(path)
        elif result == "skipped":
            skipped.append(path)
    for path in skipped:
        print(f"no header style: {path}", file=sys.stderr)
    print(f"{'changed' if args.write else 'would change'} {len(changed)} files", file=sys.stderr)
    if not args.write:
        for path in changed:
            print(path)
    return 1 if (changed and not args.write) else 0


if __name__ == "__main__":
    sys.exit(main())
