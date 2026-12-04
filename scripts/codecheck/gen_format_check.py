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

"""Check that ibmw_gen output is clang-format clean (repository .clang-format).

Every src/samples/cpp/*/*.ibmw.yaml and ibmw-template/ibmw_template.ibmw.yaml is
generated into a fresh temporary directory (the same command the drift test
uses), then each generated C/C++ file is compared with the output of
clang-format 18 using the repository .clang-format. Nothing in the work copy
is written.

Usage:
  gen_format_check.py                 summary: unformatted files and changed lines
  gen_format_check.py --diff          also print the unified diff of every file
  gen_format_check.py -k dds_rpc      only samples whose yaml path contains the text
  gen_format_check.py --keep DIR      keep the generated trees under DIR; a sample whose
                                      output directory already exists there fails instead
                                      of being overwritten
  gen_format_check.py --repo DIR      check another checkout (default: this one)
Environment: CLANG_FORMAT (clang-format 18, default: clang-format on PATH).
Exit status: 0 clean, 1 unformatted output or a generator failure,
2 clang-format 18 is not available, 3 the Python module yaml is missing,
4 the --keep directory cannot be created (for example, a file has that name).
"""
import argparse
import difflib
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

try:
    import yaml
except ImportError:
    yaml = None

EXIT_MISSING_TOOL = 2
EXIT_MISSING_DEPENDENCY = 3
EXIT_BAD_KEEP = 4
CXX_SUFFIXES = {".h", ".hpp", ".cc", ".cpp", ".c", ".inc"}
REPO = pathlib.Path(__file__).resolve().parents[2]


def clang_format_tool():
    """Return the clang-format 18 command (CLANG_FORMAT or PATH), or None after printing why it is unusable."""
    tool = os.environ.get("CLANG_FORMAT", "clang-format")
    resolved = shutil.which(tool)
    if resolved is None:
        print(f"{tool} not found; install clang-format 18 (pip install clang-format==18.1.8) or set CLANG_FORMAT",
              file=sys.stderr)
        return None
    version = subprocess.run([resolved, "--version"], capture_output=True, text=True, check=False).stdout
    if not re.search(r"version 18\.", version):
        print(f"need clang-format 18, got: {version.strip()}", file=sys.stderr)
        return None
    return resolved


def sample_yamls(repo, filter_text):
    """Return the sample yaml files whose path contains filter_text."""
    found = sorted((repo / "src/samples/cpp").glob("*/*.ibmw.yaml"))
    found.append(repo / "ibmw-template/ibmw_template.ibmw.yaml")
    return [y for y in found if not filter_text or filter_text in str(y)]


def out_name(sample_yaml):
    """Return the output directory name ibmw_gen uses for a sample."""
    name = yaml.safe_load(sample_yaml.read_text(encoding="utf-8"))["project"]["name"]
    if "ibmw-template" in sample_yaml.parts or name.endswith("_gen"):
        return name
    return f"{name}_gen"


def is_cxx(path):
    """Tell whether a generated file is C/C++ source."""
    return path.is_file() and (path.suffix in CXX_SUFFIXES or ".inc." in path.name)


def formatted(tool, repo, path):
    """Return the clang-format output for a file."""
    proc = subprocess.run(
        [tool, f"--style=file:{repo / '.clang-format'}", f"--assume-filename={path.name}"],
        input=path.read_bytes(), capture_output=True, check=True)
    return proc.stdout


def generate(repo, sample_yaml, out):
    """Run ibmw_gen for one sample into a new directory; return an error text or None.

    An existing output directory is never removed or overwritten: it may hold files
    this run did not create (for example an earlier --keep tree).
    """
    if out.exists() or out.is_symlink():
        return f"{out} already exists; refusing to overwrite it, choose a new or empty --keep directory"
    proc = subprocess.run(
        [sys.executable, str(repo / "src/tools/ibmw_gen/ibmw_gen.py"), str(sample_yaml), "-o", str(out), "--force"],
        capture_output=True, text=True, timeout=300, check=False)
    if proc.returncode == 0:
        return None
    return proc.stderr[-2000:] or f"ibmw_gen exited with status {proc.returncode}"


def compare(tool, repo, root, path, show_diff):
    """Return None for a clean file, else the number of lines clang-format would change."""
    before = path.read_bytes()
    after = formatted(tool, repo, path)
    if before == after:
        return None
    diff = list(difflib.unified_diff(
        before.decode(errors="replace").splitlines(), after.decode(errors="replace").splitlines(),
        f"generated/{path.relative_to(root)}", "clang-format", lineterm="", n=1))
    changed = sum(1 for line in diff if line[:1] in "+-" and line[:3] not in ("+++", "---"))
    print(f"UNFORMATTED {path.relative_to(root)} ({changed} changed lines)")
    if show_diff:
        print("\n".join(diff))
    return changed


def make_keep_dir(keep):
    """Create the --keep directory; print why and return False when that is not possible."""
    try:
        pathlib.Path(keep).mkdir(parents=True, exist_ok=True)
    except OSError as exc:
        print(f"gen_format_check: --keep {keep!r} is not a usable directory: {exc.strerror}", file=sys.stderr)
        return False
    return True


def main():
    """Command line entry point."""
    parser = argparse.ArgumentParser(description="Check that ibmw_gen output is clang-format clean.")
    parser.add_argument("--diff", action="store_true", help="print the unified diff of every file")
    parser.add_argument("-k", default="", help="only samples whose yaml path contains the text")
    parser.add_argument("--keep", help="keep the generated trees under DIR")
    parser.add_argument("--repo", default=str(REPO), help="repository root (default: this checkout)")
    args = parser.parse_args()
    if args.keep and not make_keep_dir(args.keep):
        return EXIT_BAD_KEEP
    if yaml is None:
        print("gen_format_check: the Python module yaml is missing; install it with: pip install pyyaml",
              file=sys.stderr)
        return EXIT_MISSING_DEPENDENCY
    tool = clang_format_tool()
    if tool is None:
        return EXIT_MISSING_TOOL
    repo = pathlib.Path(args.repo).resolve()

    root = pathlib.Path(args.keep) if args.keep else pathlib.Path(tempfile.mkdtemp(prefix="gen_fmt_"))
    total_files = bad_files = bad_lines = 0
    try:
        for sample_yaml in sample_yamls(repo, args.k):
            rel_yaml = sample_yaml.relative_to(repo)
            out = root / rel_yaml.parent / rel_yaml.name
            failed = generate(repo, sample_yaml, out)
            if failed is not None:
                print(f"GEN-FAIL {rel_yaml}\n{failed}")
                bad_files += 1
                continue
            generated = sorted(p for p in out.rglob("*") if is_cxx(p))
            if not generated:
                print(f"GEN-FAIL {rel_yaml}: no generated C/C++ files")
                bad_files += 1
            for path in generated:
                total_files += 1
                changed = compare(tool, repo, root, path, args.diff)
                if changed is not None:
                    bad_files += 1
                    bad_lines += changed
    finally:
        if not args.keep:
            shutil.rmtree(root, ignore_errors=True)
    print(f"SUMMARY generated_cxx_files={total_files} unformatted={bad_files} changed_lines={bad_lines}")
    return 1 if bad_files or not total_files else 0


if __name__ == "__main__":
    sys.exit(main())
