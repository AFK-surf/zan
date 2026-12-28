"""Compile the fullscreen sidebar gates and layout choices against a mock M160 host."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name
from patch_sources import patch_source

ROOT = Path(__file__).resolve().parents[2]
FRAME = Path("chrome/browser/ui/views/frame")


def between(source, first, last):
    start = source.index(first)
    end = source.index(last, start) + len(last)
    return source[start:end]


def generate(chromium):
    if chromium:
        browser = (chromium / FRAME / "browser_view.cc").read_text()
        vts = (chromium / FRAME / "vertical_tab_strip_region_view.cc").read_text()
        layout = (chromium / FRAME / "layout/browser_view_tabbed_layout_impl.cc").read_text()
    else:
        browser = patch_source((FRAME / "browser_view.cc").as_posix())
        vts = patch_source((FRAME / "vertical_tab_strip_region_view.cc").as_posix())
        layout = patch_source((FRAME / "layout/browser_view_tabbed_layout_impl.cc").as_posix())
    parts = {
        "ELIGIBLE": between(browser, "bool zan::CanFloatSidebarInFullscreen(", "\n}"),
        "TABSTRIP": between(browser, "  if (browser_widget_ && IsFullscreen() && zan::IsShellEnabled()",
                            "vertical_tab_strip_region_view_->GetTabStripView() != nullptr;\n  }"),
        "EVENT_GUARD": between(vts, "    if (!zan::IsShellEnabled() || !browser_view_ || !state_controller_ ||",
                               "!vts_->GetWidget()->ShouldPaintAsActive()) {"),
        "EXPAND_GUARD": between(vts, "              if (!self->state_controller_->ShouldDisplayVerticalTabs() ||",
                                "self->is_expanded_on_hover_) {"),
        "HOVER": between(vts, "bool ZanSidebarCanFloat(", "\n}"),
        "MODE": between(vts, "  void SyncFullscreenMode(", "\n  }"),
        "DISMISS": between(vts, "          self->ResetExpandOnHoverTimers();",
                           "animations->Reset(group, TabStripAnimations::kCollapseOnHover);\n          }"),
        "CANCEL_GUARD": between(vts, "      if (!target_collapse_state_.collapsed &&",
                                "        update_state_controller_collapsed_callback_.Run(true);\n      }"),
        "PREFERRED": between(layout, "    const bool fullscreen_flyout =",
                             "fullscreen_flyout ? 0 : vertical_tab_strip->GetPreferredSize().width();"),
        "COLLAPSED": between(layout, "    layout.vertical_tab_strip_collapsed_state =\n        fully_expanded",
                             ": GetVerticalTabStripCollapsedState();"),
    }
    template = Path(__file__).with_suffix(".cc.in").read_text()
    for name, code in parts.items():
        template = template.replace(f"/* {name} */", code)
    return template


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--chromium-src", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        src = Path(work) / "fullscreen_sidebar.cc"
        exe = Path(work) / exe_name(src.stem)
        src.write_text(generate(args.chromium_src))
        cas_check_call([*cxx_command(os.environ.get("CXX", "c++")), "-std=c++20",
                        "-I" + str(ROOT / "engine/overlay"), str(src), "-o", str(exe)], exe, work=work)
        subprocess.run([str(exe)], check=True)
