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

"""End-to-end contributor self-check fixtures in disposable repositories.

Run with: python3 -m unittest scripts/tests/test_self_check.py
Tests that need clang-format 18, clang-tidy 18, flake8, pylint or lizard are
skipped with the reason when the tool is not available to the python3 on PATH.
"""

import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CODECHECK = ROOT / 'scripts/codecheck'
HEADER = Path(__file__).read_text(encoding='utf-8').splitlines()[1:13]
CXX_HEADER = '/*\n' + '\n'.join((' *' + line[1:]).rstrip() for line in HEADER) + '\n */\n\n'
PY_HEADER = '\n'.join(HEADER) + '\n\n'


def load_script(name):
    """Import a codecheck script by path without writing bytecode next to it."""
    sys.dont_write_bytecode = True
    if str(CODECHECK) not in sys.path:
        sys.path.insert(0, str(CODECHECK))
    spec = importlib.util.spec_from_file_location(name, CODECHECK / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def missing_modules(*names):
    """Return the modules that the python3 on PATH cannot import, as self_check.sh would run it."""
    python = shutil.which('python3')
    if python is None:
        return list(names)
    return [name for name in names
            if subprocess.run([python, '-c', f'import {name}'], capture_output=True, check=False).returncode]


def clang18(name, variable):
    """Tell whether the self-check finds version 18 of a clang tool."""
    tool = shutil.which(os.environ.get(variable) or '') or shutil.which(f'{name}-18') or shutil.which(name)
    if tool is None:
        return False
    proc = subprocess.run([tool, '--version'], capture_output=True, text=True, check=False)
    return re.search(r'\bversion 18\.', proc.stdout) is not None


def requires(*tools):
    """Skip a test, with the reason, when a tool it needs is missing."""
    missing = missing_modules(*[t for t in tools if not t.startswith('clang')])
    missing += [t for t in tools if t == 'clang-format' and not clang18(t, 'CLANG_FORMAT')]
    missing += [t for t in tools if t == 'clang-tidy' and not clang18(t, 'CLANG_TIDY')]
    return unittest.skipIf(missing, 'needs ' + ', '.join(missing))


class FixtureRepo(unittest.TestCase):
    """A disposable checkout with the self-check scripts and a baseline commit."""

    def setUp(self):
        directory = tempfile.mkdtemp(prefix='ibmw self check ')
        self.addCleanup(shutil.rmtree, directory)
        self.repo = Path(directory) / 'checkout with spaces'
        self.repo.mkdir()
        self.env = dict(os.environ, GIT_CONFIG_NOSYSTEM='1', GIT_CONFIG_GLOBAL=os.devnull,
                        GIT_OPTIONAL_LOCKS='0', PYTHONDONTWRITEBYTECODE='1')
        self.git('init', '-q')
        self.git('config', 'user.name', 'Fixture Author')
        self.git('config', 'user.email', 'fixture@example.test')
        shutil.copytree(CODECHECK, self.repo / 'scripts/codecheck', ignore=shutil.ignore_patterns('__pycache__'))
        for name in ('check_docs_governance.py', 'check_release_hygiene.py', '.clang-format', 'githooks/commit-msg'):
            path = Path(name) if '/' in name or name.startswith('.') else Path('scripts') / name
            self.repo.joinpath(path).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, self.repo / path)
        governance = runpy.run_path(str(ROOT / 'scripts/check_docs_governance.py'))
        for name in governance['REQUIRED_DOCUMENTS']:
            self.write(name, 'Fixture content.\n')
        self.write('.gitignore', 'scratch/\n')
        self.write('existing file.cpp', CXX_HEADER + '// ' + 'TO' + 'DO kept in the baseline.\n')
        self.git('add', '.')
        self.git('commit', '-qm', 'test(fixtures): create baseline')
        self.git('branch', 'baseline')

    def git(self, *args):
        """Run Git in the disposable checkout."""
        return subprocess.check_output(['git', *args], cwd=self.repo, env=self.env)

    def write(self, name, text):
        """Write a fixture file with its literal path."""
        path = self.repo / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding='utf-8')

    def commit_baseline(self, message):
        """Commit everything and move the baseline branch to the new commit."""
        self.git('add', '-A')
        self.git('commit', '-qm', message)
        self.git('branch', '-f', 'baseline')

    def entry(self, *args, base='baseline', env=None):
        """Invoke from outside the checkout and confirm the index/work tree are unchanged."""
        before = self.git('status', '--porcelain=v1', '-z', '--untracked-files=all')
        index = (self.repo / '.git/index').read_bytes()
        paths = self.git('ls-files', '-zco', '--exclude-standard').split(b'\0')
        before_files = {p: (self.repo / os.fsdecode(p)).read_bytes() for p in paths
                        if p and (self.repo / os.fsdecode(p)).is_file()}
        base_args = ('--base', base) if base else ()
        proc = subprocess.run([str(self.repo / 'scripts/codecheck/self_check.sh'), *base_args, *args],
                              cwd=self.repo.parent, env=env or self.env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, errors='replace', timeout=120, check=False)
        self.assertEqual(self.git('status', '--porcelain=v1', '-z', '--untracked-files=all'), before)
        self.assertEqual((self.repo / '.git/index').read_bytes(), index)
        for path, data in before_files.items():
            self.assertEqual((self.repo / os.fsdecode(path)).read_bytes(), data, os.fsdecode(path))
        return proc.returncode, proc.stdout


