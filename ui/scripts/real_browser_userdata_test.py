#!/usr/bin/env python3
"""Mock host for the real-browser gate's user-data directory: reads beside a writing
Chromium, a delete that waits out held files, and the order in which a launch closes.

Clocks and the browser are scripted. Files are real, and on Windows so are the
handles that hold them."""
import contextlib
import io
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
import userdata  # noqa: E402

# profiles.py with the gate's dependencies, which the offline runners do not install, stood in for.
STUBS = {name: types.ModuleType(name) for name in ("psutil", "websocket", "mac", "windows")}
STUBS["mac"].DesktopInput = STUBS["windows"].DesktopInput = mock.Mock()
with mock.patch.dict(sys.modules, STUBS):
    import profiles  # noqa: E402

WINDOWS = sys.platform == "win32"
IN_USE = "The process cannot access the file because it is being used by another process"


def sharing_violation(path):
    error = PermissionError(13, IN_USE, str(path))
    error.winerror = 32
    return error


class Ticks:
    """Time that only passes when the code under test sleeps."""

    def __init__(self, on_sleep=None, breath=0):
        self.now = 0.0
        self.sleeps = []
        self.on_sleep = on_sleep
        self.breath = breath

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds
        if self.on_sleep:
            self.on_sleep(len(self.sleeps))
        # Real files can be held for a moment by a real scanner: let it finish.
        time.sleep(min(seconds, self.breath))


class Case(unittest.TestCase):
    def setUp(self):
        # Removed by the test itself; this only clears what a failed assertion leaves.
        self.root = Path(tempfile.mkdtemp(prefix="zan-userdata-test-"))
        self.addCleanup(userdata.shutil.rmtree, self.root, ignore_errors=True)

    def tree(self):
        """A profile shaped like the one the gate could not delete."""
        profile = self.root / "profile"
        cache = profile / "Default" / "Cache" / "Cache_Data"
        cache.mkdir(parents=True)
        (cache / "sqldb0").write_bytes(b"cache")
        (cache / "index").write_bytes(b"index")
        (profile / "Local State").write_text("{}", encoding="utf8")
        return profile, cache / "sqldb0"


class ReadTest(Case):
    def test_absent_then_present(self):
        path = self.root / "DevToolsActivePort"
        self.assertIsNone(userdata.read(path))
        path.write_text("9222\n/devtools/browser/id", encoding="utf8")
        self.assertEqual(userdata.read(path).splitlines(), ["9222", "/devtools/browser/id"])

    def denied(self, platform, winerror):
        error = PermissionError(13, "Permission denied")
        error.winerror = winerror
        path = mock.Mock()
        path.read_text.side_effect = error
        with mock.patch.object(userdata.sys, "platform", platform):
            return userdata.read(path)

    def test_a_writer_on_windows_reads_as_not_ready(self):
        # open() reports the denial through errno alone; os-level calls carry the code.
        for winerror in (None, 5, 32, 33):
            self.assertIsNone(self.denied("win32", winerror))

    def test_other_denials_are_errors(self):
        with self.assertRaises(PermissionError):
            self.denied("win32", 1314)  # A privilege is missing: waiting will not help.
        with self.assertRaises(PermissionError):
            self.denied("darwin", None)

    @unittest.skipUnless(WINDOWS, "needs a Windows file handle")
    def test_real_unshared_writer(self):
        import ctypes
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel.CreateFileW.restype = wintypes.HANDLE
        path = self.root / "DevToolsActivePort"
        # A writer that shares nothing: GENERIC_WRITE, share mode 0, CREATE_ALWAYS.
        handle = kernel.CreateFileW(str(path), 0x40000000, 0, None, 2, 0x80, None)
        self.assertNotEqual(handle, wintypes.HANDLE(-1).value)
        try:
            with self.assertRaises(PermissionError):
                path.read_text()
            self.assertIsNone(userdata.read(path))
        finally:
            kernel.CloseHandle(wintypes.HANDLE(handle))
        path.write_text("9222\n/devtools/browser/id", encoding="utf8")
        self.assertEqual(len(userdata.read(path).splitlines()), 2)


