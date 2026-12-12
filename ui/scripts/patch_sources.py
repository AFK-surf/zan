"""The Zan-written source of each declared upstream patch (engine/patches/manifest.json).

Offline tests read hooks through patch_source(rel) instead of opening the patch carrier, so they
follow the manifest's apply.kind: today the patchFile() section of the node entry, after the switch
to standard patches the new side of that file's hunks.

Still sliced on node-entry syntax (template literal ends, replaceOnce labels, JS constants), to move to C++ anchors
with the carrier switch: crash_startup, session_placement, member_rescue, compact_header_policy, inset_corner_masks
and vts_hover_probe. window_padding, fullscreen_sidebar and multiprofile_ux already read either carrier.
"""
import json
import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MANIFEST = ROOT / "engine/patches/manifest.json"


def manifest():
    return json.loads(MANIFEST.read_text(encoding="utf-8"))


def _node_sections(text):
    starts = [(m.start(), m.group(1)) for m in re.finditer(r'patchFile\(\s*"([^"]+)"', text)]
    ends = [s for s, _ in starts[1:]] + [len(text)]
    return {rel: text[s:e] for (s, rel), e in zip(starts, ends)}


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
    kind = m["apply"]["kind"]
    if kind == "node-entry":
        sections = _node_sections((ROOT / m["apply"]["entry"]).read_text(encoding="utf-8"))
        return "\n".join(sections[rel] for rel in rels)
    if kind == "git-apply":
        texts = [(ROOT / p).read_text(encoding="utf-8") for p in m["apply"]["patches"]]
        return "\n".join("\n".join(h for t in texts for h in _hunks_new_side(t, rel)) for rel in rels)
    raise ValueError(f"unknown apply.kind {kind!r}")
