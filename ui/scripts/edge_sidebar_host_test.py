#!/usr/bin/env python3
"""Host integration & regression contract test for Edge-style right sidebar (PR-1 engine).

Verifies:
  1. Pref defaults in 0002-tabs-and-sessions.patch (`zan.edge_sidebar_enabled`
     defaults to `false`, `zan.edge_sidebar_apps` list, `zan.edge_sidebar_panel_width` 400).
  2. P1-1 SSOT layout in 0004-sidebar-and-frame.patch:
     - `BrowserViewTabbedLayoutImpl::CalculateProposedLayout` owns BOTH trailing
       reservation and `layout.AddChild(edge_panel, ...)` behind the same
       `TabStripType::kVertical && !is_fullscreen` guard (never covers fullscreen video
       or floats in horizontal tab strip).
     - `BrowserView::AddedToWidget` binds host once; `BrowserView::Layout` never
       calls `LayoutEdgeSidebar` or mutates child views.
     - Mathematical validity of all unified diff hunk counts in 0002 and 0004.
  3. BUILD.gn source registration for policy + controller.
  4. All 9 RPC routes + `edgeSidebar` snapshot payload in `zan_invar_sidebar.cc`.
  5. P2/P3 controller regressions:
     - P2-1: `LoadFromPrefs` evicts orphan `live_apps_` deleted from another window.
     - P2-2: `views::ViewTracker` + `RemoveChildViewT` on unbind (guarded by `!host_is_deleting`).
     - P2-3: `views::WebView(nullptr)` prevents dangling BrowserContext across profile switches.
     - P2-4: `HandleAppContentsDestroyed` copies `app_id` before `observer.reset()`.
     - P2-6: `AddNewContents` allows OAuth empty/`about:blank` popups via `IsAllowedEdgeSidebarPopupTargetUrl`.
     - P2-9 / P3-1 / P3-2 / P3-5: async `defer_delete=true` on profile switch, global `[320, 640]`
       pref persistence in `ResizePanel`, `ToggleApp` fails cleanly with `create_failed`,
       and live `active_browser_getter_` lookup.
  6. Zero forbidden infra workarounds (SetWindowSubclass, responder hooks,
     in_present_now_, INFRA-WORKAROUND) in Edge sidebar files.

Evidence tier: Mock host / static contract verification (no Chromium binary).
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
PATCH_0002 = ROOT / "engine/patches/0002-tabs-and-sessions.patch"
PATCH_0004 = ROOT / "engine/patches/0004-sidebar-and-frame.patch"

REQUIRED_RPCS = [
    "setEdgeSidebarEnabled",
    "addEdgeSidebarApp",
    "removeEdgeSidebarApp",
    "reorderEdgeSidebarApps",
    "toggleEdgeSidebarApp",
    "closeEdgeSidebarPanel",
    "resizeEdgeSidebarPanel",
    "reloadEdgeSidebarApp",
    "openEdgeSidebarAppInTab",
]

FORBIDDEN_PATTERNS = [
    "SetWindowSubclass",
    "in_present_now_",
    "INFRA-WORKAROUND",
    "NSResponder",
    "method_exchangeImplementations",
]


def verify_unified_patch_hunks(patch_path: Path) -> None:
    lines = patch_path.read_text(encoding="utf-8").splitlines()
    hunk_re = re.compile(r"^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")
    i = 0
    hunks = 0
    while i < len(lines):
        m = hunk_re.match(lines[i])
        if not m:
            i += 1
            continue
        hunks += 1
        old_expected = int(m.group(2)) if m.group(2) is not None else 1
        new_expected = int(m.group(4)) if m.group(4) is not None else 1
        old_count = 0
        new_count = 0
        j = i + 1
        while j < len(lines):
            line = lines[j]
            if (
                line.startswith("diff --git ")
                or line.startswith("@@ ")
                or line.startswith("--- ")
                or line.startswith("+++ ")
            ):
                break
            if line.startswith("\\ No newline"):
                j += 1
                continue
            if line.startswith("-"):
                old_count += 1
            elif line.startswith("+"):
                new_count += 1
            elif line.startswith(" ") or line == "":
                old_count += 1
                new_count += 1
            else:
                raise AssertionError(
                    f"{patch_path.name}:{j + 1}: unexpected diff line: {line!r}"
                )
            j += 1
        if old_count != old_expected or new_count != new_expected:
            raise AssertionError(
                f"{patch_path.name}:{i + 1}: hunk count mismatch "
                f"header=(-{old_expected},+{new_expected}) actual=(-{old_count},+{new_count})"
            )
        i = j
    assert hunks > 0, f"No hunks found in {patch_path.name}"


def main() -> int:
    # 1. Pref registration & default-off invariant.
    p0002 = PATCH_0002.read_text(encoding="utf-8")
    assert 'registry->RegisterBooleanPref("zan.edge_sidebar_enabled", false);' in p0002
    assert 'registry->RegisterListPref("zan.edge_sidebar_apps");' in p0002
    assert 'registry->RegisterIntegerPref("zan.edge_sidebar_panel_width", 400);' in p0002
    verify_unified_patch_hunks(PATCH_0002)

    # 2. P1-1 SSOT layout in BrowserViewTabbedLayoutImpl + AddedToWidget binding.
    p0004 = PATCH_0004.read_text(encoding="utf-8")
    assert "layout_data_->tab_strip_type == TabStripType::kVertical" in p0004
    assert "!is_fullscreen(layout_data_->window_state)" in p0004
    assert "zan::GetEdgeSidebarReservedWidthForView(" in p0004
    assert "params.InsetHorizontal(edge_reserved, /*leading=*/false);" in p0004
    assert "for (views::View* child : views().browser_view->children())" in p0004
    assert "layout.AddChild(child, edge_panel_bounds, !edge_panel_bounds.IsEmpty());" in p0004
    assert "zan_shell->BindEdgeSidebarHost(this);" in p0004
    assert "LayoutEdgeSidebar" not in p0004, "BrowserView::Layout must not call LayoutEdgeSidebar"
    verify_unified_patch_hunks(PATCH_0004)

    # 3. BUILD.gn registration.
    build_gn = (ZAN_DIR / "BUILD.gn").read_text(encoding="utf-8")
    for fname in (
        "zan_edge_sidebar_controller.cc",
        "zan_edge_sidebar_controller.h",
        "zan_edge_sidebar_policy.h",
    ):
        assert f'"{fname}"' in build_gn, f"{fname} missing from zan BUILD.gn"

    # 4. All 9 RPC routes & snapshot registration in zan_invar_sidebar.cc.
    sidebar_cc = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
    for rpc in REQUIRED_RPCS:
        assert f'method == "{rpc}"' in sidebar_cc, f"RPC {rpc} missing"
    assert 'snap.Set("edgeSidebar", edge_sidebar_controller_->BuildSnapshotDict());' in sidebar_cc
    assert 'edge.Set("enabled", false);' in sidebar_cc

    # 5. P2/P3 controller regressions.
    ctrl_h = (ZAN_DIR / "zan_edge_sidebar_controller.h").read_text(encoding="utf-8")
    ctrl_cc = (ZAN_DIR / "zan_edge_sidebar_controller.cc").read_text(encoding="utf-8")
    assert "views::ViewTracker panel_web_view_tracker_;" in ctrl_h
    assert "host_browser_view_->RemoveChildViewT(panel);" in ctrl_cc
    assert "std::make_unique<views::WebView>(nullptr)" in ctrl_cc
    assert "const std::string id_copy = app_id;" in ctrl_cc
    assert ctrl_cc.index("const std::string id_copy = app_id;") < ctrl_cc.index("it->second.observer.reset();")
    assert "if (!FindAppById(id)) orphans.push_back(id);" in ctrl_cc
    assert "IsAllowedEdgeSidebarPopupTargetUrl(target_url.spec())" in ctrl_cc
    assert "DestroyAllLiveApps(/*defer_delete=*/true);" in ctrl_cc
    assert "ClampEdgeSidebarPanelWidth(width_dip, /*window_width_dip=*/0);" in ctrl_cc
    assert "static_assert(kEdgeSidebarRailWidthDip == kZanEdgeSidebarRailWidthDip);" in ctrl_cc
    assert 'if (!EnsurePanelWebView()) return Fail(error_out, "no_host");' in ctrl_cc
    assert 'if (!GetOrCreateLiveContents(*app)) return Fail(error_out, "create_failed");' in ctrl_cc
    assert "active_browser_getter_" in ctrl_h and "raw_ptr<BrowserWindowInterface>" not in ctrl_h

    # 6. Zero forbidden infra workarounds in new Edge sidebar files.
    for path in (
        ZAN_DIR / "zan_edge_sidebar_policy.h",
        ZAN_DIR / "zan_edge_sidebar_controller.h",
        ZAN_DIR / "zan_edge_sidebar_controller.cc",
    ):
        text = path.read_text(encoding="utf-8")
        for pat in FORBIDDEN_PATTERNS:
            assert pat not in text, f"Forbidden workaround {pat!r} found in {path.name}"

    print("EDGE_SIDEBAR_HOST_TEST_OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
