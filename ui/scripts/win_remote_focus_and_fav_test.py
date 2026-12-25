"""Offline unit tests for favorites Button scoping and Windows focused_address transient handoff/rebuild retries."""
from pathlib import Path
from types import ModuleType, SimpleNamespace
from unittest import mock
import _ctypes
import ctypes
import importlib.util
import json
import sys
import tempfile
import unittest


class FakeCOMError(Exception):
    def __init__(self, hresult):
        super().__init__(hresult)
        self.hresult = hresult


class FakeElementNotFoundError(Exception):
    pass


REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"


class FakeRect:
    def __init__(self, left, top, right, bottom):
        self.left, self.top, self.right, self.bottom = left, top, right, bottom

    def width(self):
        return self.right - self.left

    def height(self):
        return self.bottom - self.top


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
        spec = importlib.util.spec_from_file_location("zan_windows_focus_fav_test", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    return module


windows = load_windows()

if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import favorites
    import profiles


def make_desktop(pid=4242):
    desktop = windows.DesktopInput.__new__(windows.DesktopInput)
    desktop.pid = pid
    desktop._last_click = None
    desktop._user32 = mock.Mock()
    desktop._allow_remote = True
    desktop._require_remote = True
    desktop._remote_seen = set()
    desktop._remote_miss_until = {}
    return desktop


def make_edit(name="Address Bar", *, focused=True, value="hello"):
    return SimpleNamespace(
        element_info=SimpleNamespace(
            control_type="Edit",
            name=name,
            element=SimpleNamespace(CurrentHasKeyboardFocus=focused),
        ),
        iface_value=SimpleNamespace(CurrentValue=value),
        is_visible=lambda: True,
        rectangle=lambda: FakeRect(10, 10, 210, 40),
        window_text=lambda: name,
    )


class FavoritesButtonScopingTest(unittest.TestCase):
    def _make_browser_with_tooltip_collision(self, *, platform="win32"):
        invoked = []
        clicked = []
        button = SimpleNamespace(
            control_type="Button",
            role="AXButton",
            is_enabled=lambda: True,
            iface_invoke=SimpleNamespace(Invoke=lambda: invoked.append("button")),
        )
        tooltip = SimpleNamespace(
            control_type="ToolTip",
            role="AXHelpTag",
            iface_invoke=SimpleNamespace(Invoke=lambda: invoked.append("tooltip")),
        )
        fav_btn = SimpleNamespace(
            control_type="Button",
            role="AXButton",
            is_enabled=lambda: True,
            iface_invoke=SimpleNamespace(Invoke=lambda: invoked.append("fav_btn")),
        )

        controls = {
            favorites.TITLE: [button, tooltip],
            "Favorite Current Tab": [fav_btn],
        }

        class FakeDesktop:
            def find(self, label, *, control_type=None, role=None):
                items = list(controls.get(label, []))
                if control_type is not None:
                    items = [el for el in items if el.control_type == control_type]
                if role is not None:
                    items = [el for el in items if el.role == role]
                return items

            def click(self, el):
                clicked.append(el)

        browser = object.__new__(profiles.Browser)
        browser.proc = mock.Mock(poll=lambda: None)
        browser.desktop = FakeDesktop()
        return browser, invoked, clicked, button

    def test_press_scopes_to_button_ignoring_same_title_tooltip_on_win32(self):
        browser, invoked, _clicked, _button = self._make_browser_with_tooltip_collision(platform="win32")
        with mock.patch.object(favorites.sys, "platform", "win32"), \
                mock.patch.object(profiles.sys, "platform", "win32"):
            favorites.press(browser, favorites.TITLE)
        self.assertEqual(invoked, ["button"])

    def test_save_ignores_tooltip_with_same_title_on_win32(self):
        browser, invoked, _clicked, _button = self._make_browser_with_tooltip_collision(platform="win32")
        with tempfile.TemporaryDirectory() as tmp:
            profile_dir = Path(tmp)
            fav_dir = profile_dir / "Zan" / "profiles"
            fav_dir.mkdir(parents=True)
            url = "http://127.0.0.1:12345/saved"
            (fav_dir / "Default.json").write_text(
                json.dumps({"favorites": [{"id": "fav-1", "title": favorites.TITLE, "url": url}]}),
                encoding="utf-8",
            )
            browser.profile = profile_dir
            browser.settings = mock.Mock()
            browser.fill = mock.Mock()
            browser.check = mock.Mock()
            closed = [False]

            def fake_cdp(method, **params):
                if method == "Target.createTarget":
                    return {"targetId": "t1"}
                if method == "Target.getTargets":
                    if closed[0]:
                        return {"targetInfos": []}
                    return {"targetInfos": [{"targetId": "t1", "type": "page", "url": url}]}
                if method == "Target.closeTarget":
                    closed[0] = True
                    return {}
                return {}

            browser.cdp = fake_cdp
            with mock.patch.object(favorites.sys, "platform", "win32"), \
                    mock.patch.object(profiles.sys, "platform", "win32"):
                fav = favorites.save(browser, profiles.until, url)
            self.assertEqual(fav["id"], "fav-1")
            self.assertEqual(invoked, ["fav_btn"])


class FocusedAddressTransientHandoffAndRebuildTest(unittest.TestCase):
    def test_retries_when_roots_present_but_fields_empty_during_virtual_tree_rebuild(self):
        desktop = make_desktop(pid=4242)
        field = make_edit("Address Bar", focused=True, value="x" * 64)
        calls = [0]

        def descendants(title=None, control_type=None):
            calls[0] += 1
            return [] if calls[0] == 1 else [field]

        desktop.foreground_roots = lambda _w: [SimpleNamespace(descendants=descendants)]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=0x102B2), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, 4242)), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertEqual(result, (0x102B2, "x" * 64))
        self.assertEqual(calls[0], 2)
        self.assertEqual(sleep_mock.call_count, 1)

    def test_returns_none_after_four_empty_field_polls_when_overlay_closed(self):
        desktop = make_desktop(pid=4242)
        calls = [0]

        def descendants(title=None, control_type=None):
            calls[0] += 1
            return []

        desktop.foreground_roots = lambda _w: [SimpleNamespace(descendants=descendants)]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=0x102B2), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, 4242)), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(calls[0], 4)
        self.assertEqual(sleep_mock.call_count, 3)

    def test_retries_same_process_foreground_handoff_to_overlay(self):
        desktop = make_desktop(pid=4242)
        field = make_edit("Address Bar", focused=True, value="zan")
        fg_seq = iter([0x102A0, 0x102B2, 0x102B2, 0x102B2])
        roots_seen = []

        def foreground_roots(w):
            roots_seen.append(w)
            return [SimpleNamespace(descendants=lambda title=None, control_type=None: [field])]

        desktop.foreground_roots = foreground_roots
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", side_effect=lambda: next(fg_seq)), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, 4242)), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertEqual(result, (0x102B2, "zan"))
        self.assertEqual(roots_seen, [0x102A0, 0x102B2])
        self.assertEqual(sleep_mock.call_count, 1)

    def test_foreign_foreground_pid_returns_none_immediately_without_sleep(self):
        desktop = make_desktop(pid=4242)
        roots_called = [0]
        desktop.foreground_roots = lambda _w: (roots_called.__setitem__(0, roots_called[0] + 1), [])[1]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=0x99999), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, 7777)), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(roots_called[0], 0)
        sleep_mock.assert_not_called()

    def test_unfocused_address_field_returns_none_immediately(self):
        desktop = make_desktop(pid=4242)
        field = make_edit("Address Bar", focused=False, value="zan")
        calls = [0]

        def descendants(title=None, control_type=None):
            calls[0] += 1
            return [field]

        desktop.foreground_roots = lambda _w: [SimpleNamespace(descendants=descendants)]
        with mock.patch.object(windows.win32gui, "GetForegroundWindow", return_value=0x102B2), \
                mock.patch.object(windows.win32process, "GetWindowThreadProcessId", return_value=(1, 4242)), \
                mock.patch.object(windows.time, "sleep") as sleep_mock:
            result = desktop.focused_address()
        self.assertIsNone(result)
        self.assertEqual(calls[0], 1)
        sleep_mock.assert_not_called()


if __name__ == "__main__":
    unittest.main()
