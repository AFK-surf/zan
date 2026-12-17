"""Mock host counterexamples for the real-browser layout checks."""
from pathlib import Path
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import layout
with mock.patch.dict(sys.modules, {"psutil": mock.Mock(), "websocket": mock.Mock(),
                                   "ApplicationServices": mock.Mock(), "Quartz": mock.Mock()}):
    import profiles
    import mac


def until(description, observe, proc):
    for _ in range(3):
        value = observe()
        if value:
            return value
    raise AssertionError(description)


class FullscreenExitTest(unittest.TestCase):
    def setUp(self):
        self.desktop = object.__new__(mac.DesktopInput)
        self.desktop.app, self.desktop.pid = "app", 12
        self.desktop.click = mock.Mock()
        self.desktop.find = mock.Mock(return_value=[])
        self.tree = {
            "app": dict(AXFrontmost=True, AXMainWindow="main", AXFocusedWindow="main", AXMenuBar="bar"),
            "main": dict(AXFullScreen=True), "other": dict(AXFullScreen=True),
            "bar": dict(AXChildren=["view"]),
            "view": dict(AXRole="AXMenuBarItem", AXTitle="View", AXEnabled=True, AXChildren=["menu"]),
            "menu": dict(AXRole="AXMenu", AXChildren=["exit", "alternate"]),
            "exit": dict(AXRole="AXMenuItem", AXTitle="Exit Full Screen", AXEnabled=True),
            "alternate": dict(AXRole="AXMenuItem", AXTitle="Exit Full Screen", AXEnabled=True, AXHidden=True),
        }
        self.rect = dict(windowState="fullscreen", top=1, width=1024, height=767)
        self.tick = 0

    def run_exit(self, update=lambda tick: None, foreign=None, *, restored=False):
        def observe(description, predicate, proc):
            for _ in range(10):
                self.tick += 1
                update(self.tick)
                if predicate():
                    return
            raise RuntimeError("Timed out: " + description)

        def pid(node, _):
            return 0, 7 if node == foreign else self.tree[node].get("pid", 12)

        with mock.patch.object(mac, "attr", lambda node, key: self.tree[node].get(key)), \
                mock.patch.object(mac.AX, "AXUIElementGetPid", pid), \
                mock.patch.object(layout, "time") as clock, mock.patch("builtins.print"):
            clock.monotonic.side_effect = lambda: self.tick * .25
            if restored:
                self.desktop.restored_settings(mock.Mock(), observe, "main", self.rect.copy, "normal")
            else:
                self.desktop.exit_fullscreen(mock.Mock(), observe, "main", self.rect.copy)

    def restored_window(self):
        self.rect.update(windowState="normal", top=25, width=1000, height=684)
        self.tree["main"]["AXFullScreen"] = False
        self.tree["bar"]["AXChildren"].append("appMenu")
        self.tree["appMenu"] = dict(AXRole="AXMenuBarItem", AXEnabled=True, AXChildren=["commands"])
        self.tree["commands"] = dict(AXRole="AXMenu", AXChildren=["settings"])
        self.tree["settings"] = dict(AXRole="AXMenuItem", AXTitle="Settings…", AXEnabled=True)
        self.tree["replacement"] = self.tree["settings"].copy()

    def test_restored_settings_wait_for_focus_ax_exit_and_stable_bounds(self):
        self.restored_window()
        presses = []
        self.desktop.click.side_effect = lambda node: presses.append((node, self.tick))

        def update(tick):
            self.tree["main"]["AXFullScreen"] = tick < 4
            self.tree["app"]["AXFocusedWindow"] = "other" if tick == 5 else "main"
            if tick == 7:
                self.rect.update(top=37, height=672)

        self.run_exit(update, restored=True)
        # The mock advances one tick for the first visibility check after the menu opens.
        self.assertEqual(presses, [("appMenu", 9), ("settings", 10)])

    def test_restored_settings_require_original_window_and_one_owned_enabled_item(self):
        self.restored_window()
        for node, change in (("app", dict(AXFrontmost=False)), ("app", dict(AXMainWindow="other")),
                             ("app", dict(AXFocusedWindow="other")), ("main", dict(AXFullScreen=None)),
                             ("main", dict(AXFullScreen=True)), ("settings", dict(AXEnabled=False)),
                             ("commands", dict(AXChildren=["settings", "replacement"]))):
            with self.subTest(node=node, change=change), mock.patch.dict(self.tree[node], change):
                with self.assertRaises(RuntimeError):
                    self.run_exit(restored=True)
                self.desktop.click.assert_not_called()
        for foreign in ("main", "appMenu", "settings"):
            with self.subTest(foreign=foreign), self.assertRaises(RuntimeError):
                self.run_exit(foreign=foreign, restored=True)
            self.desktop.click.assert_not_called()

    def test_restored_settings_reject_wrong_state_empty_or_moving_bounds(self):
        self.restored_window()
        for update in (dict(windowState="fullscreen"), dict(width=0), dict(height=0)):
            with mock.patch.dict(self.rect, update), self.assertRaises(RuntimeError):
                self.run_exit(restored=True)
        with self.assertRaises(RuntimeError):
            self.run_exit(lambda tick: self.rect.update(top=tick), restored=True)
        self.desktop.click.assert_not_called()

    def test_restored_settings_distinguish_empty_from_unavailable_visible_children(self):
        self.restored_window()
        for visible in ([], ["other"], ["settings"], None):
            with self.subTest(visible=visible):
                self.desktop.click.reset_mock()
                self.tree["commands"]["AXVisibleChildren"] = visible
                if visible is None or "settings" in visible:
                    self.run_exit(restored=True)
                    self.assertEqual(self.desktop.click.call_args_list, [mock.call("appMenu"), mock.call("settings")])
                else:
                    with self.assertRaisesRegex(RuntimeError, "visible Settings"):
                        self.run_exit(restored=True)
                    self.desktop.click.assert_called_once_with("appMenu")

    def test_restored_settings_wait_for_visibility_without_reopening_the_menu(self):
        self.restored_window()
        self.tree["commands"]["AXVisibleChildren"] = []
        presses = []
        self.desktop.click.side_effect = lambda node: presses.append((node, self.tick))

        def update(tick):
            if tick == 6:
                self.tree["commands"]["AXVisibleChildren"] = ["settings"]

        self.run_exit(update, restored=True)
        self.assertEqual(presses, [("appMenu", 3), ("settings", 6)])

    def test_restored_settings_refuse_focus_loss_while_waiting_for_visibility(self):
        self.restored_window()
        self.tree["commands"]["AXVisibleChildren"] = []

        def update(tick):
            if tick == 5:
                self.tree["app"]["AXFocusedWindow"] = "other"
                self.tree["commands"]["AXVisibleChildren"] = ["settings"]

        with self.assertRaisesRegex(RuntimeError, "original window"):
            self.run_exit(update, restored=True)
        self.desktop.click.assert_called_once_with("appMenu")

    def test_restored_settings_never_press_after_focus_or_menu_changes(self):
        self.restored_window()
        for node, change in (("app", dict(AXFocusedWindow="other")), ("settings", dict(AXEnabled=False)),
                             ("settings", dict(pid=7)), ("appMenu", dict(pid=7)), ("main", dict(pid=7)),
                             ("commands", dict(AXChildren=["replacement"])),
                             ("commands", dict(AXChildren=["settings", "replacement"]))):
            with self.subTest(node=node, change=change), mock.patch.dict(self.tree[node]):
                self.desktop.click.reset_mock()
                self.desktop.click.side_effect = lambda top: self.tree[node].update(change)
                with self.assertRaises(RuntimeError):
                    self.run_exit(restored=True)
                self.desktop.click.assert_called_once_with("appMenu")

    def test_waits_for_overlay_focus_geometry_and_dynamic_title_then_presses_once(self):
        self.desktop.find.side_effect = lambda label: (self.tick == 1 and label == "Filter Settings"
                                                      or self.tick == 2 and label == "Close Settings")
        self.tree["exit"]["AXTitle"] = "Enter Full Screen"
        presses = []
        self.desktop.click.side_effect = lambda node: presses.append((node, self.tick))

        def update(tick):
            self.tree["app"]["AXFocusedWindow"] = "other" if tick == 3 else "main"
            self.rect["height"] = 721 if tick == 4 else 767
            if tick == 9:
                self.tree["exit"]["AXTitle"] = "Exit Full Screen"

        self.run_exit(update)
        self.assertEqual(presses, [("view", 7), ("exit", 11)])

    def test_view_menu_can_change_the_stable_fullscreen_bounds(self):
        presses = []
        self.desktop.click.side_effect = lambda node: presses.append((node, self.tick))

        def update(tick):
            if tick == 5:
                self.rect.update(top=47, height=721)

        self.run_exit(update)
        self.assertEqual(presses, [("view", 3), ("exit", 7)])

    def test_moving_bounds_under_view_never_press_exit(self):
        def update(tick):
            if self.desktop.click.called:
                self.rect.update(top=tick, height=768 - tick)

        with self.assertRaisesRegex(RuntimeError, "Exit Full Screen"):
            self.run_exit(update)
        self.desktop.click.assert_called_once_with("view")

    def test_never_opens_view_for_missing_focus_or_another_window(self):
        for change in (dict(AXFrontmost=False), dict(AXFocusedWindow=None),
                       dict(AXFocusedWindow="other", AXMainWindow="other")):
            with self.subTest(change=change), mock.patch.dict(self.tree["app"], change):
                with self.assertRaisesRegex(RuntimeError, "original fullscreen window"):
                    self.run_exit()
                self.desktop.click.assert_not_called()

    def test_missing_duplicate_hidden_disabled_or_foreign_exit_is_not_pressed(self):
        for node, changes, foreign in (
                ("menu", {"AXChildren": []}, None), ("alternate", {"AXHidden": False}, None),
                ("menu", {"AXVisibleChildren": ["alternate"]}, None), ("exit", {"AXEnabled": False}, None),
                ("exit", {"AXRole": "AXMenu"}, None), ("exit", {}, "exit"), ("view", {}, "view")):
            with self.subTest(node=node, changes=changes, foreign=foreign), mock.patch.dict(self.tree[node], changes):
                self.desktop.click.reset_mock()
                with self.assertRaises(RuntimeError):
                    self.run_exit(foreign=foreign)
                self.assertEqual(self.desktop.click.call_args_list, [] if foreign == "view" else [mock.call("view")])

    def test_focus_lost_after_view_opened_blocks_exit(self):
        self.desktop.click.side_effect = lambda node: self.tree["app"].update(AXFrontmost=False)
        with self.assertRaisesRegex(RuntimeError, "Exit Full Screen"):
            self.run_exit()
        self.desktop.click.assert_called_once_with("view")


