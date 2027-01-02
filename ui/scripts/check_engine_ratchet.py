#!/usr/bin/env python3
"""Enforce Zan engine module line ratchets, Views paint whitelist, and ABI capability bit bounds.

Checks (when engine/overlay/chrome/browser/ui/zan/ exists):
  1. Non-test C/C++/ObjC++ line caps (excluding *_test.* and *_unittest.*):
       - zan_invar_sidebar* (filename or directory segment) <= 18,044 lines
       - zan_sync_* / zan_sync (filename or directory segment) <= 23,013 lines
     Also reports informational overlay_total across all non-test C/C++/ObjC++ files under engine/overlay/.
  2. Views self-painting whitelist ratchet (VIEWS_PAINT_WHITELIST):
       - Scans non-test C/C++/ObjC++ production files under engine/overlay/chrome/browser/ui/zan/
         after stripping comments and string/char literals for OnPaint(, PaintButtonContents(,
         gfx::Canvas, and views::Label.
       - Any non-whitelisted file with >= 1 hit fails red; any whitelisted file above its cap fails red.
  3. zan_invar_abi.h uint32_t capability bit safety bounds (ZAN_INVAR_CAP_*) & bridge parity:
       - Fails closed if zan_invar_abi.h exists with 0 ZAN_INVAR_CAP_* definitions.
       - Shift amount must be in [0, 31] (prevents C++ uint32_t shift UB).
       - Evaluated mask must be a single non-zero bit within [1, 0xFFFFFFFF].
       - No two ZAN_INVAR_CAP_* constants may map to the same bit.
       - When bridge_source is provided (or ui/packages/zan_shell/ exists), fails closed if missing
         and verifies #define/enum/const/constexpr ZAN_INVAR_CAP_* definitions match zan_invar_abi.h.
"""

from __future__ import annotations

import argparse
import pathlib
import re
import sys
from typing import Dict, List, Optional, Sequence, Tuple

SIDEBAR_MAX_LINES = 18044
SYNC_MAX_LINES = 23013
MAX_ABI_CAP_BITS = 32

VIEWS_PAINT_WHITELIST: Dict[str, int] = {
    "zan_compact_curtain.cc": 1,
    "zan_frame_theme_view.cc": 4,
    "zan_frame_theme_view.h": 3,
    "zan_inset_corner_masks.cc": 2,
    "zan_live_pages_overlay.cc": 14,
    "zan_sidebar_resize_grip.cc": 2,
    "zan_sidebar_resize_grip.h": 2,
    "zan_split_drop_preview.cc": 2,
    "zan_top_toolbar.cc": 2,
    "zan_top_toolbar.h": 1,
}

_VIEWS_PAINT_RE = re.compile(
    r"\b(?:OnPaint(?:Background|Border)?\s*\(|PaintButtonContents\s*\(|gfx\s*::\s*Canvas\b|views\s*::\s*(?:Label|LabelButton|MdTextButton|StyledLabel|Link)\b)"
)

CPP_EXTS = frozenset({".cc", ".h", ".mm", ".c", ".m", ".cpp", ".hpp", ".hh", ".inc", ".inl"})

_DIGIT_SEP_PREV = frozenset("0123456789abcdefABCDEF_")
_IDENT_CHARS = frozenset(
    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_"
)
_RAW_STR_START_RE = re.compile(r'(?:u8|u|U|L)?R"([^\s()\\]{0,16})\(')

