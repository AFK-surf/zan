"""Unit tests for reading Profile names from Chromium's Local State after a clean shutdown."""
from contextlib import ExitStack, contextmanager, redirect_stdout
import io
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


@contextmanager
def _tmp_ctx(prefix):
    with tempfile.TemporaryDirectory(prefix=prefix) as d:
        yield Path(d)


@contextmanager
def _provider_ctx():
    yield ("http://127.0.0.1:0", None)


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

        @contextmanager
        def ctx(*a, **k):
            yield browser

        with mock.patch.object(profiles.TRACE, "enabled", True), \
                mock.patch.object(profiles.TRACE, "check_complete", lambda: events.append("trace_complete")), \
                mock.patch.object(profiles, "scratch", _tmp_ctx), \
                mock.patch.object(profiles, "launch", ctx), \
                mock.patch.object(profiles, "catalog", lambda _p: {}), \
                mock.patch.object(profiles, "names_on_disk", lambda _p: (events.append("names_on_disk"), {"Default": "Your Zan"})[1]), \
                mock.patch.object(profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]), \
                mock.patch.object(profiles, "case_rename", lambda _b, _c: events.append("rename")), \
                mock.patch.object(profiles, "case_drag_before", lambda _b: events.append("drag")), \
                mock.patch.object(profiles, "check_navigation", lambda _b, _u, **k: events.append("nav")), \
                mock.patch.object(profiles.app_menu, "check_pages", lambda _b, _u, **k: events.append("app_menu")), \
                mock.patch.object(profiles, "case_compact_spaces", lambda _b: events.append("compact_spaces")), mock.patch.object(profiles, "check_sidebar_settings_entries", lambda _e, _l: events.append("settings_gear")), \
                mock.patch.object(profiles, "case_switch", lambda _b, _o, _m: events.append("switch")), \
                mock.patch.object(profiles, "case_delete", lambda _b, _c=None, wait_disk=True: events.append(f"delete:{wait_disk}")):
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"))

        self.assertEqual(events, [
            "settings", "create:False", "rename", "click:Close Settings",
            "drag", "nav", "app_menu", "compact_spaces",
            "settings", "switch", "delete:False", "names_on_disk", "settings_gear", "trace_complete",
        ])

    def test_profiles_schedules_create_before_check_tabs_and_reads_id_after(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (events.append(f"profile_id:{name}"), "Profile 1" if name == profiles.NAME else "Default")[1]

        @contextmanager
        def ctx(*a, **k):
            yield browser

        disk_snapshots = iter([
            {"Default": "HandoffHome", "Profile 1": profiles.RENAMED},
            {"Default": "HandoffHome"},
        ])
        @contextmanager
        def recovery_ctx(*a, **k):
            events.append("recovery_phase1")
            yield lambda: events.append("recovery_finish")

        with mock.patch.object(profiles.TRACE, "enabled", False), \
                mock.patch.object(profiles, "recovery_session", recovery_ctx), \
                mock.patch.object(profiles, "search_provider", _provider_ctx), \
                mock.patch.object(profiles, "only_page", lambda _b: {"targetId": "t1"}), \
                mock.patch.object(profiles, "check_search", lambda *a: events.append("search")), \
                mock.patch.object(profiles, "check_windows", lambda *a: events.append("windows")), \
                mock.patch.object(profiles, "check_navigation", lambda *a, **k: events.append("nav")), \
                mock.patch.object(profiles, "restore_control_page", lambda *a, **k: events.append("restore")), \
                mock.patch.object(profiles, "scratch", _tmp_ctx), \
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

        self.assertLess(events.index("recovery_phase1"), events.index("create:False"))
        self.assertLess(events.index("create:False"), events.index("search"))
        self.assertLess(events.index("search"), events.index("windows"))
        self.assertLess(events.index("windows"), events.index("nav"))
        self.assertLess(events.index("nav"), events.index("restore"))
        self.assertLess(events.index("restore"), events.index("check_tabs"))
        self.assertLess(events.index("check_tabs"), events.index(f"profile_id:{profiles.NAME}"))
        self.assertLess(events.index("switch"), events.index("recovery_finish"))
        self.assertLess(events.index("recovery_finish"), events.index("delete:Profile 1:False"))
        self.assertIn("rename:Profile 1", events)
        self.assertIn("delete:Profile 1:False", events)


class BoundedPollBackoffTest(unittest.TestCase):
    """Positive condition polls use 25ms->100ms bounded backoff without shortening timeouts."""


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
        browser.click.assert_any_call(
            "Delete Profile " + profiles.RENAMED,
            invoke=True,
            witness=None,
            control_type="Button",
        )
        browser.click.assert_any_call(
            "Confirm Delete Profile " + profiles.RENAMED,
            invoke=True,
            witness=("case_delete", "settings-delete"),
            control_type="Button",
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

            @contextmanager
            def fake_launch(*args):
                seen_before_launch.append((args, json.loads((profile / "Local State").read_text(encoding="utf8"))))
                raise RuntimeError("stop-after-launch-check")
                yield

            server = mock.MagicMock()
            server.lock = mock.MagicMock()
            server.hits = {}
            with mock.patch.object(session_recovery, "native_launch", fake_launch):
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

    def test_native_launch_windows_warp_and_require_remote(self):
        cases = (
            ("win32", "windows", "zan.exe", ["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"], {"allow_remote": True, "require_remote": True}),
            ("darwin", "mac", "/app/Zan", [], {}),
        )
        for plat, mod_name, exe, expected_gpu_flags, expected_desktop_kw in cases:
            with self.subTest(platform=plat), tempfile.TemporaryDirectory() as tmp:
                profile = Path(tmp)
                proc = mock.MagicMock(pid=4321)
                proc.poll.return_value = 0
                popen_cm = mock.MagicMock()
                popen_cm.__enter__.return_value = proc
                desktop_cls = mock.MagicMock()
                fake_mod = mock.MagicMock(DesktopInput=desktop_cls)
                with mock.patch.object(session_recovery.sys, "platform", plat), \
                        mock.patch.dict(sys.modules, {mod_name: fake_mod}), \
                        mock.patch.object(session_recovery.subprocess, "Popen", return_value=popen_cm) as popen, \
                        mock.patch.object(session_recovery, "environment", return_value={"K": "V"}), \
                        mock.patch.object(session_recovery, "verify_handler", return_value=None), \
                        mock.patch.object(session_recovery, "wind_down"), \
                        mock.patch.object(session_recovery, "no_dumps"), \
                        mock.patch.object(session_recovery.frame_intervals, "check"):
                    with session_recovery.native_launch(exe, profile, Path("/tmp/lib"), "--no-first-run") as got:
                        self.assertEqual(got, (proc, desktop_cls.return_value))
                popen.assert_called_once_with(
                    [exe, f"--user-data-dir={profile}", *expected_gpu_flags, "--no-first-run"],
                    env={"K": "V"},
                )
                desktop_cls.assert_called_once_with(4321, **expected_desktop_kw)


class DebrittleAndReportAllTest(unittest.TestCase):
    """Offline tests for non-fail-fast run_ci_suites, debrittled guards, control-type scoping, and settings_local."""

    def test_run_ci_suites_runs_all_phases_and_aggregates_failures(self):
        ran = []

        def fake_profiles(b, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
            ran.append(("profiles", profiles.TRACE.enabled, include_e2e, smoke))
            if not profiles.TRACE.enabled:
                raise RuntimeError("profiles boom")
            profiles.timed_case("trace.fake", lambda: None)

        def fake_sidebar(b, lib):
            ran.append(("sidebar", profiles.TRACE.enabled))

        def fake_layout(b, lib):
            ran.append(("layout", profiles.TRACE.enabled))
            raise ValueError("layout boom")

        buf = io.StringIO()
        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fake_profiles), \
                mock.patch.object(profiles, "check_sidebar_actions", fake_sidebar), \
                mock.patch.object(profiles, "layout_cases", fake_layout), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(buf):
            profiles.TRACE.enabled = False
            with self.assertRaises(RuntimeError) as ctx:
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"))
            self.assertFalse(profiles.TRACE.enabled)

        self.assertEqual(ran, [
            ("profiles", False, True, False),
            ("sidebar", False),
            ("layout", False),
            ("profiles", True, False, False),
        ])
        msg = str(ctx.exception)
        self.assertIn("Run profiles: profiles boom", msg)
        self.assertIn("Run layout: layout boom", msg)
        out = buf.getvalue()
        self.assertIn("::error::[phase=Run profiles] profiles boom", out)
        self.assertIn("::error::[phase=Run layout] layout boom", out)
        self.assertIn("[timing] suites_total ", out)


class CiTierSmokeAndTimingTest(unittest.TestCase):
    """Behavior contracts for --tier smoke|full, per-case timing, and zero-case fail-closed guard."""

    def test_run_ci_suites_smoke_runs_profiles_smoke_and_trace_only(self):
        events = []

        def fake_profiles(b, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
            events.append(("profiles", profiles.TRACE.enabled, include_multiselect, include_e2e, smoke, b, lib))
            profiles.timed_case("trace.case_create" if profiles.TRACE.enabled else "profiles.case_create", lambda: None)

        def fail_unexpected(*_a, **_k):
            raise AssertionError("smoke tier must not run sidebar or layout")

        for plat in ("darwin", "win32"):
            events.clear()
            buf = io.StringIO()
            with mock.patch.object(profiles.sys, "platform", plat), \
                    mock.patch.object(profiles, "check_profiles", fake_profiles), \
                    mock.patch.object(profiles, "check_sidebar_actions", fail_unexpected), \
                    mock.patch.object(profiles, "layout_cases", fail_unexpected), \
                    mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                    mock.patch.object(profiles.win_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                    mock.patch.object(profiles.TRACE, "configure",
                                      side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                    redirect_stdout(buf):
                profiles.TRACE.enabled = False
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")
                self.assertFalse(profiles.TRACE.enabled)
            self.assertEqual(events, [
                ("profiles", False, False, True, True, Path("/tmp/app"), Path("/tmp/ui")),
                ("profiles", True, False, False, False, Path("/tmp/app"), Path("/tmp/swapped")),
            ])
            out = buf.getvalue()
            self.assertIn("[timing] case=profiles.case_create ms=", out)
            self.assertIn("[timing] case=trace.case_create ms=", out)
            self.assertIn("[tier=smoke] phases=Run profiles,Run trace executed_cases=2 cases=profiles.case_create,trace.case_create", out)

    def test_run_ci_suites_fails_closed_on_zero_cases_or_smoke_failure(self):
        def noop_profiles(*_a, **_k):
            pass

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", noop_profiles), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "executed 0 cases"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

        def fail_trace(*_a, **_k):
            if profiles.TRACE.enabled:
                raise RuntimeError("trace contract failed")
            profiles.timed_case("profiles.ok", lambda: None)

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fail_trace), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "Run trace: trace contract failed"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

        def fail_profiles(*_a, **_k):
            if not profiles.TRACE.enabled:
                raise RuntimeError("profiles smoke failed")
            profiles.timed_case("trace.ok", lambda: None)

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fail_profiles), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "Run profiles: profiles smoke failed"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

    def test_check_profiles_smoke_single_launch_skips_recovery_delete_and_multiselect(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.desktop.rename_profile_names.return_value = ["Your Zan"]
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (
            events.append(f"profile_id:{name}"),
            "Profile 1" if name == profiles.NAME else "Default",
        )[1]

        @contextmanager
        def ctx(*a, **k):
            events.append(("launch", k.get("dedicated_pgid"), k.get("verify_residuals")))
            yield browser

        def fail_called(name):
            def _boom(*_a, **_k):
                raise AssertionError(f"{name} must not run in smoke mode")
            return _boom

        with ExitStack() as stack:
            for target, attr, repl in (
                (profiles.TRACE, "enabled", False),
                (profiles.e2e_checks, "verify_host_binary", lambda exe, lib: events.append(("host_check", exe, lib))),
                (profiles.e2e_checks, "verify_in_launch",
                 lambda _b, _u, tid, restore: (events.append(("e2e_inline", tid)), restore())),
                (profiles, "recovery_session", fail_called("recovery_session")),
                (profiles, "search_provider", _provider_ctx),
                (profiles, "only_page", lambda _b: {"targetId": "t1"}),
                (profiles, "check_search", lambda *a: events.append("search")),
                (profiles, "check_windows", lambda *a: events.append("windows")),
                (profiles, "check_navigation", lambda *a, **k: events.append("nav")),
                (profiles, "restore_control_page", lambda *a, **k: events.append("restore")),
                (profiles, "scratch", _tmp_ctx),
                (profiles, "launch", ctx),
                (profiles, "catalog", lambda _p: {}),
                (profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]),
                (profiles, "check_tabs", lambda _b, _u: events.append("check_tabs")),
                (profiles, "switch_rename_editor", fail_called("switch_rename_editor")),
                (profiles, "case_rename", lambda _b, cid: events.append(f"rename:{cid}")),
                (profiles, "case_switch", lambda _b, _o, _m: events.append("switch")),
                (profiles, "names_on_disk", lambda _p: (events.append("names_on_disk"), {"Default": "Your Zan", "Profile 1": profiles.RENAMED})[1]),
                (profiles, "case_delete", fail_called("case_delete")),
                (profiles.subprocess, "run", fail_called("e2e_subprocess")),
            ):
                stack.enter_context(mock.patch.object(target, attr, repl))
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"), include_multiselect=False, include_e2e=True, smoke=True)

        launches = [e for e in events if isinstance(e, tuple) and e[0] == "launch"]
        self.assertEqual(launches, [("launch", True, True)])
        self.assertIn(("host_check", Path("/bin/true"), Path("/tmp/lib")), events)
        self.assertIn(("e2e_inline", "t1"), events)
        self.assertIn("search", events)
        self.assertIn("windows", events)
        self.assertIn("nav", events)
        self.assertIn("check_tabs", events)
        self.assertIn("rename:Profile 1", events)
        self.assertIn("switch", events)
        self.assertIn("names_on_disk", events)

    def test_cli_rejects_tier_smoke_outside_suite_ci(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exe = root / "chrome"
            exe.write_bytes(b"exe")
            manifest = root / "engine-manifest.json"
            manifest.write_text(json.dumps({"engineVersion": "0.5.26", "chromiumVersion": "159.0.0.0"}), encoding="utf-8")
            for suite in ("profiles", "sidebar", "layout"):
                with self.subTest(suite=suite), \
                        mock.patch.object(profiles.TRACE, "enabled", False), \
                        mock.patch.object(sys, "argv", ["profiles.py", "--suite", suite, "--tier", "smoke", "--exe", str(exe), "--manifest", str(manifest)]):
                    with self.assertRaisesRegex(RuntimeError, "--tier smoke requires --suite ci"):
                        profiles.main()


if __name__ == "__main__":
    unittest.main()
