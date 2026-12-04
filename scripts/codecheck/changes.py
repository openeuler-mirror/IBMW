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

"""Collect the changed files and added lines of a change and scan the added lines.

Imported by self_check.py; the subcommands below give the same data for manual
use or other scripts. The change is the difference between BASE (a commit,
normally the merge base with the target branch) and the work tree, so staged
and unstaged edits count, plus untracked files that are not ignored. With
--all every line of every tracked or untracked file counts as added.

A file deleted and re-added under the same name with another C/C++ suffix of
the same kind (source x.cc -> x.cpp, header x.hpp -> x.h) is treated as a
rename even when git does not pair the two, so only the lines that really
changed count as added.

The line detectors look at code only: in C/C++ files string and character
literals and comments are removed first (block comments are followed across
the lines of the file), and in Python files comments are removed with the
tokenize module. The C++ detectors (unsafe functions, default lambda captures)
apply to C/C++ files and to the code generators and their templates only.

Usage:
  changes.py prepare --base COMMIT [--all] [--build-dir DIR] --out DIR
      writes into the output directory:
        files.lst        changed files that exist (NUL separated)
        added.json       {path: [added line numbers]}
        old_paths.json   base commit and the base path of every changed file
        det_<name>.txt   detector findings, one "path:line: text" per line
        tidy_units.lst   translation units for the naming check (NUL separated),
                         only with --build-dir and compile_commands.json
  changes.py tidy-filter --out DIR < clang-tidy-output
      prints the clang-tidy warnings on added lines whose identifier is new,
      that is, not already in the base version of the file
"""
import argparse
import difflib
import json
import os
import pathlib
import io
import re
import subprocess
import sys
import tokenize

REPO = pathlib.Path(__file__).resolve().parents[2]
CXX_SUFFIXES = (".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inc", ".ipp")
CXX_SOURCE_SUFFIXES = (".c", ".cc", ".cpp", ".cxx")
LEGACY_SUFFIXES = (".cc", ".cxx", ".hh", ".hpp", ".hxx")
CXX_HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".inc", ".ipp")
TEMPLATE_SUFFIXES = (".j2", ".jinja2")
CODE_SUFFIXES = CXX_SUFFIXES + (".py", ".sh", ".bash", ".cmake", ".yaml", ".yml") + TEMPLATE_SUFFIXES
HASH_COMMENT_SUFFIXES = (".sh", ".bash", ".cmake", ".yaml", ".yml")
GENERATOR_PATH = re.compile(r"src/tools/(?:ibmw_gen|ibmw_cli|[^/]*gen_rpc[^/]*)/")
# C++ raw string opening: optional encoding prefix, R, quote, delimiter of up to 16 characters, parenthesis.
RAW_STRING = re.compile(r'(?<!\w)(?:u8|[uUL])?R"([^()\\\s]{0,16})\(')
EXCLUDED_PREFIXES = ("third_party/",)
TIDY_WARNING = re.compile(r"^(.+?):(\d+):\d+: warning: (.*)$")
QUOTED_NAME = re.compile(r"'([A-Za-z_]\w*)'")


def private_path_pattern():
    """Personal absolute paths; built from parts so this file does not match itself."""
    roots = ["/" + "home" + "/[A-Za-z0-9_.-]+", "/" + "Users" + "/[A-Za-z0-9_.-]+", "/" + "go" + "/",
             "/" + "tmp" + "/" + "opencode"]
    return re.compile(r"(?<![\w.:/-])(?:" + "|".join(roots) + r")")


