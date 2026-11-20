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

"""New projects get .cpp sources; a project generated earlier with .cc keeps .cc.

The choice is made per generated file: only a source the project already holds
as "<stem>.cc" (and not as "<stem>.cpp") keeps ".cc".
"""

import contextlib
import io
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = pathlib.Path(__file__).resolve().parents[1]  # ibmw_gen/
sys.path.insert(0, str(ROOT))

import ibmw_gen  # noqa: E402
from generators._common import legacy_source_path, legacy_source_references, src_ext  # noqa: E402

IBMW_GEN = ROOT / "ibmw_gen.py"
QUICKSTART_YAML = ROOT.parent.parent / "samples" / "cpp" / "quickstart" / "quickstart.ibmw.yaml"
CMAKE_SOURCE = re.compile(r"src/[\w./-]+\.(?:cpp|cc)\b")


def _run_gen(output_dir: pathlib.Path) -> None:
    result = subprocess.run(
        [sys.executable, str(IBMW_GEN), str(QUICKSTART_YAML), "-o", str(output_dir)],
        capture_output=True, text=True, timeout=60, check=False)
    if result.returncode != 0:
        raise AssertionError(f"ibmw-gen failed:\n{result.stdout}\n{result.stderr}")


def _run_gen_in_process(output_dir: pathlib.Path) -> None:
    argv = ["ibmw-gen", str(QUICKSTART_YAML), "-o", str(output_dir)]
    with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()):
        ibmw_gen.main()


def _sources(output_dir: pathlib.Path, suffix: str) -> list[str]:
    return sorted(str(p.relative_to(output_dir)) for p in (output_dir / "src").rglob(f"*{suffix}"))


def _stems(paths: list[str]) -> list[str]:
    return sorted(path.rsplit(".", 1)[0] for path in paths)


class SourceSuffixTest(unittest.TestCase):
    def assert_cmake_sources_exist(self, out: pathlib.Path) -> str:
        cmake = (out / "CMakeLists.txt").read_text()
        listed = CMAKE_SOURCE.findall(cmake)
        self.assertTrue(listed)
        for rel in listed:
            self.assertTrue((out / rel).is_file(), f"CMakeLists.txt lists missing {rel}")
        return cmake

    def assert_no_duplicate_sources(self, out: pathlib.Path) -> None:
        stems = _stems(_sources(out, ".cpp")) + _stems(_sources(out, ".cc"))
        self.assertEqual(len(stems), len(set(stems)))

    def test_source_path_is_decided_per_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            mod = pathlib.Path(tmp) / "src" / "m"
            mod.mkdir(parents=True)
            (mod / "legacy.cc").write_text("")
            (mod / "both.cc").write_text("")
            (mod / "both.cpp").write_text("")
            (mod / "helper.cc").write_text("")
            self.assertEqual(src_ext(), ".cpp")
            self.assertEqual(legacy_source_path(tmp, "src/m/legacy.cpp"), "src/m/legacy.cc")
            self.assertEqual(legacy_source_path(tmp, "src/m/both.cpp"), "src/m/both.cpp")
            self.assertEqual(legacy_source_path(tmp, "src/m/fresh.cpp"), "src/m/fresh.cpp")
            self.assertEqual(legacy_source_path(tmp, "src/m/legacy.h"), "src/m/legacy.h")
            self.assertEqual(legacy_source_path(str(pathlib.Path(tmp) / "missing"), "src/m/legacy.cpp"),
                             "src/m/legacy.cpp")

    def test_references_follow_the_kept_names(self):
        with tempfile.TemporaryDirectory() as tmp:
            mod = pathlib.Path(tmp) / "src" / "m"
            mod.mkdir(parents=True)
            (mod / "legacy.cc").write_text("")
            content = ("SRCS src/m/legacy.cpp src/m/fresh.cpp\n"
                       '#include "m/legacy.cpp"\n#include "m/fresh.cpp"\n')
            self.assertEqual(legacy_source_references(tmp, content),
                             ("SRCS src/m/legacy.cc src/m/fresh.cpp\n"
                              '#include "m/legacy.cc"\n#include "m/fresh.cpp"\n'))

    def test_cc_outside_src_is_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = pathlib.Path(tmp) / "build"
            build.mkdir()
            (build / "main.cc").write_text("")
            self.assertEqual(legacy_source_path(tmp, "src/main.cpp"), "src/main.cpp")

    def test_generate_new_project_emits_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "proj"
            _run_gen(out)
            self.assertTrue(_sources(out, ".cpp"))
            self.assertEqual(_sources(out, ".cc"), [])
            cmake = self.assert_cmake_sources_exist(out)
            self.assertIn("main.cpp", cmake)
            self.assertNotIn(".cc", cmake)

    def test_regenerate_legacy_cc_project_keeps_cc(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "proj"
            _run_gen(out)
            # Turn the fresh project into one generated before the switch to .cpp.
            for path in (out / "src").rglob("*.cpp"):
                path.rename(path.with_suffix(".cc"))
            legacy = _sources(out, ".cc")
            _run_gen(out)
            self.assertEqual(_sources(out, ".cpp"), [])
            self.assertEqual(_sources(out, ".cc"), legacy)
            cmake = self.assert_cmake_sources_exist(out)
            self.assertIn("main.cc", cmake)
            self.assertNotIn(".cpp", cmake)

    def test_hand_written_cc_helper_keeps_cpp_project(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "proj"
            _run_gen(out)
            generated = _sources(out, ".cpp")
            helper = out / "src" / "helpers" / "helper.cc"
            helper.parent.mkdir()
            helper.write_text("// hand-written\n")
            _run_gen(out)
            self.assertEqual(_sources(out, ".cpp"), generated)
            self.assertEqual(_sources(out, ".cc"), ["src/helpers/helper.cc"])
            self.assert_no_duplicate_sources(out)
            cmake = self.assert_cmake_sources_exist(out)
            self.assertNotIn(".cc", cmake)

    def test_mixed_project_keeps_each_file_name(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "proj"
            _run_gen(out)
            mains = [path for path in (out / "src").rglob("main.cpp")]
            self.assertTrue(mains)
            for path in mains:
                path.rename(path.with_suffix(".cc"))
            cpp_before = _sources(out, ".cpp")
            cc_before = _sources(out, ".cc")
            self.assertTrue(cpp_before)
            _run_gen(out)
            self.assertEqual(_sources(out, ".cpp"), cpp_before)
            self.assertEqual(_sources(out, ".cc"), cc_before)
            self.assert_no_duplicate_sources(out)
            cmake = self.assert_cmake_sources_exist(out)
            self.assertIn("/main.cc", cmake)
            self.assertNotIn("/main.cpp", cmake)
            self.assertIn("/pkg_main.cpp", cmake)

    def test_no_suffix_state_between_generations_in_one_process(self):
        with tempfile.TemporaryDirectory() as tmp:
            legacy = pathlib.Path(tmp) / "legacy"
            _run_gen(legacy)
            for path in (legacy / "src").rglob("*.cpp"):
                path.rename(path.with_suffix(".cc"))
            _run_gen_in_process(legacy)
            self.assertEqual(_sources(legacy, ".cpp"), [])
            fresh = pathlib.Path(tmp) / "fresh"
            _run_gen_in_process(fresh)
            self.assertEqual(_sources(fresh, ".cc"), [])
            self.assertNotIn(".cc", self.assert_cmake_sources_exist(fresh))


if __name__ == "__main__":
    unittest.main()
