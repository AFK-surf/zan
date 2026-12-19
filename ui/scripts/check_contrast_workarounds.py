#!/usr/bin/env python3
"""Fail if any ui/packages/**/*_test.pion filters contrast_faults() without // INFRA-WORKAROUND(invar):."""

from __future__ import annotations

import pathlib
import re
import sys

_WORKAROUND_RE = re.compile(r"//\s*INFRA-WORKAROUND\(invar\):\s*\S")
_DIRECT_FOR_RE = re.compile(r"\bfor\s+([A-Za-z_]\w*)\s+in\s+[^\n{]*\.contrast_faults\(\)")
_DIRECT_FILTER_RE = re.compile(r"\.contrast_faults\(\)\s*\.\s*filter\s*\(")
_BIND_RE = re.compile(r"\blet\s+(?:mut\s+)?([A-Za-z_]\w*)\s*(?::[^=]+)?=\s*[^\n;]*\.contrast_faults\(\)")
_TEST_HEADER_RE = re.compile(r'^\s*test\s+"')


def _strip_comments_and_strings(line: str) -> str:
    out: list[str] = []
    i = 0
    n = len(line)
    in_str = False
    while i < n:
        ch = line[i]
        if in_str:
            if ch == "\\" and i + 1 < n:
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == "/" and i + 1 < n and line[i + 1] == "/":
            break
        if ch == '"':
            in_str = True
            out.append('""')
            i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def _extract_brace_block(lines: list[str], start_idx: int) -> str:
    depth = 0
    started = False
    chunks: list[str] = []
    for idx in range(start_idx, min(len(lines), start_idx + 40)):
        code = _strip_comments_and_strings(lines[idx])
        for ch in code:
            if ch == "{":
                depth += 1
                started = True
            elif ch == "}" and started:
                depth -= 1
        chunks.append(code)
        if started and depth <= 0:
            break
    return "\n".join(chunks)


def _body_filters_var(body: str, var: str) -> bool:
    v = re.escape(var)
    patterns = (
        r"\bif\b",
        rf"!\s*{v}\.",
        rf"\b{v}\.(?:contains|starts_with|ends_with)\s*\(",
        rf"\.contains\s*\(\s*{v}\b",
    )
    return any(re.search(pat, body) for pat in patterns)


def _has_workaround_marker(lines: list[str], idx: int) -> bool:
    if _WORKAROUND_RE.search(lines[idx]):
        return True
    for back in range(1, 8):
        pos = idx - back
        if pos < 0:
            break
        line = lines[pos]
        if _WORKAROUND_RE.search(line):
            return True
        if _TEST_HEADER_RE.match(line):
            break
    return False


def find_violations_in_text(rel_path: str, text: str) -> list[str]:
    lines = text.splitlines()
    violations: list[str] = []
    flagged_lines: set[int] = set()
    # Track `let faults = t.contrast_faults()` bindings within a test block.
    bound_vars: set[str] = set()

    for idx, line in enumerate(lines):
        if _TEST_HEADER_RE.match(line):
            bound_vars.clear()
        code = _strip_comments_and_strings(line)
        if not code.strip():
            continue

        if _DIRECT_FILTER_RE.search(code):
            if not _has_workaround_marker(lines, idx) and idx not in flagged_lines:
                flagged_lines.add(idx)
                violations.append(
                    f"{rel_path}:{idx + 1}: contrast_faults().filter(...) requires // INFRA-WORKAROUND(invar): <reason & exit condition>"
                )
            continue

        m_for = _DIRECT_FOR_RE.search(code)
        if m_for:
            var = m_for.group(1)
            body = _extract_brace_block(lines, idx)
            if _body_filters_var(body, var) and not _has_workaround_marker(lines, idx) and idx not in flagged_lines:
                flagged_lines.add(idx)
                violations.append(
                    f"{rel_path}:{idx + 1}: filtering contrast_faults() requires // INFRA-WORKAROUND(invar): <reason & exit condition>"
                )
            continue

        m_bind = _BIND_RE.search(code)
        if m_bind:
            bound_vars.add(m_bind.group(1))
            continue

        for var in list(bound_vars):
            v = re.escape(var)
            if re.search(rf"\b{v}\s*\.\s*filter\s*\(", code):
                if not _has_workaround_marker(lines, idx) and idx not in flagged_lines:
                    flagged_lines.add(idx)
                    violations.append(
                        f"{rel_path}:{idx + 1}: filtering contrast_faults() binding '{var}' requires // INFRA-WORKAROUND(invar): <reason & exit condition>"
                    )
                continue
            m_var_for = re.search(rf"\bfor\s+([A-Za-z_]\w*)\s+in\s+{v}\b", code)
            if m_var_for:
                body = _extract_brace_block(lines, idx)
                if _body_filters_var(body, m_var_for.group(1)) and not _has_workaround_marker(lines, idx) and idx not in flagged_lines:
                    flagged_lines.add(idx)
                    violations.append(
                        f"{rel_path}:{idx + 1}: filtering contrast_faults() binding '{var}' requires // INFRA-WORKAROUND(invar): <reason & exit condition>"
                    )
    return violations


def find_violations(root: pathlib.Path) -> list[str]:
    packages = root / "ui" / "packages"
    if not packages.is_dir():
        return []
    violations: list[str] = []
    for path in sorted(packages.rglob("*_test.pion")):
        rel = path.relative_to(root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        violations.extend(find_violations_in_text(rel, text))
    return violations


def main(argv: list[str]) -> int:
    root = pathlib.Path(argv[1]).resolve() if len(argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
    violations = find_violations(root)
    if violations:
        sys.stderr.write(
            "ERROR: unregistered contrast_faults() filtering in Pion tests "
            "(remove the filter or annotate with // INFRA-WORKAROUND(invar): <root cause & exit condition>):\n"
        )
        for v in violations:
            sys.stderr.write(f"  {v}\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