_DEFINE_CAP_RE = re.compile(
    r"^\s*#\s*define\s+(ZAN_INVAR_CAP_[A-Za-z0-9_]+)(?:\s+(.*))?$"
)
_ENUM_KW_RE = re.compile(r"\benum\b")
_CONST_KW_RE = re.compile(r"\b(?:constexpr|const)\b")
_CAP_IDENT_RE = re.compile(r"\b(ZAN_INVAR_CAP_[A-Za-z0-9_]+)\b")
_ENUM_ENTRY_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)(?:\s*=\s*(.*))?$", re.DOTALL)
_MACRO_WRAPPER_PREFIX_RE = re.compile(r"^(?:UINT32_C|UINT64_C|INT32_C|INT64_C)\s*(?=\()")
_STATIC_CAST_PREFIX_RE = re.compile(r"^static_cast\s*<[^>]+>\s*(?=\()")
_C_CAST_RE = re.compile(
    r"^\(\s*(?:(?:unsigned|signed)\s+)?(?:uint32_t|uint64_t|int32_t|int64_t|int|long(?:\s+long)?)\s*\)\s*(.+)$"
)
_INT_LITERAL_RE = re.compile(
    r"^([+-])?\s*(0[xX][0-9a-fA-F']+|0[bB][01']+|0[0-7']*|[1-9][0-9']*)"
    r"(?:[uU](?:ll|LL|l|L)?|(?:ll|LL|l|L)[uU]?)?$"
)


def _is_test_cpp(name: str) -> bool:
    return "_unittest." in name or "_test." in name


def _count_lines(path: pathlib.Path) -> int:
    return len(path.read_bytes().splitlines())


def _lex_strip_cpp(src: str) -> Tuple[str, List[int]]:
    """Single-pass C/C++ Phase 2+3 lexer: splice `\\\\\\n` outside raw strings, strip comments,
    and neutralize raw/regular string and char literals while preserving 1-based physical lines.

    - C++11 raw strings (`(?:u8|u|U|L)?R"delim(...)delim"`) do NOT perform `\\\\\\n` splicing inside
      their body (ISO C++ [lex.pptoken]), emit `""` plus matching `\\n` count to preserve physical
      line numbers, and fail safe to EOF if unclosed.
    - Block comments become a single space (matching C/C++ Phase 3).
    - Single quotes preceded by a digit/hex/underscore are preserved as C++14 digit separators.
    """
    src = src.replace("\r\n", "\n").replace("\r", "\n")
    out_chars: List[str] = []
    out_lines: List[int] = []
    line_no = 1
    i = 0
    n = len(src)

    def _peek_spliced(pos: int, ln: int) -> Tuple[Optional[str], int, int]:
        while pos + 1 < n and src[pos] == "\\" and src[pos + 1] == "\n":
            ln += 1
            pos += 2
        if pos < n:
            return src[pos], pos + 1, ln
        return None, pos, ln

    while i < n:
        ch = src[i]
        # Phase 2 line splice outside raw strings / comments / literals.
        if ch == "\\" and i + 1 < n and src[i + 1] == "\n":
            line_no += 1
            i += 2
            continue

        # C++11 raw string literal (must not be preceded by an identifier character).
        if ch in ("R", "u", "U", "L") and (
            not out_chars or out_chars[-1] not in _IDENT_CHARS
        ):
            rm = _RAW_STR_START_RE.match(src, i)
            if rm is not None:
                delim = rm.group(1)
                close_seq = f"){delim}\""
                start_line = line_no
                body_start = rm.end()
                close_idx = src.find(close_seq, body_start)
                if close_idx == -1:
                    raw_body = src[body_start:]
                    i = n
                else:
                    raw_body = src[body_start:close_idx]
                    i = close_idx + len(close_seq)
                out_chars.append('"')
                out_lines.append(start_line)
                out_chars.append('"')
                out_lines.append(start_line)
                for _ in range(raw_body.count("\n")):
                    out_chars.append("\n")
                    out_lines.append(line_no)
                    line_no += 1
                continue

        # Line comment `//` and block comment `/* ... */`.
        if ch == "/":
            nxt, next_i, next_ln = _peek_spliced(i + 1, line_no)
            if nxt == "/":
                i, line_no = next_i, next_ln
                while i < n:
                    if src[i] == "\\" and i + 1 < n and src[i + 1] == "\n":
                        line_no += 1
                        i += 2
                        continue
                    if src[i] == "\n":
                        break
                    i += 1
                continue
            if nxt == "*":
                start_line = line_no
                i, line_no = next_i, next_ln
                while i < n:
                    if src[i] == "\\" and i + 1 < n and src[i + 1] == "\n":
                        line_no += 1
                        i += 2
                        continue
                    if src[i] == "*":
                        after_star, end_i, end_ln = _peek_spliced(i + 1, line_no)
                        if after_star == "/":
                            i, line_no = end_i, end_ln
                            break
                    if src[i] == "\n":
                        line_no += 1
                    i += 1
                out_chars.append(" ")
                out_lines.append(start_line)
                continue

        # Regular string literal `"..."`.
        if ch == '"':
            start_line = line_no
            out_chars.append('"')
            out_lines.append(start_line)
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n and src[i + 1] == "\n":
                    line_no += 1
                    i += 2
                    continue
                c = src[i]
                i += 1
                if c == "\\" and i < n:
                    while i + 1 < n and src[i] == "\\" and src[i + 1] == "\n":
                        line_no += 1
                        i += 2
                    if i < n:
                        if src[i] == "\n":
                            line_no += 1
                        i += 1
                    continue
                if c == '"':
                    out_chars.append('"')
                    out_lines.append(start_line)
                    break
                if c == "\n":
                    out_chars.append("\n")
                    out_lines.append(line_no)
                    line_no += 1
                    break
            continue

        # Character literal `'...'` (excluding C++14 numeric digit separators).
        if ch == "'":
            if out_chars and out_chars[-1] in _DIGIT_SEP_PREV:
                out_chars.append("'")
                out_lines.append(line_no)
                i += 1
                continue
            start_line = line_no
            out_chars.append("'")
            out_lines.append(start_line)
            i += 1
            while i < n:
                if src[i] == "\\" and i + 1 < n and src[i + 1] == "\n":
                    line_no += 1
                    i += 2
                    continue
                c = src[i]
                i += 1
                if c == "\\" and i < n:
                    while i + 1 < n and src[i] == "\\" and src[i + 1] == "\n":
                        line_no += 1
                        i += 2
                    if i < n:
                        if src[i] == "\n":
                            line_no += 1
                        i += 1
                    continue
                if c == "'":
                    out_chars.append("'")
                    out_lines.append(start_line)
                    break
                if c == "\n":
                    out_chars.append("\n")
                    out_lines.append(line_no)
                    line_no += 1
                    break
            continue

        out_chars.append(ch)
        out_lines.append(line_no)
        if ch == "\n":
            line_no += 1
        i += 1

    return "".join(out_chars), out_lines


