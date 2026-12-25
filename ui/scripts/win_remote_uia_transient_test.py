"""Offline unit tests for Windows remote UIA transient retries and Settings panel settle wait."""
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from types import ModuleType, SimpleNamespace
from unittest import mock
import _ctypes
import ctypes
import importlib.util
import sys
import unittest


class FakeCOMError(Exception):
    def __init__(self, hresult):
        super().__init__(hresult)
        self.hresult = hresult


class FakeElementNotFoundError(Exception):
    pass


TRANSIENT_HRESULT = -2147220991
FATAL_HRESULT = -2147024891
REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"


class FakeRect:
    def __init__(self, left, top, right, bottom):
        self.left = left
        self.top = top
        self.right = right
        self.bottom = bottom

    def width(self):
        return self.right - self.left

    def height(self):
        return self.bottom - self.top

    def mid_point(self):
        return SimpleNamespace(x=(self.left + self.right) // 2, y=(self.top + self.bottom) // 2)


def load_windows():
    path = REAL_BROWSER_DIR / "windows.py"
    if str(REAL_BROWSER_DIR) not in sys.path:
        sys.path.insert(0, str(REAL_BROWSER_DIR))
    pywinauto = ModuleType("pywinauto")
    pywinauto.Desktop, pywinauto.keyboard, pywinauto.mouse = mock.Mock(), mock.Mock(), mock.Mock()
    pywinauto.ElementNotFoundError = FakeElementNotFoundError
    pywinauto.controls = SimpleNamespace(uiawrapper=SimpleNamespace(UIAWrapper=mock.Mock()))
    pywinauto.uia_element_info = SimpleNamespace(UIAElementInfo=mock.Mock())
    modules = {"pywinauto": pywinauto, "win32gui": mock.Mock(), "win32process": mock.Mock()}
    with mock.patch.dict(sys.modules, modules), \
            mock.patch.object(ctypes, "windll", mock.Mock(), create=True), \
            mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True):
        spec = importlib.util.spec_from_file_location("zan_windows_uia_transient_test", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    return module


windows = load_windows()

if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import profiles


def make_desktop():
    desktop = windows.DesktopInput.__new__(windows.DesktopInput)
    desktop.pid = 4242
    desktop._last_click = None
    desktop._user32 = mock.Mock()
    desktop._user32.GetDoubleClickTime.return_value = 500
    desktop._user32.GetSystemMetrics.return_value = 0
    desktop._user32.SetCursorPos.return_value = 1
    desktop._user32.SendInput.return_value = 2
    desktop._allow_remote = True
    desktop._require_remote = True
    desktop._remote_seen = set()
    desktop._remote_miss_until = {}
    return desktop


def make_edit(name="Address Bar", *, focused=True, value="hello", rect=None, on_rect=None, on_value=None):
    rect = rect or FakeRect(10, 10, 210, 40)

    def get_rect():
        if on_rect is not None:
            return on_rect()
        return rect

    def get_value():
        if on_value is not None:
            return on_value()
        return value

    class ValueIface:
        @property
        def CurrentValue(self):
            return get_value()

    return SimpleNamespace(
        element_info=SimpleNamespace(
            control_type="Edit",
            name=name,
            element=SimpleNamespace(CurrentHasKeyboardFocus=focused),
        ),
        iface_value=ValueIface(),
        is_visible=lambda: True,
        rectangle=get_rect,
        window_text=lambda: name,
    )


class FocusedAddressTransientRetryTest(unittest.TestCase):
    def setUp(self):
        patcher = mock.patch.object(
            windows.win32process, "GetWindowThreadProcessId", return_value=(1, 4242)
        )
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_retries_transient_com_error_and_succeeds(self):
        desktop = make_desktop()
        calls = [0]
        field = make_edit("Address Bar", focused=True, value="https://example.com")

        def descendants(title=None, control_type=None):
            calls[0] += 1
            if calls[0] < 3:
                raise FakeCOMError(TRANSIENT_HRESULT)
            return [field]

        root = SimpleNamespace(descendants=descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=101), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertEqual(result, (101, "https://example.com"))
        self.assertEqual(calls[0], 3)
        self.assertEqual(sleep_mock.call_count, 2)

    def test_unfocused_without_com_error_returns_none_immediately(self):
        desktop = make_desktop()
        calls = [0]
        field = make_edit("Address Bar", focused=False, value="https://example.com")

        def descendants(title=None, control_type=None):
            calls[0] += 1
            return [field]

        root = SimpleNamespace(descendants=descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=101), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()

    def test_missing_address_bar_with_no_roots_returns_none_immediately(self):
        desktop = make_desktop()
        calls = [0]

        def foreground_roots(_w):
            calls[0] += 1
            return []

        desktop.foreground_roots = foreground_roots
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=101), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()

    def test_non_transient_com_error_raises_immediately(self):
        desktop = make_desktop()
        calls = [0]

        def descendants(title=None, control_type=None):
            calls[0] += 1
            raise FakeCOMError(FATAL_HRESULT)

        root = SimpleNamespace(descendants=descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=101), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            with self.assertRaises(FakeCOMError) as ctx:
                desktop.focused_address()
        self.assertEqual(ctx.exception.hresult, FATAL_HRESULT)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()

    def test_transient_exhausted_returns_none_after_four_attempts(self):
        desktop = make_desktop()
        calls = [0]

        def descendants(title=None, control_type=None):
            calls[0] += 1
            raise FakeCOMError(TRANSIENT_HRESULT)

        root = SimpleNamespace(descendants=descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=101), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(calls[0], 4)
        self.assertEqual(sleep_mock.call_count, 3)


