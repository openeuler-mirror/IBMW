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

"""Backslash alignment of multi-line C/C++ macros, as clang-format does it."""


def align_macro_continuations(text: str) -> str:
    """Align the trailing backslashes of every multi-line macro in ``text``.

    clang-format (repo style, AlignEscapedNewlines: Left) puts every escaped
    newline of one macro in the same column: one space after the longest
    continued line. Template lines only need to end in a backslash; the
    padding in front of it is recomputed here, so it follows the length of
    the substituted names.
    """
    lines = text.split("\n")
    out = []
    group = []
    for line in lines:
        stripped = line.rstrip()
        if stripped.endswith("\\"):
            group.append(stripped[:-1].rstrip())
            continue
        if group:
            width = max(len(g) for g in group) + 1
            out.extend(g.ljust(width) + "\\" for g in group)
            group = []
        out.append(line)
    if group:
        width = max(len(g) for g in group) + 1
        out.extend(g.ljust(width) + "\\" for g in group)
    return "\n".join(out)


def one_line_macro(head: str, body: str, limit: int = 120) -> str:
    """``#define head body`` on one line when it fits, else body on a continued line."""
    one = f"#define {head} {body}"
    if len(one) <= limit:
        return one
    return f"#define {head} \\\n    {body}"


def layout_call(indent: str, head: str, args: list, tail: str = "", limit: int = 120, decl: bool = False) -> list:
    """Lay out ``head(args)tail`` (a call or a declaration) like clang-format.

    One line when it fits. Otherwise the arguments are bin-packed aligned
    after "(" when each of them fits there, else they move to the next line
    behind "(" indented 4 more than ``indent``, bin-packed as well. ``limit``
    is 118 inside a macro body (room for the trailing " \\"). For a call the
    aligned form is only kept when it needs no more lines than the broken one;
    a declaration (``decl``) always keeps it.
    """
    one = f"{indent}{head}({', '.join(args)}){tail}"
    if len(one) <= limit or not args:
        return [one]
    pieces = [arg + ("," if i < len(args) - 1 else f"){tail}") for i, arg in enumerate(args)]

    def pack(lines, pad):
        for piece in pieces[1:]:
            if len(lines[-1]) + 1 + len(piece) <= limit:
                lines[-1] += " " + piece
            else:
                lines.append(pad + piece)
        return lines

    broken = pack([f"{indent}{head}(", indent + "    " + pieces[0]], indent + "    ")
    aligned = len(indent) + len(head) + 1
    if all(aligned + len(piece) <= limit for piece in pieces):
        lines = pack([f"{indent}{head}(" + pieces[0]], " " * aligned)
        if decl or len(lines) <= len(broken):
            return lines
    return broken


def macro_call(indent: str, head: str, args: list) -> str:
    """A ``head(args);`` statement inside a macro body, continuation lines joined with " \\"."""
    return " \\\n".join(layout_call(indent, head, args, ";", limit=118))


def info_method(name: str) -> str:
    """The Info() member of a module class, one line when it fits in 120 columns."""
    body = f'return ibmw::ModuleDescriptor{{.module_name = "{name}"}};'
    line = f"    ibmw::ModuleDescriptor Info() const override {{ {body} }}"
    if len(line) <= 120:
        return line
    return f"    ibmw::ModuleDescriptor Info() const override\n    {{\n        {body}\n    }}"


def lambda_call(indent: str, head: str, args: list, lambda_head: str, body: list, limit: int = 120) -> str:
    """``head(args..., lambda_head { body });`` with a trailing lambda, as clang-format lays it out.

    ``body`` lines carry no indentation; they are indented 4 more than the
    line that opens the lambda.
    """
    pieces = [f"{arg}," for arg in args] + [f"{lambda_head} {{"]
    one = f"{indent}{head}({' '.join(pieces)}"
    if len(one) <= limit:
        return "\n".join([one] + [f"{indent}    {line}" if line else "" for line in body] + [f"{indent}}});"])

    def pack(first, pad):
        lines = [first]
        for piece in pieces[1:]:
            if len(lines[-1]) + 1 + len(piece) <= limit:
                lines[-1] += " " + piece
            else:
                lines.append(pad + piece)
        # The lambda body and its close are indented relative to the line the lambda starts on.
        inner = pad if len(lines) > 1 or first.startswith(pad) else indent
        lines.extend(f"{inner}    {line}" if line else "" for line in body)
        lines.append(f"{inner}}});")
        return lines

    broken = pack(indent + "    " + pieces[0], indent + "    ")
    broken.insert(0, f"{indent}{head}(")
    pad = " " * (len(indent) + len(head) + 1)
    aligned = pack(f"{indent}{head}(" + pieces[0], pad)
    if len(pieces) > 1 and all(len(line) <= limit for line in aligned) and len(aligned) <= len(broken):
        return "\n".join(aligned)
    return "\n".join(broken)


