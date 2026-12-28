#!/usr/bin/env python3
"""The host patches bake the shell's floating-over-docked trailing inset as a literal: hold it to shell_ui.

The retired node-entry applier read SHELL_FLYOUT/DOCKED_TRAILING_INSET at apply time. The standard patches carry the
number, so a spacing change in shell_ui must regenerate the patch lines below.
"""
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from patch_sources import patch_source  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
SHELL_UI = ROOT / "ui/packages/shell_ui"
VTS = "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc"
LAYOUT = "chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc"

# Every place the patches use the extra inset, with {p} for the number.
BAKED = {
    VTS: [
        "    return shell->width() + kResizeAreaWidth - {p};",
        "        target_width, {p},",
    ],
    LAYOUT: [
        "          ? zan::FlyoutWindowInset(is_fullscreen(layout_data_->window_state), false) + {p} : 0;",
        "      // A pinned card is {p} DIP narrower than the floating one and its rows",
        "          zan_curve_state->last_motion != 0 && zan_decoration > {p} &&",
        "        const int whole = zan_target_width + {p};",
        "            ? std::max(0, shown - {p})",
        "                  (zan_decoration - {p}));",
    ],
}


def inset(kind):
    frame = (SHELL_UI / "shell_frame.pion").read_text(encoding="utf-8")
    style = (SHELL_UI / "shell_style.pion").read_text(encoding="utf-8")
    token = re.search(rf"^pub let SHELL_{kind}_TRAILING_INSET : Double = (SP_\d+)$", frame, re.M)
    value = token and re.search(rf"^pub let {token.group(1)} : Double = (\d+)\.0$", style, re.M)
    assert value, f"missing integral {kind} sidebar spacing token"
    return int(value.group(1))


if __name__ == "__main__":
    extra = inset("FLYOUT") - inset("DOCKED")
    for rel, lines in BAKED.items():
        source = patch_source(rel)
        for line in lines:
            assert line.format(p=extra) in source, f"{rel}: expected {line.format(p=extra)!r} (shell inset {extra})"
    print(f"SHELL_INSET_PATCH_PASS extra={extra} lines={sum(map(len, BAKED.values()))}")
