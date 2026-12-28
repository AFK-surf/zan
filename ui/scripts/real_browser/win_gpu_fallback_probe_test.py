#!/usr/bin/env python3
"""Offline unit tests for win_gpu_fallback_probe geometry & mode contracts (Refs #1539)."""
from __future__ import annotations

from pathlib import Path
import sys
import unittest

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

import win_gpu_fallback_probe as probe  # noqa: E402


def _rect(left: int, top: int, right: int, bottom: int, name: str = "") -> dict[str, object]:
    return {
        "name": name,
        "left": left,
        "top": top,
        "right": right,
        "bottom": bottom,
        "width": max(0, right - left),
        "height": max(0, bottom - top),
    }


class WinGpuFallbackProbeTest(unittest.TestCase):
    def test_mutually_exclusive_modes(self):
        self.assertEqual(probe.flags_for_mode("disable-gpu"), ["--disable-gpu"])
        self.assertEqual(
            probe.flags_for_mode("disable-gpu-compositing"),
            ["--disable-gpu-compositing"],
        )
        with self.assertRaises(ValueError):
            probe.flags_for_mode("both")

    def test_pass_native_vertical_tabs_without_dead_sidebar(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 348, "top": 98, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(356, 56, 1100, 90, "Address and search bar")],
            "tab_items": [_rect(108, 100, 340, 136, "about:blank")],
            "new_tab_buttons": [_rect(108, 140, 340, 172, "New Tab")],
        }
        ok, failures, metrics = probe.evaluate_fallback_geometry(win, content, uia, dpi_scale=1.0)
        self.assertTrue(ok, failures)
        self.assertEqual(failures, [])
        self.assertEqual(metrics["tab_orientation"], "vertical")
        self.assertEqual(metrics["tabs_leading_gap_px"], 8)
        self.assertEqual(metrics["tabs_to_content_gap_px"], 8)

    def test_pass_native_horizontal_tabs_without_dead_sidebar(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 100, "top": 136, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(200, 92, 1100, 128, "Address and search bar")],
            "tab_items": [_rect(108, 54, 300, 88, "about:blank")],
            "new_tab_buttons": [_rect(308, 56, 336, 84, "New Tab")],
        }
        ok, failures, metrics = probe.evaluate_fallback_geometry(win, content, uia, dpi_scale=1.0)
        self.assertTrue(ok, failures)
        self.assertEqual(failures, [])
        self.assertEqual(metrics["tab_orientation"], "horizontal")
        self.assertEqual(metrics["content_leading_gap_px"], 0)

    def test_fail_new_tab_button_cannot_substitute_for_missing_tab_item(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 100, "top": 136, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(200, 92, 1100, 128, "Address and search bar")],
            "tab_items": [],
            "new_tab_buttons": [_rect(308, 56, 336, 84, "New Tab")],
        }
        ok, failures, _ = probe.evaluate_fallback_geometry(win, content, uia)
        self.assertFalse(ok)
        self.assertIn("missing_native_tab_item", failures)

    def test_fail_dead_240dip_sidebar_column_left_of_horizontal_content(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 340, "top": 136, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(356, 92, 1100, 128, "Address and search bar")],
            "tab_items": [_rect(108, 54, 300, 88, "about:blank")],
            "new_tab_buttons": [],
        }
        ok, failures, _ = probe.evaluate_fallback_geometry(win, content, uia)
        self.assertFalse(ok)
        self.assertTrue(
            any(f.startswith("dead_sidebar_gap_left_of_content:") for f in failures),
            failures,
        )

    def test_fail_dead_240dip_sidebar_column_left_of_vertical_tabs(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 588, "top": 98, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(596, 56, 1100, 90, "Address and search bar")],
            "tab_items": [_rect(340, 100, 580, 136, "about:blank")],
            "new_tab_buttons": [],
        }
        ok, failures, _ = probe.evaluate_fallback_geometry(win, content, uia)
        self.assertFalse(ok)
        self.assertTrue(
            any(f.startswith("dead_sidebar_gap_left_of_tabs:") for f in failures),
            failures,
        )

    def test_fail_dead_240dip_sidebar_gap_between_vertical_tabs_and_content(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 580, "top": 98, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [_rect(590, 56, 1100, 90, "Address and search bar")],
            "tab_items": [_rect(108, 100, 340, 136, "about:blank")],
            "new_tab_buttons": [],
        }
        ok, failures, _ = probe.evaluate_fallback_geometry(win, content, uia)
        self.assertFalse(ok)
        self.assertTrue(
            any(f.startswith("dead_sidebar_gap_between_tabs_and_content:") for f in failures),
            failures,
        )

    def test_fail_missing_address_bar_or_zero_size_tab(self):
        win = {"left": 0, "top": 0, "right": 1200, "bottom": 800}
        content = {"left": 240, "top": 48, "right": 1200, "bottom": 800}
        uia = {
            "address_bars": [],
            "tab_items": [_rect(8, 56, 8, 92, "zero-width")],
            "new_tab_buttons": [],
        }
        ok, failures, _ = probe.evaluate_fallback_geometry(win, content, uia)
        self.assertFalse(ok)
        self.assertIn("missing_address_bar", failures)
        self.assertIn("missing_native_tab_item", failures)

    def test_missing_address_bar_still_checks_dead_sidebar_gaps(self):
        win = {"left": 100, "top": 50, "right": 1300, "bottom": 850}
        content = {"left": 580, "top": 98, "right": 1300, "bottom": 850}
        uia = {
            "address_bars": [],
            "tab_items": [_rect(108, 100, 340, 136, "about:blank")],
            "new_tab_buttons": [],
        }
        ok, failures, metrics = probe.evaluate_fallback_geometry(win, content, uia, dpi_scale=1.0)
        self.assertFalse(ok)
        self.assertIn("missing_address_bar", failures)
        self.assertTrue(
            any(f.startswith("dead_sidebar_gap_between_tabs_and_content:") for f in failures),
            failures,
        )
        self.assertEqual(metrics["tabs_to_content_gap_px"], 240)

    def test_collect_uia_elements_uses_element_info_name_for_edit(self):
        class _FakeRect:
            def __init__(self, left: int, top: int, right: int, bottom: int):
                self.left = left
                self.top = top
                self.right = right
                self.bottom = bottom

        class _FakeInfo:
            def __init__(self, control_type: str, name: str | None):
                self.control_type = control_type
                self.name = name

        class _FakeElement:
            def __init__(
                self,
                control_type: str,
                info_name: str | None,
                text: str,
                rect: tuple[int, int, int, int],
                visible: bool = True,
            ):
                self.element_info = _FakeInfo(control_type, info_name)
                self._text = text
                self._rect = _FakeRect(*rect)
                self._visible = visible

            def is_visible(self) -> bool:
                return self._visible

            def window_text(self) -> str:
                return self._text

            def rectangle(self) -> _FakeRect:
                return self._rect

        descendants = [
            _FakeElement("Edit", "Address and search bar", "about:blank", (416, 22, 706, 46)),
            _FakeElement("Edit", "Find", "https://search.example", (500, 100, 680, 124)),
            _FakeElement("Edit", "", "https://search.example", (500, 130, 680, 154)),
            _FakeElement("TabItem", "about:blank", "about:blank", (30, 68, 246, 98)),
            _FakeElement("Button", None, "New tab", (30, 106, 246, 138)),
        ]
        uia, _, topbar = probe._collect_uia_elements(descendants, content_top=60)
        self.assertEqual(len(uia["address_bars"]), 1)
        self.assertEqual(uia["address_bars"][0]["name"], "Address and search bar")
        self.assertEqual(len(uia["tab_items"]), 1)
        self.assertEqual(len(uia["new_tab_buttons"]), 1)
        self.assertTrue(
            any(c["ctrl_type"] == "Edit" and c["name"] == "Address and search bar" for c in topbar),
            topbar,
        )

    def test_check_no_crash_dumps_flags_nested_dmp(self):
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            probe._check_no_crash_dumps(root)
            dmp = root / "Crashpad" / "reports" / "fake-crash.dmp"
            dmp.parent.mkdir(parents=True, exist_ok=True)
            dmp.write_bytes(b"MDMP")
            with self.assertRaises(AssertionError) as ctx:
                probe._check_no_crash_dumps(root)
            self.assertIn("fake-crash.dmp", str(ctx.exception))


if __name__ == "__main__":
    unittest.main()
