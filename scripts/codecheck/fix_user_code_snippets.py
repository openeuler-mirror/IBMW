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

"""Reformat the user_code snippets of the IBMW sample yaml files to the repository C++ style.

ibmw_gen copies each `user_code:` snippet of a *.ibmw.yaml verbatim between marker comments
(`IBMW: user code begin (...)` / `... end (...)`, `IBMW_RPC_..._BEGIN` / `..._END`). This script
generates every sample into a temporary directory, runs clang-format 18 (repo .clang-format) on each
generated C/C++ file, takes the formatted text between each marker pair, and writes it back into
the yaml snippet whose code matches that region (whitespace-insensitive). Only snippet text changes.

Usage: fix_user_code_snippets.py [--dry-run] [--repo DIR]
  Without --dry-run the sample yaml files are rewritten in place.
Environment: CLANG_FORMAT (clang-format 18, default: clang-format on PATH).
Exit status: 0 done, 2 clang-format 18 is not available, 3 the Python module yaml is missing.
"""
import argparse
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

import gen_format_check as gfc

BEGIN = re.compile(r"//\s*(IBMW: user code begin \(.*\)|IBMW_\w+_BEGIN)\s*$")
END = re.compile(r"//\s*(IBMW: user code end \(.*\)|IBMW_\w+_END)\s*$")


def regions(text):
    """Return the line lists between each user code begin/end marker pair."""
    lines = text.splitlines()
    found, start = [], None
    for index, line in enumerate(lines):
        if BEGIN.search(line):
            start = index
        elif END.search(line) and start is not None:
            found.append(lines[start + 1:index])
            start = None
    return found


def squash(lines):
    """Join lines and drop all whitespace."""
    return re.sub(r"\s+", "", "\n".join(lines))


def yaml_snippets(text):
    """Yield (start, end, indent, body_lines) for every `key: |` block scalar under user_code."""
    lines = text.splitlines(keepends=True)
    index = 0
    while index < len(lines):
        match = re.match(r"^(\s*)[\w.\-]+:\s*\|[-+]?\s*$", lines[index])
        if not match:
            index += 1
            continue
        key_indent = len(match.group(1))
        start = index + 1
        end = start
        while end < len(lines) and (not lines[end].strip() or
                                    len(lines[end]) - len(lines[end].lstrip()) > key_indent):
            end += 1
        while end > start and not lines[end - 1].strip():
            end -= 1
        body = [line.rstrip("\n") for line in lines[start:end]]
        indents = [len(line) - len(line.lstrip()) for line in body if line.strip()]
        if indents:
            yield start, end, min(indents), body
        index = end


def replacements_for(tool, repo, out):
    """Map squashed raw region text to the clang-formatted region lines of one generated tree."""
    replacements = {}
    for path in sorted(p for p in out.rglob("*") if gfc.is_cxx(p)):
        raw = path.read_text(encoding="utf-8")
        pretty = gfc.formatted(tool, repo, path).decode("utf-8")
        for old, new in zip(regions(raw), regions(pretty)):
            if old != new and squash(old) == squash(new) and any(line.strip() for line in new):
                replacements[squash(old)] = new
    return replacements


def rewrite(text, replacements):
    """Return (new_text, changed_snippet_count)."""
    lines = text.splitlines(keepends=True)
    changed = 0
    for start, end, indent, body in reversed(list(yaml_snippets(text))):
        new = replacements.get(squash(body))
        if new is None:
            continue
        base = min(len(line) - len(line.lstrip()) for line in new if line.strip())
        new_body = [(" " * indent + line[base:]).rstrip() if line.strip() else "" for line in new]
        if new_body != body:
            lines[start:end] = [line + "\n" for line in new_body]
            changed += 1
    return "".join(lines), changed


def main():
    """Command line entry point."""
    parser = argparse.ArgumentParser(description="Reformat the user_code snippets of the sample yaml files.")
    parser.add_argument("--dry-run", action="store_true", help="report, do not write")
    parser.add_argument("--repo", default=str(gfc.REPO), help="repository root (default: this checkout)")
    args = parser.parse_args()
    if gfc.yaml is None:
        print("fix_user_code_snippets: the Python module yaml is missing; install it with: pip install pyyaml",
              file=sys.stderr)
        return gfc.EXIT_MISSING_DEPENDENCY
    tool = gfc.clang_format_tool()
    if tool is None:
        return gfc.EXIT_MISSING_TOOL
    repo = pathlib.Path(args.repo).resolve()
    root = pathlib.Path(tempfile.mkdtemp(prefix="ucfix_"))
    changed_total = 0
    try:
        for sample_yaml in gfc.sample_yamls(repo, ""):
            text = sample_yaml.read_text(encoding="utf-8")
            if "user_code:" not in text:
                continue
            out = root / sample_yaml.relative_to(repo).parent / gfc.out_name(sample_yaml)
            subprocess.run([sys.executable, str(repo / "src/tools/ibmw_gen/ibmw_gen.py"), str(sample_yaml), "-o",
                            str(out), "--force"], capture_output=True, check=True, timeout=300)
            new_text, changed = rewrite(text, replacements_for(tool, repo, out))
            if changed:
                changed_total += changed
                print(f"{sample_yaml.relative_to(repo)}: {changed} snippet(s)")
                if not args.dry_run:
                    sample_yaml.write_text(new_text, encoding="utf-8")
    finally:
        shutil.rmtree(root, ignore_errors=True)
    print(f"snippets changed: {changed_total}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
