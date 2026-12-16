"""Mock host checks for the standalone native multi-selection probe."""
from contextlib import contextmanager
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, call, patch

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import multiselect as m
from layout import probe_url


def until(description, observe, proc):
    for _ in range(6):
        value = observe()
        if value:
            return value
    raise RuntimeError(description)


class Fixture:
    proc = None

    def __init__(self, fault=""):
        self.desktop = self
        self.fault = fault
        self.order = [m.TITLES[i] for i in (2, 4, 0, 3, 1)]
        self.ids = {m.TITLES[0]: "0"}
        self.points = {name: (50, 30 * i) for i, name in enumerate(self.order, 1)}
        self.points["action"] = (320, 215)
        self.clicks, self.menu, self.done = [], False, False
        self.owner = "popup"
        self.menu_waits = 0
        self.menu_reads = []
        self.menu_checks = []
        self.survivor_samples = 0
        self.final_read = False
        self.armed = False
        self.detached = False

    def cdp(self, method, **kw):
        if method == "Target.createTarget":
            name = next(n for n in m.TITLES if probe_url(n) == kw["url"])
            self.ids[name] = str(m.TITLES.index(name))
            return {"targetId": self.ids[name]}
        if method == "Target.getTargets":
            pages = [dict(type="page", title=n, url=probe_url(n), targetId=i) for n, i in self.ids.items()]
            if (self.fault == "launch URL" and len(pages) == 1
                    or self.fault == "fixture URL" and len(pages) == 5
                    or self.fault == "survivor URL" and len(pages) == 2):
                pages[-1]["url"] = "about:blank"
            return {"targetInfos": pages}
        if method == "Target.attachToTarget":
            assert kw["targetId"] == self.ids[self.order[0]]
            return {"sessionId": "observed"}
        if method == "Target.detachFromTarget":
            self.detached = True
            return {}
        if method == "Runtime.evaluate":
            assert kw["session"] == "observed"
            expr = kw["expression"]
            if "addEventListener" in expr:
                self.armed = True
            if expr.startswith("["):
                assert self.armed
                if self.menu and self.menu_reads:
                    self.menu_checks.append(self.owner)
                    if self.fault == "handoff":
                        self.owner = "popup"
                    elif self.fault == "lost focus":
                        self.owner = None
                    elif self.fault == "wrong window":
                        self.owner = "sibling"
                if len(self.clicks) == 5:
                    self.final_read = True
                hidden = int(self.fault == "transient" and len(self.clicks) >= 2)
                active = "hidden" if self.fault == "switched" and len(self.clicks) >= 3 else "visible"
                name = self.order[0]
                url = "about:blank" if self.fault == "document URL" else probe_url(name)
                return {"result": {"value": [active, hidden, name, url]}}
            return {"result": {"value": "visible"}}
        raise AssertionError(method)

    def find(self, label):
        if self.survivor_samples:
            if self.fault == "rebound" and label == m.MENU:
                return [label]
            if self.fault == "one rebound" and self.survivor_samples == 2 and label == m.MENU:
                return [label]
            if label == "Dismiss Context Menu" and (
                    self.fault == "mask" or self.fault == "late mask" and self.final_read):
                return [label]
        return [label] if self.menu and label == m.MENU else []

    def tab_buttons(self):
        # Enumeration order need not match vertical order.
        if len(self.clicks) == 5:
            self.survivor_samples += 1
        rows = [(n, n) for n in sorted(self.ids)]
        if self.fault == "duplicate":
            rows.append(rows[-1])
        return rows + [("Mute " + self.order[0], "irrelevant")]

    def row_point(self, item):
        return self.points[item]

    def focus(self):
        return self.owner if self.menu else "browser"

    def scope(self, window, name):
        if name == "Tabs" and window == "browser" and self.fault != "wrong group":
            return "tabs"
        if name == m.MENU and window == self.owner and self.menu:
            return "panel"

    def menu_window(self, original, current):
        return self.fault != "alien popup" and original == "browser" and current in ("browser", "popup")

    def actions(self, menu):
        assert menu == "panel"
        self.menu_reads.append(self.owner)
        if self.fault == "late ambiguity" and self.menu_checks:
            return ["action", "other"]
        return {"single": [], "two actions": ["action", "other"]}.get(self.fault, ["action"])

    def hit(self, driver, window, node, point, modifier=None, right=False):
        assert self.focus() == window and self.points[node] == point
        self.clicks.append((node, modifier, right))
        if right:
            self.menu = True
        if node == "action":
            self.menu = self.fault == "menu stuck"
            keep = self.order[::4] if self.fault != "wrong subset" else self.order[:2]
            self.ids = {n: self.ids[n] for n in keep}
            if self.fault == "new id":
                self.ids[keep[1]] = "replacement"
            if self.fault == "swapped ids":
                self.ids = dict(zip(keep, reversed(list(self.ids.values()))))
            if self.fault == "reordered":
                self.points[keep[1]] = (50, 0)

    def check(self, stage):
        self.done = True

    def run(self):
        def wait(description, observe, proc):
            if self.menu:
                self.menu_waits += 1
            with patch.object(m, "click", side_effect=AssertionError("Click during polling")):
                return until(description, observe, proc)

        with patch.object(m, "click", self.hit), patch("builtins.print"):
            m.check(self, self, wait, probe_url)


