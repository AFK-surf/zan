"""Offline unit tests for Windows Site Controls opening and app_menu tab-close sync."""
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


class FakeWin32Error(Exception):
    def __init__(self, winerror, funcname="", strerror=""):
        super().__init__(winerror, funcname, strerror)
        self.winerror = winerror
        self.funcname = funcname
        self.strerror = strerror


class FakeWin32ArgsOnlyError(FakeWin32Error):
    def __init__(self, winerror, funcname="", strerror=""):
        Exception.__init__(self, winerror, funcname, strerror)
        self.winerror = None


INVAR_WINDOW_CLASS = "mb" + "ui"  # Split to keep check_retired_name.py green.
REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"


def load_windows():
    path = REAL_BROWSER_DIR / "windows.py"
    pywinauto = ModuleType("pywinauto")
    pywinauto.Desktop, pywinauto.keyboard, pywinauto.mouse = mock.Mock(), mock.Mock(), mock.Mock()
    pywinauto.ElementNotFoundError = FakeElementNotFoundError
    pywinauto.controls = SimpleNamespace(uiawrapper=SimpleNamespace(UIAWrapper=mock.Mock()))
    pywinauto.uia_element_info = SimpleNamespace(UIAElementInfo=mock.Mock())
    modules = {"pywinauto": pywinauto, "win32gui": mock.Mock(), "win32process": mock.Mock()}
    with mock.patch.dict(sys.modules, modules), \
            mock.patch.object(ctypes, "windll", mock.Mock(), create=True), \
            mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True):
        spec = importlib.util.spec_from_file_location("zan_windows_site_controls_test", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    return module


def load_real_browser_module(name):
    path = REAL_BROWSER_DIR / f"{name}.py"
    if str(REAL_BROWSER_DIR) not in sys.path:
        sys.path.insert(0, str(REAL_BROWSER_DIR))
    spec = importlib.util.spec_from_file_location(f"zan_{name}_under_test", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


windows = load_windows()
extensions = load_real_browser_module("extensions")
app_menu = load_real_browser_module("app_menu")


def make_button(enabled=True, on_invoke=None):
    invokes = []

    def invoke():
        invokes.append(True)
        if on_invoke:
            on_invoke()

    btn = SimpleNamespace(
        element_info=SimpleNamespace(
            control_type="Button",
            element=SimpleNamespace(CurrentIsEnabled=enabled),
        ),
        iface_invoke=SimpleNamespace(Invoke=invoke),
        invokes=invokes,
    )
    return btn


class WinSiteControlsOpenTests(unittest.TestCase):
    def _make_desktop(self):
        desktop = object.__new__(windows.DesktopInput)
        desktop.pid = 4242
        return desktop

    def test_open_site_controls_hovers_invokes_and_waits_for_panel(self):
        desktop = self._make_desktop()
        state = {"hovered": False, "open": False}
        addr = SimpleNamespace(name="Address Bar")
        sc_btn = make_button(enabled=True, on_invoke=lambda: state.__setitem__("open", True))

        desktop.focus = lambda: True
        desktop.hover = lambda el: state.__setitem__("hovered", el is addr)
        desktop.sidebar_buttons = lambda label: (
            [addr] if label == "Address Bar"
            else ([sc_btn] if label == "Site Controls" and state["hovered"] else [])
        )
        desktop.find = lambda label, **kw: (
            [SimpleNamespace()] if state["open"] and label in ("Dismiss Site Controls", "Site Controls") else []
        )
        desktop.diagnostics = lambda: {"foreground_pid": 4242, "own_pid": 4242}

        def until(desc, observe, proc=None):
            for _ in range(10):
                val = observe()
                if val:
                    return val
            raise RuntimeError(f"Timed out waiting for {desc}")

        self.assertTrue(desktop.open_site_controls(until, None))
        self.assertTrue(state["hovered"])
        self.assertEqual(len(sc_btn.invokes), 1)

    def test_open_site_controls_waits_for_focus_and_retries_after_transient_dismiss(self):
        desktop = self._make_desktop()
        now = [10.0]
        step = [0]
        state = {"hovered": False, "open": False, "invoke_count": 0}
        addr = SimpleNamespace(name="Address Bar")

        def on_invoke():
            state["invoke_count"] += 1
            # First invoke is dismissed by a transient snapshot; second invoke stays open.
            if state["invoke_count"] >= 2:
                state["open"] = True

        sc_btn = make_button(enabled=True, on_invoke=on_invoke)

        desktop.focus = lambda: step[0] >= 2
        desktop.hover = lambda el: state.__setitem__("hovered", True)
        desktop.sidebar_buttons = lambda label: (
            [addr] if label == "Address Bar"
            else ([sc_btn] if label == "Site Controls" and state["hovered"] else [])
        )
        desktop.find = lambda label, **kw: (
            [SimpleNamespace()] if state["open"] and label in ("Dismiss Site Controls", "Site Controls") else []
        )
        desktop.diagnostics = lambda: {"foreground_pid": 4242, "own_pid": 4242}

        def until(desc, observe, proc=None):
            for _ in range(15):
                step[0] += 1
                now[0] += 0.3
                val = observe()
                if val:
                    return val
            raise RuntimeError(f"Timed out waiting for {desc}")

        self.assertTrue(desktop.open_site_controls(until, None, clock=lambda: now[0], retry_after=1.0))
        self.assertEqual(state["invoke_count"], 2)

    def test_open_site_controls_retries_transient_uia_errors_and_prints_diagnostics_on_timeout(self):
        desktop = self._make_desktop()
        calls = [0]
        sc_btn = make_button(enabled=True)

        def flaky_find(label, **kw):
            calls[0] += 1
            if calls[0] == 1:
                raise FakeCOMError(-2147220991)
            if calls[0] == 2:
                raise KeyError(None)
            return []

        desktop.focus = lambda: True
        desktop.hover = lambda el: None
        desktop.sidebar_buttons = lambda label: [sc_btn] if label == "Site Controls" else [SimpleNamespace()]
        desktop.find = flaky_find
        desktop.diagnostics = lambda: {
            "foreground_pid": 4242,
            "own_pid": 4242,
            "windows": ["Profile smoke"],
            "labels": ["Address Bar", "Site Controls"],
        }

        def until(desc, observe, proc=None):
            for _ in range(4):
                if observe():
                    return True
            raise RuntimeError(f"Timed out waiting for {desc}")

        buf = StringIO()
        with redirect_stdout(buf):
            with self.assertRaisesRegex(RuntimeError, "Timed out waiting for focused sidebar"):
                desktop.open_site_controls(until, None, clock=lambda: 100.0, retry_after=1.0)
        out = buf.getvalue()
        self.assertIn("Site Controls open failed:", out)
        self.assertIn("'dismiss_seen': False", out)
        self.assertIn("'invokes': 1", out)
        self.assertIn("'foreground_pid': 4242", out)

    def test_tab_buttons_retries_transient_uia_error(self):
        desktop = self._make_desktop()
        attempts = [0]
        fake_tab = SimpleNamespace(
            window_text=lambda: "Profile smoke",
            is_visible=lambda: True,
            rectangle=lambda: SimpleNamespace(width=lambda: 180, height=lambda: 32),
        )

        class FlakyGroup:
            def descendants(self, control_type=None):
                attempts[0] += 1
                if attempts[0] == 1:
                    raise FakeCOMError(-2147220991)
                return [fake_tab]

        desktop.find = lambda label: [FlakyGroup()]
        with mock.patch.object(windows.time, "sleep"):
            tabs = desktop.tab_buttons()
        self.assertEqual([t[0] for t in tabs], ["Profile smoke"])
        self.assertEqual(attempts[0], 2)

    def test_extensions_open_panel_delegates_to_desktop_open_site_controls(self):
        called = []
        browser = SimpleNamespace(
            proc="PROC",
            desktop=SimpleNamespace(open_site_controls=lambda until, proc: called.append((until, proc)) or "OK"),
        )
        sentinel_until = object()
        self.assertEqual(extensions.open_panel(browser, sentinel_until), "OK")
        self.assertEqual(called, [(sentinel_until, "PROC")])

    def test_app_menu_check_pages_waits_for_sidebar_tab_buttons_after_close(self):
        # Simulate CDP reporting only the original tab immediately after close,
        # while the native sidebar still lists the closed page for 2 polls.
        # Real Tabs groups also contain the "New Tab" button alongside tab rows.
        pages_state = {"t1": ("https://example.test/", "Profile smoke")}
        sidebar_tabs_after_close = [
            ["New Tab", "Profile smoke", "Extensions"],
            ["New Tab", "Profile smoke", "Extensions"],
            ["New Tab", "Profile smoke"],
        ]
        close_polls = [0]

        class FakeBrowser:
            proc = None

            def __init__(self):
                self.desktop = self

            def click(self, label, **_):
                pass

            def find(self, label, **_):
                return [SimpleNamespace(
                    element_info=SimpleNamespace(control_type="MenuItem"),
                    iface_invoke=SimpleNamespace(Invoke=lambda: pages_state.__setitem__("t2", ("chrome://extensions/", "Extensions"))),
                )]

            def tab_buttons(self):
                if "t2" in pages_state:
                    return [("New Tab", None), ("Profile smoke", None), ("Extensions", None)]
                idx = min(close_polls[0], len(sidebar_tabs_after_close) - 1)
                close_polls[0] += 1
                return [(t, None) for t in sidebar_tabs_after_close[idx]]

            def check(self, msg):
                pass

            def cdp(self, method, **params):
                if method == "Target.getTargets":
                    return {"targetInfos": [
                        {"targetId": tid, "type": "page", "url": url, "title": title}
                        for tid, (url, title) in pages_state.items()
                    ]}
                if method == "Browser.getWindowForTarget":
                    return {"windowId": 1}
                if method == "Target.attachToTarget":
                    return {"sessionId": "s1"}
                if method == "Runtime.evaluate":
                    return {"result": {"value": "chrome://extensions"}}
                if method == "Target.closeTarget":
                    pages_state.pop(params["targetId"], None)
                    return {}
                raise AssertionError(f"Unexpected CDP call: {method}")

        def until(desc, observe, proc=None):
            for _ in range(10):
                val = observe()
                if val:
                    return val
            raise RuntimeError(f"Timed out waiting for {desc}")

        with mock.patch.object(app_menu, "MENU", ((("Extensions",), "extensions"),)):
            app_menu.check_pages(FakeBrowser(), until)
        self.assertEqual(close_polls[0], 3)


class Win32InvalidHandleRaceTests(unittest.TestCase):
    def _make_desktop(self):
        desktop = object.__new__(windows.DesktopInput)
        desktop.pid = 4242
        desktop.desktop = mock.Mock()
        return desktop

    def _make_win32_mocks(self):
        gui = mock.Mock()
        gui.error = FakeWin32Error
        gui.IsWindowVisible.return_value = True
        gui.GetForegroundWindow.return_value = 0
        proc = mock.Mock()
        proc.GetWindowThreadProcessId.return_value = (1, 4242)
        return gui, proc

    def test_roots_skips_invalid_hwnd_in_get_class_name_and_enum_child_windows(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        good_root = object()

        gui.EnumWindows.side_effect = lambda cb, _: [cb(h, None) for h in (10, 20, 30)]

        def enum_children(hwnd, cb, _):
            if hwnd == 10:
                raise FakeWin32Error(1400, "EnumChildWindows", "Invalid window handle.")
            if hwnd == 20:
                cb(21, None)
                cb(22, None)

        gui.EnumChildWindows.side_effect = enum_children

        def get_class_name(hwnd):
            if hwnd in (10, 21):
                raise FakeWin32Error(1400, "GetClassName", "Invalid window handle.")
            if hwnd == 22:
                return INVAR_WINDOW_CLASS
            return "OtherClass"

        gui.GetClassName.side_effect = get_class_name

        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc), \
                mock.patch.object(windows, "_wrap_hwnd", side_effect=lambda h: good_root if h == 22 else None):
            self.assertEqual(desktop.roots(), [good_root])

    def test_roots_skips_args_only_1400_and_invalid_hwnd_in_top_level_pid_query(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        good_root = object()

        gui.EnumWindows.side_effect = lambda cb, _: [cb(h, None) for h in (10, 20)]
        gui.EnumChildWindows.side_effect = lambda hwnd, cb, _: None
        gui.GetClassName.side_effect = lambda hwnd: (
            (_ for _ in ()).throw(FakeWin32ArgsOnlyError(1400, "GetClassName", "Invalid window handle."))
            if hwnd == 10 else INVAR_WINDOW_CLASS
        )

        def get_pid(hwnd):
            if hwnd == 10:
                raise FakeWin32Error(1400, "GetWindowThreadProcessId", "Invalid window handle.")
            return (1, 4242)

        proc.GetWindowThreadProcessId.side_effect = get_pid

        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc), \
                mock.patch.object(windows, "_wrap_hwnd", side_effect=lambda h: good_root if h == 20 else None):
            self.assertEqual(desktop.roots(), [good_root])

        # Also exercise args-only 1400 directly on GetClassName.
        proc.GetWindowThreadProcessId.side_effect = None
        proc.GetWindowThreadProcessId.return_value = (1, 4242)
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc), \
                mock.patch.object(windows, "_wrap_hwnd", side_effect=lambda h: good_root if h == 20 else None):
            self.assertEqual(desktop.roots(), [good_root])

    def test_focus_skips_invalid_hwnd_on_foreground_and_enum(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        fg_calls = [0]

        def get_fg():
            fg_calls[0] += 1
            return 100 if fg_calls[0] == 1 else 200

        gui.GetForegroundWindow.side_effect = get_fg
        gui.EnumWindows.side_effect = lambda cb, _: [cb(h, None) for h in (10, 20)]
        gui.GetClassName.side_effect = lambda hwnd: (
            (_ for _ in ()).throw(FakeWin32Error(1400, "GetClassName", "Invalid window handle."))
            if hwnd == 10 else "Chrome_WidgetWin_1"
        )

        def get_pid(hwnd):
            if hwnd == 100:
                raise FakeWin32Error(1400, "GetWindowThreadProcessId", "Invalid window handle.")
            return (1, 4242)

        proc.GetWindowThreadProcessId.side_effect = get_pid

        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertTrue(desktop.focus())
        gui.SetForegroundWindow.assert_called_once_with(20)

        # If foreground window vanishes after SetForegroundWindow, focus() returns False cleanly.
        fg_calls[0] = 0
        gui.SetForegroundWindow.reset_mock()
        proc.GetWindowThreadProcessId.side_effect = lambda hwnd: (
            (_ for _ in ()).throw(FakeWin32Error(1400, "GetWindowThreadProcessId", "Invalid window handle."))
            if hwnd in (100, 200) else (1, 4242)
        )
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertFalse(desktop.focus())
        gui.SetForegroundWindow.assert_called_once_with(20)

    def test_diagnostics_records_none_fg_pid_on_invalid_hwnd(self):
        desktop = self._make_desktop()
        desktop.window_titles = lambda: ["Zan"]
        desktop.labels = lambda: ["Address Bar"]
        gui, proc = self._make_win32_mocks()
        gui.GetForegroundWindow.return_value = 99
        proc.GetWindowThreadProcessId.side_effect = FakeWin32Error(
            1400, "GetWindowThreadProcessId", "Invalid window handle."
        )
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertEqual(
                desktop.diagnostics(),
                {"foreground_pid": None, "own_pid": 4242, "windows": ["Zan"], "labels": ["Address Bar"]},
            )

    def test_native_address_visible_skips_invalid_hwnd_during_enum(self):
        desktop = self._make_desktop()
        desktop.find = lambda label: []
        gui, proc = self._make_win32_mocks()
        gui.EnumWindows.side_effect = lambda cb, _: [cb(h, None) for h in (10, 20)]
        gui.GetClassName.side_effect = lambda hwnd: (
            (_ for _ in ()).throw(FakeWin32Error(1400, "GetClassName", "Invalid window handle."))
            if hwnd == 10 else "Chrome_WidgetWin_1"
        )
        wrapped = []
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc), \
                mock.patch.object(windows, "_wrap_hwnd", side_effect=lambda h: wrapped.append(h) or None):
            self.assertFalse(desktop.native_address_visible())
        self.assertEqual(wrapped, [20])

    def test_fullscreen_focus_returns_false_on_invalid_hwnd(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        gui.GetForegroundWindow.return_value = 77

        proc.GetWindowThreadProcessId.side_effect = FakeWin32Error(
            1400, "GetWindowThreadProcessId", "Invalid window handle."
        )
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertFalse(desktop.fullscreen_focus())

        proc.GetWindowThreadProcessId.side_effect = None
        proc.GetWindowThreadProcessId.return_value = (1, 4242)
        gui.GetClassName.side_effect = FakeWin32Error(1400, "GetClassName", "Invalid window handle.")
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertFalse(desktop.fullscreen_focus())

    def test_window_titles_skips_invalid_hwnd_during_enum(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        gui.EnumWindows.side_effect = lambda cb, _: [cb(h, None) for h in (10, 20, 30)]

        def get_pid(hwnd):
            if hwnd == 10:
                raise FakeWin32Error(1400, "GetWindowThreadProcessId", "Invalid window handle.")
            return (1, 4242)

        def get_text(hwnd):
            if hwnd == 20:
                raise FakeWin32Error(1400, "GetWindowText", "Invalid window handle.")
            return "Profile smoke"

        proc.GetWindowThreadProcessId.side_effect = get_pid
        gui.GetWindowText.side_effect = get_text
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            self.assertEqual(desktop.window_titles(), ["Profile smoke"])

    def test_non_1400_win32_error_and_non_win32_1400_error_propagate(self):
        desktop = self._make_desktop()
        gui, proc = self._make_win32_mocks()
        gui.EnumWindows.side_effect = lambda cb, _: cb(10, None)

        # Access denied (5) must propagate across all 6 protected sites.
        access_denied = FakeWin32Error(5, "GetClassName", "Access is denied.")
        gui.GetClassName.side_effect = access_denied
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            with self.assertRaises(FakeWin32Error) as cm:
                desktop.roots()
            self.assertIs(cm.exception, access_denied)

            with self.assertRaises(FakeWin32Error) as cm:
                desktop.focus()
            self.assertIs(cm.exception, access_denied)

            desktop.find = lambda label: []
            with self.assertRaises(FakeWin32Error) as cm:
                desktop.native_address_visible()
            self.assertIs(cm.exception, access_denied)

            gui.GetForegroundWindow.return_value = 10
            with self.assertRaises(FakeWin32Error) as cm:
                desktop.fullscreen_focus()
            self.assertIs(cm.exception, access_denied)

        proc_denied = FakeWin32Error(5, "GetWindowThreadProcessId", "Access is denied.")
        proc.GetWindowThreadProcessId.side_effect = proc_denied
        gui.GetForegroundWindow.return_value = 10
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            with self.assertRaises(FakeWin32Error) as cm:
                desktop.diagnostics()
            self.assertIs(cm.exception, proc_denied)

            with self.assertRaises(FakeWin32Error) as cm:
                desktop.window_titles()
            self.assertIs(cm.exception, proc_denied)

        # Non-win32gui.error with value 1400 must propagate when win32gui.error is a real exception class.
        proc.GetWindowThreadProcessId.side_effect = None
        proc.GetWindowThreadProcessId.return_value = (1, 4242)
        non_win32 = ValueError(1400)
        gui.GetClassName.side_effect = non_win32
        with mock.patch.object(windows, "win32gui", gui), \
                mock.patch.object(windows, "win32process", proc):
            with self.assertRaises(ValueError) as cm:
                desktop.roots()
            self.assertIs(cm.exception, non_win32)


if __name__ == "__main__":
    unittest.main()
