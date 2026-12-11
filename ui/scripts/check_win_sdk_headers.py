#!/usr/bin/env python3
"""Check that Win32 SDK headers under engine/overlay/ are included after <windows.h>."""

from __future__ import annotations

import pathlib
import re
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


def find_violations(root: pathlib.Path) -> list[str]:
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
    return bad


def main(argv: list[str]) -> int:
    root = pathlib.Path(argv[1]) if len(argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
    bad = find_violations(root)
    for line in bad:
        print(f"ERROR: {line}", file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