class SelectionTest(unittest.TestCase):
    def test_each_platform_uses_disposable_launch_even_on_failure(self):
        from userdata import scratch
        import tempfile
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        exe = Path(tmp.name, "Zan.app/Contents/MacOS/Zan").resolve()
        exe.parent.mkdir(parents=True)
        exe.touch()
        ui = exe.parents[1] / "Frameworks/libzan_remote.dylib"
        ui.parent.mkdir()
        ui.touch()
        ui.with_name("libzan_invar_gpu.dylib").touch()
        for platform, adapter in (("darwin", "Mac"), ("win32", "Windows")):
            profiles = Mock(scratch=scratch)
            paths = []

            @contextmanager
            def launch(binary, profile, lib, *, title):
                self.assertTrue(profile.is_dir())
                self.assertEqual(title, m.TITLES[0])
                if platform == "darwin":
                    self.assertNotEqual(binary, exe)
                    self.assertTrue(binary.is_file())
                    self.assertIsNone(lib)
                else:
                    self.assertEqual((binary, lib), (exe, exe))
                paths.append(profile)
                yield Mock()

            profiles.launch = launch
            with patch.dict(sys.modules, profiles=profiles), patch.object(sys, "platform", platform), \
                    patch.object(sys, "argv", ["probe", "--exe", str(exe), "--ui", str(ui if platform == "darwin" else exe)]), \
                    patch.object(m, adapter) as native, patch.object(m, "check", side_effect=RuntimeError("stop")):
                with self.assertRaisesRegex(RuntimeError, "stop"):
                    m.main()
                native.assert_called_once()
            self.assertFalse(paths[0].exists())

    def test_visual_order_primary_shift_right_click_and_batch_close(self):
        f = Fixture()
        f.run()
        a, b, c, d, e = f.order
        self.assertEqual(f.clicks, [(a, None, False), (b, "primary", False), (d, "shift", False),
                                    (c, None, True), ("action", None, False)])
        self.assertEqual(list(f.ids), [a, e])
        self.assertTrue(f.done and f.detached)

    def test_local_immediate_and_late_popup_use_one_stable_action(self):
        for initial, fault, owners in (("browser", "", ["browser"]), ("popup", "", ["popup"]),
                                       ("browser", "handoff", ["browser", "popup"])):
            with self.subTest(initial=initial, fault=fault):
                f = Fixture(fault)
                f.owner = initial
                f.run()
                self.assertEqual(f.menu_waits, 1)
                self.assertEqual(f.menu_checks, owners)
                self.assertEqual(f.menu_reads[-3:], [owners[-1]] * 3)
                self.assertEqual(f.clicks.count(("action", None, False)), 1)
                self.assertTrue(f.done and f.detached)

    def test_bad_handoff_does_not_dispatch(self):
        for fault in ("lost focus", "wrong window", "late ambiguity"):
            with self.subTest(fault=fault):
                f = Fixture(fault)
                f.owner = "browser"
                with self.assertRaises((RuntimeError, AssertionError)):
                    f.run()
                self.assertEqual(f.menu_checks, ["browser"])
                self.assertEqual(len(f.clicks), 4)
                self.assertTrue(f.detached and not f.done)

    def test_menu_and_mask_stay_gone_through_final_page_read(self):
        for fault in ("rebound", "mask", "late mask"):
            with self.subTest(fault=fault):
                f = Fixture(fault)
                with self.assertRaises((RuntimeError, AssertionError)):
                    f.run()
                self.assertEqual(f.final_read, fault == "late mask")
                self.assertEqual(f.clicks.count(("action", None, False)), 1)
                self.assertTrue(f.detached and not f.done)

    def test_one_rebound_requires_two_fresh_clean_samples(self):
        f = Fixture("one rebound")
        f.run()
        self.assertEqual(f.survivor_samples, 4)
        self.assertEqual(f.clicks.count(("action", None, False)), 1)
        self.assertTrue(f.done and f.detached)

    def test_exact_urls_and_surviving_target_mapping(self):
        for fault, reason, clicks in (("launch URL", "launch target", 0), ("fixture URL", "fixture pages", 0),
                                      ("document URL", "active page changed", 1),
                                      ("survivor URL", "unselected targets", 5),
                                      ("swapped ids", "unselected targets", 5)):
            with self.subTest(fault=fault):
                f = Fixture(fault)
                with self.assertRaisesRegex((RuntimeError, AssertionError), reason):
                    f.run()
                self.assertEqual(len(f.clicks), clicks)
                self.assertFalse(f.done)
                self.assertEqual(f.armed, f.detached)

    def test_bad_evidence_cannot_pass(self):
        for fault in ("duplicate", "wrong group", "switched", "transient", "single", "two actions",
                      "alien popup", "menu stuck", "wrong subset", "new id", "reordered"):
            with self.subTest(fault=fault):
                f = Fixture(fault)
                with self.assertRaises((RuntimeError, AssertionError)):
                    f.run()
                self.assertFalse(f.done)
                if f.armed:
                    self.assertTrue(f.detached)
                if fault in ("single", "two actions", "alien popup", "switched", "transient"):
                    self.assertNotIn("action", [node for node, _, _ in f.clicks])

    def test_key_and_mouse_release_even_on_input_failure(self):
        for modifier in ("primary", "shift"):
            for stage in ("key", "focus", "down", "up", "after"):
                with self.subTest(stage=stage, modifier=modifier):
                    d = Mock()
                    error = RuntimeError(stage)
                    if stage == "key":
                        d.key.side_effect = [error, None]
                    elif stage in ("focus", "after"):
                        d.guard.side_effect = [None] * (2 if stage == "focus" else 3) + [error]
                    else:
                        d.button.side_effect = [error, None] if stage == "down" else [None, error]
                    with self.assertRaises(RuntimeError):
                        m.click(d, 1, 2, (3, 4), modifier)
                    self.assertEqual(d.key.call_args_list, [call(modifier, True), call(modifier, False)])
                    if stage in ("down", "up", "after"):
                        self.assertEqual(d.button.call_args_list[-1], call((3, 4), False, False, modifier))
                    else:
                        d.button.assert_not_called()

    def test_mac_posts_cmd_shift_and_native_right_button(self):
        q = Mock(kCGEventFlagMaskCommand=8, kCGEventFlagMaskShift=2,
                 kCGEventMouseMoved=5, kCGEventLeftMouseDown=1, kCGEventLeftMouseUp=2,
                 kCGEventRightMouseDown=3, kCGEventRightMouseUp=4, kCGMouseButtonLeft=0,
                 kCGMouseButtonRight=1, kCGHIDEventTap=0)
        q.CGEventCreateKeyboardEvent.side_effect = lambda _, k, down: ("key", k, down)
        q.CGEventCreateMouseEvent.side_effect = lambda _, kind, p, b: (kind, p, b)
        with patch.dict(sys.modules, mac=Mock(Q=q)):
            d = m.Mac(Mock())
        d.guard, d.clean = Mock(), Mock()
        p = (30, 70)
        for name, code, flags in (("primary", 55, 8), ("shift", 56, 2)):
            q.reset_mock()
            m.click(d, 1, 2, p, name)
            packets = [(5, p, 0), ("key", code, True), (1, p, 0), (2, p, 0), ("key", code, False)]
            self.assertEqual(q.CGEventPost.call_args_list, [call(0, e) for e in packets])
            self.assertEqual(q.CGEventSetFlags.call_args_list,
                             [call(e, f) for e, f in zip(packets, [0, flags, flags, flags, 0])])
        q.reset_mock()
        m.click(d, 1, 2, p, right=True)
        self.assertEqual(q.CGEventPost.call_args_list, [call(0, e) for e in [(5, p, 0), (3, p, 1), (4, p, 1)]])
        d.ax.AXUIElementPerformAction.assert_not_called()

    def test_win_posts_ctrl_shift_and_native_right_button(self):
        c = Mock(VK_CONTROL=17, VK_SHIFT=16, KEYEVENTF_KEYUP=2, MOUSEEVENTF_LEFTDOWN=2,
                 MOUSEEVENTF_LEFTUP=4, MOUSEEVENTF_RIGHTDOWN=8, MOUSEEVENTF_RIGHTUP=16)
        api = Mock()
        p = (30, 70)
        api.GetCursorPos.return_value = p
        with patch.dict(sys.modules, win32api=api, win32gui=Mock(), win32process=Mock(), win32con=c):
            d = m.Windows(Mock())
        d.guard, d.clean = Mock(), Mock()
        for name, code in (("primary", 17), ("shift", 16)):
            api.reset_mock()
            m.click(d, 1, 2, p, name)
            self.assertEqual(api.method_calls, [
                call.SetCursorPos(p), call.keybd_event(code, 0, 0, 0), call.GetCursorPos(),
                call.mouse_event(2, 0, 0, 0, 0), call.mouse_event(4, 0, 0, 0, 0), call.keybd_event(code, 0, 2, 0)])
        api.reset_mock()
        m.click(d, 1, 2, p, right=True)
        self.assertEqual(api.mouse_event.call_args_list, [call(i, 0, 0, 0, 0) for i in (8, 16)])

    def test_same_process_preexisting_sibling_cannot_supply_menu(self):
        d = object.__new__(m.Mac)
        d.d = Mock(app="app")
        windows = ["main", "sibling"]
        state = {"AXWindows": windows, "AXMainWindow": "main", "AXParent": "app"}
        d.attr = lambda n, k: state.get(k)
        d.before_menu()
        self.assertFalse(d.menu_window("main", "sibling"))
        windows.append("popup")
        self.assertTrue(d.menu_window("main", "popup"))
        for change in (dict(AXParent="sibling"), dict(AXParent=None), dict(AXMainWindow="sibling")):
            with patch.dict(state, change):
                self.assertFalse(d.menu_window("main", "popup"))
        with patch.dict(state, AXParent="main"):
            self.assertTrue(d.menu_window("main", "popup"))
        windows.append("another")
        self.assertFalse(d.menu_window("main", "popup"))
        win = object.__new__(m.Windows)
        win.gui, win.c = Mock(), Mock()
        win.gui.GetWindow.return_value = 9
        self.assertFalse(win.menu_window(1, 2))
        win.gui.GetWindow.return_value = 1
        self.assertTrue(win.menu_window(1, 2))

    def test_ax_hit_requires_focused_window_and_exact_button(self):
        d = object.__new__(m.Mac)
        d.ax, d.d = Mock(), Mock(pid=7, app="app")
        d.ax.AXUIElementCopyElementAtPosition.return_value = (0, "text")
        d.ax.AXUIElementGetPid.return_value = (0, 7)
        tree = {"app": dict(AXFocusedWindow="w", AXFrontmost=True), "w": dict(AXRole="AXWindow"),
                "row": dict(AXParent="w", AXEnabled=True), "text": dict(AXParent="row")}
        d.attr = lambda n, k: tree[n].get(k)
        d.guard("w", "row", (1, 2))
        for node, change in (("text", dict(AXParent="w")), ("app", dict(AXFocusedWindow="other")),
                             ("app", dict(AXFrontmost=False)), ("row", dict(AXEnabled=False))):
            with patch.dict(tree[node], change), self.assertRaises(AssertionError):
                d.guard("w", "row", (1, 2))
        d.ax.AXUIElementGetPid.return_value = (0, 9)
        with self.assertRaises(AssertionError):
            d.guard("w", "row", (1, 2))

    def test_uia_hit_requires_foreground_hwnd_and_intended_row(self):
        d = object.__new__(m.Windows)
        d.gui, d.d, d.pid = Mock(), Mock(pid=7), Mock(return_value=7)
        d.gui.GetForegroundWindow.return_value = 1
        d.gui.WindowFromPoint.return_value = 2
        d.gui.IsChild.return_value = True
        row = Mock()
        row.process_id.return_value = 7
        d.d.desktop.from_point.return_value = row
        d.guard(1, row, (1, 2))
        d.gui.IsChild.return_value = False
        with self.assertRaises(AssertionError):
            d.guard(1, row, (1, 2))
        d.gui.IsChild.return_value = True
        row.parent.return_value = None
        with self.assertRaises(AssertionError):
            d.guard(1, Mock(), (1, 2))
        d.gui.GetForegroundWindow.return_value = 3
        with self.assertRaises(AssertionError):
            d.guard(1, row, (1, 2))


if __name__ == "__main__":
    unittest.main()