def _split_logical_lines(
    text: str, char_lines: List[int]
) -> List[Tuple[int, str, List[int]]]:
    """Split text on '\\n' into (first_phys_line, line_text, per_char_lines)."""
    result: List[Tuple[int, str, List[int]]] = []
    start = 0
    n = len(text)
    for i, ch in enumerate(text):
        if ch == "\n":
            seg = text[start:i]
            seg_lines = char_lines[start:i]
            first_line = seg_lines[0] if seg_lines else char_lines[i]
            result.append((first_line, seg, seg_lines))
            start = i + 1
    if start < n:
        seg = text[start:n]
        seg_lines = char_lines[start:n]
        result.append((seg_lines[0], seg, seg_lines))
    return result


def _has_outer_parens(expr: str) -> bool:
    if len(expr) < 2 or expr[0] != "(" or expr[-1] != ")":
        return False
    depth = 0
    for idx, ch in enumerate(expr):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0 and idx != len(expr) - 1:
                return False
    return depth == 0


def _unwrap_prefix_call(expr: str, prefix_re: re.Pattern[str]) -> Optional[str]:
    m = prefix_re.match(expr)
    if not m:
        return None
    paren_part = expr[m.end() :]
    if _has_outer_parens(paren_part):
        return paren_part[1:-1].strip()
    return None


def _unwrap_expr(expr: str) -> str:
    expr = expr.strip()
    while True:
        prev = expr
        if _has_outer_parens(expr):
            expr = expr[1:-1].strip()
        unwrapped = _unwrap_prefix_call(expr, _MACRO_WRAPPER_PREFIX_RE)
        if unwrapped is not None:
            expr = unwrapped
        unwrapped = _unwrap_prefix_call(expr, _STATIC_CAST_PREFIX_RE)
        if unwrapped is not None:
            expr = unwrapped
        m = _C_CAST_RE.match(expr)
        if m:
            expr = m.group(1).strip()
        if expr == prev:
            return expr


