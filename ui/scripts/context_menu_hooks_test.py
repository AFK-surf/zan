"""Compile the page menu's Windows input hooks against a mock Win32 host and run them."""
import os
from pathlib import Path
import subprocess
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

ROOT = Path(__file__).resolve().parents[2]
WIDGET = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_context_menu_widget.cc"


def generate():
    source = WIDGET.read_text()
    start = source.index("#if BUILDFLAG(IS_WIN)\nnamespace {\n") + len("#if BUILDFLAG(IS_WIN)\n")
    hooks = source[start:source.index("#endif  // BUILDFLAG(IS_WIN)", start)]
    return Path(__file__).with_suffix(".cc.in").read_text().replace("/* HOOKS */", hooks)


def check_show_push_ordering():
    source = WIDGET.read_text()
    assert "ScopedMenuCloak" not in source and "DWMWA_CLOAK" not in source, (
        "zan_context_menu_widget.cc must not use raw DWMWA_CLOAK / ScopedMenuCloak (Order #2 retired)"
    )
    show_start = source.index("bool ZanContextMenuWidget::Show(")
    show_end = source.index("bool ZanContextMenuWidget::IsOpen()", show_start)
    show_body = source[show_start:show_end]
    push_pos = show_body.index("Push(0);")
    estimate = show_body.index("EstimateLevelBounds(0,")
    pivot = show_body.index("levels_[0]->pivot =", estimate)
    assert pivot < show_body.index("ToPageRect(final_bounds)", pivot) < push_pos, (
        "the first snapshot must use this opening's pivot even on a warm window"
    )
    assert "#if BUILDFLAG(IS_WIN)" not in show_body[push_pos:], (
        "Show() reveal must use unified cross-platform present-before-ShowInactive ordering (no IS_WIN inversion)"
    )
    set_bounds_pos = show_body.index("SetBounds(final_bounds);")
    layout_after_bounds = show_body.index("LayoutRootViewIfNecessary();", set_bounds_pos)
    sync_before_show = show_body.index("SyncInvarNativeViewBoundsPlatform(", layout_after_bounds)
    present_pos = show_body.index("TryPresentNow(0,", sync_before_show)
    pending_pos = show_body.index("if (pending_place_level_)", present_pos)
    show_inactive_pos = show_body.index("ShowInactive();", pending_pos)
    layout_after_show = show_body.index("LayoutRootViewIfNecessary();", show_inactive_pos)
    sync_after_show = show_body.index("SyncInvarNativeViewBoundsPlatform(", layout_after_show)
    assert push_pos < set_bounds_pos < layout_after_bounds < sync_before_show < present_pos < pending_pos < show_inactive_pos < layout_after_show < sync_after_show, (
        "Show() must Push(0) -> SetBounds -> Layout/Sync -> TryPresentNow(0) -> pending_place_level_ -> ShowInactive() -> Layout/Sync"
    )

    invoke_start = source.index("void ZanContextMenuWidget::HandleInvoke(")
    invoke_end = source.index("std::unique_ptr<ZanContextMenuWidget::Node> ZanContextMenuWidget::BuildNode(", invoke_start)
    measured_start = source.index('method == "pageMenuMeasured"', invoke_start, invoke_end)
    measured_body = source[measured_start:invoke_end]
    in_present_pos = measured_body.index("if (in_present_now_)")
    pending_assign_pos = measured_body.index("pending_place_level_ = level;", in_present_pos)
    place_from_pos = measured_body.index("PlaceFrom(level)")
    assert place_from_pos < measured_body.index("TryPresentNow(level)"), (
        "measured placement and snapshot must precede synchronous presentation"
    )
    assert in_present_pos < pending_assign_pos < place_from_pos, (
        "HandleInvoke(pageMenuMeasured) must defer PlaceFrom(level) via pending_place_level_ while in_present_now_ is true"
    )

    place_start = source.index("bool ZanContextMenuWidget::PlaceLevel(")
    place_end = source.index("bool ZanContextMenuWidget::TryPresentNow(", place_start)
    place_body = source[place_start:place_end]
    assert place_body.index("PageMenuSubAnchor(") < place_body.index("PageMenuPivot(") < place_body.index("lv.pivot = pivot;")
    place_from = source[source.index("bool ZanContextMenuWidget::PlaceFrom("):source.index("gfx::Rect ZanContextMenuWidget::GetRootBoundsInScreen(")]
    assert place_from.index("PlaceLevel(k)") < place_from.index("PushAll();")
    push = source[source.index("void ZanContextMenuWidget::Push("):source.index("void ZanContextMenuWidget::PushAll(")]
    for axis in ("X", "Y"):
        field = f'menu.Set("pivot{axis}", levels_[k]->pivot.{axis.lower()});'
        assert push.index(field) < push.index('root.Set("menu",') < push.index("base::WriteJson(root)")
    assert place_body.index("SetBounds(bounds);") < place_body.index("LayoutRootViewIfNecessary();") < place_body.index("SyncInvarNativeViewBoundsPlatform("), (
        "PlaceLevel() must call LayoutRootViewIfNecessary() before SyncInvarNativeViewBoundsPlatform"
    )

    sync_open_start = source.index("void ZanContextMenuWidget::SyncOpenLevels(")
    sync_open_end = source.index("void ZanContextMenuWidget::RetireLevelsFrom(", sync_open_start)
    sync_open_body = source[sync_open_start:sync_open_end]
    sub_show = sync_open_body.index("ShowInactive();")
    assert sync_open_body.index("PlaceLevel(k);") < sync_open_body.index("Push(k);") < sub_show
    assert sub_show < sync_open_body.index("LayoutRootViewIfNecessary();", sub_show) < sync_open_body.index("SyncInvarNativeViewBoundsPlatform(", sub_show), (
        "SyncOpenLevels() must LayoutRootViewIfNecessary() + SyncInvarNativeViewBoundsPlatform after submenu ShowInactive()"
    )


if __name__ == "__main__":
    check_show_push_ordering()
    with tempfile.TemporaryDirectory() as work:
        src = Path(work) / "context_menu_hooks.cc"
        exe = Path(work) / exe_name(src.stem)
        src.write_text(generate())
        cas_check_call([*cxx_command(os.environ.get("CXX", "c++")), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(ROOT / "engine/overlay"), str(src), "-o", str(exe)], exe, work=work)
        subprocess.run([str(exe)], check=True)
