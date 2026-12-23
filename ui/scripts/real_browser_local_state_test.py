"""Unit tests for reading Profile names from Chromium's Local State after a clean shutdown."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"
sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import crashpad
    import profiles
    import session_recovery


def local_state(directory, names):
    cache = {key: {"name": name} for key, name in names.items()}
    (directory / "Local State").write_text(json.dumps({"profile": {"info_cache": cache}}), encoding="utf8")


class OnlyIdTest(unittest.TestCase):
    def test_the_one_secondary_profile_with_that_name(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED}
        self.assertEqual(profiles.only_id(names, profiles.RENAMED), "Profile 1")

    def test_none_until_the_rename_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan", "Profile 1": profiles.NAME}, profiles.RENAMED))

    def test_none_before_the_created_profile_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan"}, profiles.NAME))

    def test_none_when_another_secondary_profile_exists(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.NAME, "Profile 2": profiles.NAME}
        self.assertIsNone(profiles.only_id(names, profiles.NAME))
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED, "Profile 2": "Other"}
        self.assertIsNone(profiles.only_id(names, profiles.RENAMED))

    def test_default_never_counts_as_the_secondary_profile(self):
        self.assertIsNone(profiles.only_id({"Default": profiles.NAME}, profiles.NAME))


class NamesOnDiskTest(unittest.TestCase):
    def test_reads_every_profile_name_by_id(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})
            self.assertEqual(profiles.names_on_disk(directory),
                             {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})

    def test_waits_out_a_briefly_held_file(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "Your Zan", "Profile 1": profiles.NAME})
            real = profiles.read
            calls = []

            def held_once(path):
                calls.append(path)
                return None if len(calls) == 1 else real(path)

            with mock.patch.object(profiles, "read", held_once), mock.patch.object(profiles.time, "sleep"):
                self.assertEqual(profiles.names_on_disk(directory)["Profile 1"], profiles.NAME)
            self.assertEqual(len(calls), 2)

    def test_missing_default_profile_fails(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Profile 1": profiles.NAME})
            with self.assertRaisesRegex(RuntimeError, "Default Profile missing"):
                profiles.names_on_disk(directory)

    def test_absent_local_state_times_out(self):
        with tempfile.TemporaryDirectory() as raw:
            clock = iter(range(0, 100, 5))
            with mock.patch.object(profiles.time, "monotonic", lambda: next(clock)), \
                    mock.patch.object(profiles.time, "sleep"):
                with self.assertRaisesRegex(RuntimeError, "Local State after shutdown"):
                    profiles.names_on_disk(Path(raw))


class TraceDeleteTest(unittest.TestCase):
    """Under the action trace the deleted Profile's ID comes from the committed rename."""

    def test_waits_for_the_renamed_entry_then_for_its_removal(self):
        commits = iter([
            {"Default": "Your Zan", "Profile 1": profiles.NAME},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan"},
        ])
        seen = []

        def catalog(_profile):
            names = next(commits)
            seen.append(names)
            return {key: {"name": name} for key, name in names.items()}

        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        with mock.patch.object(profiles, "catalog", catalog), mock.patch.object(profiles.time, "sleep"), \
                mock.patch.object(profiles.TRACE, "enabled", False):
            profiles.case_delete(browser)
        self.assertEqual(len(seen), 4)
        browser.check.assert_called_once_with("delete")