class LayoutTest(unittest.TestCase):
    def test_mac_native_address_requires_matching_role_label_and_visible_size(self):
        desktop = object.__new__(mac.DesktopInput)
        desktop.app = "app"
        tree = {"app": dict(AXWindows=["window"]), "window": dict(AXChildren=["control"])}
        toolbar, field = "Top Address Toolbar", "Address and search bar"
        with mock.patch.object(mac, "attr", lambda node, key: tree[node].get(key)), \
                mock.patch.object(mac.AX, "AXValueGetValue", lambda size, *_: (True, size)):
            for role, label, expected in (
                    ("AXToolbar", toolbar, True), ("AXTextField", field, True), ("AXComboBox", field, True),
                    ("AXButton", toolbar + ": Shown", False), ("AXButton", toolbar + ": Hidden", False),
                    ("AXStaticText", toolbar, False), ("AXToolbar", toolbar + ": Shown", False),
                    ("AXButton", "Address Bar", False), ("AXTextField", toolbar, False)):
                with self.subTest(role=role, label=label):
                    key = "AXDescription" if role == "AXToolbar" else "AXTitle"
                    control = tree["control"] = dict(AXRole=role, AXSize=mock.Mock(width=100, height=32))
                    control[key] = label
                    self.assertIs(desktop.native_address_visible(), expected)
                    if expected:
                        for change in (dict(AXHidden=True), dict(AXSize=None), dict(AXSize=mock.Mock(width=0, height=32)),
                                       dict(AXSize=mock.Mock(width=100, height=0))):
                            with mock.patch.dict(control, change):
                                self.assertFalse(desktop.native_address_visible())

    def test_hidden_toolbar_waits_for_settings_to_close_and_sidebar_address_to_return(self):
        browser = mock.Mock()
        labels = {"Address Bar Host", "Close Settings"}
        browser.desktop.find.side_effect = lambda label: [1] if label in labels else []
        browser.desktop.sidebar_buttons.return_value = []  # A member window has focus.
        browser.desktop.native_address_visible.return_value = False
        with mock.patch.object(layout, "wait_stable") as stable:
            layout.native_toolbar(browser, until, False)
        observe = stable.call_args.args[-1]
        self.assertIsNone(observe())
        labels = {"Address Bar"}  # The GPU toolbar can supply this label on its own.
        self.assertIsNone(observe())
        labels.add("Address Bar Host")
        self.assertTrue(observe())
        browser.desktop.sidebar_buttons.assert_not_called()
        browser.desktop.native_address_visible.return_value = True
        self.assertIsNone(observe())

    def test_filter_only_the_requested_settings_section(self):
        browser = mock.Mock()
        profiles.Browser.settings(browser)
        self.assertEqual(browser.method_calls, [mock.call.open_settings(), mock.call.fill("Filter Settings", "Profiles"),
                                                mock.call.control("New Profile Name")])
        browser.reset_mock()
        layout.open_layout(browser)
        self.assertEqual(browser.method_calls, [mock.call.open_settings(), mock.call.fill("Filter Settings", "Toolbar")])

    def test_member_settings_open_only_for_the_next_action(self):
        launches = [mock.MagicMock() for _ in range(3)]
        a, b, route = [launch.__enter__.return_value for launch in launches]
        route.desktop.find.side_effect = lambda label: [1] if label == "Filter Settings" else []
        switches = iter([True, False, True, True, False])

        def value(browser, until, label, on, off, expected=None):
            return next(switches) if expected is None else expected

        with mock.patch.object(profiles, "catalog", return_value={"Default": {"name": "Home"}}), \
                mock.patch.object(profiles, "case_create", return_value="Profile 1"), \
                mock.patch.object(profiles, "check_active_profile_path"), mock.patch.object(profiles, "check_member_pages"), \
                mock.patch.object(layout, "probe_target"), mock.patch.object(layout, "switch_value", value), \
                mock.patch.object(layout, "wait_stable") as stable:
            profiles.member_case(mock.Mock(side_effect=launches), "profile", until)
        self.assertEqual(stable.call_count, 6)
        close = mock.call.click("Close Settings")
        toolbar = mock.call.fill("Filter Settings", "Toolbar")
        self.assertEqual(a.method_calls, [mock.call.settings(), toolbar, close, mock.call.open_settings(), toolbar, close])
        self.assertEqual(b.method_calls, [mock.call.open_settings(), toolbar, close])
        actions = [c for c in route.method_calls if c[0] in ("settings", "open_settings", "fill", "click")]
        self.assertEqual(actions, [
            mock.call.open_settings(), toolbar, close,
            mock.call.settings(), mock.call.click("Switch to Profile BrowserProfile"), toolbar, close,
            mock.call.settings(), mock.call.click("Switch to Profile Home"), toolbar, close,
        ])

    def test_fullscreen_opens_hover_only_on_windows_and_leaves_settings_closed(self):
        for platform in ("win32", "darwin"):
            start = mock.MagicMock()
            browser = start.return_value.__enter__.return_value
            browser.cdp.return_value = {"bounds": {"windowState": "normal"}}
            def value(browser, until, label, on, off, expected=None):
                return label == layout.TOOLBAR if expected is None else expected

            with mock.patch.object(sys, "platform", platform), mock.patch.object(layout, "probe_target"), \
                    mock.patch.object(layout, "switch_value", value), mock.patch.object(layout, "wait_stable") as stable:
                layout.fullscreen_case(start, "profile", until)
            # On macOS restored_settings waits for AX and CDP together.
            self.assertEqual(stable.call_count, 4 if platform == "win32" else 3)
            actions = [c for c in browser.mock_calls if c[0] in (
                "settings", "open_settings", "fill", "click", "desktop.fullscreen", "desktop.fullscreen_settings",
                "desktop.exit_fullscreen", "desktop.restored_settings")]
            close = mock.call.click("Close Settings")
            toolbar = mock.call.fill("Filter Settings", "Toolbar")
            windowed = [mock.call.open_settings(), toolbar, close]
            hover = [mock.call.open_settings(), toolbar, mock.call.click(layout.HOVER + "Off"), close]
            leave = (mock.call.desktop.fullscreen() if platform == "win32" else
                     mock.call.desktop.exit_fullscreen(browser, until, browser.desktop.fullscreen_settings.return_value,
                                                       mock.ANY))
            self.assertEqual(actions, windowed + (hover if platform == "win32" else []) + [
                mock.call.desktop.fullscreen(), mock.call.desktop.fullscreen_settings(browser, until),
                toolbar, mock.call.click(layout.TOOLBAR + "Shown"), close, leave,
            ] + (windowed if platform == "win32" else [
                mock.call.desktop.restored_settings(browser, until, browser.desktop.fullscreen_settings.return_value,
                                                    browser.desktop.exit_fullscreen.call_args.args[3], "normal"),
                toolbar, close]))

    def test_first_failure_skips_remaining_cases(self):
        error = RuntimeError("fullscreen failure")
        with mock.patch.object(layout, "restart_case"), mock.patch.object(
                layout, "fullscreen_case", side_effect=error), mock.patch.object(profiles, "member_case") as member:
            with self.assertRaises(RuntimeError) as caught:
                profiles.layout_cases("zan", None)
            self.assertIs(caught.exception, error)
            member.assert_not_called()

    def test_mac_menu_requires_one_enabled_entry_in_the_browser_process(self):
        desktop = object.__new__(mac.DesktopInput)
        desktop.app, desktop.pid = "browser", 12
        desktop.fullscreen_focus, desktop.click = mock.Mock(), mock.Mock()
        tree = {"browser": {"AXMenuBar": "bar"}, "bar": {"AXChildren": ["top"]},
                "top": {"AXChildren": ["menu"]}, "menu": {"AXChildren": ["entry"]},
                "entry": {"AXTitle": "Settings…", "AXEnabled": True}}
        with mock.patch.object(mac, "attr", lambda node, key: tree[node].get(key)):
            mac.AX.AXUIElementGetPid.return_value = (0, 12)
            window = mac.DesktopInput.fullscreen_settings(desktop, mock.Mock(), until)
            self.assertIs(window, desktop.fullscreen_focus.return_value)
            self.assertEqual(desktop.click.call_args_list, [mock.call("top"), mock.call("entry")])
            desktop.click.reset_mock()
            for entries, enabled, pid in (([], True, 12), (["entry"] * 2, True, 12),
                                          (["entry"], True, 9), (["entry"], False, 12)):
                tree["menu"]["AXChildren"] = entries
                tree["entry"]["AXEnabled"] = enabled
                mac.AX.AXUIElementGetPid.return_value = (0, pid)
                with self.assertRaises(RuntimeError):
                    mac.DesktopInput.fullscreen_settings(desktop, mock.Mock(), until)
                self.assertNotIn(mock.call("entry"), desktop.click.call_args_list)

    def test_restart_uses_a_distinct_launch_title(self):
        start = mock.MagicMock()
        bounds = {"width": 1000, "height": 640, "windowState": "normal"}
        with mock.patch.object(layout, "change", return_value=(True, False, 600, bounds)), mock.patch.object(
                layout, "verify_disk") as disk, mock.patch.object(layout, "verify_restart") as verify:
            layout.restart_case(start, "profile", until)
        self.assertEqual(start.call_args_list, [mock.call(), mock.call(title="Layout restart probe")])
        disk.assert_called_once_with("profile", True, False, until)
        verify.assert_called_once_with(start.return_value.__enter__.return_value, until, True, False, 600, bounds)

    def test_verify_restart_converges_and_enforces_exact_viewport_and_bounds(self):
        browser = mock.Mock()
        browser.desktop.find.side_effect = lambda label: [1] if label in (
            layout.HOVER + "On", layout.TOOLBAR + "Shown") else []
        expected_bounds = {"width": 1000, "height": 640, "windowState": "normal"}
        # First poll catches pre-relayout viewport (3px off), second converges to exact match.
        heights = iter([(("page-a", "loader-1"), 581), (("page-a", "loader-1"), 584)])
        bounds_seq = iter([expected_bounds, expected_bounds])
        with mock.patch.object(layout, "viewport", side_effect=lambda b: next(heights)), \
                mock.patch.object(layout, "window_bounds", side_effect=lambda b, t: next(bounds_seq)):
            layout.verify_restart(browser, until, True, True, 584, expected_bounds)
        browser.check.assert_called_once_with("both layout settings survived restart")

        # Persistent 3px mismatch must fail with AssertionError (never relaxed).
        def timeout_until(description, observe, proc):
            for _ in range(3):
                if observe():
                    return True
            raise RuntimeError("Timed out waiting for " + description)

        with mock.patch.object(layout, "viewport", return_value=(("page-a", "loader-1"), 581)), \
                mock.patch.object(layout, "window_bounds", return_value={"width": 1000, "height": 637}):
            with self.assertRaisesRegex(AssertionError, r"After restart viewport=581.*before shutdown viewport=584"):
                layout.verify_restart(browser, timeout_until, True, True, 584, expected_bounds)

        # Matching viewport height but mismatched outer window bounds must also fail.
        with mock.patch.object(layout, "viewport", return_value=(("page-a", "loader-1"), 584)), \
                mock.patch.object(layout, "window_bounds", return_value={"width": 1000, "height": 637}):
            with self.assertRaisesRegex(AssertionError, r"bounds=.*637"):
                layout.verify_restart(browser, timeout_until, True, True, 584, expected_bounds)

    def test_viewport_tracks_the_original_document(self):
        browser = mock.Mock(launch_title="Profile smoke")
        target, loader = "page-a", "loader-1"
        title = browser.launch_title
        url = layout.probe_url(title)

        def cdp(method, **params):
            if method == "Target.getTargets":
                return {"targetInfos": [dict(type="page", title=title, url=url, targetId=target)]}
            if method == "Target.attachToTarget":
                self.assertEqual(params["targetId"], target)
                return {"sessionId": "session"}
            if method == "Runtime.evaluate":
                return {"result": {"value": [title, url, "visible"]}}
            if method == "Page.getFrameTree":
                return {"frameTree": {"frame": {"loaderId": loader}}}
            if method == "Page.getLayoutMetrics":
                return {"cssLayoutViewport": {"clientHeight": 600}}
            self.assertEqual(method, "Target.detachFromTarget")

        browser.cdp.side_effect = cdp
        original, _ = layout.viewport(browser)
        self.assertEqual(layout.viewport(browser, original), (original, 600))
        for target, loader in (("page-b", "loader-1"), ("page-a", "loader-2")):
            with self.assertRaisesRegex(AssertionError, "Expected document"):
                layout.viewport(browser, original)
            self.assertEqual(layout.viewport(browser)[0], (target, loader))

    def test_restart_ignores_restored_pages_but_rejects_missing_or_duplicate_probe(self):
        title = "Layout restart probe"
        browser = mock.Mock(launch_title=title)
        old = dict(type="page", title="Profile smoke", url=layout.probe_url("Profile smoke"), targetId="old")
        probe = dict(type="page", title=title, url=layout.probe_url(title), targetId="new")
        history = [old, dict(old, targetId="restored")]
        for pages in (history + [probe], [probe] + history):
            browser.cdp.return_value = {"targetInfos": pages}
            self.assertEqual(layout.probe_target(browser), "new")
        for pages in (history, [probe, dict(probe, targetId="duplicate")], [dict(probe, url=old["url"])]):
            browser.cdp.return_value = {"targetInfos": pages}
            with self.assertRaises(AssertionError):
                layout.viewport(browser)

    def test_member_pages_reject_replacements_and_stale_version_tabs(self):
        browser = mock.Mock(launch_title="Route A")
        host = dict(type="page", title="Route A", url=layout.probe_url("Route A"), targetId="host")
        member = dict(type="page", title="Version", url="chrome://version/", targetId="member")
        old = dict(member, targetId="old")
        browser.cdp.return_value = {"targetInfos": [old, host, member]}
        profiles.check_member_pages(browser, "host", "member")
        for pages in ([old, host], [member, dict(host, targetId="other")], [host, member, dict(host, targetId="old")]):
            browser.cdp.return_value = {"targetInfos": pages}
            with self.assertRaises(AssertionError):
                profiles.check_member_pages(browser, "host", "member")

    def test_measurement_requires_the_same_visible_launch_document(self):
        title = "Layout restart probe"
        url = layout.probe_url(title)
        visible = [title, url, "visible"]
        for value, loader, error in ((visible, "loader-2", "reloaded"),
                                     ([title, url, "hidden"], "loader-1", "visible launch"),
                                     ([title, "data:text/html,wrong", "visible"], "loader-1", "visible launch"),
                                     (["Profile smoke", url, "visible"], "loader-1", "visible launch")):
            browser = mock.Mock(launch_title=title)
            browser.cdp.side_effect = [
                {"targetInfos": [dict(type="page", title=title, url=url, targetId="page-a")]},
                {"sessionId": "session"},
                {"result": {"value": visible}},
                {"frameTree": {"frame": {"loaderId": "loader-1"}}},
                {"cssLayoutViewport": {"clientHeight": 560}},
                {"result": {"value": value}},
                {"frameTree": {"frame": {"loaderId": loader}}},
                {},
            ]
            with self.assertRaisesRegex(AssertionError, error):
                layout.viewport(browser, ("page-a", "loader-1"))
            browser.cdp.assert_called_with("Target.detachFromTarget", sessionId="session")

    def test_restart_rejects_contradictory_switches(self):
        browser = mock.Mock()
        for duplicate in (layout.HOVER + "Off", layout.TOOLBAR + "Hidden", layout.TOOLBAR + "Shown"):
            labels = [layout.HOVER + "On", layout.TOOLBAR + "Shown", duplicate]
            browser.desktop.find.side_effect = lambda label: [item for item in labels if item == label]
            with self.assertRaisesRegex(AssertionError, "exactly one"):
                layout.verify_restart(browser, until, True, True, 600)

    def test_toolbar_waits_for_one_matching_switch(self):
        browser = mock.Mock()
        browser.desktop.find.side_effect = [[], [1], [1], [1], [1], []]
        layout.toolbar(browser, until, True)
        self.assertEqual(browser.desktop.find.call_count, 6)