class SettingsPanelTransientRetryTest(unittest.TestCase):
    def test_retries_transient_com_error_and_succeeds(self):
        desktop = make_desktop()
        calls = [0]
        edit = make_edit("Filter Settings", focused=True, value="Profiles")
        panel = SimpleNamespace(
            is_visible=lambda: True,
            descendants=lambda: [edit],
        )

        def root_descendants(title=None, control_type=None):
            calls[0] += 1
            if calls[0] == 1:
                raise FakeCOMError(TRANSIENT_HRESULT)
            return [panel]

        root = SimpleNamespace(descendants=root_descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=202), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.settings_panel({"Filter Settings": "Edit"})
        self.assertIsNotNone(result)
        window, items, focus, value = result
        self.assertEqual(window, 202)
        self.assertEqual([label for label, _ in items], ["Filter Settings"])
        self.assertTrue(focus)
        self.assertEqual(value, "Profiles")
        self.assertEqual(calls[0], 2)
        self.assertEqual(sleep_mock.call_count, 1)

    def test_missing_panel_returns_none_immediately(self):
        desktop = make_desktop()
        calls = [0]

        def root_descendants(title=None, control_type=None):
            calls[0] += 1
            return []

        root = SimpleNamespace(descendants=root_descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=202), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.settings_panel({"Filter Settings": "Edit"})
        self.assertIsNone(result)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()

    def test_non_transient_com_error_raises_immediately(self):
        desktop = make_desktop()
        calls = [0]

        def root_descendants(title=None, control_type=None):
            calls[0] += 1
            raise FakeCOMError(FATAL_HRESULT)

        root = SimpleNamespace(descendants=root_descendants)
        desktop.foreground_roots = lambda _w: [root]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=202), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            with self.assertRaises(FakeCOMError) as ctx:
                desktop.settings_panel({"Filter Settings": "Edit"})
        self.assertEqual(ctx.exception.hresult, FATAL_HRESULT)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()


