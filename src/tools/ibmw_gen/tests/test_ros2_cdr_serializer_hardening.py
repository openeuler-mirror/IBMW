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

"""Regression checks for ROS2 CDR serializer hard-fail behavior."""

import pathlib
import re
import unittest


REPO_ROOT = pathlib.Path(__file__).resolve().parents[3]
SERIALIZER = REPO_ROOT / "api" / "type_support" / "ros2" / "ros2_cdr_serializer.h"


class Ros2CdrSerializerHardeningTests(unittest.TestCase):
    def test_estimate_size_does_not_guess_when_callbacks_are_missing(self) -> None:
        text = SERIALIZER.read_text(encoding="utf-8")
        start = text.index("static uint32_t EstimateSize")
        end = re.search(r"template <typename ROS2MsgType>\n\s*static void SerializeMessage", text).start()
        estimate_body = text[start:end]

        self.assertNotIn("return 4096", estimate_body)
        self.assertNotIn("kDynamicSerializedTypeSize", estimate_body)
        self.assertIn("refusing to guess serialized size", estimate_body)
        self.assertIn("no generated FastRTPS callbacks", estimate_body)
        self.assertIn("throw std::runtime_error", estimate_body)


if __name__ == "__main__":
    unittest.main()
