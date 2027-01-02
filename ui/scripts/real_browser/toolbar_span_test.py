"""Policy and regression tests for toolbar geometry and native drag."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from types import ModuleType
import unittest
from unittest.mock import Mock, patch

from toolbar_span import (LEGACY_ENGINE, Sample, allows_legacy_span, assert_expanded_back,
                          assert_glide, host_supports_toolbar_span, spanning_mode, toolbar_dip)
from window_actions import drag_window


class ToolbarSpanTest(unittest.TestCase):
    def test_pinned_host_can_use_the_non_spanning_toolbar(self):
        self.assertFalse(spanning_mode(248, 1032, 1280, allow_legacy=True))

    def test_new_host_cannot_skip_when_spanning_fails_to_activate(self):
        with self.assertRaisesRegex(AssertionError, "Expected spansWindow=true"):
            spanning_mode(248, 1032, 1280, allow_legacy=False)

    def test_spanning_geometry_is_recognized_in_compatibility_run(self):
        self.assertTrue(spanning_mode(8, 1264, 1280, allow_legacy=True))

    def test_windows_offset_and_fractional_dpi_use_toolbar_origin(self):
        bar = (10, 10, 1580, 50)
        back = toolbar_dip((320, 10, 40, 50), bar, 1.25)
        collapsed_toggle = toolbar_dip((60, 10, 40, 50), bar, 1.25)
        self.assertEqual(back, (248, 0, 32, 40))
        self.assertEqual(collapsed_toggle, (40, 0, 32, 40))
        expanded = Sample(1024, back[0], ((40, 0),), ((8, 0),))
        collapsed = Sample(1264, collapsed_toggle[0] + collapsed_toggle[2], expanded.toggles, expanded.menus)
        self.assertEqual(collapsed.back_x, 72)
        assert_expanded_back(expanded, collapsed, expanded)
        with self.assertRaisesRegex(AssertionError, "Expanded Back should align at 248 DIP"):
            assert_expanded_back(Sample(1024, 256, expanded.toggles), collapsed, expanded)

    def test_two_samples_are_enough_in_both_directions(self):
        expanded = Sample(1024, 248, ((86, 0),))
        collapsed = Sample(1264, 118, expanded.toggles)
        assert_glide([expanded, collapsed], expanded)
        assert_glide([collapsed, expanded], expanded)

    def test_back_cannot_reverse_during_the_transition(self):
        expanded = Sample(1024, 248, ((86, 0),))
        with self.assertRaisesRegex(AssertionError, "Back reversed"):
            assert_glide([expanded, Sample(1100, 180, expanded.toggles),
                          Sample(1150, 220, expanded.toggles), Sample(1264, 118, expanded.toggles)], expanded)

    def test_toggle_cannot_move_disappear_or_duplicate_during_animation(self):
        expanded = Sample(1024, 248, ((86, 0),))
        for broken in ((), ((118, 0),), ((86, 0), (86, 0))):
            with self.subTest(toggles=broken):
                with self.assertRaisesRegex(AssertionError, "Toggle Sidebar moved"):
                    assert_glide([expanded, Sample(1264, 118, broken)], expanded)

    def test_windows_menu_must_remain_unique_and_anchored(self):
        expanded = Sample(1024, 248, ((40, 0),), ((8, 0),))
        assert_glide([expanded, Sample(1264, 72, expanded.toggles, expanded.menus)], expanded, windows=True)
        for broken in ((), ((12, 0),), ((8, 0), (8, 0))):
            with self.subTest(menus=broken):
                with self.assertRaisesRegex(AssertionError, "Zan Menu moved"):
                    assert_glide([expanded, Sample(1264, 72, expanded.toggles, broken)], expanded, windows=True)

    def test_legacy_compatibility_uses_host_binary_and_manifest(self):
        with TemporaryDirectory() as directory:
            root = Path(directory)
            contents = root / "Release install" / "Zan.app" / "Contents"
            mac_exe = contents / "MacOS" / "Chromium"
            framework = contents / "Frameworks" / "Chromium Framework.framework" / "Chromium Framework"
            framework.parent.mkdir(parents=True)
            win_exe = root / "dev-host" / "chrome.exe"
            win_exe.parent.mkdir()
            for platform, exe, binary in (("darwin", mac_exe, framework),
                                          ("win32", win_exe, win_exe.with_name("chrome.dll"))):
                with self.subTest(platform=platform):
                    binary.write_bytes(b"legacy snapshot")
                    self.assertFalse(host_supports_toolbar_span(exe, platform=platform))
                    self.assertTrue(allows_legacy_span(LEGACY_ENGINE, exe, platform=platform))
                    self.assertFalse(allows_legacy_span("0.6.17-m159.0.8154.113", exe, platform=platform))

                    binary.write_bytes(b"snapshot\0sidebarEdgeX\0")
                    self.assertTrue(host_supports_toolbar_span(exe, platform=platform))
                    self.assertFalse(allows_legacy_span(LEGACY_ENGINE, exe, platform=platform))


class DragWindowTest(unittest.TestCase):
    bounds = {"left": 20, "top": 30, "width": 1200, "height": 800, "windowState": "normal"}

    @staticmethod
    def until(description, observe, proc, seconds):
        value = observe()
        if not value:
            raise AssertionError(description)
        return value

    def test_restoration_error_preserves_drag_error(self):
        browser = Mock()
        drag_error = RuntimeError("native drag failed")
        browser.desktop.drag.side_effect = drag_error
        browser.cdp.side_effect = [{"windowId": 7, "bounds": self.bounds}, RuntimeError("restore failed")]

        output = StringIO()
        with redirect_stdout(output), self.assertRaises(RuntimeError) as error:
            drag_window(browser, self.until, "page", (200, 40))
        self.assertIs(error.exception, drag_error)
        self.assertIn("restore failed", output.getvalue())

    def test_restoration_accepts_fractional_dpi_rounding(self):
        browser = Mock()
        moved = {**self.bounds, "left": 64, "top": 58}
        restored = {**self.bounds, "left": 21, "top": 29, "width": 1199, "height": 801}
        browser.cdp.side_effect = [
            {"windowId": 7, "bounds": self.bounds}, {"bounds": moved}, {}, {"bounds": restored}
        ]
        self.assertEqual(drag_window(browser, self.until, "page", (200, 40), scale=1.25), (44, 28))

    def test_timeout_reports_last_observed_window_bounds(self):
        browser = Mock()
        partial = {**self.bounds, "left": 37, "top": 51}
        browser.cdp.side_effect = [
            {"windowId": 7, "bounds": self.bounds}, {"bounds": self.bounds}, {"bounds": partial},
            {}, {"bounds": self.bounds},
        ]

        def wait(description, observe, proc, seconds):
            if description == "native window restored":
                return self.until(description, observe, proc, seconds)
            observe()
            observe()
            raise RuntimeError(f"Timed out waiting for {description}")

        with self.assertRaisesRegex(RuntimeError, "Timed out waiting for native window moved") as error:
            drag_window(browser, wait, "page", (200, 40))
        message = str(error.exception)
        self.assertIn("point=(200, 40), end=(244, 68)", message)
        self.assertIn(f"bounds={self.bounds}, last_bounds={partial}", message)


class MacDragTest(unittest.TestCase):
    def test_hid_drag_carries_signed_displacement_and_shared_event_number(self):
        quartz = Mock()
        posted = []
        quartz.CGEventCreateMouseEvent.side_effect = (
            lambda source, kind, pos, button: {"source": source, "kind": kind, "pos": pos}
        )
        quartz.CGEventSetIntegerValueField.side_effect = lambda event, key, value: event.update({key: value})
        quartz.CGEventPost.side_effect = lambda tap, event: posted.append(event)
        with patch.dict(sys.modules, {"ApplicationServices": ModuleType("ApplicationServices"), "Quartz": quartz}):
            sys.modules.pop("mac", None)
            import mac
        desktop = object.__new__(mac.DesktopInput)
        with patch.object(desktop, "require_own_point"), patch.object(mac.frame_intervals, "boundary"):
            desktop.drag((200.4, 60.6), (244.6, 32.4), sleep=lambda _: None)

        source = quartz.CGEventSourceCreate.return_value
        quartz.CGEventSourceCreate.assert_called_once_with(quartz.kCGEventSourceStateHIDSystemState)
        pressed = [event for event in posted if event["kind"] != quartz.kCGEventMouseMoved]
        dragged = [event for event in pressed if event["kind"] == quartz.kCGEventLeftMouseDragged]
        numbers = {event[quartz.kCGMouseEventNumber] for event in pressed}
        self.assertEqual(len(numbers), 1)
        self.assertGreater(next(iter(numbers)), 0)
        self.assertTrue(all(event["source"] is source and event[quartz.kCGMouseEventClickState] == 1
                            for event in pressed))
        delta_x = sum(event[quartz.kCGMouseEventDeltaX] for event in dragged)
        delta_y = sum(event[quartz.kCGMouseEventDeltaY] for event in dragged)
        self.assertEqual((delta_x, delta_y), (44, -28))
        self.assertEqual(pressed[-1]["pos"], (244, 33))


if __name__ == "__main__":
    unittest.main()