def _split_top_level_shift(expr: str) -> Optional[Tuple[str, str]]:
    """Split `lhs << rhs` at parenthesis depth 0; return None if no `<<` exists."""
    depth = 0
    found_idx: Optional[int] = None
    i = 0
    n = len(expr)
    while i < n:
        ch = expr[i]
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        elif depth == 0 and ch == "<" and i + 1 < n and expr[i + 1] == "<":
            if found_idx is not None:
                raise ValueError(f"multiple '<<' operators in {expr!r}")
            found_idx = i
            i += 2
            continue
        i += 1
    if found_idx is None:
        return None
    return expr[:found_idx].strip(), expr[found_idx + 2 :].strip()


def _parse_int_literal(expr: str) -> int:
    s = _unwrap_expr(expr)
    m = _INT_LITERAL_RE.match(s)
    if not m:
        raise ValueError(f"expected integer literal, got {expr!r}")
    sign, digits = m.group(1), m.group(2).replace("'", "")
    if digits.startswith(("0x", "0X")):
        val = int(digits, 16)
    elif digits.startswith(("0b", "0B")):
        val = int(digits, 2)
    elif digits.startswith("0") and len(digits) > 1:
        val = int(digits, 8)
    else:
        val = int(digits, 10)
    return -val if sign == "-" else val


def _evaluate_cap_expr(raw_expr: str) -> Tuple[Optional[int], Optional[str]]:
    """Evaluate a ZAN_INVAR_CAP_* constant expression.

    Returns (mask_value, error_message). On failure, mask_value is None.
    """
    expr = _unwrap_expr(raw_expr)
    if not expr:
        return None, "empty capability expression"
    try:
        shift_parts = _split_top_level_shift(expr)
    except ValueError as exc:
        return None, str(exc)

    if shift_parts is not None:
        lhs_s, rhs_s = shift_parts
        try:
            lhs = _parse_int_literal(lhs_s)
            rhs = _parse_int_literal(rhs_s)
        except ValueError as exc:
            return None, f"unparseable shift expression {raw_expr!r}: {exc}"
        if rhs < 0 or rhs >= MAX_ABI_CAP_BITS:
            return (
                None,
                f"shift amount {rhs} is out of uint32_t bounds [0, {MAX_ABI_CAP_BITS - 1}] (C++ UB)",
            )
        val = lhs << rhs
    else:
        try:
            val = _parse_int_literal(expr)
        except ValueError as exc:
            return None, f"unparseable capability expression {raw_expr!r}: {exc}"

    if val <= 0 or val > 0xFFFFFFFF:
        return (
            None,
            f"mask value {val} ({hex(val)}) is out of valid uint32_t range [1, 0xFFFFFFFF]",
        )
    if (val & (val - 1)) != 0:
        return (
            None,
            f"mask value 0x{val:08x} is not a single-bit capability mask",
        )
    return val, None


def _find_matching_delim(text: str, open_idx: int, open_ch: str, close_ch: str) -> int:
    depth = 0
    for i in range(open_idx, len(text)):
        ch = text[i]
        if ch == open_ch:
            depth += 1
        elif ch == close_ch:
            depth -= 1
            if depth == 0:
                return i
    return -1


def _split_top_level_commas(text: str) -> List[Tuple[int, str]]:
    """Split text on commas outside (), [], {}; returns list of (start_offset, segment)."""
    parts: List[Tuple[int, str]] = []
    depth_p = depth_b = depth_c = 0
    start = 0
    for i, ch in enumerate(text):
        if ch == "(":
            depth_p += 1
        elif ch == ")":
            depth_p = max(0, depth_p - 1)
        elif ch == "[":
            depth_b += 1
        elif ch == "]":
            depth_b = max(0, depth_b - 1)
        elif ch == "{":
            depth_c += 1
        elif ch == "}":
            depth_c = max(0, depth_c - 1)
        elif ch == "," and depth_p == 0 and depth_b == 0 and depth_c == 0:
            parts.append((start, text[start:i]))
            start = i + 1
    parts.append((start, text[start:]))
    return parts