# The marker words are split so that this file does not report itself.
TODO_WORDS = ["TO" + "DO", "TB" + "D", "FIX" + "ME"]
# Functions reported by the unsafe-functions detector; the skill ibmw-code-style lists the replacements.
UNSAFE_FUNCTIONS = ("memcpy", "memset", "memmove", "strcpy", "strcat", "sprintf", "snprintf", "vsprintf", "sscanf")
# Detector name: (file kind, pattern). The kinds are resolved by applies().
DETECTORS = {
    "unsafe-functions": ("cxx-or-generator", re.compile(
        r"(?<![\w.>])(?:std::)?(?:" + "|".join(UNSAFE_FUNCTIONS) + r")\s*\(")),
    "todo-markers": ("code", re.compile(r"\b(?:" + "|".join(TODO_WORDS) + r")\b")),
    "lambda-default-capture": ("cxx-or-generator", re.compile(r"\[\s*[&=]\s*(?:\]|,)")),
    "unsafe-exec": ("cxx-or-python", None),
    "private-paths": ("any", private_path_pattern()),
}
UNSAFE_EXEC = {
    "cxx": re.compile(r"(?<![\w.>])(?:std::)?system\s*\("),
    "py": re.compile(r"\bshell\s*=\s*True\b|\byaml\.load\s*\((?!.*SafeLoader)|\bos\.system\s*\("),
}


def git(*args, check=True):
    """Run git in the repository and return stdout."""
    proc = subprocess.run(["git", "-C", str(REPO), "-c", "core.quotePath=false", *args],
                          capture_output=True, check=False)
    if check and proc.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)} failed: {os.fsdecode(proc.stderr).strip()}")
    return os.fsdecode(proc.stdout)


def git_z(*args):
    """Run git and split NUL separated output."""
    return [item for item in git(*args).split("\0") if item]


def excluded(path):
    """Tell whether a path is outside the scope of the checks."""
    return path.startswith(EXCLUDED_PREFIXES)


def read_lines(path):
    """Return the lines of a work-tree file, or None for unreadable or binary files."""
    data = (REPO / path).read_bytes()
    if b"\0" in data:
        return None
    return data.decode("utf-8", errors="replace").splitlines()


def name_status(base):
    """Return {path: (status, old_path)} for the change from base to the work tree."""
    fields = git_z("diff", "--no-ext-diff", "--name-status", "-z", "-M", base, "--")
    result = {}
    index = 0
    while index < len(fields):
        status = fields[index]
        if status[0] in "RC":
            result[fields[index + 2]] = (status[0], fields[index + 1])
            index += 3
        else:
            result[fields[index + 1]] = (status[0], fields[index + 1])
            index += 2
    for path in git_z("ls-files", "--others", "--exclude-standard", "-z"):
        result.setdefault(path, ("A", path))
    return result


def pair_suffix_renames(status):
    """Turn a deleted x.cc plus an added x.cpp (or x.hpp plus x.h) into a rename; never pair source with header."""
    def key(path):
        return os.path.splitext(path)[0], path.endswith(CXX_HEADER_SUFFIXES)

    deleted = {key(p): p for p, (s, _) in status.items() if s == "D" and p.endswith(CXX_SUFFIXES)}
    for path, (state, _) in list(status.items()):
        if state == "A" and path.endswith(CXX_SUFFIXES) and key(path) in deleted:
            old = deleted.pop(key(path))
            status[path] = ("R", old)
            del status[old]


def paired_added(base, old, new):
    """Return {line: text} of the lines of new that are not in base:old."""
    new_lines = read_lines(new)
    if new_lines is None:
        return {}
    old_lines = git("show", f"{base}:{old}").splitlines()
    found = {}
    matcher = difflib.SequenceMatcher(None, old_lines, new_lines, autojunk=False)
    for tag, _, _, first, last in matcher.get_opcodes():
        if tag in ("replace", "insert"):
            found.update({number + 1: new_lines[number] for number in range(first, last)})
    return found


