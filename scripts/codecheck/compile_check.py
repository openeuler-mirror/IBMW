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

"""Syntax-check C/C++ files with the flags of a configured build directory.

A source file is compiled with its own command from compile_commands.json.
A header is checked through up to N translation units that include it.
Only -fsyntax-only is run, so nothing in the build directory is written and
several callers can run at the same time. Files the build does not compile
are reported as NOT-BUILT; configure another build directory with the
matching options to check them.

Usage: compile_check.py --build-dir DIR [--repo DIR] [-n N] [--jobs J] FILE...
  FILE paths are relative to the repository root or absolute.
Exit status: 0 all checked files compile, 1 a file failed,
2 compile_commands.json was not found in the build directory.
"""
import argparse
import json
import os
import pathlib
import shlex
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

EXIT_NO_DATABASE = 2
HEADER_SUFFIXES = (".h", ".hpp", ".inc", ".ipp")
# Options whose file argument names an output; -o is only dropped in its separate form,
# because a joined "-o..." prefix also matches unrelated flags such as -objc options.
OUTPUT_OPTIONS = ("-o", "-MF", "-MT", "-MQ")
JOINED_OUTPUT_OPTIONS = ("-MF", "-MT", "-MQ")
REPO = str(pathlib.Path(__file__).resolve().parents[2])


def load(database):
    """Map each real source path to (directory, arguments)."""
    with open(database, encoding="utf-8") as handle:
        entries = json.load(handle)
    by_file = {}
    for entry in entries:
        args = entry.get("arguments") or shlex.split(entry["command"])
        by_file[os.path.realpath(os.path.join(entry["directory"], entry["file"]))] = (entry["directory"], args)
    return by_file


def syntax_cmd(args):
    """Turn a compile command into a -fsyntax-only command without outputs.

    Drops -c, -MD and -MMD, and -o, -MF, -MT and -MQ together with their file
    argument, written either separately (-MF dep.d) or joined (-MFdep.d).
    """
    out = []
    skip = False
    for arg in args:
        if skip:
            skip = False
            continue
        if arg in OUTPUT_OPTIONS:
            skip = True
            continue
        if arg in ("-c", "-MD", "-MMD") or arg.startswith(JOINED_OUTPUT_OPTIONS):
            continue
        out.append(arg)
    return out + ["-fsyntax-only"]


def includes(path, base):
    """Tell whether a source file includes a header with the given base name."""
    try:
        with open(path, encoding="utf-8", errors="replace") as handle:
            text = handle.read()
    except OSError:
        return False
    return base in text and ("/" + base + '"' in text or '"' + base + '"' in text or "/" + base + ">" in text)


def units_for_header(header, by_file, limit):
    """Return up to limit translation units that include the header."""
    base = os.path.basename(header)
    found = []
    for path in by_file:
        if includes(path, base):
            found.append(path)
            if len(found) >= limit:
                break
    return found


def plan(names, repo, by_file, limit):
    """Return (name, unit) jobs for the given files, printing the files that cannot be checked."""
    jobs = []
    for name in names:
        path = os.path.realpath(name if os.path.isabs(name) else os.path.join(repo, name))
        if path in by_file:
            jobs.append((name, path))
        elif path.endswith(HEADER_SUFFIXES) or ".inc." in path:
            units = units_for_header(path, by_file, limit)
            if not units:
                print(f"NO-TU  {name} (header not included by any built translation unit)")
            jobs.extend((name, unit) for unit in units)
        else:
            print(f"NOT-BUILT {name} (not in compile_commands.json for this configuration)")
    return jobs


def main():
    """Command line entry point."""
    parser = argparse.ArgumentParser(description="Syntax-check C/C++ files with the flags of a build directory.")
    parser.add_argument("--build-dir", required=True, help="configured build directory with compile_commands.json")
    parser.add_argument("--repo", default=REPO, help="repository root (default: this checkout)")
    parser.add_argument("-n", type=int, default=3, help="translation units per header (default 3)")
    parser.add_argument("--jobs", type=int, default=4, help="parallel compiler runs (default 4)")
    parser.add_argument("files", nargs="+")
    args = parser.parse_args()
    database = os.path.join(args.build_dir, "compile_commands.json")
    if not os.path.isfile(database):
        print(f"compile_check: {database} not found; configure the build with "
              "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", file=sys.stderr)
        return EXIT_NO_DATABASE
    by_file = load(database)
    jobs = plan(args.files, args.repo, by_file, args.n)

    def run(job):
        name, unit = job
        directory, unit_args = by_file[unit]
        proc = subprocess.run(syntax_cmd(unit_args), cwd=directory, capture_output=True, text=True, check=False)
        return name, unit, proc.returncode, proc.stderr

    failed = 0
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        for name, unit, code, err in pool.map(run, jobs):
            rel = os.path.relpath(unit, args.repo)
            if code == 0:
                print(f"OK     {name} via {rel}")
            else:
                failed += 1
                print(f"FAIL   {name} via {rel}\n{err[:4000]}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
