#!/usr/bin/env python3
"""Bidirectional coverage gate for engine/overlay/chrome/browser/ui/zan/BUILD.gn.

Enforces two invariants:
  1. Forward (BUILD.gn -> disk): every source/header entry declared in `sources` or
     `public` (including inside `if (is_mac)` / `else if (is_win)` / `else` blocks)
     must exist on disk under `engine/overlay/chrome/browser/ui/zan/`.
  2. Reverse (disk -> BUILD.gn): every `.cc`/`.h`/`.mm`/`.c`/`.m`/`.cpp`/`.hpp`/`.hh`
     file under `engine/overlay/chrome/browser/ui/zan/` must be declared in `sources`
     or `public` (via `=` or `+=`) in `BUILD.gn`.

Usage: python3 ui/scripts/check_zan_build_gn.py [repo_root]
"""

from __future__ import annotations

from dataclasses import dataclass
import pathlib
import posixpath
import sys

ZAN_DIR_REL = pathlib.PurePosixPath("engine/overlay/chrome/browser/ui/zan")
BUILD_GN_NAME = "BUILD.gn"
SOURCE_EXTS = frozenset({".cc", ".h", ".mm", ".c", ".m", ".cpp", ".hpp", ".hh"})
LIST_FIELDS = frozenset({"sources", "public"})


@dataclass(frozen=True)
class Token:
    kind: str  # "IDENT", "STR", "OP", "PUNCT"
    value: str
    line: int


@dataclass(frozen=True)
class DeclaredEntry:
    path: str
    field: str  # "sources" or "public"
    op: str  # "=", "+=", or "-="
    line: int
    conditions: tuple[str, ...]


def tokenize_gn(text: str) -> list[Token]:
    """Tokenize GN source, skipping whitespace and `#` comments outside strings."""
    tokens: list[Token] = []
    i = 0
    n = len(text)
    line = 1
    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch in " \t\r":
            i += 1
            continue
        if ch == "#":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if ch == '"':
            start_line = line
            i += 1
            chars: list[str] = []
            while i < n and text[i] != '"':
                if text[i] == "\\" and i + 1 < n:
                    nxt = text[i + 1]
                    if nxt == "\n":
                        line += 1
                    chars.append(nxt)
                    i += 2
                else:
                    if text[i] == "\n":
                        line += 1
                    chars.append(text[i])
                    i += 1
            if i < n and text[i] == '"':
                i += 1
            tokens.append(Token("STR", "".join(chars), start_line))
            continue
        two = text[i : i + 2]
        if two in ("+=", "-=", "==", "!=", "&&", "||"):
            tokens.append(Token("OP", two, line))
            i += 2
            continue
        if ch == "=":
            tokens.append(Token("OP", "=", line))
            i += 1
            continue
        if ch in "[]{}(),":
            tokens.append(Token("PUNCT", ch, line))
            i += 1
            continue
        if ch.isalpha() or ch == "_":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            tokens.append(Token("IDENT", text[i:j], line))
            i = j
            continue
        # Other punctuation/digits (not needed for list parsing, advance safely).
        i += 1
    return tokens


def _normalize_rel_path(raw: str) -> str | None:
    """Normalize a local GN relative file path; return None for external/variable refs."""
    if not raw or raw.startswith("//") or "$" in raw:
        return None
    norm = posixpath.normpath(raw.replace("\\", "/"))
    if norm in (".", "..") or norm.startswith("../"):
        return None
    return norm


def _is_source_path(rel_path: str) -> bool:
    return pathlib.PurePosixPath(rel_path).suffix.lower() in SOURCE_EXTS


