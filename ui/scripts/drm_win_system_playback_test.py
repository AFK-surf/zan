"""Unit tests for Windows System Playback UIA fallback and WebView2 activation log helpers."""
import ctypes
import importlib.util
import sys
import types
import unittest
from pathlib import Path
from unittest import mock

import _ctypes

SCRIPTS_DIR = Path(__file__).resolve().parent
REAL_BROWSER_DIR = SCRIPTS_DIR / "real_browser"
WINDOWS_PY = REAL_BROWSER_DIR / "windows.py"
EXTENDED_SMOKE_PY = REAL_BROWSER_DIR / "extended_smoke.py"


def _load_windows_with_children(top_hwnd, direct_children):
    class FakeCOMError(Exception):
        def __init__(self, hresult, text="com error", details=None):
            super().__init__(text)
            self.hresult = hresult
            self.details = details

    class FakeElementNotFoundError(Exception):
        pass

    class FakeElementInfo:
        def __init__(self, handle):
            self.handle = handle

    class FakeTopWrapper:
        def __init__(self, info):
            self.handle = info.handle

        def descendants(self, **_kwargs):
            return []

        def children(self):
            return list(direct_children)

    win32gui = types.SimpleNamespace(
        IsWindowVisible=lambda h: h == top_hwnd,
        GetClassName=lambda h: "Chrome_WidgetWin_1" if h == top_hwnd else "",
        EnumWindows=lambda cb, param: cb(top_hwnd, param),
        EnumChildWindows=lambda _h, _cb, _p: None,
        GetWindow=lambda _h, _cmd: 0,
    )
    win32process = types.SimpleNamespace(GetWindowThreadProcessId=lambda _h: (1, 4242))

    pywinauto_mod = types.ModuleType("pywinauto")
    pywinauto_ctrl = types.ModuleType("pywinauto.controls")
    pywinauto_ctrl_uia = types.ModuleType("pywinauto.controls.uiawrapper")
    pywinauto_elem = types.ModuleType("pywinauto.uia_element_info")

    pywinauto_ctrl_uia.UIAWrapper = FakeTopWrapper
    pywinauto_ctrl.uiawrapper = pywinauto_ctrl_uia
    pywinauto_elem.UIAElementInfo = FakeElementInfo
    pywinauto_mod.Desktop = lambda backend="uia": types.SimpleNamespace(backend=backend)
    pywinauto_mod.ElementNotFoundError = FakeElementNotFoundError
    pywinauto_mod.controls = pywinauto_ctrl
    pywinauto_mod.uia_element_info = pywinauto_elem
    pywinauto_mod.keyboard = types.SimpleNamespace()
    pywinauto_mod.mouse = types.SimpleNamespace()

    added_windll = False
    added_com_error = False
    saved = {}
    stubs = {
        "pywinauto": pywinauto_mod,
        "pywinauto.controls": pywinauto_ctrl,
        "pywinauto.controls.uiawrapper": pywinauto_ctrl_uia,
        "pywinauto.uia_element_info": pywinauto_elem,
        "win32gui": win32gui,
        "win32process": win32process,
    }
    try:
        for key, val in stubs.items():
            saved[key] = sys.modules.get(key)
            sys.modules[key] = val
        if not hasattr(ctypes, "windll"):
            ctypes.windll = types.SimpleNamespace(
                user32=types.SimpleNamespace(SetProcessDpiAwarenessContext=lambda _: 1)
            )
            added_windll = True
        if not hasattr(_ctypes, "COMError"):
            _ctypes.COMError = FakeCOMError
            added_com_error = True
        spec = importlib.util.spec_from_file_location("zan_windows_sysplay_test", WINDOWS_PY)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod, getattr(_ctypes, "COMError", FakeCOMError)
    finally:
        if added_windll:
            delattr(ctypes, "windll")
        if added_com_error:
            delattr(_ctypes, "COMError")
        for key, old in saved.items():
            if old is None:
                sys.modules.pop(key, None)
            else:
                sys.modules[key] = old


def _load_extended_smoke():
    if str(REAL_BROWSER_DIR) not in sys.path:
        sys.path.insert(0, str(REAL_BROWSER_DIR))
    with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
        spec = importlib.util.spec_from_file_location("zan_extended_smoke_sysplay_test", EXTENDED_SMOKE_PY)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        return mod


