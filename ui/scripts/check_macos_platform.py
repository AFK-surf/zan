#!/usr/bin/env python3
"""Fail if production Pion UI files use raw macOS ui::platform() checks or match ui::platform()."""

from __future__ import annotations

import pathlib
import re
import sys

_SCAN_DIRS = (pathlib.Path("ui/packages/zan_shell/src"), pathlib.Path("ui/packages/shell_ui"))
_TOKEN_RE = re.compile(r"::|==|!=|[{}()\[\]=.,:;]|[+\-*/%]|[A-Za-z_]\w*|[0-9]+|[^\s]")
_STRIP_RE = re.compile(r'//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"')
_ARITH_OR_DOT = frozenset({"+", "-", "*", "/", "%", "."})
_GROUP_PREFIX_KEYWORDS = frozenset({"if", "while", "match", "return", "let", "else", "for", "in"})
_HINT = "(use proto::keys_are_macos(ui::platform()) for macOS; only ui::platform() == 3 for Windows)"


def _strip_comments_and_strings(text: str) -> str:
    return _STRIP_RE.sub(lambda m: "\n" * m.group(0).count("\n") or " ", text)


def _is_platform_var(scopes: list[dict[str, bool]], name: str) -> bool:
    return next((s[name] for s in reversed(scopes) if name in s), False)


def _is_call_prefix(code: str, toks: list[tuple[str, int]], paren_idx: int) -> bool:
    if paren_idx <= 0 or "\n" in code[toks[paren_idx - 1][1] : toks[paren_idx][1]]:
        return False
    tok = toks[paren_idx - 1][0]
    return tok in (")", "]") or (tok.isidentifier() and tok not in _GROUP_PREFIX_KEYWORDS)


def _extract_fn_params(toks: list[tuple[str, int]], i: int) -> list[str]:
    n, k = len(toks), i + 1
    if k < n and toks[k][0].isidentifier():
        k += 1
    if k < n and toks[k][0] == "[":
        b = 1
        k += 1
        while k < n and b > 0:
            b += (toks[k][0] == "[") - (toks[k][0] == "]")
            k += 1
    if k >= n or toks[k][0] != "(":
        return []
    params, depth, expect = [], 1, True
    k += 1
    while k < n and depth > 0:
        t = toks[k][0]
        if t in ("(", "["):
            depth += 1
            expect = False
        elif t in (")", "]"):
            depth -= 1
        elif depth == 1 and t == ",":
            expect = True
        elif depth == 1 and expect:
            if t == "mut":
                k += 1
                continue
            if t.isidentifier() and k + 1 < n and toks[k + 1][0] in (":", ",", ")"):
                params.append(t)
            expect = False
        k += 1
    return params


def _match_platform_fwd(toks: list[tuple[str, int]], i: int, scopes: list[dict[str, bool]]) -> int | None:
    n, depth = len(toks), 0
    while i < n and toks[i][0] == "(":
        depth += 1
        i += 1
    if i + 4 < n and [toks[i + o][0] for o in range(5)] == ["ui", "::", "platform", "(", ")"]:
        j = i + 5
    elif i < n and _is_platform_var(scopes, toks[i][0]) and (i == 0 or toks[i - 1][0] not in (".", "::")):
        j = i + 1
    else:
        return None
    for _ in range(depth):
        if j >= n or toks[j][0] != ")":
            return None
        j += 1
    return j


def _match_platform_bwd(code: str, toks: list[tuple[str, int]], i: int, scopes: list[dict[str, bool]]) -> bool:
    depth = 0
    while i >= 0 and toks[i][0] == ")" and not (i >= 1 and toks[i - 1][0] == "("):
        depth += 1
        i -= 1
    if i >= 4 and [toks[i - 4 + o][0] for o in range(5)] == ["ui", "::", "platform", "(", ")"]:
        j = i - 5
    elif i >= 0 and _is_platform_var(scopes, toks[i][0]) and (i == 0 or toks[i - 1][0] not in (".", "::")):
        j = i - 1
    else:
        return False
    for _ in range(depth):
        if j < 0 or toks[j][0] != "(":
            return False
        j -= 1
    return j < 0 or (toks[j][0] not in (".", "::") and not (depth > 0 and _is_call_prefix(code, toks, j + 1)))


