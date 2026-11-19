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

"""New projects get .cpp sources; a project generated earlier with .cc keeps .cc."""

import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]  # ibmw_gen/
sys.path.insert(0, str(ROOT))

from generators._common import source_suffix  # noqa: E402

IBMW_GEN = ROOT / "ibmw_gen.py"
QUICKSTART_YAML = ROOT.parent.parent / "samples" / "cpp" / "quickstart" / "quickstart.ibmw.yaml"


def _run_gen(output_dir: pathlib.Path) -> None:
    result = subprocess.run(
        [sys.executable, str(IBMW_GEN), str(QUICKSTART_YAML), "-o", str(output_dir)],
        capture_output=True, text=True, timeout=60, check=False)
    if result.returncode != 0:
        raise AssertionError(f"ibmw-gen failed:\n{result.stdout}\n{result.stderr}")


def _sources(output_dir: pathlib.Path, suffix: str) -> list[str]:
    return sorted(str(p.relative_to(output_dir)) for p in (output_dir / "src").rglob(f"*{suffix}"))


class SourceSuffixTest(unittest.TestCase):
    def test_new_dir_uses_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(source_suffix(tmp), ".cpp")
            self.assertEqual(source_suffix(str(pathlib.Path(tmp) / "missing")), ".cpp")

    def test_dir_with_cpp_uses_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            mod = pathlib.Path(tmp) / "src" / "a_module"
            mod.mkdir(parents=True)
            (mod / "a.cpp").write_text("")
            self.assertEqual(source_suffix(tmp), ".cpp")

    def test_dir_with_legacy_cc_keeps_cc(self):
        with tempfile.TemporaryDirectory() as tmp:
            mod = pathlib.Path(tmp) / "src" / "a_module"
            mod.mkdir(parents=True)
            (mod / "a.cc").write_text("")
            self.assertEqual(source_suffix(tmp), ".cc")

    def test_cc_outside_src_is_ignored(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = pathlib.Path(tmp) / "build"
            build.mkdir()
            (build / "x.ibmw_rpc.dds.cc").write_text("")
            self.assertEqual(source_suffix(tmp), ".cpp")

    def test_generate_new_project_emits_cpp(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = pathlib.Path(tmp) / "proj"
            _run_gen(out)
            self.assertTrue(_sources(out, ".cpp"))
            self.assertEqual(_sources(out, ".cc"), [])
            cmake = (out / "CMakeLists.txt").read_text()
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
            cmake = (out / "CMakeLists.txt").read_text()
            self.assertIn("main.cc", cmake)
            self.assertNotIn(".cpp", cmake)


if __name__ == "__main__":
    unittest.main()