class FillPollingTransientRetryTest(unittest.TestCase):
    def setUp(self):
        patcher = mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True)
        patcher.start()
        self.addCleanup(patcher.stop)
    def test_fill_entered_ignores_transient_field_value_error(self):
        desktop = make_desktop()
        value_calls = [0]

        def get_value():
            value_calls[0] += 1
            if value_calls[0] == 1:
                raise FakeCOMError(TRANSIENT_HRESULT)
            return "Profiles"

        edit = make_edit("Filter Settings", value="Profiles", on_value=get_value)
        desktop.find = lambda label, **k: [edit]
        desktop.fill_resolved = mock.Mock()
        browser = profiles.Browser(mock.Mock(poll=lambda: None), Path("/tmp"), mock.Mock(), desktop, "t")
        with mock.patch.dict(sys.modules, {"windows": windows}), \
                mock.patch.object(profiles.sys, "platform", "win32"), \
                mock.patch.object(profiles.time, "sleep"):
            browser.fill("Filter Settings", "Profiles")
        self.assertEqual(value_calls[0], 2)

    def test_fill_entered_raises_non_transient_error(self):
        desktop = make_desktop()

        def get_value():
            raise FakeCOMError(FATAL_HRESULT)

        edit = make_edit("Filter Settings", value="Profiles", on_value=get_value)
        desktop.find = lambda label, **k: [edit]
        desktop.fill_resolved = mock.Mock()
        browser = profiles.Browser(mock.Mock(poll=lambda: None), Path("/tmp"), mock.Mock(), desktop, "t")
        with mock.patch.dict(sys.modules, {"windows": windows}), \
                mock.patch.object(profiles.sys, "platform", "win32"), \
                mock.patch.object(profiles.time, "sleep"):
            with self.assertRaises(FakeCOMError) as ctx:
                browser.fill("Filter Settings", "Profiles")
        self.assertEqual(ctx.exception.hresult, FATAL_HRESULT)


