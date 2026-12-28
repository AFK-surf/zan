#!/usr/bin/env python3
"""Check Win32 SDK header ordering and <windows.h> min/max macro safety under engine/overlay/."""

from __future__ import annotations

import pathlib
import re
import subprocess
import sys

WIN_SDK_DEP_HEADERS = (
    "commctrl",
    "dwmapi",
    "shellapi",
    "shobjidl",
    "shobjidl_core",
    "shlobj",
    "knownfolders",
    "objbase",
    "combaseapi",
    "ole2",
    "shlwapi",
    "uxtheme",
    "psapi",
    "tlhelp32",
    "propsys",
    "wincrypt",
    "wintrust",
    "winhttp",
    "version",
    "d3d11",
    "dxgi",
    "dxgi1_2",
    "dxgi1_6",
    "dcomp",
)
SOURCE_GLOBS = ("*.cc", "*.c", "*.mm", "*.h")
HEADER_SUFFIXES = (".h", ".hpp")
MINMAX_SUFFIXES = (".h", ".hpp", ".cc", ".cpp")

_DEP_ALT = "|".join(WIN_SDK_DEP_HEADERS)
_LINE_SPLICE_RE = re.compile(r"\\\r?\n")
_STRIP_RE = re.compile(
    r'(?P<raw>\b(?:u8|u|U|L)?R"([^\s()\\]{0,16})\([\s\S]*?\)\2")'
    r'|(?P<keep>"(?:\\.|[^"\\\n])*"|(?<![0-9a-fA-F_])\'(?:\\.|[^\'\\\n])*\')'
    r"|(?P<line>//[^\n]*)"
    r"|(?P<block>/\*[\s\S]*?\*/)"
)
_IF_RE = re.compile(r"^\s*#\s*if(?:n?def)?\b")
_ELIF_RE = re.compile(r"^\s*#\s*elif(?:n?def)?\b")
_ELSE_RE = re.compile(r"^\s*#\s*else\b")
_ENDIF_RE = re.compile(r"^\s*#\s*endif\b")
_WIN_RE = re.compile(r'^\s*#\s*include\s*(?:<windows\.h>|"windows\.h")', re.IGNORECASE)
_NOMINMAX_DEF_RE = re.compile(r"^\s*#\s*define\s+NOMINMAX\b")
_NOMINMAX_UNDEF_RE = re.compile(r"^\s*#\s*undef\s+NOMINMAX\b")
_IFNDEF_NOMINMAX_RE = re.compile(
    r"^\s*#\s*(?:ifndef\s+NOMINMAX|if\s+!\s*defined\s*(?:\(\s*NOMINMAX\s*\)|NOMINMAX))\s*$"
)
_BARE_MINMAX_RE = re.compile(r"\bstd::(min|max)\s*\(")
_HUNK_RE = re.compile(r"^@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
_DEP_RE = re.compile(
    rf'^\s*#\s*include\s*(?:<({_DEP_ALT})\.h>|"({_DEP_ALT})\.h")',
    re.IGNORECASE,
)


def strip_non_code(text: str) -> str:
    spliced = _LINE_SPLICE_RE.sub("", text)

    def _replace(m: re.Match[str]) -> str:
        if m.group("keep") is not None:
            return m.group(0)
        if m.group("raw") is not None:
            return "\n" * m.group(0).count("\n")
        if m.group("block") is not None:
            return " "
        return ""

    return _STRIP_RE.sub(_replace, spliced)


def strip_comments_preserving_lines(text: str) -> str:
    """Strip comments and raw strings while preserving 1-based line numbers and keeping single-line strings."""
    def _replace(m: re.Match[str]) -> str:
        if m.group("keep") is not None:
            return m.group(0)
        nl = m.group(0).count("\n")
        return "\n" * nl if nl else " "

    return _STRIP_RE.sub(_replace, text)


def strip_comments_and_strings(text: str) -> str:
    """Strip C/C++ comments, string/char literals, and raw strings while preserving 1-based line numbers."""
    def _replace(m: re.Match[str]) -> str:
        nl = m.group(0).count("\n")
        return "\n" * nl if nl else " "

    return _STRIP_RE.sub(_replace, text)


def _analyze_nominmax(raw: str) -> tuple[bool, bool, list[bool]]:
    """Track NOMINMAX across preprocessor branches and #undef, preserving 1-based line alignment.

    Returns (has_windows_h, windows_h_without_nominmax, nominmax_active_per_line).
    """
    cleaned = strip_comments_preserving_lines(raw)
    # Each frame: [cur, all_prev, saw_else, parent_cur, is_ifndef_nominmax]
    stack: list[list[bool]] = [[False, True, False, False, False]]
    has_win = False
    win_without_nominmax = False
    per_line: list[bool] = []
    for line in cleaned.splitlines():
        if _IF_RE.match(line):
            parent_cur = stack[-1][0]
            stack.append([parent_cur, True, False, parent_cur, bool(_IFNDEF_NOMINMAX_RE.match(line))])
        elif _ELIF_RE.match(line):
            if len(stack) > 1:
                top = stack[-1]
                top[1] = top[1] and top[0]
                top[0] = top[3]
                top[4] = False
        elif _ELSE_RE.match(line):
            if len(stack) > 1:
                top = stack[-1]
                top[1] = top[1] and top[0]
                top[0] = top[3]
                top[2] = True
                top[4] = False
        elif _ENDIF_RE.match(line):
            if len(stack) > 1:
                frame = stack.pop()
                if frame[2]:
                    stack[-1][0] = frame[1] and frame[0]
                elif frame[4]:
                    stack[-1][0] = frame[0]
                else:
                    stack[-1][0] = frame[3] and frame[1] and frame[0]
        elif _NOMINMAX_DEF_RE.match(line):
            stack[-1][0] = True
        elif _NOMINMAX_UNDEF_RE.match(line):
            stack[-1][0] = False
        elif _WIN_RE.match(line):
            has_win = True
            if not stack[-1][0]:
                win_without_nominmax = True
        per_line.append(stack[-1][0])
    return has_win, win_without_nominmax, per_line


def find_win_header_minmax_violations(root: pathlib.Path) -> list[str]:
    """Check engine/overlay headers that include <windows.h> for NOMINMAX and bare std::min/max."""
    overlay = root / "engine" / "overlay"
    if not overlay.is_dir():
        return []
    files = sorted({p for suffix in HEADER_SUFFIXES for p in overlay.rglob(f"*{suffix}")})
    bad: list[str] = []
    for path in files:
        raw = path.read_text(encoding="utf-8-sig", errors="replace")
        has_win, win_without_nominmax, _ = _analyze_nominmax(raw)
        if not has_win:
            continue
        rel = path.relative_to(root).as_posix()
        if win_without_nominmax:
            bad.append(
                f"{rel} includes <windows.h> without prior #define NOMINMAX "
                "(can break std::min/std::max in downstream TUs)"
            )
        code = strip_comments_and_strings(raw)
        for lineno, line in enumerate(code.splitlines(), start=1):
            m = _BARE_MINMAX_RE.search(line)
            if m:
                fn = m.group(1)
                bad.append(
                    f"{rel}:{lineno}: bare std::{fn}(...) in <windows.h> header; "
                    f"use (std::{fn})(...) or a conditional expression"
                )
    return bad


def _parse_added_lines(diff_text: str) -> dict[str, set[int]]:
    added: dict[str, set[int]] = {}
    cur_file: str | None = None
    in_header = False
    rem_old = 0
    rem_new = 0
    for line in diff_text.splitlines():
        if rem_old > 0 or rem_new > 0:
            if line.startswith("+"):
                rem_new = max(0, rem_new - 1)
                continue
            if line.startswith("-"):
                rem_old = max(0, rem_old - 1)
                continue
            if line.startswith(" "):
                rem_old = max(0, rem_old - 1)
                rem_new = max(0, rem_new - 1)
                continue
            if line.startswith("\\"):
                continue
            rem_old = rem_new = 0
        if line.startswith("diff --git "):
            cur_file = None
            in_header = True
            continue
        if in_header and line.startswith("+++ "):
            target = line[4:].strip()
            cur_file = target[2:] if target.startswith("b/") else None
            in_header = False
            continue
        if cur_file is None:
            continue
        m = _HUNK_RE.match(line)
        if m:
            old_count = int(m.group(1)) if m.group(1) is not None else 1
            new_start = int(m.group(2))
            new_count = int(m.group(3)) if m.group(3) is not None else 1
            rem_old = old_count
            rem_new = new_count
            if new_count > 0:
                added.setdefault(cur_file, set()).update(range(new_start, new_start + new_count))
    return added


def find_diff_minmax_violations(root: pathlib.Path, base_ref: str) -> list[str]:
    """Check added/modified lines under engine/overlay/ against base_ref for bare std::min/max."""
    proc = subprocess.run(
        ["git", "-C", str(root), "diff", "--unified=0", "--no-renames", base_ref, "--", "engine/overlay"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    if proc.returncode != 0:
        return [f"git diff against {base_ref} failed: {proc.stderr.strip()}"]
    added_by_file = _parse_added_lines(proc.stdout)
    bad: list[str] = []
    for rel in sorted(added_by_file):
        path = root / rel
        if not path.is_file() or path.suffix.lower() not in MINMAX_SUFFIXES:
            continue
        raw = path.read_text(encoding="utf-8-sig", errors="replace")
        is_header = path.suffix.lower() in HEADER_SUFFIXES
        has_win, win_without_nominmax, nominmax_per_line = _analyze_nominmax(raw)
        if is_header and has_win:
            # Already checked in full by find_win_header_minmax_violations; avoid duplicate errors.
            continue
        code_lines = strip_comments_and_strings(raw).splitlines()
        for lineno in sorted(added_by_file[rel]):
            if 1 <= lineno <= len(code_lines):
                if not is_header and not win_without_nominmax and nominmax_per_line[lineno - 1]:
                    continue
                m = _BARE_MINMAX_RE.search(code_lines[lineno - 1])
                if m:
                    fn = m.group(1)
                    bad.append(
                        f"{rel}:{lineno}: bare std::{fn}(...) can collide with Windows <windows.h> min/max macros; "
                        f"use (std::{fn})(...) or a conditional expression"
                    )
    return bad


def find_violations(root: pathlib.Path, *, base_ref: str | None = None) -> list[str]:
    overlay = root / "engine" / "overlay"
    if not overlay.is_dir():
        return []
    files = sorted({p for pattern in SOURCE_GLOBS for p in overlay.rglob(pattern)})
    bad: list[str] = []
    for path in files:
        cleaned = strip_non_code(path.read_text(encoding="utf-8-sig", errors="replace"))
        # Each frame: [cur_has_win, all_prev_branches_had_win, saw_else]
        stack: list[list[bool]] = [[False, True, False]]
        for line in cleaned.splitlines():
            if _IF_RE.match(line):
                stack.append([False, True, False])
            elif _ELIF_RE.match(line):
                top = stack[-1]
                top[1] = top[1] and top[0]
                top[0] = False
            elif _ELSE_RE.match(line):
                top = stack[-1]
                top[1] = top[1] and top[0]
                top[0] = False
                top[2] = True
            elif _ENDIF_RE.match(line):
                if len(stack) > 1:
                    frame = stack.pop()
                    if frame[2] and frame[1] and frame[0]:
                        stack[-1][0] = True
            elif _WIN_RE.match(line):
                stack[-1][0] = True
            else:
                m_dep = _DEP_RE.match(line)
                if m_dep and not any(frame[0] for frame in stack):
                    hdr = m_dep.group(1) or m_dep.group(2)
                    rel = path.relative_to(root).as_posix()
                    bad.append(f"{rel} includes <{hdr}.h> without prior <windows.h>")
                    break
    bad.extend(find_win_header_minmax_violations(root))
    if base_ref:
        bad.extend(find_diff_minmax_violations(root, base_ref))
    return bad


def main(argv: list[str]) -> int:
    base_ref: str | None = None
    positional: list[str] = []
    i = 1
    while i < len(argv):
        if argv[i] == "--base" and i + 1 < len(argv):
            base_ref = argv[i + 1]
            i += 2
        else:
            positional.append(argv[i])
            i += 1
    root = pathlib.Path(positional[0]) if positional else pathlib.Path(__file__).resolve().parents[2]
    bad = find_violations(root, base_ref=base_ref)
    for line in bad:
        print(f"ERROR: {line}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
