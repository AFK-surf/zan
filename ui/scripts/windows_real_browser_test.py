"""Mock host tests for the Windows real-browser input harness (runs offline on any OS)."""
from ctypes import addressof, sizeof, string_at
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


def load_windows():
    path = Path(__file__).resolve().parent / "real_browser" / "windows.py"
    pywinauto = ModuleType("pywinauto")
    pywinauto.Desktop, pywinauto.keyboard, pywinauto.mouse = mock.Mock(), mock.Mock(), mock.Mock()
    pywinauto.ElementNotFoundError = FakeElementNotFoundError
    pywinauto.controls = SimpleNamespace(uiawrapper=SimpleNamespace(UIAWrapper=mock.Mock()))
    pywinauto.uia_element_info = SimpleNamespace(UIAElementInfo=mock.Mock())
    modules = {"pywinauto": pywinauto, "win32gui": mock.Mock(), "win32process": mock.Mock()}
    with mock.patch.dict(sys.modules, modules), \
            mock.patch.object(ctypes, "windll", mock.Mock(), create=True), \
            mock.patch.object(_ctypes, "COMError", FakeCOMError, create=True):
        spec = importlib.util.spec_from_file_location("zan_windows_under_test", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    return module


windows = load_windows()


class FakeUser32:
    def __init__(self, swap=0, cursor=1, sent=2):
        self.metrics = {windows.SM_SWAPBUTTON: swap, windows.SM_CXDOUBLECLK: 4, windows.SM_CYDOUBLECLK: 4}
        self.cursor, self.sent, self.calls = cursor, sent, []

    def GetDoubleClickTime(self):
        return 500

    def GetSystemMetrics(self, index):
        return self.metrics[index]

    def SetCursorPos(self, x, y):
        self.calls.append(("SetCursorPos", x, y))
        return self.cursor

    def SendInput(self, count, inputs, size):
        self.calls.append(("SendInput", count, [(i.type, i.u.mi.dwFlags) for i in inputs], size))
        return self.sent


class Clock:
    def __init__(self):
        self.now, self.sleeps = 100.0, []

    def __call__(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds


class InputLayoutTest(unittest.TestCase):
    def test_stubs_do_not_leak(self):
        if sys.platform != "win32":
            for name in ("pywinauto", "win32gui", "win32process", "zan_windows_under_test"):
                self.assertNotIn(name, sys.modules)
            self.assertFalse(hasattr(ctypes, "windll"))
            self.assertFalse(hasattr(_ctypes, "COMError"))

    def test_win64_input_abi(self):
        self.assertEqual(sizeof(windows.MOUSEINPUT), 32)
        self.assertEqual(sizeof(windows.INPUT), 40)
        self.assertEqual(windows.INPUT.u.offset, 8)
        self.assertEqual(windows.MOUSEINPUT.dwFlags.offset, 12)
        self.assertEqual(windows.MOUSEINPUT.dwExtraInfo.offset, 24)
        down, up = windows.mouse_inputs(windows.MOUSE_FLAGS["left"])
        raw = string_at(addressof(down), sizeof(down))
        self.assertEqual(int.from_bytes(raw[0:4], "little"), 0)
        self.assertEqual(int.from_bytes(raw[8 + 12:8 + 16], "little"), 0x0002)
        self.assertEqual((up.type, up.u.mi.dwFlags), (0, 0x0004))


class SendClickTest(unittest.TestCase):
    def click(self, user32, clock, point, button="left", last=None):
        return windows.send_click(user32, point, button, last, clock=clock, sleep=clock.sleep)

    def test_click_sends_down_up_at_point(self):
        for button, swap, flags in [("left", 0, [(0, 2), (0, 4)]), ("right", 0, [(0, 8), (0, 16)]),
                                    ("left", 1, [(0, 8), (0, 16)]), ("right", 1, [(0, 2), (0, 4)]),
                                    ("middle", 1, [(0, 32), (0, 64)])]:
            with self.subTest(button=button, swap=swap):
                user32, clock = FakeUser32(swap=swap), Clock()
                self.assertEqual(self.click(user32, clock, (10, 20), button), (100.0, button, 10, 20))
                self.assertEqual(user32.calls, [("SetCursorPos", 10, 20), ("SendInput", 2, flags, 40)])
                self.assertEqual(clock.sleeps, [])

    def test_only_a_possible_double_click_waits(self):
        user32, clock = FakeUser32(), Clock()
        last = self.click(user32, clock, (10, 20))
        clock.now += .1
        last = self.click(user32, clock, (14, 16), last=last)
        self.assertEqual(len(clock.sleeps), 1)
        self.assertAlmostEqual(clock.sleeps[0], .4)
        self.assertAlmostEqual(last[0], 100.5)
        for point, button, gap in [((15, 20), "left", .1), ((10, 25), "left", .1), ((10, 20), "right", .1),
                                   ((10, 20), "left", .5)]:
            with self.subTest(point=point, button=button, gap=gap):
                clock = Clock()
                last = self.click(user32, clock, (10, 20))
                clock.now += gap
                self.click(user32, clock, point, button, last=last)
                self.assertEqual(clock.sleeps, [])

    def test_failed_injection_raises(self):
        for user32 in (FakeUser32(cursor=0), FakeUser32(sent=1)):
            with self.subTest(cursor=user32.cursor, sent=user32.sent), self.assertRaises(RuntimeError):
                self.click(user32, Clock(), (1, 2))
        user32 = FakeUser32(cursor=0)
        with self.assertRaises(RuntimeError):
            self.click(user32, Clock(), (1, 2))
        self.assertFalse([c for c in user32.calls if c[0] == "SendInput"])


def make_desktop(pid=7):
    desktop = object.__new__(windows.DesktopInput)
    desktop.pid, desktop.desktop = pid, mock.Mock()
    desktop._user32, desktop._last_click = FakeUser32(), None
    return desktop


def rect(left, top, right, bottom):
    return SimpleNamespace(left=left, top=top, width=lambda: right - left, height=lambda: bottom - top,
                           mid_point=lambda: SimpleNamespace(x=(left + right) // 2, y=(top + bottom) // 2))


class DesktopClickTest(unittest.TestCase):
    def setUp(self):
        self.gui = mock.patch.object(windows, "win32gui").start()
        self.process = mock.patch.object(windows, "win32process").start()
        self.addCleanup(mock.patch.stopall)

    def test_click_checks_owner_and_skips_pywinauto(self):
        desktop = make_desktop()
        self.process.GetWindowThreadProcessId.return_value = (1, 7)
        el = mock.Mock()
        el.rectangle.return_value = rect(0, 0, 20, 40)
        desktop.click(el)
        desktop.right_click(el)
        self.gui.WindowFromPoint.assert_called_with((10, 20))
        el.click_input.assert_not_called()
        self.assertEqual([c[0] for c in desktop._user32.calls], ["SetCursorPos", "SendInput"] * 2)
        self.assertEqual(desktop._last_click[1:], ("right", 10, 20))
        self.process.GetWindowThreadProcessId.return_value = (1, 8)
        with self.assertRaisesRegex(RuntimeError, "obscured"):
            desktop.click(el)
        self.assertEqual(len(desktop._user32.calls), 4)


class KeyboardTest(unittest.TestCase):
    def test_keys_have_no_per_key_sleep(self):
        desktop = make_desktop()
        desktop.require_focus = mock.Mock()
        with mock.patch.object(windows, "keyboard") as keyboard:
            desktop.shortcut("{F11}")
            desktop.text("Ab c")
        self.assertEqual(keyboard.send_keys.call_args_list, [
            mock.call("{F11}", pause=0, turn_off_numlock=False, vk_packet=False),
            mock.call("^a", pause=0, turn_off_numlock=False, vk_packet=False),
            mock.call("Ab c", pause=0, turn_off_numlock=False, vk_packet=True, with_spaces=True)])
        self.assertEqual(desktop.require_focus.call_count, 3)


class WindowLookupTest(unittest.TestCase):
    def setUp(self):
        self.gui = mock.patch.object(windows, "win32gui").start()
        self.process = mock.patch.object(windows, "win32process").start()
        self.info = mock.patch.object(windows, "UIAElementInfo", side_effect=lambda h: ("info", h)).start()
        self.wrapper = mock.patch.object(windows, "UIAWrapper").start()
        self.addCleanup(mock.patch.stopall)
        self.owner = {1: 7, 2: 7, 3: 9, 4: 7}
        self.cls = {1: "mbui", 2: "Chrome_WidgetWin_1", 3: "Chrome_WidgetWin_1", 4: "Chrome_WidgetWin_1"}
        self.gui.IsWindowVisible.return_value = True
        self.process.GetWindowThreadProcessId.side_effect = lambda h: (0, self.owner[h])
        self.gui.GetClassName.side_effect = self.cls.get
        self.gui.EnumWindows.side_effect = lambda fn, extra: [fn(h, extra) for h in (1, 2, 3, 4)]
        self.gui.EnumChildWindows.side_effect = lambda parent, fn, extra: None

    def test_roots_wrap_handles_directly(self):
        closed = {2: None}

        def wrap(info):
            _, h = info
            if h == 1 and closed[2] is not None:
                raise closed[2]
            return SimpleNamespace(handle=h)
        self.wrapper.side_effect = wrap
        desktop = make_desktop()
        self.assertEqual([r.handle for r in desktop.roots()], [1])
        self.info.assert_called_once_with(1)
        for error in (FakeCOMError(-2147220991), FakeCOMError(-2147024809), FakeElementNotFoundError()):
            with self.subTest(error=error):
                closed[2] = error
                self.assertEqual(desktop.roots(), [])
        closed[2] = FakeCOMError(-1)
        with self.assertRaises(FakeCOMError):
            desktop.roots()
        desktop.desktop.window.assert_not_called()

    def test_native_toolbar_requires_visible_owned_invar_control(self):
        desktop = make_desktop()
        self.gui.EnumWindows.side_effect = lambda fn, extra: fn(2, extra)
        self.gui.EnumChildWindows.side_effect = lambda parent, fn, extra: fn(1, extra)
        root, chrome = mock.Mock(), mock.Mock()
        self.wrapper.side_effect = lambda info: root if info[1] == 1 else chrome
        chrome.descendants.return_value = []
        toolbar = mock.Mock()
        root.descendants.side_effect = lambda title: [toolbar] if title == toolbar.element_info.name else []
        name = "Top Address Toolbar"
        for label, role, visible, width, height, expected in (
                (name, "ToolBar", True, 100, 32, True),
                (name + ": Shown", "Button", True, 100, 32, False),
                (name + ": Hidden", "Button", True, 100, 32, False),
                (name + ": Shown", "ToolBar", True, 100, 32, False),
                (name, "Text", True, 100, 32, False),
                (name, "ToolBar", False, 100, 32, False),
                (name, "ToolBar", True, 0, 32, False),
                (name, "ToolBar", True, 100, 0, False)):
            with self.subTest(label=label, role=role, visible=visible, width=width, height=height):
                toolbar.element_info = SimpleNamespace(name=label, control_type=role)
                toolbar.is_visible.return_value = visible
                toolbar.rectangle.return_value = rect(0, 0, width, height)
                self.assertIs(desktop.native_address_visible(), expected)
                if expected:
                    with mock.patch.dict(self.owner, {1: 9}):
                        self.assertFalse(desktop.native_address_visible())

    def test_native_address_uses_own_chrome_windows(self):
        field = mock.Mock()
        field.is_visible.return_value = True
        field.rectangle.return_value = rect(0, 0, 10, 10)
        window = mock.Mock()
        window.descendants.return_value = [field]
        root = mock.Mock()
        root.descendants.return_value = []

        def wrap(info):
            if info[1] == 1:
                return root
            if info[1] == 2:
                raise FakeCOMError(-2147220991)
            return window
        self.wrapper.side_effect = wrap
        desktop = make_desktop()
        hit = mock.Mock()
        hit.process_id.return_value = 7
        hit.__eq__ = lambda self, other: other is field
        desktop.desktop.from_point.return_value = hit
        self.assertTrue(desktop.native_address_visible())
        self.assertEqual([c.args[0] for c in self.info.call_args_list], [1, 2, 4])
        root.descendants.assert_called_once_with(title="Top Address Toolbar")
        window.descendants.assert_called_once_with(title="Address and search bar", control_type="Edit")
        desktop.desktop.windows.assert_not_called()
        for visible, width, height, pid in ((False, 10, 10, 7), (True, 0, 10, 7), (True, 10, 0, 7), (True, 10, 10, 9)):
            with self.subTest(visible=visible, width=width, height=height, pid=pid):
                field.is_visible.return_value = visible
                field.rectangle.return_value = rect(0, 0, width, height)
                hit.process_id.return_value = pid
                self.assertFalse(desktop.native_address_visible())
        self.wrapper.side_effect = lambda info: (_ for _ in ()).throw(FakeCOMError(-5))
        with self.assertRaises(FakeCOMError):
            desktop.native_address_visible()


class TransientUiaTest(unittest.TestCase):
    def setUp(self):
        self.gui = mock.patch.object(windows, "win32gui").start()
        mock.patch.object(windows.time, "sleep").start()
        self.addCleanup(mock.patch.stopall)
        self.root = mock.Mock(handle=1)
        self.desktop = make_desktop()
        self.desktop.roots = mock.Mock(return_value=[self.root])
        self.gui.GetForegroundWindow.return_value = 1

    def test_vanished_element_is_retried_or_skipped(self):
        button = mock.Mock(element_info=SimpleNamespace(control_type="Button"))
        button.rectangle.return_value = rect(0, 0, 10, 10)
        self.root.descendants.side_effect = [KeyError(None), FakeCOMError(-2147220991), [button]]
        self.assertEqual(self.desktop.find("Settings"), [button])
        self.root.descendants.side_effect = KeyError(None)
        with self.assertRaises(KeyError):
            self.desktop.find("Settings")
        self.assertIsNone(self.desktop.settings_panel({}))
        self.assertIsNone(self.desktop.focused_address())

    def test_other_key_errors_propagate(self):
        self.root.descendants.side_effect = KeyError("unexpected")
        for call in (lambda: self.desktop.find("Settings"), lambda: self.desktop.settings_panel({}),
                     self.desktop.focused_address):
            with self.subTest(call=call), self.assertRaises(KeyError):
                call()
        self.assertEqual(self.root.descendants.call_count, 3)

    def test_focus_brings_chrome_window_to_foreground_when_unfocused(self):
        proc = mock.patch.object(windows, "win32process").start()
        fg = {"hwnd": 99}
        self.gui.GetForegroundWindow.side_effect = lambda: fg["hwnd"]
        self.gui.IsWindowVisible.return_value = True
        self.gui.GetClassName.side_effect = lambda h: "Chrome_WidgetWin_1" if h == 2 else "Other"
        proc.GetWindowThreadProcessId.side_effect = lambda h: (0, 7 if h == 2 else 9)
        self.gui.EnumWindows.side_effect = lambda fn, extra: [fn(2, extra)]
        self.gui.SetForegroundWindow.side_effect = lambda h: fg.update(hwnd=h)
        self.assertTrue(self.desktop.focus())
        self.gui.SetForegroundWindow.assert_called_once_with(2)


if __name__ == "__main__":
    unittest.main()
