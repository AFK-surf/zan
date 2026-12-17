#!/usr/bin/env python3
"""Mock host for the real-browser gate's crash handler wait: the dump check runs
once every handler on the profile's database has exited, and never later than WIND_DOWN.

Clocks and processes are scripted, except one real child process."""
from pathlib import Path
import io
import subprocess
import sys
import tempfile
import time
import types
import unittest
from contextlib import redirect_stdout
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent / "real_browser"))
try:
    import psutil
except ImportError:
    # The offline runners do not install the gate's dependencies: stand in only what wind_down catches.
    psutil = types.ModuleType("psutil")
    psutil.Error = type("Error", (Exception,), {})
    psutil.NoSuchProcess = type("NoSuchProcess", (psutil.Error,), {})
    psutil.AccessDenied = type("AccessDenied", (psutil.Error,), {})
    psutil.TimeoutExpired = type("TimeoutExpired", (psutil.Error,), {})
    sys.modules["psutil"] = psutil
import crashpad  # noqa: E402


class Clock:
    def __init__(self):
        self.now = 100.0
        self.sleeps = []

    def clock(self):
        return self.now

    def sleep(self, seconds):
        self.sleeps.append(seconds)
        self.now += seconds


class Handler:
    """A crash handler that exits `after` seconds into the wait, or raises `error`."""

    def __init__(self, clock, pid, after=0.0, error=None, children=()):
        self.ticks, self.pid, self.after, self.error, self.kids = clock, pid, after, error, list(children)
        self.timeouts = []
        self.done = False

    def name(self):
        return "chrome_crashpad_handler"

    def is_running(self):
        return not self.done and not isinstance(self.error, psutil.NoSuchProcess)

    def children(self, recursive=False):
        if isinstance(self.error, psutil.NoSuchProcess):
            raise self.error
        return self.kids

    def wait(self, timeout=None):
        self.timeouts.append(timeout)
        if self.error is not None:
            raise self.error
        if self.after > timeout:
            self.ticks.now += timeout
            raise psutil.TimeoutExpired(timeout)
        self.ticks.now += self.after
        self.done = True


PROFILE = Path("/fixture/profile")