def _extract_non_pp_cap_defs(
    code: str, code_lines: List[int]
) -> List[Tuple[int, str, Optional[str], Optional[str]]]:
    """Extract ZAN_INVAR_CAP_* definitions from enum blocks and constexpr/const declarations.

    Returns list of (line_no, name, raw_expr, parse_error).
    """
    defs: List[Tuple[int, str, Optional[str], Optional[str]]] = []
    enum_spans: List[Tuple[int, int]] = []

    # 1. Scan all enum { ... } blocks.
    pos = 0
    n = len(code)
    while pos < n:
        m = _ENUM_KW_RE.search(code, pos)
        if not m:
            break
        # Find the opening '{' before any ';' or '}'.
        scan = m.end()
        brace_idx = -1
        while scan < n:
            ch = code[scan]
            if ch == "{":
                brace_idx = scan
                break
            if ch in (";", "}"):
                break
            scan += 1
        if brace_idx == -1:
            pos = m.end()
            continue
        close_idx = _find_matching_delim(code, brace_idx, "{", "}")
        if close_idx == -1:
            pos = brace_idx + 1
            continue

        enum_spans.append((m.start(), close_idx + 1))
        body_start = brace_idx + 1
        body = code[body_start:close_idx]
        for seg_off, raw_seg in _split_top_level_commas(body):
            stripped_seg = raw_seg.strip()
            if not stripped_seg:
                continue
            lead_ws = len(raw_seg) - len(raw_seg.lstrip())
            seg_line = code_lines[body_start + seg_off + lead_ws]
            em = _ENUM_ENTRY_RE.match(stripped_seg)
            if em:
                name = em.group(1)
                expr = em.group(2)
                if name.startswith("ZAN_INVAR_CAP_"):
                    if expr is None:
                        defs.append(
                            (
                                seg_line,
                                name,
                                None,
                                "implicit enum enumerator without explicit single-bit mask",
                            )
                        )
                    else:
                        defs.append((seg_line, name, expr.strip(), None))
            elif "ZAN_INVAR_CAP_" in stripped_seg:
                cap_m = _CAP_IDENT_RE.search(stripped_seg)
                name = cap_m.group(1) if cap_m else "ZAN_INVAR_CAP_*"
                defs.append(
                    (
                        seg_line,
                        name,
                        None,
                        f"unparseable enum capability entry {stripped_seg!r}",
                    )
                )
        pos = close_idx + 1

    # Mask out enum spans with spaces so constexpr/const scanning skips them.
    if enum_spans:
        masked_chars = list(code)
        for s, e in enum_spans:
            for idx in range(s, e):
                masked_chars[idx] = " "
        masked_code = "".join(masked_chars)
    else:
        masked_code = code

    # 2. Scan constexpr / const variable declarations outside enum blocks.
    #    Walk statements delimited by ';' (and block-opening '{' / '}' that are not
    #    list-initializers for a declaration).
    stmt_start = 0
    i = 0
    m_len = len(masked_code)
    paren_depth = 0
    bracket_depth = 0
    stmts: List[Tuple[int, int]] = []
    while i < m_len:
        ch = masked_code[i]
        if ch == "(":
            paren_depth += 1
        elif ch == ")":
            paren_depth = max(0, paren_depth - 1)
        elif ch == "[":
            bracket_depth += 1
        elif ch == "]":
            bracket_depth = max(0, bracket_depth - 1)
        elif paren_depth == 0 and bracket_depth == 0:
            if ch == ";":
                stmts.append((stmt_start, i))
                stmt_start = i + 1
            elif ch == "{":
                prefix = masked_code[stmt_start:i]
                # Keep list-initialization `{expr}` attached to a constexpr/const declaration;
                # split block wrappers like `extern "C" {`, `namespace {`, `struct {`, functions.
                if _CONST_KW_RE.search(prefix) and _CAP_IDENT_RE.search(prefix):
                    close_brace = _find_matching_delim(masked_code, i, "{", "}")
                    if close_brace != -1:
                        i = close_brace + 1
                        continue
                stmts.append((stmt_start, i))
                stmt_start = i + 1
            elif ch == "}":
                stmts.append((stmt_start, i))
                stmt_start = i + 1
        i += 1
    if stmt_start < m_len:
        stmts.append((stmt_start, m_len))

    for s_start, s_end in stmts:
        stmt = masked_code[s_start:s_end]
        if "ZAN_INVAR_CAP_" not in stmt or not _CONST_KW_RE.search(stmt):
            continue
        # Split multi-declarator statements at top-level commas.
        for decl_off, raw_decl in _split_top_level_commas(stmt):
            decl = raw_decl.strip()
            if not decl or "ZAN_INVAR_CAP_" not in decl:
                continue
            lead_ws = len(raw_decl) - len(raw_decl.lstrip())
            decl_base = s_start + decl_off + lead_ws
            # Check each ZAN_INVAR_CAP_* occurrence in this declarator.
            cap_m = _CAP_IDENT_RE.search(decl)
            if not cap_m:
                continue
            before = decl[: cap_m.start()]
            # If '=' or '(' appears before the identifier, it is a reference (RHS or call/param),
            # not a capability constant definition.
            if "=" in before or "(" in before or re.search(r"\breturn\b", before):
                continue
            # First declarator must carry const/constexpr in `before`; subsequent comma declarators
            # inherit const/constexpr from the statement header.
            if decl_off == 0 and not _CONST_KW_RE.search(before):
                continue
            name = cap_m.group(1)
            cap_line = code_lines[decl_base + cap_m.start()]
            after = decl[cap_m.end() :].strip()
            if after.startswith("="):
                defs.append((cap_line, name, after[1:].strip(), None))
            elif after.startswith("{") and after.endswith("}") and _find_matching_delim(after, 0, "{", "}") == len(after) - 1:
                defs.append((cap_line, name, after[1:-1].strip(), None))
            elif after.startswith("(") and after.endswith(")") and _has_outer_parens(after):
                defs.append((cap_line, name, after[1:-1].strip(), None))
            else:
                defs.append(
                    (
                        cap_line,
                        name,
                        None,
                        f"unparseable const/constexpr capability declaration {decl!r}",
                    )
                )

    return defs


