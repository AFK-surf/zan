#!/usr/bin/env python3
"""Fail if any English UI string in ui/packages/**/*.pion maps to multiple Chinese translations.

Scans all non-test Pion files under ui/packages/ for single-line and multi-line calls
to the repository's bilingual helpers (`tr`, `tr1`, `tr2`, `tr_for`, `tr1_for`, `tr2_for`,
and `i18n::t`, with or without a module qualifier such as `shell_ui::`).

Genuine English polysemes whose Chinese rendering depends on grammatical role or UI
context must be listed in POLYSEMY_WHITELIST with the exact set of permitted Chinese
translations and a rationale. Any unapproved third translation or stale/zombie whitelist
entry (fewer than 2 translations or unused permitted variant in source) fails the check.
"""

from __future__ import annotations

import argparse
import collections
import pathlib
import sys
from typing import Dict, FrozenSet, List, Mapping, Optional, Sequence, Tuple

# Bilingual helper function names -> (en_arg_index, zh_arg_index).
BILINGUAL_CALLEES: Mapping[str, Tuple[int, int]] = {
    "tr": (0, 1),
    "tr1": (0, 1),
    "tr2": (0, 1),
    "tr_for": (1, 2),
    "tr1_for": (1, 2),
    "tr2_for": (1, 2),
    "t": (0, 1),  # only matched when module-qualified as `i18n::t(...)`
}

# Exact permitted translations for genuine English polysemes:
#   en -> (frozenset({zh1, zh2, ...}), rationale)
POLYSEMY_WHITELIST: Mapping[str, Tuple[FrozenSet[str], str]] = {
    "Back": (
        frozenset({"后退", "返回"}),
        "browser history navigation ('后退') vs wizard/panel step back ('返回')",
    ),
    "Code": (
        frozenset({"代码", "代码等宽"}),
        "Boosts code editor panel ('代码') vs monospace font style option ('代码等宽')",
    ),
    "Default": (
        frozenset({"默认", "已设为默认"}),
        "option/profile label ('默认') vs active default-browser status badge ('已设为默认')",
    ),
    "Dismiss": (
        frozenset({"关闭", "暂不决定"}),
        "dismiss banner/toast ('关闭') vs defer permission prompt ('暂不决定')",
    ),
    "New Tab": (
        frozenset({"新建标签页", "新标签页"}),
        "action button/menu item ('新建标签页') vs new-tab page title ('新标签页')",
    ),
    "Off": (
        frozenset({"关闭", "已关闭"}),
        "toggle/option value ('关闭') vs sync disabled status ('已关闭')",
    ),
}

_HEX_DIGITS = frozenset("0123456789abcdefABCDEF")

Token = Tuple[str, str, int]