class RemoveTest(Case):
    def flaky(self, name, failures):
        """os.unlink or os.rmdir, refusing `name` the first `failures` times as Windows does."""
        real = getattr(os, name)
        calls = []

        def call(path, *args, **kwargs):
            if os.path.basename(os.fspath(path)) in failures:
                calls.append(path)
                if len(calls) <= failures[os.path.basename(os.fspath(path))]:
                    raise sharing_violation(path)
            return real(path, *args, **kwargs)

        return mock.patch.object(os, name, call), calls

    def test_file_released_after_three_refusals(self):
        profile, _ = self.tree()
        ticks = Ticks(breath=.02)
        patch, calls = self.flaky("unlink", {"sqldb0": 3})
        with patch:
            userdata.remove(profile, sleep=ticks.sleep, clock=ticks.clock)
        self.assertFalse(profile.exists())
        self.assertEqual(len(calls), 4)
        self.assertEqual(ticks.sleeps[:3], [.05, .1, .2])

    def test_directory_released_after_two_refusals(self):
        profile, _ = self.tree()
        ticks = Ticks(breath=.02)
        patch, calls = self.flaky("rmdir", {"Cache_Data": 2})
        with patch:
            userdata.remove(profile, sleep=ticks.sleep, clock=ticks.clock)
        self.assertFalse(profile.exists())
        self.assertEqual(len(calls), 3)
        self.assertEqual(ticks.sleeps[:2], [.05, .1])

    def test_file_never_released_fails_within_bounds_and_is_named(self):
        profile, held = self.tree()
        ticks = Ticks()
        patch, calls = self.flaky("unlink", {"sqldb0": 10 ** 6})
        with patch, self.assertRaises(RuntimeError) as failure:
            userdata.remove(profile, seconds=10, sleep=ticks.sleep, clock=ticks.clock)
        message = str(failure.exception)
        self.assertGreaterEqual(ticks.now, 10)
        self.assertLess(ticks.now, 11)
        self.assertLessEqual(max(ticks.sleeps), 1)
        self.assertGreater(len(calls), 10)
        self.assertIn(f"Could not delete {profile} in 10s:", message)
        self.assertIn(IN_USE, message)
        self.assertIn("sqldb0", message)
        # Only the held file is reported, not each directory it keeps from being removed.
        self.assertEqual(message.count("held by"), 1)
        self.assertTrue(held.exists())
        self.assertEqual(sorted(p.name for p in profile.rglob("*") if p.is_file()), ["sqldb0"])

    def test_a_long_list_of_held_files_is_cut_short(self):
        profile, held = self.tree()
        for index in range(11):
            (held.parent / f"f_{index:06x}").write_bytes(b"entry")
        ticks = Ticks()
        patch, _ = self.flaky("unlink", dict.fromkeys(os.listdir(held.parent), 10 ** 6))
        with patch, self.assertRaises(RuntimeError) as failure:
            userdata.remove(profile, seconds=1, sleep=ticks.sleep, clock=ticks.clock)
        message = str(failure.exception)
        self.assertEqual(message.count("held by"), 8)
        self.assertEqual(message.splitlines()[-1], "  and 5 more")

    def test_missing_directory_is_already_removed(self):
        ticks = Ticks()
        userdata.remove(self.root / "never-made", sleep=ticks.sleep, clock=ticks.clock)
        self.assertEqual(ticks.sleeps, [])

    @unittest.skipUnless(WINDOWS, "needs a Windows file handle")
    def test_real_handle_released_while_waiting(self):
        profile, held = self.tree()
        handle = open(held, "rb")
        self.addCleanup(handle.close)
        with self.assertRaises(PermissionError) as denied:
            os.unlink(held)
        self.assertEqual(denied.exception.winerror, 32)
        ticks = Ticks(on_sleep=lambda count: count == 3 and handle.close(), breath=.02)
        userdata.remove(profile, sleep=ticks.sleep, clock=ticks.clock)
        self.assertFalse(profile.exists())
        self.assertEqual(ticks.sleeps[:3], [.05, .1, .2])

    @unittest.skipUnless(WINDOWS, "needs a Windows file handle")
    def test_real_process_that_exits_on_its_own_is_waited_out(self):
        # What the browser's children do: hold a file, then exit a little later, unasked.
        profile, held = self.tree()
        code = "import sys, time; f = open(sys.argv[1], 'rb'); print('held', flush=True); time.sleep(.6)"
        child = subprocess.Popen([sys.executable, "-c", code, str(held)], stdout=subprocess.PIPE)
        try:
            self.assertEqual(child.stdout.readline().strip(), b"held")
            with self.assertRaises(PermissionError) as denied:
                os.unlink(held)
            self.assertEqual(denied.exception.winerror, 32)
            userdata.remove(profile)
            self.assertFalse(profile.exists())
            self.assertEqual(child.wait(timeout=5), 0)
        finally:
            child.kill()
            child.wait()
            child.stdout.close()

    @unittest.skipUnless(WINDOWS, "needs a Windows file handle")
    def test_real_handle_never_released_names_the_file_and_its_holder(self):
        profile, held = self.tree()
        handle = open(held, "rb")
        self.addCleanup(handle.close)
        ticks = Ticks(breath=.02)
        with self.assertRaises(RuntimeError) as failure:
            userdata.remove(profile, seconds=3, sleep=ticks.sleep, clock=ticks.clock)
        message = str(failure.exception)
        self.assertIn("[WinError 32]", message)
        self.assertIn("sqldb0", message)
        self.assertEqual(message.count("held by"), 1)
        # The Restart Manager is a best-effort witness: when it answers, it names us.
        named = userdata.holders(held)
        print("Restart Manager holders:", named)
        if named:
            self.assertTrue(any(name.endswith(f" {os.getpid()}") for name in named), named)
            self.assertIn(f" {os.getpid()}'", message)
        handle.close()
        userdata.remove(profile, sleep=ticks.sleep, clock=ticks.clock)
        self.assertFalse(profile.exists())

    @unittest.skipUnless(WINDOWS, "the read-only attribute blocks deletes only on Windows")
    def test_read_only_file_is_deleted(self):
        profile, held = self.tree()
        os.chmod(held, 0o400)
        with self.assertRaises(PermissionError):
            os.unlink(held)
        ticks = Ticks(breath=.02)
        userdata.remove(profile, sleep=ticks.sleep, clock=ticks.clock)
        self.assertFalse(profile.exists())
        self.assertEqual(ticks.sleeps[:1], [.05])