def collect(base, all_files):
    """Return (files, added, new_files, old_paths); added maps path to {line: text}."""
    status = name_status(base)
    pair_suffix_renames(status)
    paths = set(status)
    for flags in ((base, "HEAD"), ("--cached", "HEAD"), ()):
        paths.update(git_z("diff", "--no-ext-diff", "--name-only", "-z", *flags, "--"))
    if all_files:
        paths.update(git_z("ls-files", "-z"))
    files, added, new_files, old_paths = [], {}, [], {}
    for path in sorted(paths):
        full = REPO / path
        if excluded(path) or not full.is_file() or full.resolve() != full:
            continue
        files.append(path)
        state, old = status.get(path, ("M", path))
        if state == "A":
            new_files.append(path)
        if all_files or state == "A":
            lines = dict(enumerate(read_lines(path) or [], 1))
        else:
            old_paths[path] = old
            lines = paired_added(base, old, path)
        if lines:
            added[path] = lines
    return files, added, new_files, old_paths


def is_cxx(path):
    """Recognize C and C++ sources, headers, and include fragments."""
    return path.endswith(CXX_SUFFIXES) or ".inc." in pathlib.Path(path).name


def is_generator(path):
    """Tell whether a path belongs to a code generator or a template that emits C++."""
    return GENERATOR_PATH.match(path) is not None or path.endswith(TEMPLATE_SUFFIXES)


def applies(name, path):
    """Tell whether detector name looks at the lines of path."""
    kind = DETECTORS[name][0] if name in DETECTORS else "new-file"
    if kind == "cxx-or-generator":
        return is_cxx(path) or is_generator(path)
    if kind == "code":
        return is_cxx(path) or path.endswith(CODE_SUFFIXES)
    if kind == "cxx-or-python":
        return is_cxx(path) or path.endswith(".py")
    if kind == "new-file":
        return is_cxx(path)
    return True


def literal_end(text, pos):
    """Return the index after the string or character literal that starts with the quote at pos."""
    quote = text[pos]
    pos += 1
    while pos < len(text):
        if text[pos] == "\\":
            pos += 2
        elif text[pos] == quote:
            return pos + 1
        else:
            pos += 1
    return len(text)


def strip_cxx_line(text, state=None):
    """Return (code, state): text without literals and comments.

    state is None, or the text that closes an open block comment or raw string
    on an earlier line; pass the returned state to the call for the next line.
    Literals become empty quotes, so a "//" inside a string does not cut the line.
    """
    out = []
    pos = 0
    while pos < len(text):
        if state is not None:
            end = text.find(state, pos)
            if end < 0:
                return "".join(out), state
            out.append(" " if state == "*/" else '""')
            pos, state = end + len(state), None
            continue
        if text.startswith("//", pos):
            break
        if text.startswith("/*", pos):
            pos, state = pos + 2, "*/"
            continue
        raw = RAW_STRING.match(text, pos)
        if raw:
            pos, state = raw.end(), ")" + raw.group(1) + '"'
            continue
        char = text[pos]
        word = re.search(r"\w+$", text[:pos]) if char == "'" else None
        if char == '"' or (char == "'" and not (word and word.group(0)[0].isdigit())):
            out.append(char * 2)
            pos = literal_end(text, pos)
            continue
        out.append(char)
        pos += 1
    return "".join(out), state


def surrounding_lines(path, lines):
    """Return all lines of the work-tree file when they hold the given added lines, else None."""
    try:
        full = read_lines(path)
    except OSError:
        return None
    if full is None or any(number > len(full) or full[number - 1] != text for number, text in lines.items()):
        return None
    return full


def cxx_code(path, lines):
    """Map added line numbers to code, following comments over the whole file when it is readable."""
    full = surrounding_lines(path, lines)
    whole = full is not None
    code, state, previous = {}, None, None
    for number, text in enumerate(full, 1) if whole else sorted(lines.items()):
        if not whole and (previous is None or number != previous + 1):
            state = None
        previous = number
        if not whole and state is None and re.match(r"\s*\*(?:\s|$)", text):
            # Added lines without the file around them: a " * text" line is taken as part of a block comment.
            stripped, state = strip_cxx_line(text, "*/")
            state = None if state == "*/" else state
        else:
            stripped, state = strip_cxx_line(text, state)
        if number in lines:
            code[number] = stripped
    return code