def _collect_cap_defs(
    path: pathlib.Path,
) -> List[Tuple[int, str, Optional[str], Optional[str]]]:
    """Collect ZAN_INVAR_CAP_* definitions (#define, enum, const/constexpr) from a C/C++ file."""
    src = path.read_text(encoding="utf-8", errors="replace")
    cleaned, cleaned_lines = _lex_strip_cpp(src)

    all_defs: List[Tuple[int, str, Optional[str], Optional[str]]] = []
    non_pp_chars: List[str] = []
    non_pp_lines: List[int] = []

    for line_no, line_text, seg_lines in _split_logical_lines(cleaned, cleaned_lines):
        if line_text.lstrip().startswith("#"):
            m = _DEFINE_CAP_RE.match(line_text)
            if m:
                name = m.group(1)
                raw_expr = (m.group(2) or "").strip()
                all_defs.append((line_no, name, raw_expr, None))
            # Preserve a newline separator in the non-preprocessor stream.
            non_pp_chars.append("\n")
            non_pp_lines.append(line_no)
        else:
            non_pp_chars.extend(line_text)
            non_pp_lines.extend(seg_lines)
            non_pp_chars.append("\n")
            non_pp_lines.append(line_no)

    all_defs.extend(_extract_non_pp_cap_defs("".join(non_pp_chars), non_pp_lines))
    all_defs.sort(key=lambda item: item[0])
    return all_defs


