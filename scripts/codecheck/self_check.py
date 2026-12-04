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

"""Read-only contributor checks for the current checkout.

flake8 and pylint run as modules of the Python that runs this script; the shell
entry point self_check.sh uses the python3 first on PATH. Both report findings
on added lines only, except hard errors that make the whole file fail: flake8
E9, F63, F7 and F82 (syntax errors, invalid comparisons and statements,
undefined names), and pylint error and fatal messages other than the
environment-dependent import errors E0401 and E0611.
"""

import argparse
import functools
import importlib.metadata
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import NamedTuple

import apply_license_header as license_header
import changes
import fn_metrics

REPO = changes.REPO
HERE = Path(__file__).resolve().parent
PYTHON = [sys.executable, '-B']
DEFAULT_JOBS = 4
# Tried in order when --base is not given; the upstream branch only counts when it is a master or main branch.
BASE_CANDIDATES = ('@{upstream}', 'origin/master', 'master', 'main')
TARGET_BRANCHES = ('master', 'main')
FLAKE8_OPTIONS = ('--max-line-length=120', '--jobs=1', '--format=%(row)d:%(col)d:%(code)s: %(text)s')
FLAKE8_MESSAGE = re.compile(r'^(\d+):\d+:([A-Z]+\d+):')
# flake8 codes that fail the whole file: syntax errors, invalid comparisons and statements, undefined names.
FLAKE8_HARD = ('E9', 'F63', 'F7', 'F82')
# Full pylint at 120 columns. duplicate-code is disabled because it compares files with
# each other, which a per-file run cannot judge; no other message is disabled.
PYLINT_OPTIONS = ('--max-line-length=120', '--persistent=n', '--jobs=1', '--score=n',
                  '--disable=duplicate-code', '--msg-template={line}:{msg_id}:{symbol}: {msg}')
PYLINT_MESSAGE = re.compile(r'^(\d+):(([A-Z])\d+):')
# Import errors depend on the installed packages, so they count on added lines only.
PYLINT_ENVIRONMENT = ('E0401', 'E0611')
# pylint exit status bits for a fatal message and for a usage error.
PYLINT_FATAL_OR_USAGE = 1 | 32
TIMEOUT = 600
TIMED_OUT = 124
CLANG_HINT = 'pip install {name}==18.1.8 into the python3 on PATH, or a distribution package'


class Scope(NamedTuple):
    """The change under check: base commit, changed files and added lines."""

    base: str
    files: list
    added: dict
    new_files: list
    old_paths: dict