def _lambda_layouts(col: int, params: list, body: str, limit: int):
    """Yield (lines, inline, single) for a ``[this](params)`` lambda whose text starts at column ``col``.

    ``lines[0]`` is the text that goes at ``col``; further lines are complete
    (parameters bin-packed and aligned behind "[this](").  ``inline`` tells
    whether ``{ body });`` is already on the last line, ``single`` whether all
    parameters are on one line.
    """
    inline_tail = f" {{ {body} }});"
    lam = f"[this]({', '.join(params)})"
    if col + len(lam) + len(inline_tail) <= limit:
        yield [lam + inline_tail], True, True
    if col + len(lam) + 2 <= limit:
        yield [lam + " {"], False, True
    pad = " " * (col + len("[this]("))
    lines = [" " * col + "[this](" + params[0]]
    for param in params[1:]:
        if len(lines[-1]) + 2 + len(param) + 1 <= limit:
            lines[-1] += ", " + param
        else:
            lines[-1] += ","
            lines.append(pad + param)
    lines[-1] += ")"
    if len(lines) == 1 or any(len(line) > limit for line in lines[:-1]):
        return
    lines[0] = lines[0][col:]
    if len(lines[-1]) + len(inline_tail) <= limit:
        yield lines[:-1] + [lines[-1] + inline_tail], True, False
    if len(lines[-1]) + 2 <= limit:
        yield lines[:-1] + [lines[-1] + " {"], False, False


def sole_lambda_call(indent: str, head: str, params: list, body_call: tuple, lhs: str = "",
                     limit: int = 120) -> list:
    """``lhs head([this](params) { body });`` with a one-statement lambda, laid out like clang-format.

    ``head`` is the callee (``obj.Method``), ``lhs`` an optional ``"type var = "``,
    ``body_call`` the ``(head, args)`` of the call statement forming the body.
    """
    body = f"{body_call[0]}({', '.join(body_call[1])});"
    first = f"{indent}{lhs}{head}("
    nxt = indent + "    "
    candidates = []

    def build(lead, start, layout, base):
        lines, inline, _ = layout
        out = lead + [start + lines[0]] + lines[1:]
        wrapped = 0
        if not inline:
            body_lines = layout_call(f"{base}    ", body_call[0], body_call[1], ";", limit=limit)
            wrapped = 2 if len(body_lines) > 1 else 0
            out += body_lines + [f"{base}}});"]
        return wrapped, out

    for layout in _lambda_layouts(len(first), params, body, limit):
        rank = {(True, True): 1, (False, True): 3, (True, False): 4, (False, False): 7}[layout[1:]]
        wrapped, lines = build([], first, layout, indent)
        candidates.append((rank + wrapped, lines))
    for layout in _lambda_layouts(len(nxt), params, body, limit):
        rank = {(True, True): 2, (True, False): 5, (False, True): 6, (False, False): 8}[layout[1:]]
        wrapped, lines = build([first], nxt, layout, nxt)
        candidates.append((rank + wrapped, lines))
    if lhs:
        broken = f"{nxt}{head}("
        for layout in _lambda_layouts(len(broken), params, body, limit):
            if layout[1:] == (True, False):
                candidates.append((4.5, build([f"{indent}{lhs.rstrip()}"], broken, layout, nxt)[1]))
    if not candidates:
        return [first, f"{nxt}[this]({', '.join(params)}) {{", f"{nxt}    {body}", f"{nxt}}});"]
    return min(candidates, key=lambda c: c[0])[1]


def assign_call(indent: str, lhs: str, head: str, args: list, limit: int = 120) -> str:
    """``lhs = head(args);`` laid out like clang-format.

    One line when it fits; else the break goes after "=" when the call then
    fits on the next line (indented 4 more); else the call itself wraps.
    """
    one = f"{indent}{lhs} = {head}({', '.join(args)});"
    nxt = f"{indent}    {head}({', '.join(args)});"
    if len(one) <= limit:
        return one
    if len(nxt) <= limit:
        return f"{indent}{lhs} =\n{nxt}"
    return "\n".join(layout_call(indent, f"{lhs} = {head}", args, ";", limit=limit))


def member_decl(indent: str, decl_type: str, var: str, limit: int = 120) -> str:
    """``decl_type var;`` with the variable on the next line (indented 4 more) when too long."""
    one = f"{indent}{decl_type} {var};"
    if len(one) <= limit:
        return one
    return f"{indent}{decl_type}\n{indent}    {var};"