class SelfCheckTest(FixtureRepo):
    """Exercise the actual shell entry point and real policy checkers."""

    @requires('clang-format', 'flake8', 'pylint', 'lizard')
    def test_clean_changes(self):
        """Check a signed commit, staged source, unstaged edit, and untracked Python."""
        self.write('committed.md', 'Public notes.\n')
        self.git('add', 'committed.md')
        self.git('commit', '-qsm', 'docs(fixtures): add notes')
        self.write('staged source.cpp', CXX_HEADER + 'int Value()\n{\n    return 1;\n}\n')
        self.git('add', 'staged source.cpp')
        with (self.repo / 'existing file.cpp').open('a', encoding='utf-8') as stream:
            stream.write('// A clean addition.\n')
        self.write('untracked_file.py', PY_HEADER + '"""A clean file."""\n')
        self.write('scratch/ignored.hpp', 'TO' + 'DO ignored.\n')
        self.write('unstaged.swp', 'release hygiene checks the staged tree only\n')
        code, output = self.entry('--jobs', '2')
        self.assertEqual(code, 0, output)
        for status in ('PASS clang-format (2)', 'PASS function-metrics (2)', 'PASS flake8 (1)',
                       'PASS pylint (1)', 'PASS commit-message (1)', 'PASS sign-off (1)',
                       'PASS unsafe-functions (2)', 'PASS todo-markers (3)', 'PASS unsafe-exec (3)',
                       'PASS new-cc-hpp-files (1)', 'SKIP generator', 'SKIP naming (2)',
                       'PASS release-hygiene', 'jobs=2', 'FAIL=0'):
            self.assertIn(status, output)

    @requires('clang-format', 'flake8', 'pylint', 'lizard')
    def test_reject_policy_violations(self):
        """Check independent diagnostics for source, history, docs and release artifacts."""
        self.write('bad history.md', 'Example.\n')
        self.git('add', 'bad history.md')
        self.git('commit', '-qm', 'invalid subject')
        self.write('new header.hpp', '// ' + 'TO' + 'DO new issue\nint Bad( ){return 0;}\n')
        self.write('invalid lint.py', PY_HEADER + 'print(undefined_value)\n')
        self.write('stray.swp', 'fixture\n')
        self.git('add', 'stray.swp')
        (self.repo / 'SECURITY.md').unlink()
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        for name in ('license', 'clang-format', 'flake8', 'pylint', 'todo-markers', 'new-cc-hpp-files',
                     'commit-message', 'sign-off', 'docs', 'docs-deletions', 'release-hygiene'):
            self.assertIn(f'FAIL {name} (', output)
        self.assertIn('new header.hpp:1:', output)

    def test_missing_database_is_explained(self):
        """A build directory without compile_commands.json fails naming with the configure hint."""
        self.write('new naming.cpp', CXX_HEADER + 'int bad_name()\n{\n    return 0;\n}\n')
        code, output = self.entry('--build-dir', str(self.repo / 'scratch' / 'build with spaces'))
        self.assertEqual(code, 1, output)
        self.assertIn('FAIL naming (1)', output)
        self.assertIn('-DCMAKE_EXPORT_COMPILE_COMMANDS=ON', output)
        self.assertNotIn('Errno', output)

    @requires('clang-tidy')
    def test_naming(self):
        """Require an actual warning with a database; skip generator output and protocol names."""
        source = 'new naming.cpp'
        self.write(source, CXX_HEADER + 'struct Awaiter {\n    bool await_ready() { return true; }\n};\n\n'
                   'int bad_name()\n{\n    return 0;\n}\n')
        generated = 'src/samples/cpp/demo/demo_gen/out.cpp'
        self.write('src/samples/cpp/demo/demo.ibmw.yaml', 'project:\n  name: demo\n')
        self.write(generated, CXX_HEADER + 'int generated_name()\n{\n    return 0;\n}\n')
        build = self.repo / 'scratch' / 'build with spaces'
        build.mkdir(parents=True)
        entries = [{'directory': str(self.repo), 'file': path, 'arguments': ['clang++', '-c', path]}
                   for path in (source, generated)]
        (build / 'compile_commands.json').write_text(json.dumps(entries), encoding='utf-8')
        code, output = self.entry('--build-dir', str(build))
        self.assertEqual(code, 1, output)
        self.assertIn('FAIL naming (1)', output)
        self.assertIn("'bad_name'", output)
        self.assertNotIn('await_ready', output)
        self.assertNotIn('generated_name', output)
        self.assertIn('SKIP naming generated (1)', output)

    @requires('pylint')
    def test_pylint_reports_new_lines_and_all_errors(self):
        """Fail pylint warnings on added lines and errors anywhere; keep older warnings out."""
        self.write('old_module.py', PY_HEADER + '"""Baseline."""\n\n\ndef legacy(unused):\n'
                   '    """Keep an old warning."""\n    return 1\n')
        self.commit_baseline('test(fixtures): add module')
        with (self.repo / 'old_module.py').open('a', encoding='utf-8') as stream:
            stream.write('\n\ndef added(value):\n    return value\n')
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        self.assertIn('FAIL pylint (1)', output)
        self.assertIn('missing-function-docstring', output)
        self.assertNotIn('unused-argument', output)

    @requires('pylint')
    def test_pylint_import_errors_only_on_added_lines(self):
        """An unresolved import of an untouched line passes; a new one and other errors fail."""
        self.write('imports.py', PY_HEADER + '"""Baseline."""\n\nimport not_installed_anywhere  # noqa\n\n'
                   'VALUE = not_installed_anywhere\n')
        self.commit_baseline('test(fixtures): add imports')
        with (self.repo / 'imports.py').open('a', encoding='utf-8') as stream:
            stream.write('OTHER = 1\n')
        code, output = self.entry()
        self.assertIn('PASS pylint (1)', output)
        with (self.repo / 'imports.py').open('a', encoding='utf-8') as stream:
            stream.write('import also_not_installed  # noqa\n')
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        self.assertIn('E0401', output)
        self.assertIn('also_not_installed', output)
        self.assertNotIn("'not_installed_anywhere'", output)
        self.write('imports.py', PY_HEADER + '"""Baseline."""\n\n\ndef broken():\n    """Call."""\n'
                   '    return undefined_thing  # noqa\n')
        self.commit_baseline('test(fixtures): add an error')
        with (self.repo / 'imports.py').open('a', encoding='utf-8') as stream:
            stream.write('OTHER = 1\n')
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        self.assertIn('FAIL pylint (1)', output)
        self.assertIn('E0602', output)

    @requires('flake8')
    def test_flake8_reports_added_lines_and_hard_errors(self):
        """Old style findings stay out; new findings and file-wide hard errors fail."""
        self.write('style.py', PY_HEADER + '"""Baseline."""\nimport os\n')
        self.commit_baseline('test(fixtures): add style')
        with (self.repo / 'style.py').open('a', encoding='utf-8') as stream:
            stream.write('VALUE = 1\n')
        code, output = self.entry()
        self.assertIn('PASS flake8 (1)', output)
        with (self.repo / 'style.py').open('a', encoding='utf-8') as stream:
            stream.write('OTHER=2\n')
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        self.assertIn('E225', output)
        self.assertNotIn('F401', output)
        self.write('style.py', PY_HEADER + '"""Baseline."""\nVALUE = undefined_name\n')
        self.commit_baseline('test(fixtures): add hard error')
        with (self.repo / 'style.py').open('a', encoding='utf-8') as stream:
            stream.write('OTHER = 1\n')
        code, output = self.entry()
        self.assertEqual(code, 1, output)
        self.assertIn('F821', output)

    def test_default_base_and_jobs(self):
        """Use a master/main upstream, else origin/master, master, main; default to four jobs."""
        self.git('checkout', '-qb', 'work')
        self.git('branch', '-f', 'master', 'baseline')
        self.write('later.md', 'Later notes.\n')
        self.git('add', 'later.md')
        self.git('commit', '-qsm', 'docs(fixtures): add later notes')
        later = self.git('rev-parse', 'HEAD').decode().strip()
        baseline = self.git('rev-parse', 'baseline').decode().strip()
        code, output = self.entry(base=None)
        self.assertEqual(code, 0, output)
        self.assertIn(f'Scope: base=master commit={baseline} merge-base={baseline} ', output)
        self.assertIn('jobs=4', output)
        self.git('update-ref', 'refs/remotes/origin/master', later)
        code, output = self.entry(base=None)
        self.assertIn(f'Scope: base=origin/master commit={later} merge-base={later} ', output)
        # An upstream that is not a target branch (as after "git push -u") does not narrow the scope.
        self.git('branch', 'up', later)
        self.git('branch', '--set-upstream-to=up')
        code, output = self.entry(base=None)
        self.assertIn('Scope: base=origin/master ', output)
        self.git('branch', 'main', 'baseline')
        self.git('branch', '--set-upstream-to=main')
        code, output = self.entry(base=None)
        self.assertIn(f'Scope: base=main commit={baseline} merge-base={baseline} ', output)
        self.git('branch', '--unset-upstream')
        for ref in ('refs/heads/master', 'refs/heads/up', 'refs/remotes/origin/master'):
            self.git('update-ref', '-d', ref)
        code, output = self.entry(base=None)
        self.assertIn('Scope: base=main ', output)
        self.git('update-ref', '-d', 'refs/heads/main')
        code, output = self.entry(base=None)
        self.assertEqual(code, 1, output)
        self.assertIn('no base found', output)

    def test_merge_commit_needs_no_signoff(self):
        """A merge commit is checked for its message only; other commits still need a sign-off."""
        self.git('checkout', '-qb', 'work')
        self.git('checkout', '-qb', 'side', 'baseline')
        self.write('side.md', 'Side notes.\n')
        self.git('add', 'side.md')
        self.git('commit', '-qsm', 'docs(fixtures): add side notes')
        self.git('checkout', '-q', 'work')
        self.write('work.md', 'Work notes.\n')
        self.git('add', 'work.md')
        self.git('commit', '-qsm', 'docs(fixtures): add work notes')
        self.git('merge', '-q', '--no-ff', '-m', "Merge branch 'side' into work", 'side')
        code, output = self.entry()
        self.assertEqual(code, 0, output)
        self.assertIn('PASS commit-message (3)', output)
        self.assertIn('PASS sign-off (2)', output)

    def test_rename_and_deletion(self):
        """A moved file reports only its new lines; a deleted file is not checked."""
        self.write('gone.py', PY_HEADER + '"""Removed later."""\n')
        self.commit_baseline('test(fixtures): add a file to delete')
        text = (self.repo / 'existing file.cpp').read_text(encoding='utf-8')
        self.git('rm', '-q', 'existing file.cpp', 'gone.py')
        self.write('moved/existing file.cpp', text + 'int Added()\n{\n    return 0;\n}\n')
        self.git('add', '-A')
        code, output = self.entry()
        self.assertIn('files=1 added_lines=4 ', output)
        self.assertIn('PASS todo-markers (1)', output)
        self.assertIn('SKIP flake8 (0)', output)
        self.assertNotEqual(code, 2, output)

    def test_non_utf8_path_does_not_stop_the_run(self):
        """A file name that is not valid UTF-8 is printed with escapes."""
        if sys.platform == 'darwin':
            self.skipTest('the file system requires UTF-8 names')
        name = os.fsencode(self.repo) + b'/bad\xff ' + b'TO' + b'DO.sh'
        with open(name, 'wb') as stream:
            stream.write(b'echo ' + b'TO' + b'DO\n')
        code, output = self.entry()
        self.assertIn('FAIL todo-markers (1)', output)
        self.assertIn('bad', output)
        self.assertNotIn('Traceback', output)
        self.assertNotIn('FAIL runner', output)
        self.assertEqual(code, 1, output)

    @unittest.skipUnless(shutil.which('nice') and shutil.which('ionice'), 'needs nice and ionice')
    def test_entry_runs_at_low_priority(self):
        """The shell entry point starts the checker at nice 19 and idle I/O class."""
        if subprocess.run(['ionice', '-c3', 'true'], capture_output=True, check=False).returncode:
            self.skipTest('ionice -c3 is not permitted here')
        fake = self.repo.parent / 'fake bin'
        fake.mkdir()
        (fake / 'python3').write_text('#!/bin/sh\nnice\nionice -p $$\n', encoding='utf-8')
        (fake / 'python3').chmod(0o755)
        env = dict(self.env, PATH=f'{fake}{os.pathsep}{self.env["PATH"]}')
        code, output = self.entry(env=env)
        self.assertEqual(code, 0, output)
        self.assertEqual(output.split(), ['19', 'idle'])