class WindowsUiaWebViewChildFallbackTest(unittest.TestCase):
    def test_root_entries_falls_back_to_children_and_skips_invar_webview_child(self):
        visited = []
        com_error_holder = []

        class FakeSurface:
            def __init__(self, rid):
                self.element_info = types.SimpleNamespace(runtime_id=rid)

        remote_surface = FakeSurface((42, 7))

        class FakeChild:
            def __init__(self, class_name, *, surfaces=None, raise_com=False):
                self.element_info = types.SimpleNamespace(class_name=class_name)
                self._surfaces = surfaces or []
                self._raise_com = raise_com

            def descendants(self, class_name=None):
                visited.append((self.element_info.class_name, class_name))
                if self._raise_com:
                    raise com_error_holder[0](-2147467259, "transient sibling error", (None, None, None, 0, None))
                return list(self._surfaces)

        webview_child = FakeChild("InvarWebViewChild")
        d3d_child = FakeChild("Intermediate D3D Window", raise_com=True)
        browser_root = FakeChild("BrowserRootView", surfaces=[remote_surface])

        mod, com_error_cls = _load_windows_with_children(0x1C026A, [webview_child, d3d_child, browser_root])
        com_error_holder.append(com_error_cls)

        desktop = mod.DesktopInput(4242, allow_remote=True, require_remote=True)
        entries = desktop._root_entries()
        self.assertEqual(entries, [(0x1C026A, remote_surface)])
        self.assertTrue(desktop.has_remote_root())
        self.assertEqual(
            visited,
            [
                ("Intermediate D3D Window", mod.REMOTE_SURFACE_CLASS),
                ("BrowserRootView", mod.REMOTE_SURFACE_CLASS),
            ],
        )


class ExtendedSmokeWinDrmLogHelpersTest(unittest.TestCase):
    def test_win_drm_webview_fatal_detects_init_and_nonzero_open_errors(self):
        mod = _load_extended_smoke()
        self.assertEqual(mod.win_drm_webview_fatal("DevTools listening\n"), [])
        self.assertEqual(
            mod.win_drm_webview_fatal("[zan-drm-webview] opened view=5 error=0 why=\n"),
            [],
        )
        self.assertIn(
            "[zan-drm-webview] init failed",
            mod.win_drm_webview_fatal("[zan-drm-webview] init failed res=4\n"),
        )
        self.assertIn(
            "opened error!=0",
            mod.win_drm_webview_fatal("[zan-drm-webview] opened view=5 error=5 why=boom\n"),
        )
        self.assertIn(
            "opened error!=0",
            mod.win_drm_webview_fatal("[zan-drm-webview] opened view=5 error=5 why=error=0x0\n"),
        )
        self.assertIn(
            "opened error!=0",
            mod.win_drm_webview_fatal("[zan-drm-webview] opened view=5 error=-1 why=fail\n"),
        )

    def test_win_drm_webview_created_accepts_legacy_and_invar_logs(self):
        mod = _load_extended_smoke()
        self.assertTrue(mod.win_drm_webview_created("info: web view made\n"))
        self.assertTrue(mod.win_drm_webview_created("[zan-drm-webview] opened view=5 error=0 why=\n"))
        self.assertFalse(mod.win_drm_webview_created("[zan-drm-webview] opened view=5 error=5 why=failed\n"))
        self.assertFalse(mod.win_drm_webview_created("[zan-drm-webview] opened view=5 error=5\nother error=0\n"))
        self.assertFalse(mod.win_drm_webview_created("DevTools listening on ws://127.0.0.1:1234\n"))

    def test_win_drm_webview_activated_accepts_legacy_and_invar_logs(self):
        mod = _load_extended_smoke()
        self.assertTrue(mod.win_drm_webview_activated("web view made\ntold 1\n"))
        self.assertFalse(mod.win_drm_webview_activated("web view made\n"))
        self.assertTrue(
            mod.win_drm_webview_activated(
                "[zan-drm-webview] opened view=5 error=0 why=\n"
                "[zan-drm-webview] loaded view=5 error=0\n"
            )
        )
        self.assertFalse(
            mod.win_drm_webview_activated("[zan-drm-webview] opened view=5 error=0 why=\n")
        )
        self.assertFalse(
            mod.win_drm_webview_activated(
                "[zan-drm-webview] opened view=5 error=5 why=boom\n"
                "[zan-drm-webview] loaded view=5 error=0\n"
            )
        )
        self.assertFalse(
            mod.win_drm_webview_activated(
                "[zan-drm-webview] opened view=5 error=0 why=\n"
                "[zan-drm-webview] loaded view=5 error=1\n"
            )
        )


if __name__ == "__main__":
    unittest.main()