def run(*args):
    """Run a check without changing the calling shell or repository; a timeout is a failed run."""
    try:
        return subprocess.run(args, cwd=REPO, capture_output=True, text=True,
                              errors='replace', check=False, timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        return subprocess.CompletedProcess(args, TIMED_OUT, '', f'timed out after {TIMEOUT} s')


def indent(text):
    """Indent every line of a possibly multi-line diagnostic."""
    return '\n'.join('  ' + line for line in str(text).splitlines() or [''])


class Report:
    """Print a status for each check and aggregate failures and skips."""

    def __init__(self):
        self.counts = {'PASS': 0, 'FAIL': 0, 'SKIP': 0}

    def record(self, state, name, count, detail=''):
        """Report a finding count, or a checked/skipped item count."""
        self.counts[state] += 1
        print(f'{state} {name} ({count})' + (f': {detail}' if detail else ''), flush=True)

    def findings(self, name, issues, checked):
        """Report individual findings, or a pass for exercised checks."""
        if issues:
            self.record('FAIL', name, len(issues))
            for issue in issues:
                print(indent(issue), flush=True)
        elif checked:
            self.record('PASS', name, checked)
        else:
            self.record('SKIP', name, 0, 'no applicable inputs')

    def command(self, name, proc, success_count=1, failure_pattern=None):
        """Report a subprocess failure even if it emitted no diagnostics."""
        output = '\n'.join(part.strip() for part in (proc.stdout, proc.stderr) if part.strip())
        if output:
            print(indent(output), flush=True)
        count = len(re.findall(failure_pattern, output, re.M)) if failure_pattern else 1
        self.record('FAIL' if proc.returncode else 'PASS', name,
                    max(1, count) if proc.returncode else success_count)


def parallel(jobs, function, paths):
    """Bound concurrent per-file checks and preserve path order."""
    with ThreadPoolExecutor(max_workers=jobs) as pool:
        return [item for group in pool.map(function, paths) for item in group]


def clang_tool(name, variable):
    """Resolve the versioned executable, allowing an explicit override."""
    override = os.environ.get(variable)
    tool = shutil.which(override) if override else shutil.which(f'{name}-18') or shutil.which(name)
    if not tool:
        raise RuntimeError(f'{name} 18 not found; ' + CLANG_HINT.format(name=name) + f', or set {variable}')
    version = run(tool, '--version')
    if version.returncode or not re.search(r'\bversion 18\.', version.stdout):
        raise RuntimeError(f'{name} 18 required; got {version.stdout.strip() or version.stderr.strip()}; '
                           + CLANG_HINT.format(name=name) + f', or set {variable}')
    return os.path.abspath(tool)


def check_license(report, files):
    """Require the canonical header for supported, non-exempt files."""
    issues, checked = [], 0
    for path in files:
        if license_header.is_excluded(path):
            continue
        with (REPO / path).open('rb') as handle:
            prefix = handle.read(8192)
        if not license_header.style_for(path, prefix.decode(errors='replace')):
            continue
        checked += 1
        result = license_header.fix_file(REPO / path, path, True)
        if result is not None:
            issues.append(f'{path!r}: ' + ('license header differs' if result == 'changed' else 'cannot check header'))
    report.findings('license', issues, checked)


def check_cxx(report, files, jobs):
    """Check actual formatting and per-function metrics of changed C/C++ files."""
    if not files:
        for name in ('clang-format', 'function-metrics'):
            report.findings(name, [], 0)
        return

    def format_file(path):
        proc = run(tool, '--dry-run', '--Werror', f'--style=file:{REPO / ".clang-format"}', str(REPO / path))
        return [f'{path!r}: {proc.stderr.strip() or proc.stdout.strip()}'] if proc.returncode else []

    try:
        tool = clang_tool('clang-format', 'CLANG_FORMAT')
        report.findings('clang-format', parallel(jobs, format_file, files), len(files))
    except (RuntimeError, OSError, subprocess.SubprocessError) as exc:
        report.findings('clang-format', [str(exc)], 0)
    if fn_metrics.lizard is None:
        report.findings('function-metrics', ['install Python dependency lizard'], 0)
        return
    issues = []
    for path in files:
        for line, function, metric, value, cap in fn_metrics.file_violations(REPO, path):
            issues.append(f'{path!r}:{line}: {function} {metric}={value} (limit {cap})')
    report.findings('function-metrics', issues, len(files))


def flake8_file(path, added):
    """Return flake8 hard errors anywhere in the file and other findings on added lines."""
    proc = run(*PYTHON, '-m', 'flake8', *FLAKE8_OPTIONS, str(REPO / path))
    lines = added.get(path, {})
    issues = []
    for text in proc.stdout.splitlines():
        match = FLAKE8_MESSAGE.match(text)
        if match and (match.group(2).startswith(FLAKE8_HARD) or int(match.group(1)) in lines):
            issues.append(f'{path!r}:{text}')
    if not issues and proc.returncode and not any(FLAKE8_MESSAGE.match(t) for t in proc.stdout.splitlines()):
        issues.append(f'{path!r}: flake8 failed ({proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}')
    return issues


@functools.lru_cache(maxsize=None)
def pylint_source_roots():
    """Let pylint 3 or later resolve the packages under tools/ (for example mw_perf_collect)."""
    try:
        major = int(importlib.metadata.version('pylint').split('.', 1)[0])
    except (importlib.metadata.PackageNotFoundError, ValueError):
        return ()
    return (f'--source-roots={REPO / "tools"}',) if major >= 3 and (REPO / 'tools').is_dir() else ()


def pylint_file(path, added):
    """Return pylint errors anywhere in the file (except import errors) and other messages on added lines."""
    proc = run(*PYTHON, '-m', 'pylint', *PYLINT_OPTIONS, *pylint_source_roots(), str(REPO / path))
    lines = added.get(path, {})
    issues = []
    for text in proc.stdout.splitlines():
        match = PYLINT_MESSAGE.match(text)
        if not match:
            continue
        file_wide = match.group(3) in 'EF' and match.group(2) not in PYLINT_ENVIRONMENT
        if file_wide or int(match.group(1)) in lines:
            issues.append(f'{path!r}:{text}')
    if not issues and (proc.returncode & PYLINT_FATAL_OR_USAGE or proc.returncode == TIMED_OUT):
        issues.append(f'{path!r}: pylint failed ({proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}')
    return issues


def check_python(report, files, added, jobs):
    """Lint changed Python files using the active Python environment."""
    for module, function in (('flake8', flake8_file), ('pylint', pylint_file)):
        if not files:
            report.findings(module, [], 0)
        elif importlib.util.find_spec(module) is None:
            report.findings(module, [f'install Python dependency {module}'], 0)
        else:
            report.findings(module, parallel(jobs, functools.partial(function, added=added), files), len(files))


def check_generator(report, paths):
    """Regenerate representative outputs only for generator-related changes."""
    if not any(p.startswith(('src/tools/ibmw_gen/', 'ibmw-template/')) or p.endswith('.ibmw.yaml')
               or p == '.clang-format' for p in paths):
        report.record('SKIP', 'generator', 0, 'no generator inputs changed')
        return
    try:
        tool = clang_tool('clang-format', 'CLANG_FORMAT')
        os.environ['CLANG_FORMAT'] = tool
        proc = run(*PYTHON, str(HERE / 'gen_format_check.py'))
        report.command('generator', proc, failure_pattern=r'^(?:GEN-FAIL|UNFORMATTED) ')
    except (RuntimeError, OSError, subprocess.SubprocessError) as exc:
        report.findings('generator', [str(exc)], 0)


def tidy_unit(tool, build, unit, scope, generated):
    """Return the naming findings of one translation unit on added lines outside generator output."""
    proc = run(tool, f'--config-file={HERE / "clang-tidy-naming.yaml"}', '-p', str(build),
               '--header-filter=.*', '--use-color=false', unit)
    if proc.returncode == TIMED_OUT:
        return [f'{unit!r}: clang-tidy {proc.stderr}']
    if proc.returncode:
        return [f'{unit!r}: clang-tidy failed ({proc.returncode})\n{proc.stderr}{proc.stdout}']
    found = changes.naming_findings((proc.stdout + '\n' + proc.stderr).splitlines(),
                                    scope.added, scope.base, scope.old_paths)
    return [finding for finding in found if not finding.startswith(generated)]


def check_naming(report, build, files, scope):
    """Run clang-tidy on available units; filter to newly introduced identifiers outside generator output."""
    added = scope.added
    generated = changes.generated_prefixes()
    skipped = [p for p in files if added.get(p) and p.startswith(generated)]
    if skipped:
        report.record('SKIP', 'naming generated', len(skipped), 'generator output is not checked: '
                      + ', '.join(map(repr, skipped)))
    paths = [p for p in files if added.get(p) and not p.startswith(generated)]
    if not paths or build is None:
        report.record('SKIP', 'naming', len(paths), 'supply --build-dir' if paths else 'no added C/C++ lines')
        return
    database = build / 'compile_commands.json'
    if not database.is_file():
        report.findings('naming', [f'{str(database)!r} not found: configure the build with '
                                   '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON and pass that directory as --build-dir'], 0)
        return
    try:
        units, missing = changes.tidy_selection(build, paths)
        if missing:
            report.record('SKIP', 'naming coverage', len(missing), ', '.join(map(repr, missing)))
        if not units:
            report.record('SKIP', 'naming', 0, 'no matching translation units')
            return
        tool = clang_tool('clang-tidy', 'CLANG_TIDY')
        issues = [issue for unit in units for issue in tidy_unit(tool, build, unit, scope, generated)]
        report.findings('naming', list(dict.fromkeys(issues)), len(units))
    except (OSError, RuntimeError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        report.findings('naming', [str(exc)], 0)


def check_commits(report, base):
    """Validate the existing message hook in branch commits, and the author sign-off in non-merge commits."""
    commits = changes.git('rev-list', f'{base}..HEAD').splitlines()
    merges = set(changes.git('rev-list', '--merges', f'{base}..HEAD').splitlines())
    messages, signoffs = [], []
    with tempfile.TemporaryDirectory(prefix='ibmw-self-check-') as directory:
        path = Path(directory) / 'message'
        for commit in commits:
            author, message = changes.git('show', '-s', '--format=%an <%ae>%x00%B', commit).split('\0', 1)
            path.write_text(message, encoding='utf-8')
            proc = run(*PYTHON, str(REPO / 'githooks/commit-msg'), str(path))
            if proc.returncode:
                messages.append(f'{commit[:12]}: {proc.stderr.strip()}')
            if commit in merges:
                continue
            trailers = run('git', 'show', '-s', '--format=%(trailers:key=Signed-off-by,valueonly,unfold)', commit)
            signers = {v.strip().casefold() for v in trailers.stdout.splitlines()}
            if trailers.returncode or author.casefold() not in signers:
                signoffs.append(f'{commit[:12]}: missing Signed-off-by trailer matching the author')
    report.findings('commit-message', messages, len(commits))
    report.findings('sign-off', signoffs, len(commits) - len(merges))


def govern(report, base):
    """Check docs, and release hygiene of the staged tree as githooks/pre-commit does."""
    script = REPO / 'scripts/check_docs_governance.py'
    for name, flags in (('docs', ('--check',)), ('docs-deletions', ('--check-deletions', base))):
        proc = run(*PYTHON, str(script), '--repo-root', str(REPO), *flags)
        report.command(name, proc, failure_pattern=r'^ERROR:')
    staged = len(changes.git_z('ls-files', '--cached', '-z'))
    with tempfile.TemporaryDirectory(prefix='ibmw-hygiene-') as directory:
        # The work tree holds ignored build and tool output; check what would be committed.
        proc = run('git', 'checkout-index', '--all', f'--prefix={directory}{os.sep}')
        if proc.returncode:
            report.command('release-hygiene', proc)
            return
        proc = run(*PYTHON, str(REPO / 'scripts/check_release_hygiene.py'), '--repo-root', directory)
        report.command('release-hygiene', proc, success_count=staged, failure_pattern=r'^ERROR:')


def default_base():
    """Return (name, branch) of the base: a master/main upstream, else origin/master, master, main."""
    for candidate in BASE_CANDIDATES:
        if not changes.git('rev-parse', '--verify', '-q', f'{candidate}^{{commit}}', check=False).strip():
            continue
        if candidate != '@{upstream}':
            return candidate, candidate
        # After "git push -u" the upstream is the branch itself; only a target branch is a useful base.
        branch = changes.git('rev-parse', '--abbrev-ref', '--symbolic-full-name', candidate, check=False).strip()
        if branch.rsplit('/', 1)[-1] in TARGET_BRANCHES:
            return candidate, branch
    raise RuntimeError('no base found (' + ', '.join(BASE_CANDIDATES) + '); pass --base REF')


def main():
    """Resolve scope, run the applicable checks, and propagate aggregate failure."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base', help='comparison ref, using its merge base with HEAD (default: the upstream '
                        'branch if it is a master or main branch, else origin/master, else master, else main)')
    parser.add_argument('--all', action='store_true', help='check all tracked and non-ignored untracked files')
    parser.add_argument('--jobs', type=int, choices=range(1, DEFAULT_JOBS + 1), default=DEFAULT_JOBS,
                        help=f'parallel file checks (default: {DEFAULT_JOBS})')
    parser.add_argument('--build-dir', type=Path, help='configured directory with compile_commands.json for naming')
    args = parser.parse_args()
    # Paths that are not valid UTF-8 are printed with escapes instead of stopping the run.
    sys.stdout.reconfigure(errors='backslashreplace')
    report = Report()
    try:
        name, branch = (args.base, args.base) if args.base else default_base()
        ref = changes.git('rev-parse', '--verify', '--end-of-options', f'{name}^{{commit}}').strip()
        base = changes.git('merge-base', ref, 'HEAD').strip()
        scope = Scope(base, *changes.collect(base, args.all))
        print(f'Scope: base={branch} commit={ref} merge-base={base} files={len(scope.files)} '
              f'added_lines={sum(map(len, scope.added.values()))} jobs={args.jobs}', flush=True)
        check_license(report, scope.files)
        cxx = [p for p in scope.files if changes.is_cxx(p)]
        check_cxx(report, cxx, args.jobs)
        check_python(report, [p for p in scope.files if p.endswith('.py')], scope.added, args.jobs)
        for detector, issues in changes.detect(scope.added, scope.new_files).items():
            inputs = scope.new_files if detector == 'new-cc-hpp-files' else scope.added
            report.findings(detector, issues, sum(1 for p in inputs if changes.applies(detector, p)))
        check_generator(report, set(scope.files) | set(changes.name_status(base)))
        check_naming(report, args.build_dir.resolve() if args.build_dir else None, cxx,
                     scope._replace(base='' if args.all else base))
        check_commits(report, base)
        govern(report, base)
    except (RuntimeError, OSError, ValueError, subprocess.SubprocessError) as exc:
        report.findings('runner', [str(exc)], 0)
    print('SUMMARY ' + ' '.join(f'{key}={value}' for key, value in report.counts.items()), flush=True)
    return int(bool(report.counts['FAIL']))


if __name__ == '__main__':
    sys.exit(main())