class InvokeAndPreInputRetryTest(unittest.TestCase):
    def test_invoke_control_retries_transient_com_error_with_fresh_resolve(self):
        resolves = [0]
        invokes = [0]

        def resolve():
            resolves[0] += 1
            attempt = resolves[0]

            def do_invoke():
                invokes[0] += 1
                if attempt < 2:
                    raise FakeCOMError(TRANSIENT_HRESULT)

            return SimpleNamespace(iface_invoke=SimpleNamespace(Invoke=do_invoke))

        sleeps = []
        windows.invoke_control(resolve, sleep=sleeps.append)
        self.assertEqual(resolves[0], 2)
        self.assertEqual(invokes[0], 2)
        self.assertEqual(sleeps, [0.05])

    def test_invoke_control_raises_non_transient_immediately(self):
        resolves = [0]

        def resolve():
            resolves[0] += 1

            def do_invoke():
                raise FakeCOMError(FATAL_HRESULT)

            return SimpleNamespace(iface_invoke=SimpleNamespace(Invoke=do_invoke))

        sleeps = []
        with self.assertRaises(FakeCOMError) as ctx:
            windows.invoke_control(resolve, sleep=sleeps.append)
        self.assertEqual(ctx.exception.hresult, FATAL_HRESULT)
        self.assertEqual(resolves[0], 1)
        self.assertEqual(sleeps, [])

    def test_invoke_control_exhausts_after_three_attempts(self):
        resolves = [0]

        def resolve():
            resolves[0] += 1

            def do_invoke():
                raise FakeCOMError(TRANSIENT_HRESULT)

            return SimpleNamespace(iface_invoke=SimpleNamespace(Invoke=do_invoke))

        sleeps = []
        with self.assertRaises(FakeCOMError) as ctx:
            windows.invoke_control(resolve, sleep=sleeps.append)
        self.assertEqual(ctx.exception.hresult, TRANSIENT_HRESULT)
        self.assertEqual(resolves[0], 3)
        self.assertEqual(sleeps, [0.05, 0.05])

    def test_invoke_control_propagates_ambiguous_resolve_immediately(self):
        resolves = [0]

        def resolve():
            resolves[0] += 1
            raise RuntimeError("Ambiguous visible native control: Delete")

        sleeps = []
        with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
            windows.invoke_control(resolve, sleep=sleeps.append)
        self.assertEqual(resolves[0], 1)
        self.assertEqual(sleeps, [])

    def test_click_resolved_retries_rectangle_transient_without_double_sendinput(self):
        desktop = make_desktop()
        resolves = [0]
        send_clicks = []

        def resolve():
            resolves[0] += 1
            attempt = resolves[0]

            def get_rect():
                if attempt < 2:
                    raise FakeCOMError(TRANSIENT_HRESULT)
                return FakeRect(100, 200, 140, 220)

            return SimpleNamespace(rectangle=get_rect)

        def fake_send_click(user32, point, button, last):
            send_clicks.append((point, button))
            return (1.0, button, point[0], point[1])

        sleeps = []
        with mock.patch.object(windows.win32gui, "WindowFromPoint", return_value=99), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, desktop.pid)), \
                mock.patch.object(windows, "send_click", side_effect=fake_send_click):
            desktop.click_resolved(resolve, sleep=sleeps.append)
        self.assertEqual(resolves[0], 2)
        self.assertEqual(sleeps, [0.05])
        self.assertEqual(send_clicks, [((120, 210), "left")])

    def test_click_resolved_never_retries_after_sendinput_error(self):
        desktop = make_desktop()
        resolves = [0]
        send_clicks = [0]

        def resolve():
            resolves[0] += 1
            return SimpleNamespace(rectangle=lambda: FakeRect(100, 200, 140, 220))

        def failing_send_click(user32, point, button, last):
            send_clicks[0] += 1
            raise FakeCOMError(TRANSIENT_HRESULT)

        sleeps = []
        with mock.patch.object(windows.win32gui, "WindowFromPoint", return_value=99), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, desktop.pid)), \
                mock.patch.object(windows, "send_click", side_effect=failing_send_click):
            with self.assertRaises(FakeCOMError):
                desktop.click_resolved(resolve, sleep=sleeps.append)
        self.assertEqual(resolves[0], 1)
        self.assertEqual(send_clicks[0], 1)
        self.assertEqual(sleeps, [])

    def test_no_bare_iface_invoke_outside_windows_py(self):
        offenders = []
        for path in sorted(REAL_BROWSER_DIR.glob("*.py")):
            if path.name in ("windows.py", "win_uia.py"):
                continue
            for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                if "iface_invoke.Invoke" in line:
                    offenders.append(f"{path.name}:{lineno}: {line.strip()}")
        self.assertEqual(offenders, [])

    def test_enter_resolved_retries_pre_input_transient_and_clicks_once(self):
        desktop = make_desktop()
        resolves = [0]
        send_clicks = []
        shortcuts = []
        focused_state = [False]

        def resolve():
            resolves[0] += 1
            attempt = resolves[0]

            class Element:
                @property
                def CurrentHasKeyboardFocus(self):
                    if attempt == 1:
                        raise FakeCOMError(TRANSIENT_HRESULT)
                    return focused_state[0]

            return SimpleNamespace(
                element_info=SimpleNamespace(element=Element()),
                rectangle=lambda: FakeRect(10, 20, 110, 60),
            )

        def fake_send_click(user32, point, button, last):
            send_clicks.append((point, button))
            focused_state[0] = True
            return (1.0, button, point[0], point[1])

        desktop.shortcut = shortcuts.append
        sleeps = []
        with mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True), \
                mock.patch.object(windows.win32gui, "WindowFromPoint", return_value=99), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, desktop.pid)), \
                mock.patch.object(windows, "send_click", side_effect=fake_send_click):
            desktop.enter_resolved(resolve, sleep=sleeps.append)
        self.assertEqual(resolves[0], 2)
        self.assertEqual(send_clicks, [((60, 40), "left")])
        self.assertEqual(shortcuts, ["{ENTER}"])
        self.assertEqual(sleeps, [0.05])


