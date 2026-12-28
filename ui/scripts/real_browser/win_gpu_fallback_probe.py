#!/usr/bin/env python3
"""Windows real-browser --disable-gpu / SwiftShader fallback verification probe (Refs #1539).

Verifies that when Windows remote GPU rendering is disabled (either via
--disable-gpu or --disable-gpu-compositing), Zan restores Chromium's native
tab strip and address bar and collapses the empty ZanShellView column to 0 DIP:
  1. Chromium's native address bar is visible with non-zero bounds.
  2. At least one native TabItem is visible with non-zero bounds (New Tab
     buttons alone never satisfy this requirement).
  3. Real window/content/tab geometry has no ~240 DIP dead sidebar column
     (verified via client rect, content viewport rect, and TabItem bounds,
     never by child HWND counts).

Usage (Windows):
  python ui/scripts/real_browser/win_gpu_fallback_probe.py --browser <path\\to\\Zan.exe> --mode disable-gpu
  python ui/scripts/real_browser/win_gpu_fallback_probe.py --browser <path\\to\\Zan.exe> --mode disable-gpu-compositing
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys
import tempfile
import time
from pathlib import Path

VALID_MODES = ("disable-gpu", "disable-gpu-compositing")


def flags_for_mode(mode: str) -> list[str]:
    if mode == "disable-gpu":
        return ["--disable-gpu"]
    if mode == "disable-gpu-compositing":
        return ["--disable-gpu-compositing"]
    raise ValueError(f"Unsupported fallback probe mode {mode!r}; expected one of {VALID_MODES}")


def _positive_rect(item: dict[str, object]) -> bool:
    left = int(item.get("left", 0))
    top = int(item.get("top", 0))
    right = int(item.get("right", left + int(item.get("width", 0))))
    bottom = int(item.get("bottom", top + int(item.get("height", 0))))
    return right > left and bottom > top


def evaluate_fallback_geometry(
    window_rect: dict[str, int] | None,
    content_rect: dict[str, int] | None,
    uia: dict[str, list[dict[str, object]]],
    *,
    dpi_scale: float = 1.0,
) -> tuple[bool, list[str], dict[str, object]]:
    """Validate native address bar, native TabItem presence, and zero dead sidebar gap."""
    scale = max(1.0, float(dpi_scale))
    max_leading_margin_px = round(64 * scale)
    max_gutter_px = round(48 * scale)
    horizontal_slack_px = round(16 * scale)

    address_bars = [el for el in uia.get("address_bars", []) if _positive_rect(el)]
    tab_items = [el for el in uia.get("tab_items", []) if _positive_rect(el)]
    new_tab_buttons = [el for el in uia.get("new_tab_buttons", []) if _positive_rect(el)]

    failures: list[str] = []
    if not address_bars:
        failures.append("missing_address_bar")
    if not tab_items:
        failures.append("missing_native_tab_item")
    if not window_rect or not _positive_rect(window_rect):
        failures.append("missing_window_rect")
    if not content_rect or not _positive_rect(content_rect):
        failures.append("missing_content_rect")

    metrics: dict[str, object] = {
        "dpi_scale": scale,
        "address_bar_count": len(address_bars),
        "tab_item_count": len(tab_items),
        "new_tab_button_count": len(new_tab_buttons),
        "window_rect": window_rect,
        "content_rect": content_rect,
    }

    if (
        tab_items
        and window_rect is not None
        and _positive_rect(window_rect)
        and content_rect is not None
        and _positive_rect(content_rect)
    ):
        win_left = int(window_rect["left"])
        content_left = int(content_rect["left"])
        content_top = int(content_rect["top"])
        tabs_left = min(int(t["left"]) for t in tab_items)
        tabs_right = max(int(t["right"]) for t in tab_items)
        tabs_bottom = max(int(t["bottom"]) for t in tab_items)

        tabs_leading_gap_px = tabs_left - win_left
        horizontal_tabs = tabs_bottom <= content_top + horizontal_slack_px
        metrics.update(
            {
                "tab_orientation": "horizontal" if horizontal_tabs else "vertical",
                "tabs_left": tabs_left,
                "tabs_right": tabs_right,
                "tabs_bottom": tabs_bottom,
                "tabs_leading_gap_px": tabs_leading_gap_px,
            }
        )

        if tabs_leading_gap_px > max_leading_margin_px:
            failures.append(
                f"dead_sidebar_gap_left_of_tabs:{tabs_leading_gap_px}px>{max_leading_margin_px}px"
            )

        if horizontal_tabs:
            content_leading_gap_px = content_left - win_left
            metrics["content_leading_gap_px"] = content_leading_gap_px
            if content_leading_gap_px > max_leading_margin_px:
                failures.append(
                    f"dead_sidebar_gap_left_of_content:{content_leading_gap_px}px>{max_leading_margin_px}px"
                )
        else:
            tabs_to_content_gap_px = content_left - tabs_right
            metrics["tabs_to_content_gap_px"] = tabs_to_content_gap_px
            if tabs_to_content_gap_px > max_gutter_px:
                failures.append(
                    f"dead_sidebar_gap_between_tabs_and_content:{tabs_to_content_gap_px}px>{max_gutter_px}px"
                )

    return len(failures) == 0, failures, metrics


def _find_browser_window_and_content(pid: int) -> list[tuple[int, dict[str, int], dict[str, int] | None, float]]:
    import ctypes
    import win32gui
    import win32process

    results: list[tuple[int, dict[str, int], dict[str, int] | None, float]] = []

    def _client_screen_rect(hwnd: int) -> dict[str, int]:
        cl, ct, cr, cb = win32gui.GetClientRect(hwnd)
        sx, sy = win32gui.ClientToScreen(hwnd, (cl, ct))
        ex, ey = win32gui.ClientToScreen(hwnd, (cr, cb))
        return {"left": sx, "top": sy, "right": ex, "bottom": ey}

    def _visit_top(hwnd: int, _extra: object) -> bool:
        _, win_pid = win32process.GetWindowThreadProcessId(hwnd)
        if win_pid != pid or not win32gui.IsWindowVisible(hwnd):
            return True
        if win32gui.GetClassName(hwnd) != "Chrome_WidgetWin_1":
            return True
        content_rect: dict[str, int] | None = None

        def _visit_child(child: int, _c_extra: object) -> bool:
            nonlocal content_rect
            if win32gui.GetClassName(child) == "Chrome_RenderWidgetHostHWND" and win32gui.IsWindowVisible(child):
                l, t, r, b = win32gui.GetWindowRect(child)
                if r > l and b > t:
                    content_rect = {"left": l, "top": t, "right": r, "bottom": b}
            return True

        win32gui.EnumChildWindows(hwnd, _visit_child, None)
        dpi = 96
        try:
            dpi = int(ctypes.windll.user32.GetDpiForWindow(hwnd)) or 96
        except Exception:
            dpi = 96
        results.append((hwnd, _client_screen_rect(hwnd), content_rect, dpi / 96.0))
        return True

    win32gui.EnumWindows(_visit_top, None)
    return results


def _collect_uia_elements(
    descendants: object,
    *,
    content_top: int | None = None,
) -> tuple[dict[str, list[dict[str, object]]], dict[str, int] | None, list[dict[str, object]]]:
    address_bars: list[dict[str, object]] = []
    tab_items: list[dict[str, object]] = []
    new_tab_buttons: list[dict[str, object]] = []
    topbar_candidates: list[dict[str, object]] = []
    doc_rect: dict[str, int] | None = None
    top_cutoff = (content_top + 40) if content_top is not None else 200
    for el in descendants:
        try:
            if not el.is_visible():
                continue
            ctrl_type = getattr(el.element_info, "control_type", None) or ""
            # Read UIA Name from element_info.name (pywinauto Edit.window_text() returns the
            # edit value/URL instead of the accessible label; never fall back to window_text()
            # for Edit controls).
            name = (getattr(el.element_info, "name", None) or "").strip()
            if not name and ctrl_type != "Edit":
                name = (el.window_text() or "").strip()
            rect = el.rectangle()
            width = max(0, rect.right - rect.left)
            height = max(0, rect.bottom - rect.top)
            if width <= 0 or height <= 0:
                continue
            entry: dict[str, object] = {
                "name": name,
                "left": rect.left,
                "top": rect.top,
                "right": rect.right,
                "bottom": rect.bottom,
                "width": width,
                "height": height,
            }
            if rect.top < top_cutoff and len(topbar_candidates) < 30:
                topbar_candidates.append(
                    {
                        "ctrl_type": ctrl_type,
                        "name": name,
                        "rect": [rect.left, rect.top, rect.right, rect.bottom],
                    }
                )
            if ctrl_type == "Edit" and ("address" in name.lower() or "search" in name.lower()):
                address_bars.append(entry)
            elif ctrl_type == "TabItem":
                tab_items.append(entry)
            elif ctrl_type == "Button" and "new tab" in name.lower():
                new_tab_buttons.append(entry)
            elif ctrl_type == "Document" and doc_rect is None:
                doc_rect = {
                    "left": rect.left,
                    "top": rect.top,
                    "right": rect.right,
                    "bottom": rect.bottom,
                }
        except Exception:
            continue
    return (
        {
            "address_bars": address_bars,
            "tab_items": tab_items,
            "new_tab_buttons": new_tab_buttons,
        },
        doc_rect,
        topbar_candidates,
    )


def _inspect_uia(
    hwnd: int,
    *,
    content_top: int | None = None,
) -> tuple[dict[str, list[dict[str, object]]], dict[str, int] | None, list[dict[str, object]]]:
    from pywinauto import controls, uia_element_info

    root = controls.uiawrapper.UIAWrapper(uia_element_info.UIAElementInfo(hwnd))
    return _collect_uia_elements(root.descendants(), content_top=content_top)


def _check_no_crash_dumps(profile_dir: Path) -> None:
    dumps = sorted(
        str(p.relative_to(profile_dir))
        for p in profile_dir.rglob("*.dmp")
        if p.is_file()
    )
    if dumps:
        raise AssertionError(
            f"Unexpected crash dump(s) found during GPU fallback probe: {dumps}"
        )


def _verify_ctrl_l_navigation(hwnd: int, *, timeout_s: float = 10.0) -> dict[str, object]:
    import http.server
    import threading
    import win32gui
    from pywinauto import keyboard

    hits: list[str] = []

    class _NavHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self) -> None:
            if self.path.startswith("/fallback-nav-ok"):
                hits.append(self.path)
                body = b"<!doctype html><html><head><title>FALLBACK_NAV_OK</title></head><body>OK</body></html>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
            else:
                self.send_response(404)
                self.end_headers()

        def log_message(self, format: str, *args: object) -> None:
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _NavHandler)
    port = server.server_address[1]
    url = f"http://127.0.0.1:{port}/fallback-nav-ok"
    srv_thread = threading.Thread(target=server.serve_forever, daemon=True)
    srv_thread.start()
    try:
        if win32gui.IsIconic(hwnd):
            win32gui.ShowWindow(hwnd, 9)
        win32gui.SetForegroundWindow(hwnd)
        time.sleep(0.2)
        keyboard.send_keys("^l")
        time.sleep(0.3)
        keyboard.send_keys(f"{url}{{ENTER}}", pause=0.01)

        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline and not hits:
            time.sleep(0.1)
        if not hits:
            raise AssertionError(
                f"Timed out after {timeout_s:.1f}s waiting for Ctrl+L navigation to {url}; "
                f"hwnd_title={win32gui.GetWindowText(hwnd)!r}"
            )
        time.sleep(0.3)
        return {
            "ok": True,
            "url": url,
            "hits": len(hits),
            "final_title": win32gui.GetWindowText(hwnd),
        }
    finally:
        server.shutdown()
        server.server_close()


def run_probe(browser: Path, *, mode: str = "disable-gpu", timeout_s: float = 30.0) -> dict[str, object]:
    if sys.platform != "win32":
        raise RuntimeError("win_gpu_fallback_probe.py must be run on Windows")
    if not browser.is_file():
        raise FileNotFoundError(f"Browser executable not found: {browser}")
    gpu_flags = flags_for_mode(mode)

    with tempfile.TemporaryDirectory(prefix="zan-win-gpu-fallback-") as profile_dir:
        cmd = [
            str(browser),
            f"--user-data-dir={profile_dir}",
            "--no-first-run",
            "--no-default-browser-check",
            "--zan-no-onboarding",
            *gpu_flags,
            "about:blank",
        ]
        proc = subprocess.Popen(cmd)
        try:
            deadline = time.monotonic() + timeout_s
            last_report: dict[str, object] = {}
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise RuntimeError(f"Browser exited early with code {proc.returncode}")
                for hwnd, win_rect, hwnd_content_rect, dpi_scale in _find_browser_window_and_content(proc.pid):
                    hint_content_top = hwnd_content_rect["top"] if hwnd_content_rect else None
                    uia, uia_doc_rect, topbar_candidates = _inspect_uia(
                        hwnd, content_top=hint_content_top
                    )
                    content_rect = hwnd_content_rect or uia_doc_rect
                    ok, failures, metrics = evaluate_fallback_geometry(
                        win_rect, content_rect, uia, dpi_scale=dpi_scale
                    )
                    report: dict[str, object] = {
                        "browser": str(browser),
                        "mode": mode,
                        "flags": gpu_flags,
                        "hwnd": hwnd,
                        "ok": ok,
                        "failures": failures,
                        "metrics": metrics,
                        "uia": uia,
                        "topbar_uia_candidates": topbar_candidates,
                    }
                    last_report = report
                    if ok:
                        report["navigation"] = _verify_ctrl_l_navigation(hwnd, timeout_s=10.0)
                        return report
                time.sleep(0.25)
            raise AssertionError(
                "Timed out waiting for native tabs + address bar + 0 dead sidebar width: "
                + json.dumps(last_report, ensure_ascii=False)
            )
        finally:
            proc.terminate()
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            _check_no_crash_dumps(Path(profile_dir))


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--browser", required=True, type=Path, help="Path to Zan.exe")
    parser.add_argument(
        "--mode",
        choices=VALID_MODES,
        default="disable-gpu",
        help="Mutually exclusive GPU fallback trigger flag",
    )
    parser.add_argument("--timeout", type=float, default=30.0, help="Seconds to wait for UIA")
    args = parser.parse_args(argv)
    report = run_probe(args.browser, mode=args.mode, timeout_s=args.timeout)
    print(json.dumps(report, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
