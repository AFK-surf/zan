"""Run the production popup dispatcher against two mock desktop windows."""
import os
import pathlib
import subprocess
import sys
import tempfile

from cpp_host_harness import cas_check_call, cxx_command, exe_name

root = pathlib.Path(__file__).resolve().parents[2]
src = (root / "engine/overlay/chrome/browser/ui/zan/zan_overlay_widget.cc").read_text()


def block(start, end):
    return src[src.index(start):src.index(end, src.index(start))]


# Both native teardown paths must revoke the surface before detaching the
# guest. The executable below also exercises slot reuse and generation loss.
for method in ("DestroyWidget", "OnWidgetDestroying"):
    body = src.split("void ZanOverlayWidget::" + method + "(", 1)[1].split("\n}", 1)[0]
    assert body.index("InvalidatePopupSurface();") < body.index("->detach()")

with tempfile.TemporaryDirectory() as tmp:
    path = pathlib.Path(tmp)
    (path / "dispatcher.inc").write_text(
        block("base::DictValue RectDict", "std::string RequestSignature")
        + block("base::Value ZanOverlayWidget::HandlePopup", "bool ZanOverlayWidget::CanPresentPopup")
        + block("void ZanOverlayWidget::RefreshPopupMouseAccess", "void ZanOverlayWidget::ReleasePopupKeyboard")
        + block("void ZanOverlayWidget::DismissPopup", "bool ZanOverlayWidget::Show(")
        + block("void ZanOverlayWidget::InvalidatePopupSurface", "void ZanOverlayWidget::DestroyWidget")
    )
    # Run the production half of HideInternal that issues the native hide.
    # The fixture supplies the independent AppKit requested/actual states.
    hide = src.split("bool ZanOverlayWidget::HideInternal(", 1)[1]
    (path / "native_hide.inc").write_text(
        hide.split("{", 1)[1].split("  paint_as_active_lock_.reset();", 1)[0]
    )
    (path / "visibility.inc").write_text(
        block("void ZanOverlayWidget::OnWidgetVisibilityChanged", "void ZanOverlayWidget::OnWidgetDestroying")
    )
    sidebar = (root / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text()
    # Drive the shipping observer entry points. The tab-change suffix handles
    # unrelated favicon, archive and snapshot updates outside this fixture.
    tab = sidebar.split("void ZanInvarSidebar::OnTabStripModelChanged(", 1)[1]
    split = sidebar.split("void ZanInvarSidebar::OnSplitTabChanged(", 1)[1]
    (path / "observers.inc").write_text(
        "void Sidebar::OnTabStripModelChanged(" +
        tab.split("  const std::string active_pid", 1)[0] + "(void)tab_strip_model; (void)change; (void)selection; }\n" +
        "void Sidebar::OnSplitTabChanged(" + split.split("\n}", 1)[0] + "\n}\n"
    )
    start = sidebar.index("void* ZanInvarSidebar::NativePopupOpenerView")
    end = sidebar.index("void ZanInvarSidebar::StopOmniboxSession", start)
    (path / "receipt.inc").write_text(sidebar[start:end].replace("ZanInvarSidebar::", "Sidebar::"))
    # Ordinary full snapshots never replay a receipt from an earlier profile.
    assert "popupClosed" not in sidebar.split("ZanInvarSidebar::BuildSnapshot() const", 1)[1]
    dispatcher = sidebar.split('if (method == "popupGeometry"',1)[1].split('if (method == "getSnapshot")',1)[0]
    assert dispatcher.count("caller_is_live()") >= 2 and "caller.IsLive(" in dispatcher
    assert "if (reply_surface_id > 0)\n        Reply(reply_surface_id, req_id, false, base::Value(false));" in dispatcher
    (path / "bounds.inc").write_text(
        src.split("void ZanOverlayWidget::SyncBounds()", 1)[1]
        .split("  widget_->SetBounds(", 1)[1].split(");", 1)[0]
    )
    exe = path / exe_name("popup_host_test")
    cas_check_call([*cxx_command(os.environ.get("CXX", "clang++")), "-std=c++20", "-Wall", "-Wextra",
                    "-Werror", "-I" + str(path), "-I" + str(root / "engine/overlay"),
                    "-x", "c++", str(pathlib.Path(__file__).with_suffix(".inc")),
                    "-o", str(exe)], exe, work=path)
    subprocess.run([exe], check=True)
    if sys.platform == "darwin":
        mac = (root / "engine/overlay/chrome/browser/ui/zan/zan_invar_view_mac.mm").read_text()
        interface = (root / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.h").read_text()
        (path / "popup_dispatch_interface.inc").write_text(
            interface[interface.index("class PopupMouseDispatch {"):interface.index("#endif", interface.index("class PopupMouseDispatch {"))]
        )
        (path / "dispatch.inc").write_text(
            mac[mac.index("namespace {"):mac.index("bool InvarNativeViewHasFocusPlatform")]
        )
        subprocess.run([*cxx_command(os.environ.get("CXX", "clang++")), "-std=c++20", "-fobjc-arc",
                        "-Wall", "-Wextra", "-Werror", "-I" + str(path), "-x", "objective-c++",
                        str(root / "ui/scripts/popup_mouse_dispatch_test.inc"),
                        "-framework", "Cocoa", "-o", str(exe)], check=True)
        subprocess.run([exe], check=True)