class OpenSettingsSettleTest(unittest.TestCase):
    def setUp(self):
        patcher = mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True)
        patcher.start()
        self.addCleanup(patcher.stop)
    def _run_open_settings(self, frames, *, browser_w=1000, scale=1.0):
        desktop = make_desktop()
        desktop.browser_window_metrics = lambda: (browser_w, scale)
        clock = [0.0]
        idx = [0]

        def fake_monotonic():
            return clock[0]

        def fake_sleep(dt):
            clock[0] += dt

        def fake_find(label, *, control_type=None, **kwargs):
            cur = frames[min(idx[0], len(frames) - 1)]
            if callable(cur):
                cur = cur(idx[0])
            if label == "Settings" and control_type == "Window":
                if isinstance(cur, BaseException):
                    idx[0] += 1
                    raise cur
                return cur["panels"]
            if label == "Filter Settings" and control_type == "Edit":
                res = cur["filters"]
                idx[0] += 1
                return res
            return []

        desktop.find = fake_find
        browser = profiles.Browser(mock.Mock(poll=lambda: None), Path("/tmp"), mock.Mock(), desktop, "t")
        browser.click = mock.Mock()
        buf = StringIO()
        with mock.patch.dict(sys.modules, {"windows": windows}), \
                mock.patch.object(profiles.sys, "platform", "win32"), \
                mock.patch.object(profiles.time, "monotonic", side_effect=fake_monotonic), \
                mock.patch.object(profiles.time, "sleep", side_effect=fake_sleep), \
                redirect_stdout(buf):
            browser.open_settings()
        return buf.getvalue(), idx[0], clock[0], browser.click.call_args_list

    def test_waits_for_resize_from_narrow_menu_and_logs_transition(self):
        narrow_panel = SimpleNamespace(rectangle=lambda: FakeRect(0, 0, 250, 450))
        narrow_filter = SimpleNamespace(rectangle=lambda: FakeRect(16, 48, 234, 78))
        wide_panel = SimpleNamespace(rectangle=lambda: FakeRect(132, 80, 868, 560))  # 736x480
        wide_filter = SimpleNamespace(rectangle=lambda: FakeRect(156, 108, 356, 138))
        frames = [
            {"panels": [narrow_panel], "filters": [narrow_filter]},
            {"panels": [narrow_panel], "filters": [narrow_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
        ]
        out, polls, elapsed, clicks = self._run_open_settings(frames, browser_w=1000, scale=1.0)
        self.assertGreaterEqual(polls, 5)
        self.assertGreaterEqual(elapsed, 0.08)
        self.assertIn("[open-settings]", out)
        self.assertIn("(0, 0, 250, 450)->(132, 80, 868, 560)", out)
        self.assertEqual(len(clicks), 2)

    def test_150_dpi_rejects_narrow_and_accepts_scaled_dialog(self):
        narrow_panel = SimpleNamespace(rectangle=lambda: FakeRect(0, 0, 375, 675))  # 250*1.5
        narrow_filter = SimpleNamespace(rectangle=lambda: FakeRect(24, 72, 351, 117))
        wide_panel = SimpleNamespace(rectangle=lambda: FakeRect(198, 120, 1302, 840))  # 736*1.5=1104
        wide_filter = SimpleNamespace(rectangle=lambda: FakeRect(234, 162, 534, 207))
        frames = [
            {"panels": [narrow_panel], "filters": [narrow_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
        ]
        out, polls, elapsed, _ = self._run_open_settings(frames, browser_w=1500, scale=1.5)
        self.assertGreaterEqual(polls, 4)
        self.assertGreaterEqual(elapsed, 0.08)
        self.assertIn("[open-settings]", out)

    def test_duplicate_settings_raises_ambiguous_immediately(self):
        p1 = SimpleNamespace(rectangle=lambda: FakeRect(132, 80, 868, 560))
        p2 = SimpleNamespace(rectangle=lambda: FakeRect(132, 80, 868, 560))
        f1 = SimpleNamespace(rectangle=lambda: FakeRect(156, 108, 356, 138))
        frames = [{"panels": [p1, p2], "filters": [f1]}]
        with self.assertRaisesRegex(RuntimeError, "Ambiguous visible native control: Settings"):
            self._run_open_settings(frames)

    def test_transient_uia_error_during_settle_continues_waiting(self):
        wide_panel = SimpleNamespace(rectangle=lambda: FakeRect(132, 80, 868, 560))
        wide_filter = SimpleNamespace(rectangle=lambda: FakeRect(156, 108, 356, 138))
        frames = [
            FakeCOMError(TRANSIENT_HRESULT),
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
            {"panels": [wide_panel], "filters": [wide_filter]},
        ]
        out, polls, elapsed, _ = self._run_open_settings(frames)
        self.assertEqual(out, "")
        self.assertGreaterEqual(elapsed, 0.08)


if __name__ == "__main__":
    unittest.main()