class DetectorTest(unittest.TestCase):
    """Line detectors look at code, not at literals or comments, and only where they apply."""

    @classmethod
    def setUpClass(cls):
        cls.changes = load_script('changes')

    def hits(self, name, added):
        """Return the line numbers that detector name reports."""
        return [int(line.split(':')[1]) for line in self.changes.detect(added, [])[name]]

    def test_cxx_literals_and_comments(self):
        """Strings, characters and comments do not hit; code after them does."""
        lines = {1: 'auto s = "memcpy(";', 2: ' * replaced memcpy(dst, src)',
                 3: 'auto u = "http://x"; memcpy(a, b, c);', 4: "char q = '\"'; memset(p, 0, 1);",
                 5: "int n = 1'000; strcpy(a, b);", 6: '/* starts memcpy(', 7: '   still memcpy( */ sprintf(b, "x");',
                 8: 'auto r = R"(memcpy( )";', 9: 'call(); // memcpy(a, b, c)', 11: '/**', 12: ' * memcpy(a, b, 1)',
                 13: ' */'}
        self.assertEqual(self.hits('unsafe-functions', {'src/a.cpp': lines}), [3, 4, 5, 7])

    def test_block_comment_from_the_work_tree(self):
        """An added doc-comment line is recognized from the unchanged opener in the file."""
        root = Path(tempfile.mkdtemp(prefix='ibmw detect '))
        self.addCleanup(shutil.rmtree, root)
        text = ['/**', ' * Helper.', ' * replaced memcpy(dst, src)', ' */', '*p = 1; memcpy(a, b, c);']
        (root / 'a.cpp').write_text('\n'.join(text) + '\n', encoding='utf-8')
        old_repo = self.changes.REPO
        self.changes.REPO = root
        self.addCleanup(setattr, self.changes, 'REPO', old_repo)
        self.assertEqual(self.hits('unsafe-functions', {'a.cpp': {3: text[2], 5: text[4]}}), [5])

    def test_cxx_detectors_apply_to_cxx_and_generators_only(self):
        """Unrelated Python regexes do not hit; generator Python and templates do."""
        regex = 'PATTERN = re.compile(r"[&,]")'
        call = 'out.write("memcpy(dst, src, n);")'
        added = {'tools/other.py': {1: regex, 2: call}, 'src/tools/ibmw_gen/gen.py': {1: regex, 2: call},
                 'src/tools/ros2_gen_rpc/x.py': {2: call}, 'src/tools/ibmw_cli/x.py': {2: call},
                 'templates/a.j2': {2: '  memcpy({{ dst }}, src, n);'}, 'src/tools/ibmw_diag/x.py': {2: call}}
        found = self.changes.detect(added, [])
        self.assertEqual([f.split(':')[0] for f in found['lambda-default-capture']], ['src/tools/ibmw_gen/gen.py'])
        self.assertEqual(sorted(f.split(':')[0] for f in found['unsafe-functions']),
                         ['src/tools/ibmw_cli/x.py', 'src/tools/ibmw_gen/gen.py', 'src/tools/ros2_gen_rpc/x.py',
                          'templates/a.j2'])
        self.assertEqual(self.hits('lambda-default-capture', {'a.cpp': {1: 'auto f = [&](int v) {};',
                                                                        2: 'auto g = [=, this]() {};',
                                                                        3: 'int a[2] = {};'}}), [1, 2])

    def test_python_comments_use_tokenize(self):
        """A hash inside a string is not a comment; a real comment is ignored."""
        # Built from parts so that the self-check of this file does not report the fixtures.
        system, shell, load = 'os.' + 'system', 'shell' + '=True', 'yaml.' + 'load'
        lines = {1: f'x = "#"; {system}("a")', 2: f'y = 1  # {system}("b")', 3: f'run(cmd, {shell})',
                 4: f'z = "{shell}"  # {load}(data)'}
        self.assertEqual(self.hits('unsafe-exec', {'tools/a.py': lines}), [1, 3, 4])

    def test_suffix_rename_pairs_same_kind(self):
        """x.cc pairs with x.cpp and x.hpp with x.h; a source never pairs with a header."""
        status = {'a.cc': ('D', 'a.cc'), 'a.cpp': ('A', 'a.cpp'), 'b.hpp': ('D', 'b.hpp'), 'b.h': ('A', 'b.h'),
                  'c.cc': ('D', 'c.cc'), 'c.h': ('A', 'c.h')}
        self.changes.pair_suffix_renames(status)
        self.assertEqual(status, {'a.cpp': ('R', 'a.cc'), 'b.h': ('R', 'b.hpp'), 'c.cc': ('D', 'c.cc'),
                                  'c.h': ('A', 'c.h')})

    def test_generated_prefixes(self):
        """Generator output directories are derived from the sample yaml files."""
        prefixes = self.changes.generated_prefixes()
        self.assertIn('ibmw-template/my_ibmw_project/', prefixes)
        self.assertIn('src/samples/cpp/quickstart/quickstart_gen/', prefixes)
        self.assertFalse(any(p.startswith('src/tools/') for p in prefixes))