class LocalStateOverlapOrderTest(unittest.TestCase):
    """Profile Local State writes run before the ~13-15s single-window checks so the 10s timer overlaps."""

    def test_trace_schedules_create_and_rename_before_drag_and_delete_after(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")

        from contextlib import contextmanager

        @contextmanager
        def ctx(*a, **k):
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        with mock.patch.object(profiles.TRACE, "enabled", True), \
                mock.patch.object(profiles.TRACE, "check_complete", lambda: events.append("trace_complete")), \
                mock.patch.object(profiles, "scratch", tmp_ctx), \
                mock.patch.object(profiles, "launch", ctx), \
                mock.patch.object(profiles, "catalog", lambda _p: {}), \
                mock.patch.object(profiles, "names_on_disk", lambda _p: (events.append("names_on_disk"), {"Default": "Your Zan"})[1]), \
                mock.patch.object(profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]), \
                mock.patch.object(profiles, "case_rename", lambda _b, _c: events.append("rename")), \
                mock.patch.object(profiles, "case_drag_before", lambda _b: events.append("drag")), \
                mock.patch.object(profiles, "check_navigation", lambda _b, _u, **k: events.append("nav")), \
                mock.patch.object(profiles.app_menu, "check_pages", lambda _b, _u, **k: events.append("app_menu")), \
                mock.patch.object(profiles, "case_compact_spaces", lambda _b: events.append("compact_spaces")), \
                mock.patch.object(profiles, "case_switch", lambda _b, _o, _m: events.append("switch")), \
                mock.patch.object(profiles, "case_delete", lambda _b, _c=None, wait_disk=True: events.append(f"delete:{wait_disk}")):
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"))

        self.assertEqual(events, [
            "settings", "create:False", "rename", "click:Close Settings",
            "drag", "nav", "app_menu", "compact_spaces",
            "settings", "switch", "delete:False", "names_on_disk", "trace_complete",
        ])

    def test_profiles_schedules_create_before_check_tabs_and_reads_id_after(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (events.append(f"profile_id:{name}"), "Profile 1" if name == profiles.NAME else "Default")[1]

        from contextlib import contextmanager

        @contextmanager
        def ctx(*a, **k):
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        @contextmanager
        def provider_ctx():
            yield ("http://127.0.0.1:0", None)

        disk_snapshots = iter([
            {"Default": "HandoffHome", "Profile 1": profiles.RENAMED},
            {"Default": "HandoffHome"},
        ])
        with mock.patch.object(profiles.TRACE, "enabled", False), \
                mock.patch.object(profiles, "verify_recovery", lambda *a: events.append("recovery")), \
                mock.patch.object(profiles, "search_provider", provider_ctx), \
                mock.patch.object(profiles, "only_page", lambda _b: {"targetId": "t1"}), \
                mock.patch.object(profiles, "check_search", lambda *a: events.append("search")), \
                mock.patch.object(profiles, "check_windows", lambda *a: events.append("windows")), \
                mock.patch.object(profiles, "check_navigation", lambda *a, **k: events.append("nav")), \
                mock.patch.object(profiles, "restore_control_page", lambda *a, **k: events.append("restore")), \
                mock.patch.object(profiles, "scratch", tmp_ctx), \
                mock.patch.object(profiles, "launch", ctx), \
                mock.patch.object(profiles, "catalog", lambda _p: {}), \
                mock.patch.object(profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]), \
                mock.patch.object(profiles, "check_tabs", lambda _b, _u: events.append("check_tabs")), \
                mock.patch.object(profiles, "switch_rename_editor", lambda _b, orig: (events.append("switch_editor"), "HandoffHome")[1]), \
                mock.patch.object(profiles, "case_rename", lambda _b, cid: events.append(f"rename:{cid}")), \
                mock.patch.object(profiles, "case_switch", lambda _b, _o, _m: events.append("switch")), \
                mock.patch.object(profiles, "names_on_disk", lambda _p: next(disk_snapshots)), \
                mock.patch.object(profiles, "case_delete", lambda _b, cid=None, wait_disk=True: events.append(f"delete:{cid}:{wait_disk}")), \
                mock.patch.object(profiles, "check_active_profile_path", lambda _b, pid: events.append(f"path:{pid}")), \
                mock.patch.object(profiles.subprocess, "run", lambda *a, **k: events.append("e2e")):
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"))

        self.assertLess(events.index("create:False"), events.index("search"))
        self.assertLess(events.index("search"), events.index("windows"))
        self.assertLess(events.index("windows"), events.index("nav"))
        self.assertLess(events.index("nav"), events.index("restore"))
        self.assertLess(events.index("restore"), events.index("check_tabs"))
        self.assertLess(events.index("check_tabs"), events.index(f"profile_id:{profiles.NAME}"))
        self.assertIn("rename:Profile 1", events)
        self.assertIn("delete:Profile 1:False", events)


