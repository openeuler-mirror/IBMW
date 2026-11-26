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

# json_types `bulk: true`: the generated type is the header of a JSON bulk
# frame (cpp/util/json_bulk.h), marked in the C++ type and in its schema.
#
# Usage:
#   python3 -m pytest tests/test_json_types_bulk.py -v

import contextlib
import io
import json
import pathlib
import re
import sys
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]  # ibmw_gen/
sys.path.insert(0, str(ROOT))

from generators.json_types_gen import generate_json_types  # noqa: E402
from schema import _validate_json_types  # noqa: E402


def _project(messages):
    return {"project": {"_namespace_cpp": "nav::msgs"}, "json_types": {"messages": messages}}


def _schema_of(header: str, name: str) -> dict:
    match = re.search(
        rf'struct {name} {{\n.*?kJsonSchema =\s+R"IBMW_JSON\((.*?)\)IBMW_JSON";', header, re.S)
    assert match, f"no schema for {name}"
    return json.loads(match.group(1))


class JsonTypesBulkTest(unittest.TestCase):
    def test_bulk_header_is_marked(self):
        header = generate_json_types(_project([
            {"name": "PointCloud", "bulk": True,
             "fields": [{"name": "frame_id", "type": "string"}, {"name": "width", "type": "uint32_t"}]},
            {"name": "Status", "fields": [{"name": "ok", "type": "bool"}]},
        ]))
        cloud = header.split("struct PointCloud {", 1)[1].split("};", 1)[0]
        status = header.split("struct Status {", 1)[1].split("};", 1)[0]
        self.assertIn("static constexpr bool kJsonBulk = true;", cloud)
        self.assertNotIn("kJsonBulk", status)
        self.assertIs(_schema_of(header, "PointCloud")["x-ibmw-bulk"], True)
        self.assertNotIn("x-ibmw-bulk", _schema_of(header, "Status"))
        self.assertIn('kTypeName = "nav::msgs.PointCloud"', cloud)

    def test_bulk_false_is_a_plain_type(self):
        header = generate_json_types(_project([
            {"name": "Status", "bulk": False, "fields": [{"name": "ok", "type": "bool"}]}]))
        self.assertNotIn("kJsonBulk", header)
        self.assertNotIn("x-ibmw-bulk", header)

    def test_bulk_must_be_boolean(self):
        _validate_json_types(_project([{"name": "A", "bulk": True, "fields": []}]))
        with contextlib.redirect_stderr(io.StringIO()) as err, self.assertRaises(SystemExit):
            _validate_json_types(_project([{"name": "A", "bulk": "yes", "fields": []}]))
        self.assertIn("'bulk' must be true or false", err.getvalue())


if __name__ == "__main__":
    unittest.main()