def python_comments(text):
    """Return {line: column} of the comments in Python source, or None when it does not tokenize."""
    found = {}
    try:
        for token in tokenize.generate_tokens(io.StringIO(text).readline):
            if token.type == tokenize.COMMENT:
                found[token.start[0]] = token.start[1]
    except (tokenize.TokenError, SyntaxError):
        return None
    return found


def python_code(path, lines):
    """Map added line numbers to code without comments, using the tokenize module."""
    full = surrounding_lines(path, lines)
    comments = None if full is None else python_comments("\n".join(full) + "\n")
    code = {}
    for number, text in lines.items():
        if comments is None:
            # The file is not readable or not valid Python: tokenize the line alone, else keep it whole.
            single = python_comments(text + "\n")
            column = (single or {}).get(1)
        else:
            column = comments.get(number)
        code[number] = text if column is None else text[:column]
    return code


def code_lines(path, lines):
    """Map added line numbers to the code part of the line, without comments (and C/C++ literals)."""
    if is_cxx(path) or path.endswith(TEMPLATE_SUFFIXES):
        return cxx_code(path, lines)
    if path.endswith(".py"):
        return python_code(path, lines)
    if path.endswith(HASH_COMMENT_SUFFIXES):
        return {number: re.sub(r"(?:^|\s)#.*", "", text) for number, text in lines.items()}
    return dict(lines)


def line_hit(name, path, text, code):
    """Tell whether detector name reports an added line, given its full text and its code part."""
    if not applies(name, path):
        return False
    pattern = DETECTORS[name][1]
    if name == "unsafe-exec":
        return UNSAFE_EXEC["cxx" if is_cxx(path) else "py"].search(code) is not None
    if name in ("todo-markers", "private-paths"):
        return pattern.search(text) is not None
    return pattern.search(code) is not None


def detect(added, new_files):
    """Return {detector: [finding lines]}."""
    findings = {name: [] for name in DETECTORS}
    findings["new-cc-hpp-files"] = [f"{p}:1: new file with a .cc/.hpp style suffix; use .cpp/.h"
                                    for p in new_files if p.endswith(LEGACY_SUFFIXES)]
    for path, lines in sorted(added.items()):
        code = code_lines(path, lines)
        for number, text in sorted(lines.items()):
            for name in DETECTORS:
                if line_hit(name, path, text, code[number]):
                    findings[name].append(f"{path}:{number}: {text.strip()[:160]}")
    return findings


def project_name(sample_yaml):
    """Return project.name of an ibmw_gen yaml file without importing yaml, or None."""
    try:
        text = sample_yaml.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return None
    match = re.search(r"^project:[ \t]*\n(?:[ \t]+.*\n|[ \t]*\n)*?[ \t]+name:[ \t]*[\"']?([\w.-]+)", text, re.M)
    return match.group(1) if match else None


def generated_prefixes():
    """Return the in-tree ibmw_gen output directories, computed as scripts/regen_in_tree.sh does."""
    found = []
    template = REPO / "ibmw-template/ibmw_template.ibmw.yaml"
    for sample_yaml in sorted(REPO.glob("src/samples/cpp/*/*.ibmw.yaml")) + [template]:
        name = project_name(sample_yaml)
        if name is None:
            continue
        if sample_yaml != template and not name.endswith("_gen"):
            name += "_gen"
        found.append(sample_yaml.parent.relative_to(REPO).as_posix() + "/" + name + "/")
    return tuple(found)