class Stage1BehaviorContractsTest(unittest.TestCase):
    """Contracts for A1b single-process CI orchestration, A2 control restore, A4 settle, and A5 drag steps."""

    def test_mac_drag_uses_20_steps_above_freeze_threshold(self):
        from contextlib import nullcontext
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        moved = [False]
        row_nodes = {"Row 1": object(), "Row 2": object()}
        browser.desktop.sidebar_buttons.side_effect = lambda label: [row_nodes[label]]
        browser.control.side_effect = lambda label, sidebar=False: row_nodes[label]

        def row_point(node, fraction=0.5):
            if node is row_nodes["Row 2"]:
                return (10, 80 if moved[0] else 200)
            return (10, 100 if fraction == 0.15 else 150)

        def fake_drag(_start, _end, **_k):
            moved[0] = True
            return 123

        browser.desktop.row_point.side_effect = row_point
        browser.desktop.find.return_value = []
        browser.desktop.drag.side_effect = fake_drag
        browser.cdp.side_effect = lambda method, **_k: (
            {"targetId": "t2"} if method == "Target.createTarget"
            else {"sessionId": "s1"} if method == "Target.attachToTarget"
            else {"targetInfos": [{"type": "page", "targetId": "t2", "title": "Row 2",
                                   "url": profiles.layout.probe_url("Row 2")}]} if method == "Target.getTargets"
            else {"result": {"value": False}}
        )

        def fake_until(desc, fn, *_a, **_k):
            for _ in range(5):
                val = fn()
                if val:
                    return val
            raise AssertionError(f"never settled: {desc}")

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles.TRACE, "enabled", True), \
                mock.patch.object(profiles.TRACE, "input", return_value=nullcontext()), \
                mock.patch.object(profiles.TRACE, "finish"), \
                mock.patch.object(profiles, "only_page", lambda _b: {"targetId": "t1"}), \
                mock.patch.object(profiles.frame_intervals, "boundary", return_value=456), \
                mock.patch.object(profiles, "until", side_effect=fake_until):
            profiles.case_drag_before(browser)
        browser.desktop.drag.assert_called_once_with((10, 200), (10, 100), steps=20)

    def test_native_toolbar_uses_250ms_settle_while_default_stays_500ms(self):
        observed = []
        polls = []
        browser = mock.MagicMock()
        browser.desktop.find.side_effect = lambda label: [object()] if label == "Address Bar Host" else []
        browser.desktop.native_address_visible.return_value = False
        orig_wait_stable = profiles.layout.wait_stable

        def spy(b, until, desc, obs, *, settle=0.5):
            observed.append((desc, settle))
            return orig_wait_stable(b, until, desc, obs, settle=settle)

        clock = [0.0]

        def fake_monotonic():
            t = clock[0]
            clock[0] += 0.3
            return t

        def fake_until(desc, fn, *_a, **_k):
            for step in range(1, 10):
                if fn():
                    polls.append((desc, step))
                    return True
            raise AssertionError(f"wait_stable did not settle: {desc}")

        with mock.patch.object(profiles.layout, "wait_stable", side_effect=spy), \
                mock.patch.object(profiles.layout.time, "monotonic", fake_monotonic):
            profiles.layout.native_toolbar(browser, fake_until, False)
            profiles.layout.wait_stable(browser, fake_until, "fullscreen", lambda: "fullscreen")
        self.assertEqual(observed, [
            ("native top address toolbar visible=False", 0.25),
            ("fullscreen", 0.5),
        ])
        self.assertEqual(polls, [
            ("native top address toolbar visible=False", 2),
            ("fullscreen", 3),
        ])

    def test_run_ci_suites_swaps_trace_library_once_and_restores_trace_state(self):
        import multiselect
        events = []

        def fake_check_profiles(b, lib):
            events.append(("profiles", profiles.TRACE.enabled, b, lib))

        def fake_multiselect(b, lib):
            events.append(("multiselect", profiles.TRACE.enabled, b, lib))

        def fake_sidebar(b, lib):
            events.append(("sidebar", profiles.TRACE.enabled, b, lib))

        def fake_layout(b, lib):
            events.append(("layout", profiles.TRACE.enabled, b, lib))

        def fake_swap(b, tlib):
            events.append(("swap", profiles.TRACE.enabled, b, tlib))
            return Path("/tmp/swapped")

        with mock.patch.object(profiles, "check_profiles", fake_check_profiles), \
                mock.patch.object(multiselect, "run", fake_multiselect), \
                mock.patch.object(profiles, "check_sidebar_actions", fake_sidebar), \
                mock.patch.object(profiles, "layout_cases", fake_layout), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", fake_swap), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))):
            profiles.TRACE.enabled = False
            profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"))
            self.assertFalse(profiles.TRACE.enabled)
        self.assertEqual(events, [
            ("profiles", False, Path("/tmp/app"), Path("/tmp/ui")),
            ("multiselect", False, Path("/tmp/app"), Path("/tmp/ui")),
            ("sidebar", False, Path("/tmp/app"), Path("/tmp/ui")),
            ("layout", False, Path("/tmp/app"), Path("/tmp/ui")),
            ("swap", False, Path("/tmp/app"), Path("/tmp/trace")),
            ("profiles", True, Path("/tmp/app"), Path("/tmp/swapped")),
        ])

    def test_restore_control_page_navigates_and_waits_for_title(self):
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        calls = []

        def fake_cdp(method, **params):
            calls.append((method, params))
            if method == "Target.attachToTarget":
                return {"sessionId": "s1"}
            if method == "Target.getTargets":
                return {"targetInfos": [{
                    "type": "page", "targetId": "t1", "title": "Profile smoke",
                    "url": profiles.layout.probe_url("Profile smoke"),
                }]}
            return {}

        browser.cdp.side_effect = fake_cdp
        profiles.restore_control_page(browser, "t1", title="Profile smoke")
        self.assertIn(("Page.navigate", {"session": "s1", "url": profiles.layout.probe_url("Profile smoke")}), calls)
        self.assertIn(("Target.detachFromTarget", {"sessionId": "s1"}), calls)