class FavoritesDismissSettingsTest(unittest.TestCase):
    def test_already_closed_does_not_press_or_wait_for_button(self):
        import favorites

        browser = mock.Mock()
        browser.desktop.find.return_value = []
        favorites.dismiss_settings(browser, until)
        browser.control.assert_not_called()
        browser.desktop.click.assert_not_called()

    def test_toctou_stale_button_succeeds_when_overlay_close_finished(self):
        import favorites

        button = mock.Mock()
        button.iface_invoke.Invoke.side_effect = RuntimeError("UIA_E_ELEMENTNOTAVAILABLE")
        browser = mock.Mock()
        browser.desktop.click.side_effect = RuntimeError("Native AXPress failed: -25212")
        # First find("Close Settings") sees the button; by the time until polls, Settings is gone.
        finds = iter([[button], [], []])
        browser.desktop.find.side_effect = lambda label: next(finds, [])
        for platform in ("win32", "darwin"):
            finds = iter([[button], [], []])
            with self.subTest(platform=platform), mock.patch.object(sys, "platform", platform):
                favorites.dismiss_settings(browser, until)
                browser.control.assert_not_called()

    def test_press_failure_re_raises_when_settings_stays_open(self):
        import favorites

        button = mock.Mock()
        error = RuntimeError("unexpected invoke failure")
        button.iface_invoke.Invoke.side_effect = error
        browser = mock.Mock()
        browser.desktop.find.side_effect = lambda label: [button] if label == "Close Settings" else []
        with mock.patch.object(sys, "platform", "win32"), self.assertRaises(RuntimeError) as caught:
            favorites.dismiss_settings(browser, until)
        self.assertIs(caught.exception, error)