class HelperTest(unittest.TestCase):
    """Unit checks of helper scripts that must not lose or keep the wrong data."""

    def test_syntax_cmd_drops_outputs_with_their_files(self):
        """Remove dependency and object outputs in separate and joined forms."""
        syntax_cmd = load_script('compile_check').syntax_cmd
        command = ['c++', '-Iinc', '-MD', '-MT', 'obj.o', '-MF', 'obj.d', '-MQ', 'q.o', '-MFjoined.d',
                   '-MTjoined.o', '-MQjoined.q', '-MMD', '-o', 'obj.o', '-c', 'src.cpp']
        self.assertEqual(syntax_cmd(command), ['c++', '-Iinc', 'src.cpp', '-fsyntax-only'])

    def test_keep_never_replaces_existing_output(self):
        """An existing --keep output tree is reported and left untouched."""
        generate = load_script('gen_format_check').generate
        root = Path(tempfile.mkdtemp(prefix='ibmw keep '))
        self.addCleanup(shutil.rmtree, root)
        marker = root / 'sample.ibmw.yaml' / 'user file.txt'
        marker.parent.mkdir()
        marker.write_text('not generated\n', encoding='utf-8')
        error = generate(ROOT, root / 'missing.ibmw.yaml', marker.parent)
        self.assertIn('already exists', error)
        self.assertEqual(marker.read_text(encoding='utf-8'), 'not generated\n')

    def test_keep_on_a_regular_file_is_a_clean_error(self):
        """--keep naming an existing file exits with status 4 and a message, not a traceback."""
        root = Path(tempfile.mkdtemp(prefix='ibmw keep '))
        self.addCleanup(shutil.rmtree, root)
        (root / 'file').write_text('x\n', encoding='utf-8')
        proc = subprocess.run([sys.executable, '-B', str(CODECHECK / 'gen_format_check.py'), '--keep',
                               str(root / 'file')], capture_output=True, text=True, check=False)
        self.assertEqual(proc.returncode, 4, proc.stderr)
        self.assertIn('not a usable directory', proc.stderr)
        self.assertNotIn('Traceback', proc.stderr)

    def test_license_header_writes_only_with_write(self):
        """The default run reports; --write rewrites; the C/C++ suffixes match the checker."""
        tool = load_script('apply_license_header')
        for suffix in ('.cxx', '.hh', '.hxx', '.ipp'):
            self.assertIs(tool.style_for('x' + suffix), tool.block_style)
        root = Path(tempfile.mkdtemp(prefix='ibmw license '))
        self.addCleanup(shutil.rmtree, root)
        (root / 'a.hxx').write_text('int x;\n', encoding='utf-8')
        command = [sys.executable, '-B', str(CODECHECK / 'apply_license_header.py'), '--repo', str(root), 'a.hxx']
        proc = subprocess.run(command, capture_output=True, text=True, check=False)
        self.assertEqual((proc.returncode, proc.stdout.strip()), (1, 'a.hxx'))
        self.assertEqual((root / 'a.hxx').read_text(encoding='utf-8'), 'int x;\n')
        proc = subprocess.run(command + ['--write'], capture_output=True, text=True, check=False)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue((root / 'a.hxx').read_text(encoding='utf-8').startswith('/*\n * Copyright'))

    def test_timeout_is_a_failed_run_and_output_is_indented(self):
        """A timed-out command becomes a failure result; multi-line findings are indented."""
        self_check = load_script('self_check')
        old = self_check.TIMEOUT
        self_check.TIMEOUT = 0.2
        self.addCleanup(setattr, self_check, 'TIMEOUT', old)
        proc = self_check.run('sleep', '5')
        self.assertEqual(proc.returncode, self_check.TIMED_OUT)
        self.assertIn('timed out', proc.stderr)
        stream = io.StringIO()
        with contextlib.redirect_stdout(stream):
            self_check.Report().findings('demo', ['first\nsecond'], 1)
        self.assertEqual(stream.getvalue(), 'FAIL demo (1)\n  first\n  second\n')


if __name__ == '__main__':
    unittest.main()
