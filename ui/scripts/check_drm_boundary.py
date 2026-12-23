#!/usr/bin/env python3
"""Check Widevine DRM boundary invariants (rule 4a / PDR-009) across tracked files.

Allows only a single `enable_widevine = true` in engine/gn/common.gn for Chromium
Component Updater dynamic L3 CDM; forbids bundled CDMs, VMP host verification
(`enable_cdm_host_verification` / `enable_widevine_cdm_host_verification`),
`is_chrome_branded`, custom downloaders/URLs, CDM binaries, and any widevine
reference outside engine/gn/common.gn.
"""

from __future__ import annotations

import pathlib
import re
import subprocess
import sys

EXEMPT = {
    "ui/scripts/check-pr-budget.sh",
    "ui/scripts/check_pr_budget_test.py",
    "ui/scripts/check_drm_boundary.py",
}
HASH_COMMENT_EXTS = {".gn", ".gni", ".py", ".sh", ".yml", ".yaml", ".toml"}
RESTRICTED_ASSIGN_RE = re.compile(
    r"\b(bundle_widevine_cdm|enable_widevine_cdm_host_verification|enable_cdm_host_verification|is_chrome_branded|is_chrome_for_testing_branded)\s*=(?!=)\s*([^\n;]*)",
    re.I,
)
CONT_OP_RE = re.compile(r"^\s*(?:\|\||&&|==|!=|\?|\+|-|\*|/)")
CUSTOM_URL_RE = re.compile(r"https?://[^\s]*widevine|widevine[^\s]*https?://", re.I)
WIDEVINE_RE = re.compile(r"enable_widevine|widevine", re.I)
ALLOW_GN_LINE_RE = re.compile(r"^\s*enable_widevine\s*=\s*true\s*$")


def strip_comments(rel: str, text: str) -> str:
    ext = pathlib.PurePosixPath(rel).suffix.lower()
    if ext in HASH_COMMENT_EXTS:
        return "\n".join(re.sub(r"#.*", "", ln) for ln in text.splitlines())
    if ext == ".patch":
        out = []
        for ln in text.splitlines():
            if ln.startswith("+") and not ln.startswith("+++"):
                body = ln[1:]
                body = re.sub(r"(?:#|//).*", "", body)
                out.append(body)
        return "\n".join(out)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return "\n".join(re.sub(r"//.*", "", ln) for ln in text.splitlines())


def main(argv: list[str] | None = None) -> int:
    args = sys.argv if argv is None else argv
    root = pathlib.Path(args[1] if len(args) > 1 else pathlib.Path(__file__).resolve().parents[2])

    def git_ls_files(*paths: str) -> list[str]:
        cmd = ["git", "-C", str(root), "-c", "core.quotePath=false", "ls-files", "-z"]
        if paths:
            cmd.extend(["--", *paths])
        out = subprocess.check_output(cmd)
        return [p.decode("utf-8", "surrogateescape") for p in out.split(b"\0") if p]

    # 1. Tracked closed-source CDM or binary artifacts anywhere in repo.
    bad_bins = [
        p for p in git_ls_files()
        if re.search(r"(widevinecdm|\.(dll|dylib|so)$|widevine[^/]*\.crx$)", p, re.I)
    ]
    if bad_bins:
        sys.stderr.write("ERROR: rule 4a: closed-source CDM or binary artifact tracked in repository:\n")
        for p in bad_bins:
            sys.stderr.write(f"  {p}\n")
        return 1

    errors = []
    for rel in git_ls_files("engine/", "scripts/", "ui/"):
        if rel in EXEMPT:
            continue
        full = root / rel
        if not full.is_file():
            continue
        text = full.read_text(encoding="utf-8", errors="replace")

        if CUSTOM_URL_RE.search(text):
            errors.append(f"ERROR: rule 4a: forbidden custom Widevine CDM URL detected in {rel}")

        if rel != "engine/gn/common.gn" and WIDEVINE_RE.search(text):
            errors.append(f"ERROR: rule 4a: Widevine reference outside engine/gn/common.gn is forbidden (PDR-009): {rel}")

        stripped = strip_comments(rel, text)
        seen_keys: dict[str, int] = {}
        for m in RESTRICTED_ASSIGN_RE.finditer(stripped):
            key = m.group(1)
            key_l = key.lower()
            rhs = m.group(2).strip()
            tail = stripped[m.end():].lstrip("\r\n")
            seen_keys[key_l] = seen_keys.get(key_l, 0) + 1
            if rhs != "false" or CONT_OP_RE.match(tail):
                errors.append(
                    f"ERROR: rule 4a: forbidden GN assignment '{key} = {rhs or '<empty>'}' in {rel} (only literal 'false' is allowed)"
                )
        for key_l, cnt in seen_keys.items():
            if cnt > 1:
                errors.append(f"ERROR: rule 4a: duplicate assignment to '{key_l}' in {rel} ({cnt} occurrences)")

        if rel == "engine/gn/common.gn":
            enable_count = 0
            for idx, raw_ln in enumerate(text.splitlines(), 1):
                code = re.sub(r"#.*", "", raw_ln)
                if re.search(r"widevine", code, re.I):
                    if ALLOW_GN_LINE_RE.match(code):
                        enable_count += 1
                    else:
                        errors.append(
                            f"ERROR: rule 4a: engine/gn/common.gn may only set 'enable_widevine = true' (line {idx}: {raw_ln.strip()})"
                        )
            if enable_count > 1:
                errors.append(
                    f"ERROR: rule 4a: duplicate 'enable_widevine = true' in engine/gn/common.gn ({enable_count} occurrences)"
                )

    if errors:
        sys.stderr.write("\n".join(errors) + "\n")
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