class SettleTest(unittest.TestCase):
    def steps(self, faults):
        ran = []

        def step(index):
            ran.append(index)
            if faults.get(index):
                raise faults[index]

        return ran, [lambda index=index: step(index) for index in range(4)]

    def test_a_passing_run_fails_on_its_first_closing_fault_after_every_step_ran(self):
        first, second = PermissionError("the first fault"), RuntimeError("the second fault")
        ran, steps = self.steps({1: first, 3: second})
        output = io.StringIO()
        with contextlib.redirect_stdout(output), self.assertRaises(PermissionError) as raised:
            userdata.settle(False, *steps)
        self.assertIs(raised.exception, first)
        self.assertEqual(ran, [0, 1, 2, 3])
        self.assertEqual(output.getvalue(), "Also failed while closing: RuntimeError: the second fault\n")

    def test_a_failing_run_only_prints_closing_faults(self):
        ran, steps = self.steps({0: OSError("socket gone"), 2: subprocess.TimeoutExpired("zan", 5)})
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            userdata.settle(True, *steps)
        self.assertEqual(ran, [0, 1, 2, 3])
        self.assertEqual(output.getvalue().splitlines(),
                         ["Also failed while closing: OSError: socket gone",
                          "Also failed while closing: TimeoutExpired: Command 'zan' timed out after 5 seconds"])

    def test_nothing_to_report(self):
        ran, steps = self.steps({})
        userdata.settle(False, *steps)
        userdata.settle(True, *steps)
        self.assertEqual(ran, [0, 1, 2, 3] * 2)


class ScratchTest(Case):
    def test_directory_lives_for_the_block(self):
        with userdata.scratch("zan-userdata-test-") as directory:
            self.assertTrue(directory.is_dir())
            (directory / "Local State").write_text("{}", encoding="utf8")
        self.assertFalse(directory.exists())

    def test_the_run_s_failure_is_not_replaced_by_a_failed_delete(self):
        for fault in (RuntimeError("Could not delete it"), PermissionError("Could not delete it")):
            output = io.StringIO()
            with mock.patch.object(userdata, "remove", side_effect=fault) as remove:
                with contextlib.redirect_stdout(output), self.assertRaisesRegex(KeyError, "the real failure"):
                    with userdata.scratch("zan-userdata-test-") as directory:
                        raise KeyError("the real failure")
            remove.assert_called_once_with(directory)
            self.assertIn("Could not delete it", output.getvalue())
            userdata.remove(directory)

    def test_a_failed_delete_fails_a_passing_run(self):
        with mock.patch.object(userdata, "remove", side_effect=RuntimeError("Could not delete it")):
            with self.assertRaisesRegex(RuntimeError, "Could not delete it"):
                with userdata.scratch("zan-userdata-test-") as directory:
                    pass
        userdata.remove(directory)


