"""Mock host for the macOS popup-to-sidebar focus and hover handoff."""
import io
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import extensions
with patch.dict(sys.modules, ApplicationServices=Mock(), Quartz=Mock()):
    import mac


class PanelTest(unittest.TestCase):
    def fixture(self):
        self.desktop = object.__new__(mac.DesktopInput)
        self.desktop.app, self.desktop.pid = "app", 7
        self.browser = Mock(desktop=self.desktop, proc=None)
        self.tree = {
            "app": dict(AXFrontmost=True, AXMainWindow="main", AXFocusedWindow="main", AXWindows=["main", "popup"]),
            "main": dict(AXRole="AXWindow", AXChildren=["sidebar", "content"]),
            "popup": dict(AXRole="AXWindow", AXChildren=["outside"]),
            "outside": dict(AXRole="AXButton", AXTitle="Site Controls", AXEnabled=True),
            "content": dict(AXRole="AXGroup", AXWindow="main"),
            "sidebar": dict(AXTitle="Sidebar", AXChildren=["address", "text"]),
            "address": dict(AXRole="AXButton", AXDescription="Address Bar", AXParent="sidebar"),
            "label": dict(AXRole="AXStaticText", AXParent="address"),
            "text": dict(AXRole="AXStaticText", AXTitle="Site Controls", AXEnabled=True),
            "site": dict(AXRole="AXButton", AXTitle="Site Controls", AXEnabled=False),
        }
        self.tree["sidebar"]["AXParent"] = "main"
        self.rects = {"main": (10, 20, 1000, 700), "sidebar": (10, 20, 300, 700),
                      "address": (20, 80, 240, 36)}
        self.desktop.bounds = self.rects.__getitem__
        self.moves = []
        self.cursor = (80, 98)  # Already over the address. A one-point hover need not trigger mouseEntered.
        self.ax, self.q = Mock(), Mock()
        self.ax.AXUIElementGetPid.return_value = (0, 7)
        self.ax.AXUIElementPerformAction.return_value = 0
        self.ax.AXUIElementCopyElementAtPosition.side_effect = lambda _, x, y, out: (0, "content" if x > 310 else "label")
        self.q.CGEventGetLocation.side_effect = lambda _: SimpleNamespace(x=self.cursor[0], y=self.cursor[1])
        self.q.CGEventCreateMouseEvent.side_effect = lambda _, kind, pos, button: pos
        self.q.CGEventPost.side_effect = lambda tap, event: self.moves.append(event)

    def run_panel(self, tick):
        def observe(description, read, proc):
            for frame in range(10):
                tick(frame)
                result = read()
                if result:
                    return result
            raise RuntimeError("Timed out waiting for " + description)

        self.output = io.StringIO()
        with patch.object(sys, "platform", "darwin"), patch.object(sys, "stdout", self.output), \
                patch.multiple(mac, AX=self.ax, Q=self.q, attr=lambda node, key: self.tree[node].get(key)):
            extensions.open_panel(self.browser, observe)

    def test_waits_for_handoff_and_both_actual_hits_before_one_press(self):
        self.fixture()

        def tick(frame):
            app = self.tree["app"]
            app["AXFrontmost"] = frame > 0
            app["AXFocusedWindow"] = "popup" if frame == 1 else "main"
            if frame == 2:
                self.assertEqual(self.moves, [])
            if frame == 4:
                self.assertEqual(self.moves, [(660, 370)])
                self.cursor = self.moves[-1]
            if frame == 5:
                self.assertEqual(self.moves, [(660, 370), (80, 98)])
                self.tree["sidebar"]["AXChildren"].append("site")
            if frame == 6:
                self.cursor = self.moves[-1]
            if frame == 7:
                self.assertEqual(self.moves, [(660, 370), (80, 98), (100, 98)])
                self.cursor = self.moves[-1]
            if frame == 8:
                self.tree["site"]["AXEnabled"] = True
            self.ax.AXUIElementPerformAction.assert_not_called()
            self.frame = frame

        self.run_panel(tick)
        self.assertEqual(self.frame, 8)
        self.assertEqual(self.moves, [(660, 370), (80, 98), (100, 98)])
        for call in self.q.CGEventCreateMouseEvent.call_args_list:
            self.assertEqual(call.args[1], self.q.kCGEventMouseMoved)
        self.ax.AXUIElementPerformAction.assert_called_once_with("site", "AXPress")

    def test_content_container_with_parent_window_and_direct_button_hit(self):
        self.fixture()
        self.tree["content"] = dict(AXRole="AXGroup", AXParent="main")
        self.ax.AXUIElementCopyElementAtPosition.side_effect = lambda _, x, y, out: (
            0, "content" if x > 310 else "address")
        self.tree["sidebar"]["AXChildren"].append("site")
        self.tree["site"]["AXEnabled"] = True

        def tick(frame):
            if self.moves:
                self.cursor = self.moves[-1]
            if len(self.moves) == 2:
                self.rects["address"] = (20, 80, 192, 36)

        self.run_panel(tick)
        self.assertEqual(self.moves, [(660, 370), (80, 98), (84, 98)])
        self.ax.AXUIElementPerformAction.assert_called_once_with("site", "AXPress")

    def test_rejects_invalid_window_hit_path_and_controls(self):
        for fault in ("early", "other window", "other pid", "foreign hit", "lost focus", "stationary",
                      "off target", "missing", "disabled", "duplicate", "two sidebars", "other address",
                      "unowned", "lost before press", "second move dropped", "top bar", "wrong window after move",
                      "address in popup", "wrong coordinate", "parent cycle",
                      "third move dropped", "third hit wrong", "third lost focus", "same point", "replaced address"):
            with self.subTest(fault=fault):
                self.fixture()

                def tick(frame):
                    app = self.tree["app"]
                    if frame == 0:
                        if fault != "missing":
                            self.tree["sidebar"]["AXChildren"].append("site")
                        self.tree["site"]["AXEnabled"] = fault != "disabled"
                        if fault == "early":
                            app["AXFocusedWindow"] = "popup"
                        if fault == "other window":
                            self.tree["content"]["AXWindow"] = "popup"
                        if fault == "unowned":
                            self.tree["content"].pop("AXWindow")
                        if fault == "parent cycle":
                            self.tree["content"] = dict(AXRole="AXGroup", AXParent="content")
                        if fault == "address in popup":
                            self.tree["label"]["AXWindow"] = "popup"
                        if fault == "other address":
                            self.tree["main"]["AXChildren"].append("second")
                            self.tree["second"] = dict(AXRole="AXButton", AXTitle="Address Bar")
                        if fault == "lost before press":
                            def read(node, key):
                                if node == "site" and key == "AXEnabled":
                                    app["AXFocusedWindow"] = "popup"
                                return self.tree[node].get(key)
                            mac.attr = read
                        if fault == "two sidebars":
                            self.tree["outside"]["AXTitle"] = "Sidebar"
                        if fault == "duplicate":
                            self.tree["sidebar"]["AXChildren"].append("outside")
                        if fault in ("other pid", "foreign hit"):
                            foreign = "main" if fault == "other pid" else "content"
                            self.ax.AXUIElementGetPid.side_effect = lambda n, _: (0, 12 if n == foreign else 7)
                    if len(self.moves) == 3:
                        if fault == "third move dropped":
                            return
                        if fault == "third hit wrong":
                            self.tree["label"]["AXParent"] = "sidebar"
                        if fault == "third lost focus":
                            app["AXFrontmost"] = False
                    if fault == "second move dropped" and len(self.moves) == 2:
                        return
                    if self.moves and fault != "stationary":
                        self.cursor = self.moves[-1]
                    if len(self.moves) == 1:
                        if fault == "top bar":
                            self.cursor = (660, 98)
                        if fault == "wrong window after move":
                            self.tree["content"]["AXWindow"] = "popup"
                    if len(self.moves) == 2:
                        if fault == "replaced address":
                            self.tree["sidebar"]["AXChildren"][0] = "new"
                            self.tree["new"] = self.tree["address"]
                            self.tree["label"]["AXParent"] = "new"
                            self.rects["new"] = self.rects["address"]
                        if fault == "same point":
                            self.rects["address"] = (20, 80, 180, 36)
                        if fault == "wrong coordinate":
                            self.cursor = (200, 98)
                        if fault == "lost focus":
                            app["AXFrontmost"] = False
                        if fault == "off target":
                            self.tree["label"]["AXParent"] = "sidebar"

                with self.assertRaises(RuntimeError):
                    self.run_panel(tick)
                self.ax.AXUIElementPerformAction.assert_not_called()
                if fault in ("early", "other window", "other pid", "foreign hit", "two sidebars",
                             "other address", "unowned", "parent cycle"):
                    self.assertEqual(self.moves, [])
                elif fault in ("stationary", "top bar", "wrong window after move", "address in popup"):
                    self.assertEqual(self.moves, [(660, 370)])
                elif fault in ("wrong coordinate", "lost focus", "off target", "second move dropped",
                               "same point", "replaced address"):
                    self.assertEqual(self.moves, [(660, 370), (80, 98)])
                else:
                    self.assertEqual(self.moves, [(660, 370), (80, 98), (100, 98)])
                if fault == "missing":
                    for key in ("addressSizes", "windowRoles", "sidebarRoles", "Copy Current URL", "AXStaticText"):
                        self.assertIn(key, self.output.getvalue())
                for key in ("window", "frontmost", "position", "hit", "candidates"):
                    self.assertIn(key, self.output.getvalue())


if __name__ == "__main__":
    unittest.main()