class BoundedPollBackoffTest(unittest.TestCase):
    """Positive condition polls use 25ms->100ms bounded backoff without shortening timeouts."""

    def test_until_backs_off_from_25ms_to_100ms_and_never_overshoots_deadline(self):
        sleeps = []
        now = [0.0]

        def fake_monotonic():
            return now[0]

        def fake_sleep(dt):
            sleeps.append(round(dt, 6))
            now[0] += dt

        attempts = [0]

        def ready_on_seventh():
            attempts[0] += 1
            return "ok" if attempts[0] == 7 else None

        with mock.patch.object(profiles.time, "monotonic", fake_monotonic), \
                mock.patch.object(profiles.time, "sleep", fake_sleep):
            self.assertEqual(profiles.until("demo", ready_on_seventh, seconds=15), "ok")

        self.assertEqual(sleeps, [0.025, 0.0375, 0.05625, 0.084375, 0.1, 0.1])

        # Clamps final sleep to remaining deadline instead of overshooting.
        sleeps.clear()
        now[0] = 0.0
        with mock.patch.object(profiles.time, "monotonic", fake_monotonic), \
                mock.patch.object(profiles.time, "sleep", fake_sleep):
            with self.assertRaisesRegex(RuntimeError, "short"):
                profiles.until("short", lambda: None, seconds=0.05)
        self.assertEqual(sleeps, [0.025, 0.025])
        self.assertAlmostEqual(now[0], 0.05, places=6)

    def test_verify_handler_backs_off_and_preserves_12s_deadline(self):
        sleeps = []
        now = [0.0]

        def fake_monotonic():
            return now[0]

        def fake_sleep(dt):
            sleeps.append(round(dt, 6))
            now[0] += dt

        root = mock.MagicMock()
        root.is_running.return_value = True
        root.children.return_value = []
        root.create_time.return_value = 1.0

        with tempfile.TemporaryDirectory() as raw, \
                mock.patch.object(crashpad.psutil, "Process", return_value=root), \
                mock.patch.object(crashpad.psutil, "process_iter", return_value=[]), \
                mock.patch.object(crashpad.time, "monotonic", fake_monotonic), \
                mock.patch.object(crashpad.time, "sleep", fake_sleep):
            with self.assertRaisesRegex(RuntimeError, "No live Crashpad handler"):
                crashpad.verify_handler(1234, Path(raw))

        self.assertEqual(sleeps[:6], [0.025, 0.0375, 0.05625, 0.084375, 0.1, 0.1])
        self.assertAlmostEqual(now[0], 12.0, places=6)

    def test_environment_sets_disable_crash_upload_by_default_and_allows_override(self):
        with tempfile.TemporaryDirectory() as raw:
            profile = Path(raw)
            with mock.patch.dict(crashpad.os.environ, {}, clear=True):
                env = crashpad.environment(profile)
            self.assertEqual(env["ZAN_DISABLE_CRASH_UPLOAD"], "1")
            self.assertNotIn("CHROME_HEADLESS", env)
            self.assertEqual(env["BREAKPAD_DUMP_LOCATION"], str((profile.resolve() / "Crashpad")))

            with mock.patch.dict(crashpad.os.environ, {"ZAN_DISABLE_CRASH_UPLOAD": "1"}, clear=True):
                env_enabled = crashpad.environment(profile, disable_crash_upload=False)
            self.assertNotIn("ZAN_DISABLE_CRASH_UPLOAD", env_enabled)
            self.assertNotIn("CHROME_HEADLESS", env_enabled)