class SuiteTest(unittest.TestCase):
    def run_suites(self, *args, fail=False, marked=False, packaged=False):
        calls = []
        def profiles_case(exe, lib):
            calls.append("profiles")
            if fail:
                raise RuntimeError("profiles failed")

        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        exe = Path(tmp.name, "Zan.app", "Contents", "MacOS", "Zan")
        lib = (exe.parents[1] / "Frameworks/libzan_remote.dylib" if sys.platform == "darwin"
               else exe.with_name("zan_invar_shell.dll"))
        exe.parent.mkdir(parents=True)
        exe.touch()
        lib.parent.mkdir(exist_ok=True)
        if sys.platform == "darwin":
            lib.with_name("libzan_invar_gpu.dylib").touch()
        lib.write_bytes(b"ZAN_TEST_ACTION_TRACE_FILE" if marked else b"production")
        argv = ["profiles.py", "--exe", str(exe), "--manifest", str(ROOT / "engine-manifest.json"), *args]
        if not packaged:
            argv.extend(["--ui", str(lib)])
        with mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(io.StringIO()), \
                mock.patch.object(profiles, "layout_cases", lambda exe, lib: calls.append("layout")), \
                mock.patch.object(profiles, "check_profiles", profiles_case), \
                mock.patch.object(profiles, "check_sidebar_actions", lambda exe, lib: calls.append("sidebar")):
            if fail:
                with self.assertRaisesRegex(RuntimeError, "profiles failed"):
                    profiles.main()
            else:
                profiles.main()
        return calls

    def test_default_runs_both_in_order_and_stops_at_first_failure(self):
        self.assertEqual(self.run_suites(), ["profiles", "sidebar"])
        self.assertEqual(self.run_suites(fail=True), ["profiles"])

    def test_named_suite_runs_alone(self):
        for name in ("profiles", "sidebar", "layout"):
            self.assertEqual(self.run_suites("--suite", name), [name])

    def test_trace_requires_explicit_profiles_and_instrumented_ui(self):
        with mock.patch.object(profiles.TRACE, "enabled", True):
            for args in ((), ("--suite", "layout"), ("--suite", "sidebar")):
                with self.subTest(args=args), self.assertRaisesRegex(RuntimeError, "explicit --suite profiles"):
                    self.run_suites(*args, marked=True)
            with self.assertRaisesRegex(RuntimeError, "instrumentation"):
                self.run_suites("--suite", "profiles")
            with self.assertRaisesRegex(RuntimeError, "instrumentation"):
                self.run_suites("--suite", "profiles", marked=True, packaged=True)
            self.assertEqual(self.run_suites("--suite", "profiles", marked=True), ["profiles"])
        with self.assertRaisesRegex(RuntimeError, "instrumentation"):
            self.run_suites("--suite", "profiles", marked=True)