def _count_views_paint_hits(path: pathlib.Path) -> int:
    """Count Views self-painting pattern hits after stripping comments and literals."""
    src = path.read_text(encoding="utf-8", errors="replace")
    cleaned, _ = _lex_strip_cpp(src)
    return len(_VIEWS_PAINT_RE.findall(cleaned))


def check_abi_caps(
    abi_header: pathlib.Path,
    *,
    bridge_source: Optional[pathlib.Path] = None,
) -> Tuple[int, List[str]]:
    """Validate ZAN_INVAR_CAP_* definitions in zan_invar_abi.h (and optional zan_invar_bridge.c parity).

    Returns (cap_count, violations).
    """
    if not abi_header.is_file():
        return 0, [f"zan_invar_abi.h: missing required ABI capability header ({abi_header.name})"]

    all_defs = _collect_cap_defs(abi_header)

    violations: List[str] = []
    seen_bits: Dict[int, str] = {}
    header_caps: Dict[str, int] = {}
    cap_count = len(all_defs)

    if cap_count == 0:
        violations.append("zan_invar_abi.h:1: found 0 ZAN_INVAR_CAP_* definitions")
        return 0, violations

    for line_no, name, raw_expr, parse_err in all_defs:
        if parse_err is not None:
            violations.append(f"zan_invar_abi.h:{line_no}: {name}: {parse_err}")
            continue
        assert raw_expr is not None
        val, err = _evaluate_cap_expr(raw_expr)
        if err is not None:
            violations.append(f"zan_invar_abi.h:{line_no}: {name}: {err}")
            continue
        assert val is not None
        bit = val.bit_length() - 1
        if bit in seen_bits:
            violations.append(
                f"zan_invar_abi.h:{line_no}: {name} (bit {bit}, 0x{val:08x}) "
                f"conflicts with {seen_bits[bit]}"
            )
        else:
            seen_bits[bit] = f"{name} (line {line_no})"
        if name not in header_caps:
            header_caps[name] = val

    if bridge_source is not None:
        if not bridge_source.is_file():
            violations.append(
                f"zan_invar_bridge.c: missing required ABI bridge source ({bridge_source.name})"
            )
        else:
            for line_no, name, raw_expr, parse_err in _collect_cap_defs(bridge_source):
                if parse_err is not None:
                    violations.append(f"zan_invar_bridge.c:{line_no}: {name}: {parse_err}")
                    continue
                assert raw_expr is not None
                val, err = _evaluate_cap_expr(raw_expr)
                if err is not None:
                    violations.append(f"zan_invar_bridge.c:{line_no}: {name}: {err}")
                    continue
                assert val is not None
                if name not in header_caps:
                    violations.append(
                        f"zan_invar_bridge.c:{line_no}: {name} is not defined in zan_invar_abi.h"
                    )
                    continue
                header_val = header_caps[name]
                if val != header_val:
                    bridge_bit = val.bit_length() - 1
                    header_bit = header_val.bit_length() - 1
                    violations.append(
                        f"zan_invar_bridge.c:{line_no}: {name} (bit {bridge_bit}, 0x{val:08x}) "
                        f"mismatches zan_invar_abi.h (bit {header_bit}, 0x{header_val:08x})"
                    )

    return cap_count, violations


