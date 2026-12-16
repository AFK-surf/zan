#!/usr/bin/env python3
"""The retired UI framework's old name (any case) only where ui/scripts/retired-name-allowlist.json says why.

Each allowlist entry is {"file", "text", "why"}: a line of `file` that is `text` (stripped; "*": any line of it) may name it.
Fails on every other line naming it and on every entry that no longer matches anything (so the list shrinks as the
old names go). Usage: python3 ui/scripts/check_retired_name.py [repo_root]
"""
import json
import os
import subprocess
import sys

ALLOWLIST = "ui/scripts/retired-name-allowlist.json"
OLD = "mb" + "ui"  # (split, so this file is no hit of its own)
BINARY_EXTS = {".png", ".jpg", ".jpeg", ".gif", ".ico", ".icns", ".webp", ".woff", ".woff2", ".ttf", ".otf",
               ".wasm", ".zip", ".gz", ".a", ".o", ".so", ".dylib", ".dll", ".exe", ".pdf", ".mp4", ".mov"}


def check(root, rel_files):
    """(file, line, message) for each fault."""
    out = []
    try:
        with open(os.path.join(root, ALLOWLIST), "r", encoding="utf-8") as f:
            entries = json.load(f)["entries"]
        for i, e in enumerate(entries):
            if not (isinstance(e, dict) and all(isinstance(e.get(k), str) and e.get(k) for k in ("file", "text", "why"))):
                raise ValueError(f"entry {i} needs non-empty string file, text and why")
    except FileNotFoundError:
        entries = []
    except (OSError, ValueError, KeyError, TypeError) as ex:
        return [(ALLOWLIST, 1, f"cannot read the allowlist: {ex}")]
    used = [False] * len(entries)
    for rel in sorted(rel_files):
        if rel == ALLOWLIST or os.path.splitext(rel)[1].lower() in BINARY_EXTS:
            continue
        try:
            with open(os.path.join(root, rel), "rb") as f:
                raw = f.read()
        except OSError:
            continue
        if b"\0" in raw[:2048] or OLD.encode() not in raw.lower():
            continue
        for ln, text in enumerate(raw.decode("utf-8", errors="replace").splitlines(), 1):
            if OLD not in text.lower():
                continue
            hit = [i for i, e in enumerate(entries) if e["file"] == rel and e["text"] in ("*", text.strip())]
            for i in hit:
                used[i] = True
            if not hit:
                out.append((rel, ln, f"the retired framework's name: {text.strip()[:120]}"))
    for i, e in enumerate(entries):
        if not used[i]:
            out.append((ALLOWLIST, 1, f"entry for {e['file']} ({e['text']}) matches nothing: remove it"))
    return out


def main(argv):
    root = os.path.abspath(argv[1] if len(argv) > 1 else os.path.join(os.path.dirname(__file__), "..", ".."))
    files = [r for r in subprocess.check_output(["git", "-C", root, "ls-files", "-z"]).decode().split("\0") if r]
    faults = check(root, files)
    for rel, ln, msg in faults:
        print(f"ERROR: {rel}:{ln}: {msg}", file=sys.stderr)
    if faults:
        print(f"ERROR: say what is true now (Invar, INVAR_<NAME>), or keep it with an entry in {ALLOWLIST} saying why.",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
