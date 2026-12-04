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

"""Report C/C++ functions and files that exceed the CI size limits.

Limits used by the CI code check:
  function: more than 50 lines without blanks and comments, nesting depth more than 4
            (if/else if/for/switch/do/while/try/catch; lambdas count), cyclomatic complexity
            more than 20 (lizard CCN plus the number of `else` keywords, as the CI counts else);
  file:     source file more than 2000 code lines, header more than 500 code lines.
Measured with lizard, so numbers are close to, not identical with, the CI.

Usage: fn_metrics.py [--repo DIR] [--summary] [PATH_PREFIX...]   (prefixes relative to the repo)
Files are the tracked and untracked (not ignored) files of the repository.
Output: one TSV line per violation: file, line, function, metric, value, limit.
Exit status: 0 clean, 1 violations found, 3 lizard is not installed.
"""
import argparse
import pathlib
import re
import subprocess
import sys

try:
    import lizard
    from lizard_ext.lizardns import LizardExtension as NestedStructures
except ImportError:
    lizard = None
    NestedStructures = None

EXIT_MISSING_DEPENDENCY = 3
MAX_NLOC = 50
MAX_DEPTH = 4
MAX_CCN = 20
MAX_SOURCE = 2000
MAX_HEADER = 500
SUFFIXES = (".cpp", ".cc", ".c", ".h", ".hpp", ".inc")
ELSE = re.compile(r"\belse\b")
EXCLUDE = ("third_party/", "/third_party/", "build-ci/")


def default_repo():
    """Return the repository that contains this script."""
    return pathlib.Path(__file__).resolve().parents[2]


def repo_files(repo, prefixes):
    """Yield C/C++ files of the repository that start with one of the prefixes (all files if none)."""
    out = subprocess.run(["git", "-C", str(repo), "ls-files", "--cached", "--others", "--exclude-standard"],
                         capture_output=True, text=True, check=True).stdout
    for name in sorted(set(out.splitlines())):
        if not (name.endswith(SUFFIXES) or ".inc." in name):
            continue
        if any(part in name for part in EXCLUDE):
            continue
        if prefixes and not any(name.startswith(prefix) for prefix in prefixes):
            continue
        if (repo / name).is_file():
            yield name


def strip_comments(text):
    """Remove C and C++ comments."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def file_violations(repo, name):
    """Return (line, function, metric, value, limit) tuples for one file."""
    text = (repo / name).read_text(encoding="utf-8", errors="replace")
    info = lizard.FileAnalyzer(lizard.get_extensions([NestedStructures()])).analyze_source_code(name, text)
    lines = text.splitlines()
    found = []
    limit = MAX_HEADER if name.endswith((".h", ".hpp")) else MAX_SOURCE
    if info.nloc > limit:
        found.append((1, "-", "file_nloc", info.nloc, limit))
    for func in info.function_list:
        body = strip_comments("\n".join(lines[func.start_line - 1:func.end_line]))
        ccn = func.cyclomatic_complexity + len(ELSE.findall(body))
        depth = getattr(func, "max_nested_structures", 0) + 1
        for metric, value, cap in (("nloc", func.nloc, MAX_NLOC), ("depth", depth, MAX_DEPTH), ("ccn", ccn, MAX_CCN)):
            if value > cap:
                found.append((func.start_line, func.long_name[:120], metric, value, cap))
    return found


def main():
    """Command line entry point."""
    parser = argparse.ArgumentParser(description="Report C/C++ functions and files over the CI size limits.")
    parser.add_argument("--repo", default=str(default_repo()), help="repository root (default: this checkout)")
    parser.add_argument("--summary", action="store_true", help="print per-metric counts on stderr")
    parser.add_argument("prefixes", nargs="*", help="path prefixes relative to the repository")
    args = parser.parse_args()
    if lizard is None:
        print("fn_metrics: the Python module lizard is missing; install it with: pip install lizard", file=sys.stderr)
        return EXIT_MISSING_DEPENDENCY
    repo = pathlib.Path(args.repo).resolve()
    counts = {}
    for name in repo_files(repo, args.prefixes):
        for line, function, metric, value, cap in file_violations(repo, name):
            counts[metric] = counts.get(metric, 0) + 1
            print(f"{name}\t{line}\t{function}\t{metric}\t{value}\t{cap}")
    if args.summary:
        print("SUMMARY " + " ".join(f"{k}={v}" for k, v in sorted(counts.items())), file=sys.stderr)
    return 1 if counts else 0


if __name__ == "__main__":
    sys.exit(main())
