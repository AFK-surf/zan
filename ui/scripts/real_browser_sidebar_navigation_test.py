"""Mock host checks for focused-window scoping and actual loopback document commits."""
from http.client import HTTPConnection
from http.server import BaseHTTPRequestHandler
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from threading import Event
import unittest
from unittest.mock import Mock, patch
from urllib.parse import urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
from sidebar_navigation import exercise


class NavigationTest(unittest.TestCase):
    def test_reload_in_sidebar_of_focused_window_only(self):
        with patch.dict("sys.modules", ApplicationServices=Mock(), Quartz=Mock(),
                        websocket=Mock(), psutil=Mock()):
            import mac
            from profiles import Browser
        desktop = mac.DesktopInput.__new__(mac.DesktopInput)
        desktop.app = "app"
        tree = {
            "app": dict(AXFrontmost=True, AXFocusedWindow="focused", AXWindows=["other", "focused"]),
            "other": dict(AXChildren=["other-sidebar"]),
            "other-sidebar": dict(AXRole="AXGroup", AXDescription="Sidebar", AXChildren=["other-reload"]),
            "focused": dict(AXChildren=["toolbar-reload", "sidebar", "page"]),
            "page": dict(AXRole="AXWebArea", AXChildren=["other-sidebar"]),
            "sidebar": dict(AXRole="AXGroup", AXDescription="Sidebar", AXChildren=["reload", "text"]),
            "text": dict(AXRole="AXStaticText", AXTitle="Reload"),
        }
        for name in ("reload", "other-reload", "toolbar-reload", "duplicate"):
            tree[name] = dict(AXRole="AXButton", AXTitle="Reload")
        browser = Browser(None, None, None, desktop, "Profile smoke")
        with patch.object(mac, "attr", lambda node, key: tree[node].get(key)):
            self.assertEqual(desktop.sidebar_buttons("Reload"), ["reload"])
            tree["sidebar"]["AXChildren"].append("duplicate")
            with self.assertRaisesRegex(RuntimeError, "Ambiguous visible native control"):
                browser.control("Reload", sidebar=True)
            tree["app"]["AXFrontmost"] = False
            self.assertEqual(desktop.sidebar_buttons("Reload"), [])
            tree["app"]["AXFrontmost"] = True
            tree["app"]["AXFocusedWindow"] = None
            self.assertEqual(desktop.sidebar_buttons("Reload"), [])

    def test_uia_scopes_visible_buttons_to_one_foreground_sidebar(self):
        import ctypes
        import _ctypes
        gui = Mock()
        with patch.object(ctypes, "windll", Mock(), create=True), patch.object(
                _ctypes, "COMError", OSError, create=True), patch.dict(
                "sys.modules", pywinauto=Mock(), win32gui=gui, win32process=Mock()):
            import windows
        desktop = windows.DesktopInput.__new__(windows.DesktopInput)
        root, other = Mock(handle=21), Mock(handle=31)
        desktop.roots = lambda: [other, root]
        gui.GetForegroundWindow.return_value = 2
        gui.IsChild.side_effect = lambda parent, child: (parent, child) == (2, 21)
        group, button, menu, hidden = Mock(), Mock(), Mock(), Mock()
        root.descendants.return_value = [group]
        group.descendants.return_value = [menu, hidden, button]
        button.element_info.control_type = hidden.element_info.control_type = "Button"
        menu.element_info.control_type = "MenuItem"
        hidden.is_visible.return_value = False
        button.rectangle.return_value.width.return_value = 20
        button.rectangle.return_value.height.return_value = 20
        self.assertEqual(desktop.sidebar_buttons("Address Bar"), [button])
        other.descendants.assert_not_called()
        root.descendants.assert_called_once_with(title="Sidebar", control_type="Group")
        group.descendants.assert_called_once_with(title="Address Bar")
        gui.GetForegroundWindow.side_effect = [2, 3]
        self.assertEqual(desktop.sidebar_buttons("Address Bar"), [])

    def test_search_and_windows_must_leave_only_original_tab(self):
        for targets in ([], ["other"], ["original", "other"]):
            with self.subTest(targets=targets):
                browser = Mock()
                browser.cdp.return_value = {"targetInfos": [dict(type="page", targetId=t) for t in targets]}
                with self.assertRaisesRegex(AssertionError, "original tab"):
                    exercise(browser, Mock(), before_input=Mock(), original_id="original")
                browser.click.assert_not_called()

    @patch("socket.getfqdn", side_effect=AssertionError("unexpected hostname lookup"))
    def test_document_must_be_fresh_in_original_tab(self, _lookup):
        with patch.dict(sys.modules, websocket=Mock(), psutil=Mock()):
            import profiles

        def until(description, observe, _proc):
            value = observe()
            if not value:
                raise TimeoutError(description)
            return value

        def attr(item, key):
            return {"AXRole": "AXButton", "AXTitle": item.window_text()}.get(key)

        for platform in ("darwin", "win32"):
            for trace in (False, True):
                for mode in ("ok", "early-address", "early-reload", "late-address", "late-reload",
                             "stale", "forged", "wrong-url", "new-tab", "address-new-tab", "extra"):
                    with self.subTest(platform=platform, trace=trace, mode=mode), TemporaryDirectory() as tmp, \
                            patch.dict(os.environ, ZAN_REQUIRE_ACTION_TRACE=str(int(trace))), \
                            patch.object(sys, "platform", platform), patch.dict(sys.modules, mac=Mock(attr=attr)), \
                            patch.multiple(profiles, TRACE=profiles.ActionTrace(), until=until):
                        self.exercise_document(profiles, Path(tmp), mode)

    def exercise_document(self, p, profile, mode):
        desktop = Mock()
        browser = p.Browser(None, profile, None, desktop, "Profile smoke")
        page = dict(targetId="first", type="page", title="", url="")
        pages = [page]
        browser.cdp = lambda _: {"targetInfos": pages}
        checked = []
        browser.check = checked.append
        release = Event()
        headers = BaseHTTPRequestHandler.end_headers
        held = False
        pending = None
        events = []

        def send_headers(request):
            headers(request)
            if held:
                release.wait(5)  # The old GET is accepted, but its body is still outstanding.

        def request_page(defer=False):
            nonlocal held, pending
            url = urlsplit(page["url"])
            self.assertEqual(url.hostname, "127.0.0.1")
            client = HTTPConnection(url.hostname, url.port, timeout=2)
            self.addCleanup(client.close)
            held = defer
            client.request("GET", url.path)
            reply = client.getresponse()
            self.assertEqual(reply.status, 200)
            if defer:
                pending = reply
            else:
                show(reply)

        def show(reply):
            page["title"] = reply.read().decode().split("<title>")[1].split("</title>")[0]

        def dispatch(action):
            if mode == "late-" + action:
                release.set()
                show(pending)
            elif mode != "early-" + action:
                request_page()

        def before_input():
            p.TRACE.finish()
            events.append("receipt")

        def type_url(url):
            events.append("input")
            if p.TRACE.enabled:
                self.assertEqual([r[0] for r in p.TRACE.observed], ["case_sidebar_address"])
            page["url"] = url
            if mode in ("early-address", "late-address"):
                request_page(mode == "late-address")

        def enter(key):
            self.assertEqual(key, 36 if sys.platform == "darwin" else "{ENTER}")
            dispatch("address")
            if mode == "address-new-tab":
                page["targetId"] = "second"

        def buttons(label):
            if label == "Reload" and mode in ("early-reload", "late-reload"):
                request_page(mode == "late-reload")
            item = Mock()
            item.window_text.return_value = label
            item.element_info.control_type = "Button"
            return [item]

        def click(item):
            label = item.window_text()
            method = {"Address Bar": "openCommandOverlay", "Reload": "executeCommand"}[label]
            if p.TRACE.enabled:
                with (profile / "native-actions.tsv").open("a") as stream:
                    stream.write(f"sidebar\tdirect\t{method}\n")
            if label == "Reload":
                if mode == "forged":
                    page["title"] = "Navigation fixture fake"
                elif mode != "stale":
                    dispatch("reload")
                    if mode == "extra":
                        pages.append(dict(page, targetId="other"))
                    if mode == "wrong-url":
                        page["url"] += "?other"
                    if mode == "new-tab":
                        page["targetId"] = "second"

        desktop.sidebar_buttons.side_effect = buttons
        desktop.click.side_effect = click
        desktop.focused_address.side_effect = lambda: ("window", page["url"])
        desktop.text.side_effect = type_url
        desktop.key.side_effect = desktop.shortcut.side_effect = enter

        def run():
            exercise(browser, p.until, before_input=before_input)
            p.TRACE.finish()

        with patch.object(BaseHTTPRequestHandler, "end_headers", send_headers):
            try:
                if mode == "ok":
                    run()
                    self.assertEqual(checked, ["sidebar address submission", "sidebar reload"])
                    expected = {"case_sidebar_address", "case_sidebar_reload"} if p.TRACE.enabled else set()
                    self.assertEqual({row[0] for row in p.TRACE.observed}, expected)
                elif mode in ("new-tab", "address-new-tab", "extra"):
                    with self.assertRaisesRegex(AssertionError, "original tab"):
                        run()
                else:
                    stage = "address submission" if mode.endswith("-address") else "reload"
                    with self.assertRaisesRegex(TimeoutError, stage):
                        run()
            finally:
                release.set()
        self.assertEqual(events, ["receipt", "input"])
        self.assertEqual(desktop.key.call_count + desktop.shortcut.call_count, 1)
        self.assertEqual(desktop.click.call_count, 1 if mode.endswith("-address") or mode == "address-new-tab" else 2)


if __name__ == "__main__":
    unittest.main()