class InitialProfileNameAndFastDeleteTest(unittest.TestCase):
    """Avoid idling on Chromium's 10s Local State timer at startup and before immediate shutdown."""

    def test_initial_profile_name_prefers_disk_then_sole_ui_row(self):
        browser = mock.MagicMock()
        browser.desktop.rename_profile_names.return_value = ["Your Zan"]
        with mock.patch.object(profiles, "catalog", lambda _p: {"Default": {"name": "DiskName"}}):
            self.assertEqual(profiles.initial_profile_name(browser), "DiskName")
        with mock.patch.object(profiles, "catalog", lambda _p: {}):
            self.assertEqual(profiles.initial_profile_name(browser), "Your Zan")
            browser.desktop.rename_profile_names.return_value = []
            self.assertIsNone(profiles.initial_profile_name(browser))
            browser.desktop.rename_profile_names.return_value = ["Your Zan", "Other"]
            self.assertIsNone(profiles.initial_profile_name(browser))

    def test_case_delete_wait_disk_false_checks_ui_without_polling_local_state(self):
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        catalog_calls = []
        with mock.patch.object(profiles, "catalog", lambda _p: catalog_calls.append(1) or {}), \
                mock.patch.object(profiles.time, "sleep"):
            profiles.case_delete(browser, wait_disk=False)
        self.assertEqual(catalog_calls, [])
        browser.click.assert_any_call("Delete Profile " + profiles.RENAMED, invoke=True, witness=None)
        browser.click.assert_any_call(
            "Confirm Delete Profile " + profiles.RENAMED,
            invoke=True,
            witness=("case_delete", "settings-delete"),
        )
        browser.check.assert_called_once_with("delete")

    def test_session_recovery_first_checkpoint_does_not_wait_for_preferences_timer(self):
        self.assertIsNone(session_recovery.first_session_checkpoint({}, {}))
        self.assertIsNone(session_recovery.first_session_checkpoint({}, {"Session_1": 8}))
        self.assertEqual(
            session_recovery.first_session_checkpoint({}, {"Session_1": 1864}),
            {"encrypted": {"Session_1": 1864}},
        )
        self.assertEqual(
            session_recovery.first_session_checkpoint({"Session_1": [True, False]}, {}),
            {"encrypted": {}},
        )
        # Final flush still strictly requires exit_type == Crashed and full save-delay/quiet windows.
        ready, reason, _ = session_recovery.session_flush_status(
            "Normal",
            {"Session_1": [True, True]},
            {"Session_1": 3328},
            {"Session_1": 1864},
            True,
            now=10.0,
            nav_ready_at=0.0,
            last_growth_at=5.0,
        )
        self.assertFalse(ready)
        self.assertIn("exit_type Crashed", reason)

    def test_session_recovery_mark_onboarding_seen_preserves_local_state(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            # Fresh profile with no Local State yet.
            session_recovery.mark_onboarding_seen(profile)
            data = json.loads((profile / "Local State").read_text(encoding="utf8"))
            self.assertEqual(data, {"zan": {"onboarding_seen": True}})

            # Existing Local State with os_crypt / profile / other zan keys preserved.
            (profile / "Local State").write_text(
                json.dumps({
                    "os_crypt": {"encrypted_key": "RFBBUEk="},
                    "profile": {"info_cache": {"Default": {"name": "Your Zan"}}},
                    "zan": {"other_flag": 42},
                }),
                encoding="utf8",
            )
            session_recovery.mark_onboarding_seen(profile)
            merged = json.loads((profile / "Local State").read_text(encoding="utf8"))
            self.assertEqual(merged["os_crypt"], {"encrypted_key": "RFBBUEk="})
            self.assertEqual(merged["profile"]["info_cache"]["Default"]["name"], "Your Zan")
            self.assertEqual(merged["zan"], {"other_flag": 42, "onboarding_seen": True})

            # native_restart writes zan.onboarding_seen before launching without extra flags.
            (profile / "Local State").unlink()
            seen_before_launch = []

            class FakeLaunch:
                def __init__(self, *args):
                    self.args = args

                def __enter__(self):
                    raw = json.loads((profile / "Local State").read_text(encoding="utf8"))
                    seen_before_launch.append((self.args, raw))
                    raise RuntimeError("stop-after-launch-check")

                def __exit__(self, *_):
                    return False

            server = mock.MagicMock()
            server.lock = mock.MagicMock()
            server.hits = {}
            with mock.patch.object(session_recovery, "native_launch", FakeLaunch):
                with self.assertRaisesRegex(RuntimeError, "stop-after-launch-check"):
                    session_recovery.native_restart("zan.exe", profile, None, server, lambda *a: None)
            self.assertEqual(len(seen_before_launch), 1)
            launch_args, local_state = seen_before_launch[0]
            self.assertEqual(launch_args, ("zan.exe", profile, None))
            self.assertTrue(local_state["zan"]["onboarding_seen"])

            # Windows PermissionError held-once retries and preserves existing keys.
            existing = {
                "os_crypt": {"encrypted_key": "RFBBUEk="},
                "profile": {"info_cache": {"Default": {"name": "Your Zan"}}},
            }
            local_state_path = profile / "Local State"
            local_state_path.write_text(json.dumps(existing), encoding="utf8")
            real_read_text = Path.read_text
            calls = []

            def held_once(self_path, *a, **kw):
                if self_path == local_state_path and not calls:
                    calls.append(1)
                    err = PermissionError(13, "sharing violation")
                    err.winerror = 32
                    raise err
                return real_read_text(self_path, *a, **kw)

            sleeps = []
            with mock.patch.object(session_recovery.sys, "platform", "win32"), \
                    mock.patch.object(Path, "read_text", held_once):
                session_recovery.mark_onboarding_seen(profile, retries=3, sleep=sleeps.append)
            self.assertEqual(len(calls), 1)
            self.assertEqual(len(sleeps), 1)
            preserved = json.loads(local_state_path.read_text(encoding="utf8"))
            self.assertEqual(preserved["os_crypt"], existing["os_crypt"])
            self.assertEqual(preserved["profile"], existing["profile"])
            self.assertTrue(preserved["zan"]["onboarding_seen"])

            # Persistent PermissionError raises instead of wiping Local State with {}.
            local_state_path.write_text(json.dumps(existing), encoding="utf8")

            def always_held(self_path, *a, **kw):
                if self_path == local_state_path:
                    err = PermissionError(13, "sharing violation")
                    err.winerror = 32
                    raise err
                return real_read_text(self_path, *a, **kw)

            with mock.patch.object(session_recovery.sys, "platform", "win32"), \
                    mock.patch.object(Path, "read_text", always_held):
                with self.assertRaises(PermissionError):
                    session_recovery.mark_onboarding_seen(profile, retries=2, sleep=lambda _: None)
            self.assertEqual(json.loads(local_state_path.read_text(encoding="utf8")), existing)


if __name__ == "__main__":
    unittest.main()