def _is_zero_one(code: str, toks: list[tuple[str, int]], i: int, step: int) -> bool:
    n, depth = len(toks), 0
    open_p, close_p = ("(", ")") if step > 0 else (")", "(")
    while 0 <= i < n and toks[i][0] == open_p:
        depth += 1
        i += step
    if not (0 <= i < n) or toks[i][0] not in ("0", "1"):
        return False
    j = i + step
    if 0 <= j < n and toks[j][0] in _ARITH_OR_DOT:
        return False
    for _ in range(depth):
        if not (0 <= j < n) or toks[j][0] != close_p:
            return False
        j += step
    return not (0 <= j < n) or (toks[j][0] not in _ARITH_OR_DOT and not (step < 0 and depth > 0 and _is_call_prefix(code, toks, j + 1)))


def find_violations_in_text(rel_path: str, text: str) -> list[str]:
    code = _strip_comments_and_strings(text)
    toks = [(m.group(0), m.start()) for m in _TOKEN_RE.finditer(code)]
    scopes: list[dict[str, bool]] = [{}]
    pending_params: list[str] = []
    violations: list[str] = []
    n = len(toks)
    for i, (tok, pos) in enumerate(toks):
        if tok == "fn":
            pending_params = _extract_fn_params(toks, i)
        elif tok == "{":
            scopes.append({name: False for name in pending_params})
            pending_params = []
        elif tok in ("}", ";"):
            pending_params = []
            if tok == "}" and len(scopes) > 1:
                scopes.pop()
        elif tok == "let" and i + 1 < n:
            k = i + 2 if toks[i + 1][0] == "mut" else i + 1
            if k < n and toks[k][0].isidentifier():
                eq = k + 1
                while eq < n and toks[eq][0] not in ("=", "{", "}", ";", "let"):
                    eq += 1
                if eq < n and toks[eq][0] == "=":
                    end = _match_platform_fwd(toks, eq + 1, scopes)
                    scopes[-1][toks[k][0]] = end is not None and (end >= n or toks[end][0] not in ("==", "!=") and toks[end][0] not in _ARITH_OR_DOT)
        elif tok == "match" and _match_platform_fwd(toks, i + 1, scopes) is not None:
            violations.append(f"{rel_path}:{code.count(chr(10), 0, pos) + 1}: forbidden raw platform `match` {_HINT}")
        elif tok in ("==", "!=") and (
            (_is_zero_one(code, toks, i + 1, 1) and _match_platform_bwd(code, toks, i - 1, scopes))
            or (_is_zero_one(code, toks, i - 1, -1) and _match_platform_fwd(toks, i + 1, scopes) is not None)
        ):
            violations.append(f"{rel_path}:{code.count(chr(10), 0, pos) + 1}: forbidden raw macOS platform comparison `{tok}` {_HINT}")
    return violations


def find_violations(root: pathlib.Path) -> list[str]:
    violations: list[str] = []
    for rel_dir in _SCAN_DIRS:
        if (scan_dir := root / rel_dir).is_dir():
            for path in sorted(scan_dir.glob("*.pion")):
                if not path.name.endswith("_test.pion"):
                    violations.extend(find_violations_in_text(path.relative_to(root).as_posix(), path.read_text(encoding="utf-8", errors="replace")))
    return violations


def main(argv: list[str]) -> int:
    root = pathlib.Path(argv[1]).resolve() if len(argv) > 1 else pathlib.Path(__file__).resolve().parents[2]
    if violations := find_violations(root):
        sys.stderr.write(f"ERROR: raw macOS ui::platform() check detected in production Pion UI {_HINT}:\n")
        sys.stderr.writelines(f"  {v}\n" for v in violations)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