class SidebarSnapshotTest(unittest.TestCase):
    def setUp(self):
        self.browser = mock.Mock(proc=None)
        sleep = mock.patch.object(profiles.time, "sleep")
        self.addCleanup(sleep.stop)
        sleep.start()

    def test_folder_creation_needs_both_ids_in_one_read(self):
        keep = {"FolderToKeep": {"id": "a"}}
        other = {"FolderToExercise": {"id": "b"}}
        snapshots = [keep, other, {}, {**keep, **other}]
        with mock.patch.object(profiles, "folders", side_effect=snapshots):
            self.assertEqual(profiles.saved_folder_ids(self.browser),
                             {"FolderToKeep": "a", "FolderToExercise": "b"})

    def check_transition(self, read, both, kept, keep, stale, delete):
        # A transient read failure at restart, then a saved deletion with the UI still catching up.
        states = ([], [keep, keep], *[[keep, label] for label in stale], [keep])

        def snapshots():
            yield {}
            yield both
            for visible in states:
                self.browser.desktop.find.side_effect = lambda label: [s for s in visible if s == label]
                yield kept

        with mock.patch.object(profiles, read, side_effect=snapshots()) as reads:
            delete()
            self.assertEqual(reads.call_count, 2 + len(states))

    def test_folder_must_keep_exactly_one_surviving_row(self):
        kept = {"FolderToKeep": {"id": "a"}}
        both = {**kept, "FolderToExercise": {"id": "b"}}
        ids = {"FolderToKeep": "a", "FolderToExercise": "b"}
        self.check_transition("folders", both, kept, "Delete Folder FolderToKeep",
                              ["Delete Folder FolderToExercise"],
                              lambda: profiles.case_delete_folder(self.browser, ids))

    def test_space_checks_settings_before_closing_then_scopes_buttons_to_sidebar(self):
        kept = {"a": {"name": "MorningSpace"}}
        both = {**kept, "b": {"name": "AfternoonSpace"}}
        ids = {"MorningSpace": "a", "AfternoonSpace": "b"}
        stale = ["Delete Space AfternoonSpace", "Confirm Delete Space AfternoonSpace"]
        settings = ["Filter Settings", "Close Settings"]
        # Missing or duplicate root, missing or duplicate survivor, stale deletion, then settled.
        states = [([], 0, 0), ([1, 2], 1, 0), ([1], 0, 0), ([1], 2, 0), ([1], 1, 1), ([1], 1, 0)]
        counts = {}

        def snapshots():
            yield {}
            yield both
            for rows, labels in ((both, []), (kept, [stale[0]]), (kept, [stale[1]]), (kept, [])):
                settings[2:] = labels
                yield rows

        def find(label, **scope):
            if label == "Sidebar":
                self.assertFalse(settings)
                sidebar, morning, afternoon = states.pop(0)
                counts.update({"Space MorningSpace": morning, "Space AfternoonSpace": afternoon})
                return sidebar
            if label.startswith("Space "):
                if sys.platform == "darwin":
                    self.assertEqual(scope, {"roots": [1], "role": "AXButton"})
                else:
                    self.assertEqual(scope, {"within": 1, "buttons_only": True})
                return [1] * counts[label]
            return [item for item in settings if item == label]

        def close(label):
            self.assertEqual(label, "Close Settings")
            self.assertEqual(settings, ["Filter Settings", "Close Settings"])
            settings.clear()

        self.browser.desktop.find.side_effect = find
        self.browser.click.side_effect = close
        with mock.patch.object(profiles, "stored_spaces", side_effect=snapshots()):
            profiles.case_delete_space(self.browser, ids)
        self.browser.click.assert_called_once_with("Close Settings")
        self.assertFalse(states)

    def test_popup_waits_for_visible_focused_marker_before_one_escape(self):
        ext = profiles.extensions
        target = {"targetId": "popup", "url": "chrome-extension://" + "a" * 32 + "/fixture.html"}
        states = [("hidden", True, ext.MARKER), ("visible", False, ext.MARKER),
                  ("visible", True, None), ("visible", True, ext.MARKER)]
        targets = iter([[], [target], [target], []])
        events = []

        def cdp(method, **kwargs):
            if method == "Target.getTargets":
                return {"targetInfos": next(targets)}
            if method == "Target.attachToTarget":
                self.assertEqual(kwargs["targetId"], "popup")
                return {"sessionId": "attached"}
            if method == "Runtime.evaluate":
                self.assertEqual(kwargs["session"], "attached")
                visibility, focus, marker = states.pop(0)
                value = {"visibility": visibility, "focus": focus, "marker": marker}
                for token in ("document.visibilityState", "document.hasFocus()", "#fixture"):
                    self.assertIn(token, kwargs["expression"])
                return {"result": {"value": value}}
            self.assertEqual(method, "Target.detachFromTarget")
            self.assertFalse(states)
            self.assertEqual(kwargs["sessionId"], "attached")
            events.append("detach")

        self.browser.cdp.side_effect = cdp
        self.browser.desktop.shortcut.side_effect = events.append
        with mock.patch.object(sys, "platform", "win32"), mock.patch.object(ext, "press"):
            self.assertEqual(ext.popup_action(self.browser, ext.NAME, profiles.until), "a" * 32)
        self.assertEqual(events, ["detach", "{ESC}"])
        self.assertEqual(list(targets), [])

    def test_favorite_waits_for_readable_file_then_checks_identity(self):
        favorite = {"id": "a", "title": "title", "url": "url"}
        with mock.patch.object(profiles.favorites, "records", side_effect=[None, [dict(favorite, id="b")]]) as read:
            with self.assertRaisesRegex(AssertionError, "Favorite identity"):
                profiles.favorites.reopen_and_remove(self.browser, favorite, profiles.until)
            self.assertEqual(read.call_count, 2)


