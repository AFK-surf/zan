"""The Zan-written source of each declared upstream patch (engine/patches/manifest.json).

Offline tests read the hooks through patch_source(rel): the new side of every hunk the declared .patch files hold
for that upstream file (Zan's lines with their unchanged context), hunks joined by a newline. Slice it on C++ text
inside one hunk; the full patched file needs a Chromium checkout (the tests' --chromium-src).
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "engine/patches/manifest.json"


def manifest():
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def _hunks_new_side(text, rel):
    out = []
    for block in re.split(r"^(?=diff --git )", text, flags=re.M):
        if not block.startswith(f"diff --git a/{rel} b/{rel}\n"):
            continue
        for hunk in re.split(r"^@@ [^\n]*@@[^\n]*\n", block, flags=re.M)[1:]:
            out.append("".join(line[1:] for line in hunk.splitlines(True) if line[:1] in (" ", "+")))
    return out


def patch_source(*rels):
    """Zan's code for the named upstream files, joined in the order given."""
    m = manifest()
    unknown = [rel for rel in rels if rel not in m["upstreamPatches"]]
    if not rels or unknown:
        raise KeyError(f"not declared in {MANIFEST.relative_to(ROOT)} upstreamPatches: {unknown or 'nothing asked'}")
    if m["apply"]["kind"] != "git-apply":
        raise ValueError(f"unknown apply.kind {m['apply']['kind']!r}")
    texts = [(ROOT / p).read_text(encoding="utf-8") for p in m["apply"]["patches"]]
    return "\n".join("\n".join(h for t in texts for h in _hunks_new_side(t, rel)) for rel in rels)
