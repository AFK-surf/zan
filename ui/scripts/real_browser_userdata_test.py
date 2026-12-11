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
        enter(mock.patch.object(profiles, "verify_handler"))
        version = (ROOT / "engine/VERSION").read_text().strip()
        enter(mock.patch.object(profiles, "Browser")).return_value.cdp.return_value = {"product": "Zan/" + version}
        self.ws = enter(mock.patch.object(profiles.websocket, "create_connection", create=True)).return_value
        # The wait for the crash handler is real time in the gate and none here.
        self.sleep = enter(mock.patch.object(profiles.time, "sleep"))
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
        self.assertEqual(order.mock_calls, [mock.call.socket(), mock.call.wind_down(profiles.WIND_DOWN),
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
