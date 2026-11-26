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

from pathlib import Path
import re
import unittest


REPO_ROOT = Path(__file__).resolve().parents[4]
SAMPLES_CMAKE = REPO_ROOT / "src" / "samples" / "cpp" / "CMakeLists.txt"


class SamplesCMakeOrderTest(unittest.TestCase):
    def test_r8_validation_follows_its_benchmark_dependency(self):
        contents = SAMPLES_CMAKE.read_text(encoding="utf-8")
        benchmark_block = re.search(
            r"if\(IBMW_BUILD_BENCHMARKS\)(.*?)endif\(\)", contents, re.DOTALL
        )
        self.assertIsNotNone(benchmark_block)
        block = benchmark_block.group(1)
        benchmark = "add_subdirectory(transport_benchmark)"
        validation = "add_subdirectory(r8_validation)"
        self.assertIn(benchmark, block)
        self.assertIn(validation, block)
        self.assertLess(block.index(benchmark), block.index(validation))
        self.assertEqual(contents.count(validation), 1)


if __name__ == "__main__":
    unittest.main()