def parse_build_gn_declarations(text: str) -> list[DeclaredEntry]:
    """Extract all `sources` and `public` string list entries with enclosing `if`/`else` context."""
    toks = tokenize_gn(text)
    entries: list[DeclaredEntry] = []
    # Stack of block frames: each item is a condition label or None for non-conditional blocks.
    block_stack: list[str | None] = []
    pending_cond: str | None = None
    last_closed_cond: str | None = None

    i = 0
    n = len(toks)
    while i < n:
        tok = toks[i]

        if tok.kind == "IDENT" and tok.value == "if":
            # Read `if ( ... )` condition text.
            j = i + 1
            if j < n and toks[j].value == "(":
                depth = 1
                j += 1
                cond_parts: list[str] = []
                while j < n and depth > 0:
                    if toks[j].value == "(":
                        depth += 1
                        cond_parts.append("(")
                    elif toks[j].value == ")":
                        depth -= 1
                        if depth > 0:
                            cond_parts.append(")")
                    else:
                        cond_parts.append(toks[j].value)
                    j += 1
                pending_cond = f"if ({' '.join(cond_parts)})"
                last_closed_cond = None
                i = j
                continue

        if tok.kind == "IDENT" and tok.value == "else":
            if i + 1 < n and toks[i + 1].kind == "IDENT" and toks[i + 1].value == "if":
                # `else if (...)` — consume `else` and let the next iteration parse `if (...)`.
                i += 1
                continue
            pending_cond = f"else({last_closed_cond})" if last_closed_cond else "else"
            i += 1
            continue

        if tok.kind == "PUNCT" and tok.value == "{":
            block_stack.append(pending_cond)
            pending_cond = None
            last_closed_cond = None
            i += 1
            continue

        if tok.kind == "PUNCT" and tok.value == "}":
            last_closed_cond = block_stack.pop() if block_stack else None
            pending_cond = None
            i += 1
            continue

        if (
            tok.kind == "IDENT"
            and tok.value in LIST_FIELDS
            and i + 2 < n
            and toks[i + 1].kind == "OP"
            and toks[i + 1].value in ("=", "+=", "-=")
            and toks[i + 2].kind == "PUNCT"
            and toks[i + 2].value == "["
        ):
            field = tok.value
            op = toks[i + 1].value
            active_conds = tuple(c for c in block_stack if c is not None)
            j = i + 3
            depth = 1
            while j < n and depth > 0:
                if toks[j].kind == "PUNCT" and toks[j].value == "[":
                    depth += 1
                elif toks[j].kind == "PUNCT" and toks[j].value == "]":
                    depth -= 1
                elif depth == 1 and toks[j].kind == "STR":
                    norm = _normalize_rel_path(toks[j].value)
                    if norm is not None and _is_source_path(norm):
                        entries.append(DeclaredEntry(norm, field, op, toks[j].line, active_conds))
                j += 1
            i = j
            continue

        i += 1

    return entries


def find_violations(root: pathlib.Path) -> list[str]:
    """Return human-readable violation lines for bidirectional BUILD.gn coverage."""
    zan_dir = root / ZAN_DIR_REL
    build_gn = zan_dir / BUILD_GN_NAME
    if not build_gn.is_file():
        return [f"{(ZAN_DIR_REL / BUILD_GN_NAME).as_posix()}: missing BUILD.gn"]

    entries = parse_build_gn_declarations(build_gn.read_text(encoding="utf-8", errors="replace"))

    disk_files = {
        p.relative_to(zan_dir).as_posix()
        for p in zan_dir.rglob("*")
        if p.is_file() and _is_source_path(p.relative_to(zan_dir).as_posix())
    }

    violations: list[str] = []

    # 1. Forward check: every file referenced in BUILD.gn (`=`, `+=`, `-=`) must exist on disk.
    seen_missing: set[tuple[str, int]] = set()
    for entry in entries:
        if entry.path not in disk_files and (entry.path, entry.line) not in seen_missing:
            seen_missing.add((entry.path, entry.line))
            cond_note = f" [{', '.join(entry.conditions)}]" if entry.conditions else ""
            violations.append(
                f"{(ZAN_DIR_REL / BUILD_GN_NAME).as_posix()}:{entry.line}: "
                f"declared in `{entry.field} {entry.op}`{cond_note} but missing on disk: {entry.path}"
            )

    # 2. Reverse check: every source/header on disk must be declared in `sources` or `public` (`=` or `+=`).
    declared_added = {e.path for e in entries if e.op in ("=", "+=")}
    for rel in sorted(disk_files - declared_added):
        violations.append(
            f"{(ZAN_DIR_REL / rel).as_posix()}: source/header exists on disk but is not declared in "
            f"{(ZAN_DIR_REL / BUILD_GN_NAME).as_posix()}"
        )

    return violations


def main(argv: list[str] | None = None) -> int:
    args = sys.argv if argv is None else argv
    root = pathlib.Path(args[1]).resolve() if len(args) > 1 else pathlib.Path(__file__).resolve().parents[2]
    violations = find_violations(root)
    if violations:
        sys.stderr.write(
            f"ERROR: {(ZAN_DIR_REL / BUILD_GN_NAME).as_posix()} bidirectional file coverage check failed:\n"
        )
        for v in violations:
            sys.stderr.write(f"  {v}\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