class DragRowAndFocusTest(unittest.TestCase):
    def test_case_drag_before_waits_for_row2_commit_and_focus_without_nested_control_timeout(self):
        browser = mock.Mock()
        row1_url = layout.probe_url("Row 1")
        row2_url = layout.probe_url("Row 2")
        targets_seq = iter([
            {"targetInfos": [{"type": "page", "targetId": "t1", "title": "Row 1", "url": row1_url}]},
            {"targetInfos": [{"type": "page", "targetId": "t1", "title": "Row 1", "url": row1_url},
                             {"type": "page", "targetId": "t2", "title": "", "url": "about:blank"}]},
            {"targetInfos": [{"type": "page", "targetId": "t1", "title": "Row 1", "url": row1_url},
                             {"type": "page", "targetId": "t2", "title": "Row 2", "url": row2_url}]},
        ])

        def cdp(method, **params):
            if method == "Target.getTargets":
                return next(targets_seq)
            if method == "Target.createTarget":
                return {"targetId": "t2"}
            if method == "Target.attachToTarget":
                return {"sessionId": "s1"}
            if method == "Runtime.evaluate":
                return {"result": {"value": False}}
            return {}

        browser.cdp.side_effect = cdp
        focused = {"ready": False}
        dragged = {"done": False}

        def focus():
            focused["ready"] = True
            return True

        browser.desktop.focus.side_effect = focus
        browser.desktop.find.return_value = []
        browser.desktop.sidebar_buttons.side_effect = lambda label: [label] if focused["ready"] else []

        def row_point(node, fraction=.5):
            if dragged["done"]:
                return (40, 100) if node == "Row 2" else (40, 140)
            return (40, 140) if node == "Row 2" else (40, 100)

        browser.desktop.row_point.side_effect = row_point
        browser.control.side_effect = lambda label, sidebar=False: label

        def drag(start, end, **kwargs):
            dragged["done"] = True
            return (1, 2)

        browser.desktop.drag.side_effect = drag

        def fast_until(description, observe, proc=None, seconds=15):
            for _ in range(10):
                val = observe()
                if val:
                    return val
            raise RuntimeError("Timed out waiting for " + description)

        with mock.patch.object(profiles, "until", fast_until), \
                mock.patch.object(profiles.TRACE, "input", return_value=profiles.nullcontext()), \
                mock.patch.object(profiles.TRACE, "finish"), \
                mock.patch.object(profiles.frame_intervals, "boundary", return_value=(3, 4)):
            profiles.case_drag_before(browser)

        self.assertTrue(dragged["done"])
        browser.desktop.focus.assert_called()

    def test_mac_focus_activates_app_when_not_frontmost(self):
        desktop = object.__new__(mac.DesktopInput)
        desktop.app, desktop.pid = "app", 42
        tree = {"app": dict(AXFrontmost=False, AXFocusedWindow=None, AXWindows=["win"])}
        fake_app = mock.Mock()
        fake_ns_running = mock.Mock()
        fake_ns_running.runningApplicationWithProcessIdentifier_.return_value = fake_app

        def activate(opts):
            tree["app"]["AXFrontmost"] = True
            tree["app"]["AXFocusedWindow"] = "win"

        fake_app.activateWithOptions_.side_effect = activate
        fake_appkit = mock.Mock(NSRunningApplication=fake_ns_running, NSApplicationActivateIgnoringOtherApps=2)
        with mock.patch.dict(sys.modules, {"AppKit": fake_appkit}), \
                mock.patch.object(mac, "attr", lambda node, key: tree[node].get(key)), \
                mock.patch.object(mac.AX, "AXUIElementSetAttributeValue") as set_attr, \
                mock.patch.object(mac.AX, "AXUIElementPerformAction") as perform:
            self.assertTrue(desktop.focus())
        fake_app.activateWithOptions_.assert_called_once_with(2)
        set_attr.assert_called_once_with("app", "AXFrontmost", True)
        perform.assert_called_once_with("win", "AXRaise")


if __name__ == "__main__":
    unittest.main()