class LaunchTest(Case):
    """profiles.launch() around a mocked browser: what its one closing sequence does on each exit."""

    def setUp(self):
        super().setUp()
        self.addCleanup(os.chdir, os.getcwd())
        os.chdir(ROOT)  # launch() reads engine/VERSION from the repository root.
        self.stack = contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        enter = self.stack.enter_context
        enter(mock.patch.dict(sys.modules, STUBS))
        self.proc = enter(mock.patch.object(profiles.subprocess, "Popen")).return_value.__enter__.return_value
        self.proc.poll.return_value = 0
        self.proc.wait.return_value = 0
        enter(mock.patch.object(profiles, "until", return_value=["9222", "/devtools/browser/id"]))
        self.handler = enter(mock.patch.object(profiles, "verify_handler")).return_value
        version = (ROOT / "engine/VERSION").read_text().strip()
        enter(mock.patch.object(profiles, "Browser")).return_value.cdp.return_value = {"product": "Zan/" + version}
        self.ws = enter(mock.patch.object(profiles.websocket, "create_connection", create=True)).return_value
        # The wait for the crash handler is real time in the gate and none here.
        self.sleep = enter(mock.patch.object(profiles, "wind_down"))
        self.output = io.StringIO()
        enter(contextlib.redirect_stdout(self.output))

    def run_launch(self, body=lambda: None):
        with profiles.launch("zan", self.root, None):
            body()

    def dump(self, *_args):
        (self.root / "Crashpad" / "late.dmp").write_bytes(b"MDMP")

    def test_a_clean_run_closes_once_and_looks_for_dumps_last(self):
        order = mock.Mock()
        order.attach_mock(self.ws.close, "socket")
        order.attach_mock(self.sleep, "wind_down")
        with mock.patch.object(profiles, "no_dumps") as no_dumps:
            order.attach_mock(no_dumps, "dumps")
            self.run_launch()
        self.assertEqual(order.mock_calls, [mock.call.socket(), mock.call.wind_down(self.handler, self.root),
                                            mock.call.dumps(self.root)])
        self.proc.kill.assert_not_called()
        self.assertEqual(self.output.getvalue(), "")

    def test_a_dump_written_after_the_browser_exited_fails_a_clean_run(self):
        self.sleep.side_effect = self.dump
        with self.assertRaisesRegex(RuntimeError, r"Crash dumps in isolated profile: .*late\.dmp"):
            self.run_launch()

    def test_any_closing_fault_fails_a_clean_run_after_the_rest_has_run(self):
        self.ws.close.side_effect = OSError("socket already gone")
        self.sleep.side_effect = self.dump
        with self.assertRaisesRegex(OSError, "socket already gone"):
            self.run_launch()
        self.assertIn("Also failed while closing: RuntimeError: Crash dumps in isolated profile", self.output.getvalue())

    def test_a_failed_wait_for_the_crash_handler_still_looks_for_dumps(self):
        self.sleep.side_effect = OSError("stdout closed")
        with mock.patch.object(profiles, "no_dumps") as no_dumps:
            with self.assertRaisesRegex(OSError, "stdout closed"):
                self.run_launch()
        no_dumps.assert_called_once_with(self.root)

    def test_an_unclean_exit_is_the_failure_and_closing_still_runs(self):
        self.proc.wait.return_value = 1
        self.sleep.side_effect = self.dump
        with self.assertRaisesRegex(RuntimeError, "^Unclean shutdown$"):
            self.run_launch()
        self.ws.close.assert_called_once_with()
        self.assertIn("Also failed while closing: RuntimeError: Crash dumps in isolated profile", self.output.getvalue())

    def test_no_closing_fault_replaces_the_run_s_own_failure(self):
        def body():
            raise ValueError("the run's own failure")

        self.proc.poll.return_value = None
        self.proc.wait.side_effect = subprocess.TimeoutExpired("zan", 5)
        self.ws.close.side_effect = OSError("socket already gone")
        self.sleep.side_effect = self.dump
        with mock.patch.object(profiles, "catalog", side_effect=ValueError("Local State is not JSON")):
            with self.assertRaisesRegex(ValueError, "^the run's own failure$"):
                self.run_launch(body)
        self.proc.kill.assert_called_once_with()
        notes = self.output.getvalue()
        for fault in ("ValueError: Local State is not JSON", "OSError: socket already gone",
                      "TimeoutExpired: Command 'zan' timed out after 5 seconds",
                      "RuntimeError: Crash dumps in isolated profile"):
            self.assertIn("Also failed while closing: " + fault, notes)


if __name__ == "__main__":
    unittest.main(verbosity=2)
