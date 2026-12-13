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

    def test_session_flush_status_plaintext_passes_immediately(self):
        ready, reason, deltas = recovery.session_flush_status(
            "Crashed",
            {"Session_1": [True, True]},
            {},
            {},
            True,
            now=100.0,
            nav_ready_at=100.0,
            last_growth_at=100.0,
        )
        self.assertTrue(ready)
        self.assertIn("plaintext", reason)
        self.assertEqual(deltas, {})

    def test_session_flush_status_rejects_early_60b_encrypted_metadata(self):
        baseline = {"Session_13441630297019260": 1864}
        current = {"Session_13441630297019260": 1924}
        for now in (100.0, 103.5, 110.0):
            with self.subTest(now=now):
                ready, reason, deltas = recovery.session_flush_status(
                    "Crashed",
                    {},
                    current,
                    baseline,
                    True,
                    now=now,
                    nav_ready_at=100.0,
                    last_growth_at=100.0,
                )
                self.assertFalse(ready)
                self.assertEqual(deltas, {"Session_13441630297019260": 60})
                self.assertIn("delta=60B", reason)

    def test_session_flush_status_waits_for_save_delay_and_quiet_window(self):
        baseline = {"Session_1": 1864}
        # Enough bytes early (e.g. NTP navigation) must still wait out Chromium's save delay.
        ready, reason, deltas = recovery.session_flush_status(
            "Crashed",
            {},
            {"Session_1": 2024},
            baseline,
            True,
            now=101.0,
            nav_ready_at=100.0,
            last_growth_at=100.0,
        )
        self.assertFalse(ready)
        self.assertEqual(deltas, {"Session_1": 160})
        self.assertIn("save delay", reason)

        # Late flush at t=102.8s must still settle for the quiet window past t=103.0s.
        ready, reason, _ = recovery.session_flush_status(
            "Crashed",
            {},
            {"Session_1": 2140},
            baseline,
            True,
            now=103.0,
            nav_ready_at=100.0,
            last_growth_at=102.8,
        )
        self.assertFalse(ready)
        self.assertIn("settle", reason)

        # Once both save delay (>=3.0s) and quiet window (>=0.5s) are satisfied, pass.
        ready, reason, deltas = recovery.session_flush_status(
            "Crashed",
            {},
            {"Session_1": 2140},
            baseline,
            True,
            now=103.3,
            nav_ready_at=100.0,
            last_growth_at=102.8,
        )
        self.assertTrue(ready)
        self.assertEqual(deltas, {"Session_1": 276})
        self.assertIn("276B", reason)

        # Unrelated encrypted file name not present in baseline does not count.
        ready, reason, deltas = recovery.session_flush_status(
            "Crashed",
            {},
            {"Session_other": 4096},
            baseline,
            True,
            now=110.0,
            nav_ready_at=100.0,
            last_growth_at=100.0,
        )
        self.assertFalse(ready)
        self.assertEqual(deltas, {})
        self.assertIn("encrypted session file", reason)

    def test_save_session_encrypted_waits_for_flush_and_times_out_on_stall(self):
        def run_case(samples, proc=None):
            proc = proc or Mock()
            desktop, server = Mock(), Mock()
            proc.pid = 1234
            proc.wait.return_value = 1
            server.lock = threading.Lock()
            server.server_address = ("127.0.0.1", 49217)
            server.hits = {"/first": 1, "/second": 1}
            desktop.find.return_value = ["node"]
            clock = [100.0]
            states = iter(samples)
            last_state = samples[-1]

            def fake_state(_profile, _urls):
                nonlocal last_state
                try:
                    last_state = next(states)
                except StopIteration:
                    pass
                return last_state

            def until(description, observe, _proc, seconds=15):
                for _ in range(12):
                    result = observe()
                    if result:
                        return result
                    clock[0] += 0.5
                raise RuntimeError(f"Timed out waiting for {description}")

            with tempfile.TemporaryDirectory() as tmp, \
                    patch.object(recovery, "native_launch") as launch, \
                    patch.object(recovery, "fixture_state", side_effect=fake_state), \
                    patch.object(recovery, "roles", return_value={"--type=gpu-process": {1}, "--type=renderer": {2}}), \
                    patch.object(recovery, "no_dumps"), \
                    patch.object(recovery.psutil, "Process") as process_cls, \
                    patch.object(recovery.psutil, "wait_procs", return_value=([], [])), \
                    patch.object(recovery.time, "monotonic", side_effect=lambda: clock[0]), \
                    patch("sys.stdout", new_callable=io.StringIO) as out:
                launch.return_value.__enter__.return_value = (proc, desktop)
                process_cls.return_value.children.return_value = []
                recovery.save_session("browser", Path(tmp), None, server, until)
                return proc, out.getvalue()

        # First checkpoint sees 1864B; after nav, +60B metadata lands early, then
        # /second UpdateTabNavigation lands at +276B and settles past 3.0s.
        proc, stdout = run_case([
            ("Crashed", {}, {"Session_1": 1864}),  # first_checkpoint
            ("Crashed", {}, {"Session_1": 1924}),  # t=100.0 (+60B only)
            ("Crashed", {}, {"Session_1": 1924}),  # t=100.5
            ("Crashed", {}, {"Session_1": 1924}),  # t=101.0
            ("Crashed", {}, {"Session_1": 1924}),  # t=101.5
            ("Crashed", {}, {"Session_1": 1924}),  # t=102.0
            ("Crashed", {}, {"Session_1": 2140}),  # t=102.5 (+276B flush)
            ("Crashed", {}, {"Session_1": 2140}),  # t=103.0 (settled 0.5s, elapsed 3.0s -> ready)
            ("Crashed", {}, {"Session_1": 2140}),  # checkpoint log
        ])
        proc.kill.assert_called_once()
        self.assertIn("delta={'Session_1': 276}", stdout)
        self.assertIn("reason=encrypted journal grew by 276B", stdout)

        # If the encrypted file stays stuck at +60B (or never grows), timeout instead of killing early.
        for stalled_size in (1864, 1924):
            with self.subTest(stalled_size=stalled_size):
                stalled_proc = Mock()
                with self.assertRaisesRegex(RuntimeError, "second navigation saved"):
                    run_case([
                        ("Crashed", {}, {"Session_1": 1864}),
                        ("Crashed", {}, {"Session_1": stalled_size}),
                    ], proc=stalled_proc)
                stalled_proc.kill.assert_not_called()


if __name__ == "__main__":
    unittest.main()