class WindDownTest(unittest.TestCase):
    def setUp(self):
        self.ticks = Clock()
        self.out = io.StringIO()
        self.scans = []

    def wind_down(self, handler, others=()):
        """Run wind_down with `others` as what a scan of the profile's database finds (a list, or an error)."""
        def writers(expected, name):
            self.scans.append((expected, name))
            if isinstance(others, Exception):
                raise others
            return list(others)

        start = self.ticks.now
        with mock.patch.object(crashpad, "writers", writers), redirect_stdout(self.out):
            crashpad.wind_down(handler, PROFILE, sleep=self.ticks.sleep, clock=self.ticks.clock)
        return self.ticks.now - start

    def test_a_handler_that_exits_ends_the_wait_at_once(self):
        handler = Handler(self.ticks, 7, after=.02)
        self.assertAlmostEqual(self.wind_down(handler), .02)
        self.assertEqual(handler.timeouts, [crashpad.WIND_DOWN])
        self.assertEqual(self.ticks.sleeps, [])
        self.assertEqual(self.out.getvalue(), "Crashpad handler 7 gone in 0.02 s\n")

    def test_a_handler_still_running_is_waited_on_for_wind_down_and_no_longer(self):
        handler = Handler(self.ticks, 7, after=30)
        self.assertAlmostEqual(self.wind_down(handler), crashpad.WIND_DOWN)
        self.assertEqual(self.out.getvalue(), f"Crashpad handler 7 still running after {crashpad.WIND_DOWN} s\n")

    def test_a_handler_it_started_shares_the_same_bound(self):
        monitor = Handler(self.ticks, 8, after=.25)
        handler = Handler(self.ticks, 7, after=.3, children=[monitor])
        self.assertAlmostEqual(self.wind_down(handler), .55)
        self.assertAlmostEqual(monitor.timeouts[0], crashpad.WIND_DOWN - .3)

        slow = Handler(self.ticks, 9, after=30)
        self.assertAlmostEqual(self.wind_down(Handler(self.ticks, 7, after=.5, children=[slow])), crashpad.WIND_DOWN)
        self.assertIn("Crashpad handler 9 still running", self.out.getvalue())

    def test_a_handler_already_gone_ends_the_wait(self):
        self.assertEqual(self.wind_down(Handler(self.ticks, 7, error=psutil.NoSuchProcess(7))), 0)
        self.assertEqual(self.ticks.sleeps, [])

    def test_without_a_handler_the_whole_bound_is_slept(self):
        self.assertEqual(self.wind_down(None), crashpad.WIND_DOWN)
        self.assertEqual(self.ticks.sleeps, [crashpad.WIND_DOWN])

    def test_a_handler_that_cannot_be_waited_on_sleeps_out_the_bound(self):
        handler = Handler(self.ticks, 7, error=psutil.AccessDenied(7))
        self.assertEqual(self.wind_down(handler), crashpad.WIND_DOWN)
        self.assertEqual(self.ticks.sleeps, [crashpad.WIND_DOWN])

    def test_a_detached_monitor_on_the_same_database_outlives_its_gone_handler(self):
        monitor = Handler(self.ticks, 8, after=.4)
        self.assertAlmostEqual(self.wind_down(Handler(self.ticks, 7, error=psutil.NoSuchProcess(7)), [monitor]), .4)
        self.assertEqual(monitor.timeouts, [crashpad.WIND_DOWN])
        self.assertEqual(self.scans[0], ((PROFILE / "Crashpad").resolve(), "chrome_crashpad_handler"))
        self.assertEqual(self.out.getvalue(), "Crashpad handler 7 gone in 0.40 s\n")

    def test_the_handler_found_first_exiting_does_not_end_the_wait_for_another_on_its_database(self):
        handler = Handler(self.ticks, 7, after=.01)
        other = Handler(self.ticks, 9, after=.5)
        self.assertAlmostEqual(self.wind_down(handler, [handler, other]), .51)
        self.assertEqual(handler.timeouts, [crashpad.WIND_DOWN])  # listed twice, waited on once
        self.assertAlmostEqual(other.timeouts[0], crashpad.WIND_DOWN - .01)
        self.assertGreaterEqual(len(self.scans), 2)  # looked again once both had exited

        late = Handler(self.ticks, 10, after=30)
        self.assertAlmostEqual(self.wind_down(Handler(self.ticks, 7, after=.2), [late]), crashpad.WIND_DOWN)
        self.assertIn("Crashpad handler 10 still running", self.out.getvalue())

    def test_a_database_that_cannot_be_scanned_sleeps_out_the_bound(self):
        self.assertEqual(self.wind_down(Handler(self.ticks, 7, after=.1), psutil.AccessDenied(1)), crashpad.WIND_DOWN)
        self.assertEqual(self.ticks.sleeps, [crashpad.WIND_DOWN])
        self.assertIn("unreadable (AccessDenied)", self.out.getvalue())

    def test_writers_are_handlers_on_that_database_only(self):
        expected = Path("/fixture/profile/Crashpad").resolve()

        def proc(pid, name, *args, error=None):
            listed = mock.Mock(pid=pid, info={"name": name})
            listed.cmdline.side_effect = error
            listed.cmdline.return_value = list(args)
            return listed

        listed = [
            proc(1, "chrome_crashpad_handler", "/Apps/chrome_crashpad_handler", f"--database={expected}"),
            proc(2, "zan.exe", "C:/zan.exe", "--type=crashpad-handler", f"--database={expected}"),
            proc(3, "chrome_crashpad_handler", "/Apps/chrome_crashpad_handler", "--database=/elsewhere/Crashpad"),
            proc(4, "zan.exe", "C:/zan.exe", "--type=renderer", f"--database={expected}"),
            proc(5, "zan.exe", error=psutil.AccessDenied(5)),
            proc(6, "svchost.exe", "C:/svchost.exe"),
            proc(7, None),
        ]
        with mock.patch.object(crashpad.psutil, "process_iter", create=True, return_value=listed):
            self.assertEqual([p.pid for p in crashpad.writers(expected, "zan.exe")], [1, 2])
            self.assertEqual([p.pid for p in crashpad.writers(expected)], [1])
        for unread in listed[5:]:
            unread.cmdline.assert_not_called()  # named like neither a handler nor the browser

    def test_verify_handler_returns_the_handler_it_found(self):
        profile = Path(__file__).resolve().parent  # any existing directory with a Crashpad entry stood in below
        expected = profile / "Crashpad"
        root = mock.Mock(pid=1)
        root.is_running.return_value = True
        root.create_time.return_value = 10.0
        root.children.return_value = [mock.Mock(pid=2)]
        found = mock.Mock(pid=2, info={"name": "chrome_crashpad_handler"})
        found.cmdline.return_value = ["chrome_crashpad_handler", f"--database={expected}"]
        found.create_time.return_value = 11.0
        with mock.patch.object(crashpad.psutil, "Process", create=True, return_value=root), \
                mock.patch.object(crashpad.psutil, "process_iter", create=True, return_value=[found]), \
                mock.patch.object(crashpad.Path, "is_dir", return_value=True), redirect_stdout(self.out):
            self.assertIs(crashpad.verify_handler(1, profile), found)
        self.assertIn("Crashpad handler 2: --database=", self.out.getvalue())

    @unittest.skipIf(not hasattr(psutil, "Process"), "psutil is not installed")
    def test_a_real_process_is_waited_on_until_it_exits(self):
        child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(.2)"])
        self.addCleanup(child.wait)
        began = time.monotonic()
        with tempfile.TemporaryDirectory() as profile, redirect_stdout(self.out):
            crashpad.wind_down(psutil.Process(child.pid), Path(profile))
        elapsed = time.monotonic() - began
        self.assertLess(elapsed, crashpad.WIND_DOWN - .5)
        self.assertIn(f"Crashpad handler {child.pid} gone in", self.out.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