def tidy_selection(build_dir, files):
    """Return compiled sources or direct includers and explicitly uncovered paths."""
    database = pathlib.Path(build_dir) / "compile_commands.json"
    entries = json.loads(database.read_text(encoding="utf-8"))
    units = {os.path.realpath(os.path.join(e["directory"], e["file"])) for e in entries}
    units = sorted(u for u in units if u.startswith(str(REPO) + os.sep) and pathlib.Path(u).is_file())
    missing = set(files)
    chosen = {u for u in units if os.path.relpath(u, REPO) in missing}
    missing.difference_update(os.path.relpath(u, REPO) for u in chosen)
    headers = {p for p in missing if not p.endswith(CXX_SOURCE_SUFFIXES)}
    for unit in units:
        if not headers:
            break
        text = pathlib.Path(unit).read_text(encoding="utf-8", errors="replace")
        includes = re.findall(r'^\s*#\s*include\s*"([^"\n]+)"', text, re.M)
        included = {os.path.normpath(os.path.join(os.path.dirname(unit), inc)) for inc in includes}
        covered = {p for p in headers if str(REPO / p) in included}
        if covered:
            chosen.add(unit)
            headers -= covered
            missing -= covered
    return sorted(chosen), sorted(missing)


def prepare(args):
    """The prepare subcommand."""
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    files, added, new_files, old_paths = collect(args.base, args.all)
    (out / "files.lst").write_text("".join(p + "\0" for p in files), encoding="utf-8")
    (out / "added.json").write_text(json.dumps({p: sorted(v) for p, v in added.items()}), encoding="utf-8")
    (out / "old_paths.json").write_text(json.dumps({"base": "" if args.all else args.base, "paths": old_paths}),
                                        encoding="utf-8")
    for name, lines in detect(added, new_files).items():
        (out / f"det_{name}.txt").write_text("".join(line + "\n" for line in lines), encoding="utf-8")
    if args.build_dir and (pathlib.Path(args.build_dir) / "compile_commands.json").is_file():
        units, _ = tidy_selection(args.build_dir, files)
        (out / "tidy_units.lst").write_text("".join(u + "\0" for u in units), encoding="utf-8")
    return 0


def tidy_filter(args):
    """The tidy-filter subcommand: keep naming warnings for new identifiers on added lines."""
    out = pathlib.Path(args.out)
    added = json.loads((out / "added.json").read_text(encoding="utf-8"))
    lines = {path: set(numbers) for path, numbers in added.items()}
    old = json.loads((out / "old_paths.json").read_text(encoding="utf-8"))
    for finding in naming_findings(sys.stdin, lines, old["base"], old["paths"]):
        print(finding)
    return 0


def naming_findings(output, lines, base, paths):
    """Yield naming warnings on added lines for new identifiers."""
    base_text = {}

    def existed(path, name):
        """Tell whether name is a word of the base version of path (never true in --all mode)."""
        if not base or path not in paths:
            return False
        if path not in base_text:
            base_text[path] = git("show", f"{base}:{paths[path]}", check=True)
        return re.search(rf"\b{re.escape(name)}\b", base_text[path]) is not None

    seen = set()
    for line in output:
        match = TIDY_WARNING.match(line.rstrip("\n"))
        if not match or not match.group(3).endswith("[readability-identifier-naming]"):
            continue
        path = os.path.relpath(os.path.realpath(REPO / match.group(1)), REPO)
        number = int(match.group(2))
        key = (path, number, match.group(3))
        if number not in lines.get(path, ()) or key in seen:
            continue
        seen.add(key)
        name = QUOTED_NAME.search(match.group(3))
        if name is None or not existed(path, name.group(1)):
            yield f"{path}:{number}: {match.group(3)}"


def main():
    """Command line entry point."""
    parser = argparse.ArgumentParser(description="Changed files and added lines of a change.")
    sub = parser.add_subparsers(dest="command", required=True)
    prep = sub.add_parser("prepare")
    prep.add_argument("--base", required=True, help="base commit")
    prep.add_argument("--all", action="store_true", help="treat every line of every file as added")
    prep.add_argument("--build-dir", help="build directory with compile_commands.json")
    prep.add_argument("--out", required=True, help="output directory")
    filt = sub.add_parser("tidy-filter")
    filt.add_argument("--out", required=True, help="directory written by prepare")
    args = parser.parse_args()
    return prepare(args) if args.command == "prepare" else tidy_filter(args)


if __name__ == "__main__":
    sys.exit(main())
