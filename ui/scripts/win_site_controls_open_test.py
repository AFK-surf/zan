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
        command_bar = {"open": False, "seen": False}

        class FakeBrowser:
            proc = None

            def __init__(self):
                self.desktop = self

            def click(self, label, **_):
                # (the Zan Menu's Command Bar row opens the bar; Escape puts it away)
                if label == "Command Bar":
                    command_bar.update(open=True, seen=True)

            def shortcut(self, combo):
                if combo == "{ESC}":
                    # (Escape before the field has the keys reaches the page, not the bar)
                    if command_bar.get("polls", 0) > 1:
                        command_bar["open"] = False

            def find(self, label, **_):
                if label == "Command Bar":
                    return [SimpleNamespace(element_info=SimpleNamespace(control_type="Group"))] if command_bar["open"] else []
                if label == "Command Bar Search":
                    # (the field takes the keys a poll after the bar shows: Escape waits for it)
                    command_bar["polls"] = command_bar.get("polls", 0) + 1
                    focused = command_bar["open"] and command_bar["polls"] > 1
                    return [SimpleNamespace(element_info=SimpleNamespace(
                        control_type="Edit", element=SimpleNamespace(CurrentHasKeyboardFocus=focused)))] if command_bar["open"] else []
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
        self.assertTrue(command_bar["seen"] and not command_bar["open"])


if __name__ == "__main__":
    unittest.main()