def check_repo(
    root: pathlib.Path,
    *,
    sidebar_max: int = SIDEBAR_MAX_LINES,
    sync_max: int = SYNC_MAX_LINES,
    views_paint_whitelist: Optional[Dict[str, int]] = None,
) -> Tuple[bool, Dict[str, int], List[str]]:
    """Run engine line ratchet, Views paint whitelist, and ABI capability checks on `root`.

    Returns (checked, stats, violations). `checked` is False if
    engine/overlay/chrome/browser/ui/zan does not exist (synthetic repo skip).
    """
    zan_dir = root / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"
    if not zan_dir.is_dir():
        return False, {}, []

    whitelist = VIEWS_PAINT_WHITELIST if views_paint_whitelist is None else views_paint_whitelist

    sidebar_lines = 0
    sidebar_files: List[Tuple[str, int]] = []
    sync_lines = 0
    sync_files: List[Tuple[str, int]] = []
    views_paint_total = 0
    violations: List[str] = []

    for path in sorted(zan_dir.rglob("*")):
        if not path.is_file() or path.suffix.lower() not in CPP_EXTS or _is_test_cpp(path.name):
            continue
        lines = _count_lines(path)
        rel_path = path.relative_to(zan_dir)
        rel = rel_path.as_posix()
        rel_parts = rel_path.parts
        if any(part.startswith("zan_invar_sidebar") for part in rel_parts):
            sidebar_lines += lines
            sidebar_files.append((rel, lines))
        if any(part.startswith("zan_sync_") or part == "zan_sync" for part in rel_parts):
            sync_lines += lines
            sync_files.append((rel, lines))

        paint_hits = _count_views_paint_hits(path)
        if paint_hits > 0:
            views_paint_total += paint_hits
            if rel not in whitelist:
                violations.append(
                    f"VIEWS_PAINT_RATCHET: {rel} has {paint_hits} Views paint hit(s) "
                    f"(not in VIEWS_PAINT_WHITELIST; use Invar GPU UI instead)"
                )
            elif paint_hits > whitelist[rel]:
                cap = whitelist[rel]
                violations.append(
                    f"VIEWS_PAINT_RATCHET: {rel} has {paint_hits} Views paint hit(s) "
                    f"(cap <= {cap}, +{paint_hits - cap} over)"
                )

    overlay_dir = root / "engine" / "overlay"
    overlay_total = 0
    if overlay_dir.is_dir():
        for path in overlay_dir.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in CPP_EXTS or _is_test_cpp(path.name):
                continue
            overlay_total += _count_lines(path)

    if sidebar_lines > sidebar_max:
        detail = ", ".join(f"{name}={cnt}" for name, cnt in sidebar_files)
        violations.append(
            f"SIDEBAR_RATCHET: zan_invar_sidebar* total is {sidebar_lines} lines "
            f"(cap <= {sidebar_max}, +{sidebar_lines - sidebar_max} over): {detail}"
        )
    if sync_lines > sync_max:
        detail = ", ".join(f"{name}={cnt}" for name, cnt in sync_files)
        violations.append(
            f"SYNC_RATCHET: zan_sync_* total is {sync_lines} lines "
            f"(cap <= {sync_max}, +{sync_lines - sync_max} over): {detail}"
        )

    bridge_dir = root / "ui" / "packages" / "zan_shell"
    bridge_source: Optional[pathlib.Path] = (
        bridge_dir / "src" / "zan_invar_bridge.c" if bridge_dir.is_dir() else None
    )
    abi_caps, abi_violations = check_abi_caps(
        zan_dir / "zan_invar_abi.h",
        bridge_source=bridge_source,
    )
    violations.extend(abi_violations)

    stats = {
        "sidebar": sidebar_lines,
        "sidebar_max": sidebar_max,
        "sync": sync_lines,
        "sync_max": sync_max,
        "overlay_total": overlay_total,
        "abi_caps": abi_caps,
        "views_paint": views_paint_total,
        "views_paint_max": sum(whitelist.values()),
    }
    return True, stats, violations


def main(argv: Sequence[str]) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Enforce Zan engine module line ratchets (zan_invar_sidebar*, zan_sync_*) "
            "and zan_invar_abi.h uint32_t capability bit safety bounds."
        )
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

    checked, stats, violations = check_repo(root)
    if not checked:
        return 0

    if violations:
        sys.stderr.write(
            f"ERROR: engine ratchet / ABI capability gate failed ({len(violations)} issue(s)):\n"
        )
        for v in violations:
            sys.stderr.write(f"  {v}\n")
        return 1

    print(
        f"ENGINE_RATCHET_OK: sidebar={stats['sidebar']}/{stats['sidebar_max']} "
        f"sync={stats['sync']}/{stats['sync_max']} "
        f"overlay_total={stats['overlay_total']} "
        f"abi_caps={stats['abi_caps']}/{MAX_ABI_CAP_BITS} "
        f"views_paint={stats['views_paint']}/{stats['views_paint_max']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
