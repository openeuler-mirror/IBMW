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

# Pkg pkg_main.cpp generator for ibmw-gen.

"""Generate src/<pkg_name>/pkg_main.cpp files."""

from ._common import src_ext


def _snake(name: str) -> str:
    """Convert PascalCase to snake_case."""
    result = []
    for i, ch in enumerate(name):
        if ch.isupper() and i > 0:
            prev = name[i - 1]
            if prev.islower() or prev.isdigit():
                result.append("_")
            elif i + 1 < len(name) and name[i + 1].islower():
                result.append("_")
        result.append(ch.lower())
    return "".join(result)


_COPYRIGHT = """\
/*
 * Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
"""


def _module_dir(mod_name: str) -> str:
    """Compute module directory name from module name."""
    snake = _snake(mod_name)
    return snake if snake.endswith("_module") else snake + "_module"


def generate_pkg_mains(project: dict) -> list[tuple[str, str]]:
    """Generate pkg_main.cpp files.

    Returns list of (rel_path, content) tuples.
    """
    ns = project["project"]["_namespace_cpp"]
    results = []

    for app in project.get("apps", []):
        pkg_name = app["_pkg_name"]
        mod_names = app["modules"]

        # Build includes
        includes = []
        for mod_name in mod_names:
            mod_dir = _module_dir(mod_name)
            includes.append(f'#include "{mod_dir}/{_snake(mod_name)}.h"')
        include_block = "\n".join(includes)

        # Build registration array entries
        # Laid out the way clang-format (120 columns) breaks a long entry.
        entries = []
        for i, mod_name in enumerate(mod_names):
            tail = "}};" if i == len(mod_names) - 1 else "},"
            lam = f"[]() -> ibmw::Module* {{ return new {ns}::{mod_name}(); }}"
            if len(f'    {{"{mod_name}", {lam}{tail}') <= 120:
                entries.append(f'    {{"{mod_name}", {lam}{tail}')
            elif len(f"     {lam}{tail}") <= 120:
                entries.append(f'    {{"{mod_name}",\n     {lam}{tail}')
            else:
                # clang-format also breaks after the name, except in the last entry.
                gap = " " if i == len(mod_names) - 1 else "\n     "
                entries.append(f'    {{"{mod_name}",{gap}[]() -> ibmw::Module* {{\n'
                               f"         return new {ns}::{mod_name}();\n"
                               f"     }}{tail}")
        joined = "    " + " ".join(entry.strip() for entry in entries)
        entry_block = joined if "\n" not in joined and len(joined) <= 120 else "\n".join(entries)

        # Determine description
        app_type = app.get("type", "pubsub")
        desc = f"Pkg-mode entry point for {app['_snake_name']}."

        content = f"""{_COPYRIGHT}
// {desc}

#include "pkg/pkg_macro.h"

{include_block}

static std::tuple<std::string_view, std::function<ibmw::Module*()>> ibmw_module_register_array[]{{
{entry_block}

IBMW_PKG_MAIN(ibmw_module_register_array)
"""

        results.append((f"src/{pkg_name}/pkg_main{src_ext()}", content))

    return results
