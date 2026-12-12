"""Mock host checks for the search provider and asynchronous Profile editor ownership."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
from http.client import HTTPConnection
import os
from pathlib import Path
import socket
import sys
from tempfile import TemporaryDirectory
from threading import Event
import unittest
from unittest import mock
from urllib.parse import urlencode, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import address_search
with mock.patch.dict(sys.modules, {"websocket": mock.Mock(), "psutil": mock.Mock()}):
    import profiles


class SearchTest(unittest.TestCase):
    def test_empty_duplicate_query_is_rejected_on_either_side(self):
        with address_search.search_provider() as (base, query, title):
            pair = urlencode({"q": query})
            for params, status in ((pair, 200), ("q=&" + pair, 404), (pair + "&q=", 404),
                                   (pair + "&" + pair, 404)):
                url = urlsplit(base + "search?" + params)
                self.assertEqual(address_search.matches_search(url, query), status == 200)
                client = HTTPConnection(url.hostname, url.port, timeout=5)
                try:
                    client.request("GET", url.path + "?" + url.query)
                    response = client.getresponse()
                    self.assertEqual(response.status, status)
                    if status == 200:
                        self.assertIn(title, response.read().decode())
                finally:
                    client.close()

    def test_search_waits_for_focus_and_exact_text_before_return(self):
        query = "zan browser search Ab9"
        for platform in ("darwin", "win32"):
            for mode, last in (("ok", (1, query)), ("first lost", (1, query[1:])),
                               ("stale", (1, "private old address")), ("case", (1, query.lower())),
                               ("other window", (2, query)), ("blurred", None), ("never focused", None)):
                with self.subTest(platform=platform, mode=mode), mock.patch.object(sys, "platform", platform):
                    browser = mock.Mock()
                    desktop = browser.desktop
                    base = "http://127.0.0.1:8000/"
                    page = dict(type="page", targetId="original", title="result",
                                url=base + "search?" + urlencode({"q": query}))
                    browser.cdp.return_value = {"targetInfos": [page]}
                    frames = iter([] if mode == "never focused" else [None, None, (1, ""), (1, query[:3])])
                    desktop.focused_address.side_effect = lambda: next(frames, last)

                    def wait(description, read, proc):
                        for _ in range(4):
                            value = read()
                            if value:
                                return value
                        raise RuntimeError("Timed out waiting for " + description)

                    def search():
                        address_search.check_search(browser, wait, (base, query, "result"))

                    focus = mock.call.focused_address()
                    if mode == "ok":
                        search()
                        enter = mock.call.key(36) if platform == "darwin" else mock.call.shortcut("{ENTER}")
                        self.assertEqual(desktop.method_calls, [focus] * 3 + [mock.call.text(query), focus, focus, enter])
                        browser.check.assert_called_once()
                    else:
                        with self.assertRaisesRegex(RuntimeError, r"stage=.*focused=.*length=") as error:
                            search()
                        self.assertNotIn("private old address", str(error.exception))
                        self.assertNotIn(query, str(error.exception))
                        desktop.key.assert_not_called()
                        desktop.shortcut.assert_not_called()
                        browser.check.assert_not_called()
                        if mode == "never focused":
                            desktop.text.assert_not_called()
                        else:
                            desktop.text.assert_called_once_with(query)
                    browser.click.assert_called_once_with("Address Bar")

    def test_receipt_is_final_before_typing_and_stale_input_never_submits(self):
        browser = mock.Mock(proc=None)
        desktop = browser.desktop
        desktop.focused_address.side_effect = [(7, ""), (7, "Fresh")]
        address_search.submit_address(browser, profiles.until, "Fresh", before_input=desktop.finish)
        self.assertEqual(desktop.method_calls[:4], [mock.call.focused_address(), mock.call.finish(),
                                                   mock.call.text("Fresh"), mock.call.focused_address()])
        desktop.reset_mock()
        desktop.focused_address.side_effect = [(7, "Fresh")]
        with self.assertRaisesRegex(RuntimeError, "stage=focus"):
            address_search.submit_address(browser, profiles.until, "Fresh")
        self.assertEqual(desktop.method_calls, [mock.call.focused_address()])

    def test_ax_uses_the_newly_focused_overlay_not_the_tab_window(self):
        with mock.patch.dict(sys.modules, ApplicationServices=mock.Mock(), Quartz=mock.Mock()):
            import mac
        desktop = mac.DesktopInput.__new__(mac.DesktopInput)
        desktop.app = "app"
        tree = {
            "app": dict(AXFrontmost=True, AXFocusedWindow="overlay", AXWindows=["tab", "overlay"]),
            "tab": dict(AXChildren=["wrong"]),
            "overlay": dict(AXChildren=["button", "field", "web"]),
            "web": dict(AXRole="AXWebArea", AXChildren=["wrong"]),
            "wrong": dict(AXRole="AXTextField", AXTitle="Address Bar", AXFocused=True, AXValue="wrong"),
            "button": dict(AXRole="AXButton", AXTitle="Address Bar", AXFocused=True),
            "field": dict(AXRole="AXTextField", AXDescription="Address Bar", AXFocused=False, AXValue="Ab9"),
        }
        with mock.patch.object(mac, "attr", lambda node, key: tree[node].get(key)):
            self.assertEqual(desktop.find("Address Bar", roots=[]), [])
            self.assertEqual(desktop.find("Address Bar", roots=["overlay"], role="AXButton"), ["button"])
            self.assertIsNone(desktop.focused_address())
            tree["field"]["AXFocused"] = True
            self.assertEqual(desktop.focused_address(), ("overlay", "Ab9"))
            tree["app"]["AXFrontmost"] = False
            self.assertIsNone(desktop.focused_address())

    def test_uia_requires_keyboard_focus_in_foreground(self):
        import ctypes
        import _ctypes
        gui = mock.Mock()
        with mock.patch.object(ctypes, "windll", mock.Mock(), create=True), mock.patch.object(
                _ctypes, "COMError", OSError, create=True), mock.patch.dict(
                "sys.modules", pywinauto=mock.Mock(), win32gui=gui, win32process=mock.Mock()):
            import windows
        desktop = windows.DesktopInput.__new__(windows.DesktopInput)
        root, other, field = mock.Mock(handle=21), mock.Mock(handle=31), mock.Mock()
        desktop.roots = lambda: [other, root]
        other.descendants.return_value = []
        gui.GetForegroundWindow.return_value = 2
        gui.IsChild.side_effect = lambda parent, child: (parent, child) == (2, 21)
        root.descendants.return_value = [field]
        field.rectangle.return_value.width.return_value = 20
        field.rectangle.return_value.height.return_value = 20
        field.iface_value.CurrentValue = "url"
        field.element_info.element.CurrentHasKeyboardFocus = False
        self.assertIsNone(desktop.focused_address())
        field.element_info.element.CurrentHasKeyboardFocus = True
        self.assertEqual(desktop.focused_address(), (2, "url"))
        root.descendants.assert_called_with(title="Address Bar", control_type="Edit")
        other.descendants.assert_not_called()
        sidebar, button, menu = mock.Mock(), mock.Mock(), mock.Mock()
        sidebar.descendants.return_value = [button, menu]
        button.element_info.control_type = "Button"
        menu.element_info.control_type = "MenuItem"
        button.rectangle.return_value.width.return_value = 20
        button.rectangle.return_value.height.return_value = 20
        self.assertEqual(desktop.find("Space MorningSpace", within=sidebar, buttons_only=True), [button])
        sidebar.descendants.assert_called_once_with(title="Space MorningSpace")
        other.descendants.assert_not_called()
        gui.GetForegroundWindow.side_effect = [2, 3]
        self.assertIsNone(desktop.focused_address())

    def test_shutdown_while_a_preconnection_is_idle(self):
        accepted = Event()
        handler = address_search.BaseHTTPRequestHandler
        handle = handler.handle

        def signal_and_read(request):
            accepted.set()
            handle(request)

        with mock.patch.object(handler, "handle", signal_and_read), ThreadPoolExecutor(1) as worker:
            with ExitStack() as provider:
                base, _, _ = provider.enter_context(address_search.search_provider())
                url = urlsplit(base)
                with socket.create_connection((url.hostname, url.port), timeout=5):
                    self.assertTrue(accepted.wait(5))
                    worker.submit(provider.close).result(timeout=5)


class SettingsPagesTest(unittest.TestCase):
    pages = {"Open History": "history", "Open Downloads": "downloads", "Open Bookmarks": "bookmarks",
             "Open Passwords & Privacy in Chromium Settings": "settings", "Close Settings": None}

    def exercise(self, platform, fault=None, inject=None):
        original = dict(type="page", targetId="original", url="http://127.0.0.1/", title="Original")
        tabs = [original]
        closed, clicked, events = [], [], []
        desktop = mock.Mock()
        visible = False
        armed = False
        delayed = False

        def emit(label):
            with (browser.profile / "native-actions.tsv").open("a") as log:
                if self.pages[label]:
                    print("overlay\tdirect\texecuteCommand", file=log)
                print("overlay\tdirect\toverlayClose", file=log)

        def cdp(method, **args):
            nonlocal armed, delayed
            if method == "Target.getTargets":
                return {"targetInfos": tabs}
            if method == "Browser.getWindowForTarget":
                # The last preflight response can race with a previous overlay action.
                if armed:
                    armed = False
                    emit(inject)
                    events.append("preflight write")
                    delayed = fault == "late effect"
                return {"windowId": 2 if fault == "window" and args["targetId"] != "original" else 1}
            if method == "Target.attachToTarget":
                return {"sessionId": args["targetId"]}
            if method == "Runtime.evaluate":
                host = args["session"]
                return {"result": {"value": False if fault == "incomplete" else "chrome://" + host}}
            if method == "Target.closeTarget":
                self.assertNotEqual(args["targetId"], "original")
                closed.append(args["targetId"])
                tabs.remove(next(t for t in tabs if t["targetId"] == args["targetId"]))
                return {}
            self.fail(method)

        def find(label):
            if not visible and label in ("Close Settings", "Filter Settings"):
                return [1] if fault == label else []
            if fault == "early" and label == "Open History":
                tabs.append(dict(original, targetId="early", url="chrome://history/"))
            item = mock.Mock()
            item.element_info.control_type = "Button"

            def title():
                nonlocal armed
                armed = label == inject
                return label

            item.window_text.side_effect = title
            item.label = label
            return [item, item] if fault == "duplicate" and label == "Open History" else [item]

        def show():
            nonlocal visible
            visible = True

        def effect(label):
            nonlocal visible
            visible = False
            host = self.pages[label]
            if host or fault == "close opened":
                dest = "downloads" if fault == "wrong" else host
                tabs.append(dict(original, targetId=dest, url=f"chrome://{dest}/"))
            if fault == "extra":
                tabs.append(dict(original, targetId="extra"))
            if fault == "replaced":
                original["url"] = "about:blank"

        def click(item):
            label = item.label
            if label == "Zan Menu":
                return
            if label == "Settings":
                return show()
            clicked.append(label)
            if label == inject:
                events.append("click")
                if fault == "late effect":
                    return
                events.append("click effect")
            else:
                emit(label)
            effect(label)

        def wait(label, get, proc):
            nonlocal delayed
            if delayed:
                delayed = False
                events.append("late effect")
                effect(inject)
            value = get()
            if not value:
                raise TimeoutError(label)
            return value

        def attr(item, key):
            return item.window_text() if key == "AXTitle" else "AXButton" if key == "AXRole" else ""

        desktop.find.side_effect = find
        desktop.settings.side_effect = show
        desktop.click.side_effect = click
        desktop.field_value.return_value = "Chromium"
        with TemporaryDirectory() as directory, mock.patch.object(sys, "platform", platform), \
                mock.patch.dict(sys.modules, mac=mock.Mock(attr=attr)), \
                mock.patch.dict(os.environ, ZAN_REQUIRE_ACTION_TRACE="1"), \
                mock.patch.multiple(profiles, TRACE=profiles.ActionTrace(), until=wait):
            browser = profiles.Browser(None, Path(directory), None, desktop, "Original")
            browser.cdp = cdp
            browser.check = mock.Mock()
            if inject:
                methods = "executeCommand,overlayClose" if self.pages[inject] else "overlayClose"
                with self.assertRaisesRegex(TimeoutError, f"^overlay emitted {methods} after {inject}$"):
                    profiles.app_menu.check_pages(browser, wait, settings=True)
                self.assertEqual(events, ["preflight write", "click", fault])
                self.assertEqual(clicked[-1], inject)
                return
            profiles.app_menu.check_pages(browser, wait, settings=True)
            profiles.TRACE.finish()
            self.assertEqual({row[0] for row in profiles.TRACE.observed},
                             {"case_chromium_" + (host or "close") for host in self.pages.values()})
        self.assertEqual(closed, ["history", "downloads", "bookmarks", "settings"])
        self.assertEqual([c.args[1] for c in desktop.fill.call_args_list], ["Chromium"] * 5)
        self.assertEqual(clicked, list(self.pages))

    def test_each_settings_row_and_close(self):
        for platform in ("darwin", "win32"):
            self.exercise(platform)

    def test_preflight_write_cannot_supply_the_click_receipt(self):
        for platform in ("darwin", "win32"):
            for fault in ("late effect", "click effect"):
                for label in self.pages:
                    with self.subTest(platform=platform, fault=fault, label=label):
                        self.exercise(platform, fault, label)

    def test_reject_wrong_settings_outcomes(self):
        for fault, reason in [("early", "tab set"), ("wrong", "browser page"), ("window", "different window"),
                              ("incomplete", "committed document"), ("replaced", "original page"),
                              ("extra", "unrelated tabs"), ("close opened", "tab set"),
                              ("duplicate", "Ambiguous visible native control"),
                              ("Filter Settings", "dismissed Settings"), ("Close Settings", "dismissed Settings")]:
            with self.subTest(fault=fault), self.assertRaisesRegex((TimeoutError, AssertionError, RuntimeError), reason):
                self.exercise("darwin", fault)


class HandoffTest(unittest.TestCase):
    def setUp(self):
        self.browser = mock.Mock(proc=None)
        self.browser.profile_id.side_effect = {"HandoffHome": "Default", profiles.NAME: "P2"}.__getitem__
        self.browser.desktop.field_value.side_effect = lambda field: field
        self.current = {"Save Rename Profile Home": [1], "Rename Profile": ["Home"]}
        self.previous = "Save Rename Profile " + profiles.NAME

    def transfer(self, *frames):
        # Advance the native tree only when the runner waits for the next observation.
        frame = iter(frames)
        state = next(frame)
        self.browser.desktop.find.side_effect = lambda label: state.get(label, [])
        with mock.patch.object(profiles, "time") as clock:
            clock.monotonic.side_effect = [0] + list(range(len(frames))) + [16]

            def advance(_seconds):
                nonlocal state
                state = next(frame, state)

            clock.sleep.side_effect = advance
            name = profiles.switch_rename_editor(self.browser, "Home", "P2")
            self.assertEqual(clock.sleep.call_count, len(frames) - 1)
            return name

    def test_old_row_releases_the_editor_before_save(self):
        old = {self.previous: [1], "Rename Profile": ["Unsaved draft"]}
        self.assertEqual(self.transfer(old, {}, self.current), "HandoffHome")
        self.browser.click.assert_called_with("Save Rename Profile Home")
        self.assertEqual(self.browser.profile_id.call_args_list, [mock.call("HandoffHome"), mock.call(profiles.NAME)])

    def test_stale_or_ambiguous_controls_never_save(self):
        for bad in ({self.previous: [1]}, {"Save Rename Profile Home": [1, 2]},
                    {"Rename Profile": ["Home", "Unsaved draft"]}, {"Rename Profile": ["Unsaved draft"]}):
            with self.subTest(bad=bad), self.assertRaisesRegex(RuntimeError, "Timed out waiting for one rename editor"):
                self.transfer({**self.current, **bad})
        self.assertNotIn(mock.call("Save Rename Profile Home"), self.browser.click.call_args_list)
        self.browser.profile_id.assert_not_called()


if __name__ == "__main__":
    unittest.main()