def _scan_tokens(
    src: str, i: int, n: int, line: int, stop_at_rbrace: bool = False
) -> Tuple[List[Token], int, int]:
    """Tokenize Pion source from index `i`, optionally stopping at a matching `}`."""
    tokens: List[Token] = []
    brace_depth = 0
    while i < n:
        ch = src[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch in " \t\r":
            i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "/":
            while i < n and src[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and src[i + 1] == "*":
            i += 2
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    line += 1
                i += 1
            i = min(i + 2, n)
            continue
        # Multiline raw string literal: `#|...` (consecutive `#|` lines join with `\n`).
        if ch == "#" and i + 1 < n and src[i + 1] == "|":
            start_line = line
            parts: List[str] = []
            while True:
                i += 2
                eol = src.find("\n", i)
                if eol == -1:
                    segment = src[i:]
                    i = n
                else:
                    segment = src[i:eol]
                    i = eol
                if segment.endswith("\r"):
                    segment = segment[:-1]
                parts.append(segment)
                if i < n and src[i] == "\n":
                    k = i + 1
                    while k < n and src[k] in " \t":
                        k += 1
                    if k + 1 < n and src[k] == "#" and src[k + 1] == "|":
                        line += 1
                        i = k
                        continue
                break
            tokens.append(("STR", "\n".join(parts), start_line))
            continue
        if ch == '"':
            start_line = line
            i += 1
            buf = bytearray()
            has_interp = False
            while i < n and src[i] != '"':
                if src[i] == "\\" and i + 1 < n:
                    nxt = src[i + 1]
                    if nxt == "{":
                        if not has_interp:
                            has_interp = True
                            tokens.append(("INTERP", "", start_line))
                        i += 2
                        inner, i, line = _scan_tokens(src, i, n, line, stop_at_rbrace=True)
                        tokens.extend(inner)
                        continue
                    if nxt == "n":
                        buf.extend(b"\n")
                        i += 2
                    elif nxt == "t":
                        buf.extend(b"\t")
                        i += 2
                    elif nxt == "r":
                        buf.extend(b"\r")
                        i += 2
                    elif nxt == "0":
                        buf.extend(b"\x00")
                        i += 2
                    elif nxt in ('"', "\\", "'"):
                        buf.extend(nxt.encode("utf-8"))
                        i += 2
                    elif (
                        nxt == "x"
                        and i + 3 < n
                        and src[i + 2] in _HEX_DIGITS
                        and src[i + 3] in _HEX_DIGITS
                    ):
                        buf.append(int(src[i + 2 : i + 4], 16))
                        i += 4
                    elif nxt == "u" and i + 2 < n and src[i + 2] == "{":
                        end_brace = src.find("}", i + 3)
                        hex_str = src[i + 3 : end_brace] if end_brace != -1 else ""
                        if hex_str and all(c in _HEX_DIGITS for c in hex_str):
                            cp = int(hex_str, 16)
                            if 0 <= cp <= 0x10FFFF and not (0xD800 <= cp <= 0xDFFF):
                                buf.extend(chr(cp).encode("utf-8"))
                            else:
                                buf.extend(src[i : end_brace + 1].encode("utf-8"))
                            i = end_brace + 1
                        else:
                            buf.extend(b"\\u")
                            i += 2
                    else:
                        buf.extend(("\\" + nxt).encode("utf-8"))
                        i += 2
                else:
                    if src[i] == "\n":
                        line += 1
                    buf.extend(src[i].encode("utf-8"))
                    i += 1
            if i < n and src[i] == '"':
                i += 1
            if has_interp:
                tokens.append(("INTERP", "", line))
            else:
                tokens.append(("STR", buf.decode("utf-8", errors="surrogateescape"), start_line))
            continue
        if ch == "'":
            # Single-line char literal: never cross a newline so a stray apostrophe cannot eat code.
            start_line = line
            i += 1
            while i < n and src[i] != "'" and src[i] != "\n":
                if src[i] == "\\" and i + 1 < n and src[i + 1] != "\n":
                    i += 2
                else:
                    i += 1
            if i < n and src[i] == "'":
                i += 1
            tokens.append(("CHAR", "", start_line))
            continue
        if ch.isalpha() or ch == "_":
            j = i
            while j < n and (src[j].isalnum() or src[j] == "_"):
                j += 1
            tokens.append(("IDENT", src[i:j], line))
            i = j
            continue
        if ch == ":" and i + 1 < n and src[i + 1] == ":":
            tokens.append(("::", "::", line))
            i += 2
            continue
        if stop_at_rbrace:
            if ch == "{":
                brace_depth += 1
            elif ch == "}":
                if brace_depth == 0:
                    return tokens, i + 1, line
                brace_depth -= 1
        tokens.append(("PUNCT", ch, line))
        i += 1
    return tokens, i, line


def _tokenize_pion(src: str) -> List[Token]:
    """Return [(kind, value, 1-based line), ...] for Pion source, skipping comments."""
    tokens, _, _ = _scan_tokens(src, 0, len(src), 1, stop_at_rbrace=False)
    return tokens


def _unwrap_parens(arg: List[Token]) -> List[Token]:
    """Strip redundant outer matching grouping parentheses wrapping an entire argument."""
    while (
        len(arg) >= 2
        and arg[0][0] == "PUNCT"
        and arg[0][1] == "("
        and arg[-1][0] == "PUNCT"
        and arg[-1][1] == ")"
    ):
        depth = 0
        wraps_all = True
        for idx, (tk, tv, _) in enumerate(arg):
            if tk == "PUNCT" and tv == "(":
                depth += 1
            elif tk == "PUNCT" and tv == ")":
                depth -= 1
                if depth == 0 and idx < len(arg) - 1:
                    wraps_all = False
                    break
        if not wraps_all or depth != 0:
            break
        arg = arg[1:-1]
    return arg


def extract_bilingual_calls(text: str) -> List[Tuple[str, str, int]]:
    """Return [(en, zh, line), ...] for all literal bilingual helper calls in Pion source."""
    toks = _tokenize_pion(text)
    out: List[Tuple[str, str, int]] = []
    n = len(toks)
    i = 0
    while i < n:
        kind, val, line = toks[i]
        # Skip function declarations like `fn tr(...)`.
        if kind == "IDENT" and val == "fn":
            i += 2
            continue
        if kind == "IDENT" and val in BILINGUAL_CALLEES and i + 1 < n and toks[i + 1][1] == "(":
            # Skip method calls like `foo.tr(...)`.
            if i > 0 and toks[i - 1][1] == ".":
                i += 1
                continue
            # Require `i18n::` qualifier for short name `t(...)`.
            if val == "t":
                if not (
                    i >= 2
                    and toks[i - 1][0] == "::"
                    and toks[i - 2][0] == "IDENT"
                    and toks[i - 2][1] == "i18n"
                ):
                    i += 1
                    continue
            en_idx, zh_idx = BILINGUAL_CALLEES[val]
            depth = 1
            j = i + 2
            args: List[List[Token]] = []
            cur: List[Token] = []
            while j < n and depth > 0:
                tk, tv, _ = toks[j]
                if tk == "PUNCT" and tv in "([{":
                    depth += 1
                    cur.append(toks[j])
                elif tk == "PUNCT" and tv in ")]}":
                    depth -= 1
                    if depth == 0:
                        if cur:
                            args.append(cur)
                        break
                    cur.append(toks[j])
                elif tk == "PUNCT" and tv == "," and depth == 1:
                    args.append(cur)
                    cur = []
                else:
                    cur.append(toks[j])
                j += 1
            if len(args) > max(en_idx, zh_idx):
                en_arg = _unwrap_parens(args[en_idx])
                zh_arg = _unwrap_parens(args[zh_idx])
                if (
                    len(en_arg) == 1
                    and en_arg[0][0] == "STR"
                    and len(zh_arg) == 1
                    and zh_arg[0][0] == "STR"
                ):
                    out.append((en_arg[0][1], zh_arg[0][1], line))
        i += 1
    return out


def collect_translations(root: pathlib.Path) -> Dict[str, Dict[str, List[str]]]:
    """Collect {en: {zh: ['rel/path.pion:line', ...]}} under root/ui/packages."""
    packages = root / "ui" / "packages"
    by_en: Dict[str, Dict[str, List[str]]] = collections.defaultdict(
        lambda: collections.defaultdict(list)
    )
    if not packages.is_dir():
        return by_en
    for path in sorted(packages.rglob("*.pion")):
        if path.name.endswith("_test.pion"):
            continue
        rel = path.relative_to(root).as_posix()
        text = path.read_text(encoding="utf-8", errors="replace")
        for en, zh, line in extract_bilingual_calls(text):
            by_en[en][zh].append(f"{rel}:{line}")
    return by_en


def find_violations(
    root: pathlib.Path,
    whitelist: Optional[Mapping[str, Tuple[FrozenSet[str], str]]] = None,
) -> List[str]:
    """Return human-readable violation strings for term conflicts and zombie whitelist entries."""
    active_whitelist = POLYSEMY_WHITELIST if whitelist is None else whitelist
    by_en = collect_translations(root)
    violations: List[str] = []

    for en in sorted(by_en):
        zh_map = by_en[en]
        observed = frozenset(zh_map.keys())
        if len(observed) <= 1:
            continue
        if en in active_whitelist:
            allowed, _ = active_whitelist[en]
            extra = sorted(observed - allowed)
            if extra:
                details = "; ".join(
                    f"{zh!r} ({', '.join(zh_map[zh])})" for zh in sorted(zh_map)
                )
                violations.append(
                    f"WHITELIST_UNAPPROVED_VARIANT: {en!r} has unapproved translation(s) "
                    f"{extra} (allowed: {sorted(allowed)}): {details}"
                )
            continue
        details = "; ".join(
            f"{zh!r} ({', '.join(zh_map[zh])})" for zh in sorted(zh_map)
        )
        violations.append(f"CONFLICT: {en!r} maps to {len(observed)} translations: {details}")

    # Detect zombie or stale whitelist entries (0 or 1 translations, or unused permitted variant).
    if (root / "ui" / "packages").is_dir():
        for en in sorted(active_whitelist):
            allowed, _ = active_whitelist[en]
            observed = frozenset(by_en.get(en, {}).keys())
            if len(observed) < 2:
                violations.append(
                    f"STALE_WHITELIST: {en!r} has only {len(observed)} translation(s) in source "
                    f"({sorted(observed)}); remove it from POLYSEMY_WHITELIST"
                )
            else:
                unused = sorted(allowed - observed)
                if unused:
                    violations.append(
                        f"STALE_WHITELIST: {en!r} has unused whitelisted variant(s) {unused} "
                        f"(observed: {sorted(observed)}); tighten POLYSEMY_WHITELIST"
                    )

    return violations


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(
        description="Verify zero unapproved English-to-Chinese translation conflicts in ui/packages/**/*.pion."
    )
    parser.add_argument(
        "--root",
        type=pathlib.Path,
        default=None,
        help="Repository root directory (defaults to two levels above this script).",
    )
    parser.add_argument(
        "positional_root",
        nargs="?",
        type=pathlib.Path,
        default=None,
        help="Optional positional repository root directory.",
    )
    args = parser.parse_args(list(argv[1:]))
    if args.root is not None:
        root = args.root.resolve()
    elif args.positional_root is not None:
        root = args.positional_root.resolve()
    else:
        root = pathlib.Path(__file__).resolve().parents[2]

    violations = find_violations(root)
    if violations:
        sys.stderr.write(
            f"ERROR: i18n glossary consistency gate failed ({len(violations)} issue(s)):\n"
        )
        for v in violations:
            sys.stderr.write(f"  {v}\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
