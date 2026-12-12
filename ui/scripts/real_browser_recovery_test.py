"""Mock host for native recovery observations, independent of the desktop."""
import io
import json
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
with patch.dict(sys.modules, {name: Mock() for name in ("ApplicationServices", "Quartz", "psutil")}):
    import mac
    import session_recovery as recovery


class RecoveryTest(unittest.TestCase):
    def test_only_native_buttons_under_tabs_count(self):
        title = recovery.TITLES["/first"]
        desktop = object.__new__(mac.DesktopInput)
        desktop.app = "app"
        tree = {
            "app": dict(AXRole="AXApplication", AXWindows=["app"], AXTitle=title,
                        AXChildren=["app", "window", "foreign", "bar"]),
            "foreign": dict(AXRole="AXApplication", AXChildren=["other"]),
            "bar": dict(AXRole="AXMenuBar", AXChildren=["other"]),
            "window": dict(AXRole="AXWindow", AXTitle=title, AXChildren=["group", "group"]),
            "group": dict(AXRole="AXGroup", AXDescription="Tabs", AXChildren=["row", "row", "web"]),
            "row": dict(AXRole="AXButton", AXDescription=title),
            "web": dict(AXRole="AXWebArea", AXChildren=["other"]),
            "other": dict(AXRole="AXButton", AXTitle=title),
        }
        with patch.object(mac, "attr", lambda node, key: tree[node].get(key)):
            self.assertCountEqual(desktop.find(title), ["window", "row"])
            self.assertEqual(desktop.tab_buttons(), [(title, "row")])

    def test_preloaded_pages_cannot_mask_a_missed_click(self):
        proc, desktop, server = Mock(), Mock(), Mock()
        proc.wait.return_value = 0
        server.lock = threading.Lock()
        server.server_address = ("127.0.0.1", 49217)
        first, second = recovery.TITLES.values()
        desktop.tab_buttons.return_value = [(first, 1), (second, 2)]

        def until(description, observe, proc, seconds=15):
            result = observe()
            if not result:
                raise RuntimeError(description)
            return result

        def preload():
            server.hits = dict.fromkeys(recovery.TITLES, 2)
            return proc, desktop

        with tempfile.TemporaryDirectory() as tmp, patch.object(recovery, "native_launch") as launch, \
                patch.object(recovery, "roles", return_value={"--type=gpu-process": {1}}):
            launch.return_value.__enter__.side_effect = preload
            for missed in (1, 2, None):
                with self.subTest(missed=missed):
                    server.hits = dict.fromkeys(recovery.TITLES, 1)
                    clicked = []
                    desktop.window_titles.return_value = [second + " - Chromium"]

                    def click(row):
                        clicked.append(row)
                        if row != missed:
                            desktop.window_titles.return_value = [first if row == 1 else second]

                    desktop.click.side_effect = click
                    if missed:
                        with self.assertRaisesRegex(RuntimeError, "active tab"), patch("sys.stdout", new_callable=io.StringIO):
                            recovery.native_restart("browser", Path(tmp), None, server, until)
                    else:
                        recovery.native_restart("browser", Path(tmp), None, server, until)
                    self.assertEqual(clicked, [1] if missed == 1 else [1, 2])

    def test_deferred_background_tab(self):
        proc, desktop, server = Mock(), Mock(), Mock()
        proc.wait.return_value = 0
        server.lock = threading.Lock()
        server.server_address = ("127.0.0.1", 49217)
        first, second = recovery.TITLES.values()
        address = "127.0.0.1:49217/first"

        def until(description, observe, proc, seconds=15):
            for _ in range(3):
                result = observe()
                if result:
                    return result
            raise RuntimeError(description)

        def restart():
            server.hits["/second"] += 1
            desktop.window_titles.return_value = [second]
            rows = [(address, 1), (second, 2), ("New Tab", 3)]
            if fault == "wrong port":
                rows[0] = ("127.0.0.1:49218/first", 1)
            if fault == "wrong title":
                rows[0] = (first + " copy", 1)
            if fault == "partial URL":
                rows[0] = (address + "2", 1)
            if fault == "active placeholder":
                rows[1] = ("127.0.0.1:49217/second", 2)
            if fault == "both labels":
                rows.append((first, 4))
            desktop.tab_buttons.side_effect = None
            desktop.tab_buttons.return_value = rows
            return proc, desktop

        def click(row):
            clicked.append(row)
            if row == 1:
                if fault != "no request":
                    server.hits["/first"] += 1
                if fault != "stale window":
                    desktop.window_titles.return_value = [first]
                if fault != "still deferred":
                    real = [(first, 1), (second, 2)]
                    if fault == "none":
                        # The row title may lag the first request and window title.
                        desktop.tab_buttons.side_effect = [desktop.tab_buttons.return_value, real, real]
                    else:
                        desktop.tab_buttons.return_value = real
            else:
                desktop.window_titles.return_value = [second]
                if fault == "lost title":
                    desktop.tab_buttons.return_value = [(address, 1), (second, 2)]
                if fault == "extra placeholder":
                    desktop.tab_buttons.return_value.append((address, 4))

        desktop.click.side_effect = click
        with tempfile.TemporaryDirectory() as tmp, patch.object(recovery, "native_launch") as launch, \
                patch.object(recovery, "roles", return_value={"--type=gpu-process": {1}}):
            launch.return_value.__enter__.side_effect = restart
            for fault, expected in (("none", [1, 2]), ("wrong port", []), ("partial URL", []),
                                    ("wrong title", []), ("active placeholder", []),
                                    ("both labels", []), ("no request", [1]), ("stale window", [1]),
                                    ("still deferred", [1]), ("lost title", [1, 2]), ("extra placeholder", [1, 2])):
                with self.subTest(fault=fault):
                    clicked = []
                    server.hits = dict.fromkeys(recovery.TITLES, 1)
                    if fault == "none":
                        recovery.native_restart("browser", Path(tmp), None, server, until)
                    else:
                        with self.assertRaises(RuntimeError), patch("sys.stdout", new_callable=io.StringIO):
                            recovery.native_restart("browser", Path(tmp), None, server, until)
                    self.assertEqual(clicked, expected)

    def test_duplicate_rows_fail_with_bounded_evidence(self):
        proc, desktop, server = Mock(), Mock(), Mock()
        server.hits = {"/first": 1, "/second": 1}
        server.lock = threading.Lock()
        server.server_address = ("127.0.0.1", 49217)
        first, second = recovery.TITLES.values()
        desktop.tab_buttons.return_value = [(first, 1), (second, 2), (second, 3)] + [("x" * 120, 4)] * 15

        def until(description, observe, proc, seconds=15):
            if not observe():
                raise RuntimeError(description)
            return True

        with tempfile.TemporaryDirectory() as tmp, patch.object(recovery, "native_launch") as launch, \
                patch.object(recovery, "roles", return_value=True), patch("sys.stdout", new_callable=io.StringIO) as out:
            launch.return_value.__enter__.return_value = (proc, desktop)
            profile = Path(tmp)
            (profile / "Default").mkdir()
            event = {"type": 0, "crashed": True, "time": "omit"}
            prefs = {"profile": {"exit_type": "Crashed"}, "sessions": {"event_log": [event] * 10}}
            (profile / "Default" / "Preferences").write_text(json.dumps(prefs))
            with self.assertRaisesRegex(RuntimeError, "both restored tab rows"):
                recovery.native_restart("browser", profile, None, server, until)
            desktop.click.assert_not_called()
            launch.assert_called_once_with("browser", profile, None)
            evidence = json.loads(out.getvalue().split(": ", 1)[1])
        self.assertEqual(evidence["matches"], {"/first": 1, "/second": 2})
        self.assertEqual(evidence["requests_before_after"], {"/first": [1, 1], "/second": [1, 1]})
        self.assertEqual(evidence["exit_type"], "Crashed")
        self.assertEqual(evidence["event_log"], [{"type": 0, "crashed": True}] * 6)
        self.assertEqual(evidence["buttons"], [first, second, second] + ["x" * 80] * 9)


if __name__ == "__main__":
    unittest.main()
