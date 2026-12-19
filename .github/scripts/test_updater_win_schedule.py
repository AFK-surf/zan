#!/usr/bin/env python3
"""Offline checks for test-updater-win.py scheduling, with every command faked."""
from contextlib import redirect_stderr
import importlib.util
import io
import json
import os
from pathlib import Path
import subprocess
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location("test_updater_win", Path(__file__).with_name("test-updater-win.py"))
tuw = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tuw)


class Fake:
    """Stands in for tuw.run; records (command, env) in completion order."""

    def __init__(self, fail=None, hold=None):
        self.lock = threading.Lock()
        self.calls, self.finished = [], []
        self.fail, self.hold = fail, hold or (lambda command: None)

    def __call__(self, command, env=None):
        with self.lock:
            self.calls.append((list(command), env))
        self.hold(command)
        with self.lock:
            self.finished.append(list(command))
        if self.fail and self.fail(command):
            raise subprocess.CalledProcessError(1, command)


def is_parity(command):
    return "updater/pion/parity_test.py" in command


def is_build(command):
    return command[1] == "build" or "win-pion-build.mjs" in command[1]


class Schedule(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.temp = Path(tmp.name)
        env = {"PIONC": "pionc.exe", "RUNNER_TEMP": str(self.temp), "CC": "clang.exe", "CXX": "clang++.exe"}
        patcher = mock.patch.dict(os.environ, env)
        patcher.start()
        self.addCleanup(patcher.stop)

    def main(self, fake, argv):
        with mock.patch.object(tuw, "run", fake):
            tuw.main(argv)

    def test_parity_waits_for_all_five_binaries_and_overlaps_pionc_test(self):
        parity_started = threading.Event()
        last_build = "zan-setup-machine.exe"

        def hold(command):
            if is_parity(command):
                parity_started.set()
            elif command[-1].endswith(last_build):
                self.assertFalse(parity_started.wait(0.2), "parity started before the last binary was built")
            elif command[1] == "test":
                # pionc test outlives parity: parity must not wait for it.
                self.assertTrue(parity_started.wait(5))

        fake = Fake(hold=hold)
        self.main(fake, ["--run-parity"])
        finished = fake.finished
        parity = [i for i, c in enumerate(finished) if is_parity(c)]
        self.assertEqual(len(parity), 1)
        builds = [i for i, c in enumerate(finished) if is_build(c)]
        self.assertEqual(len(builds), 5)
        self.assertLess(max(builds), parity[0])
        test_index = next(i for i, c in enumerate(finished) if c[1] == "test")
        self.assertGreater(test_index, parity[0])
        binaries = {Path(c[-1]).name for c in finished if is_build(c)}
        self.assertEqual(binaries, {name for _, name in tuw.PARITY_BINARIES})
        command = finished[parity[0]]
        for flag, name in tuw.PARITY_BINARIES:
            self.assertEqual(command[command.index(flag) + 1], str(self.temp / name))

    def test_parity_env_drops_cc_and_cxx_only(self):
        fake = Fake()
        self.main(fake, ["--run-parity"])
        for command, env in fake.calls:
            if is_parity(command):
                self.assertNotIn("CC", env)
                self.assertNotIn("CXX", env)
                self.assertEqual(env["PIONC"], "pionc.exe")
            else:
                self.assertIsNone(env, command)
        self.assertEqual(os.environ["CC"], "clang.exe")

    def test_failed_build_skips_parity_and_fails(self):
        fake = Fake(fail=lambda c: c[-1].endswith("ZanLauncher.exe"))
        with self.assertRaises(subprocess.CalledProcessError):
            self.main(fake, ["--run-parity"])
        self.assertFalse(any(is_parity(c) for c, _ in fake.calls))
        # Everything started has finished before main returns.
        self.assertEqual(len(fake.calls), len(fake.finished))

    def test_failed_parity_fails(self):
        fake = Fake(fail=lambda c: is_parity(c))
        with self.assertRaises(subprocess.CalledProcessError):
            self.main(fake, ["--run-parity"])
        self.assertEqual(sum(is_parity(c) for c, _ in fake.calls), 1)
        self.assertEqual(len(fake.calls), len(fake.finished))

    def test_failure_during_parity_drains_it_before_returning(self):
        parity_started, test_failing = threading.Event(), threading.Event()

        def hold(command):
            if is_parity(command):
                parity_started.set()
                # Still running when pionc test fails.
                self.assertTrue(test_failing.wait(5))
                threading.Event().wait(0.2)
            elif command[1] == "test":
                self.assertTrue(parity_started.wait(5))
                test_failing.set()

        fake = Fake(fail=lambda c: c[1] == "test", hold=hold)
        with self.assertRaises(subprocess.CalledProcessError):
            self.main(fake, ["--run-parity"])
        parity = [c for c, _ in fake.calls if is_parity(c)]
        self.assertEqual(len(parity), 1)
        self.assertIn(parity[0], fake.finished, "parity drained before main returned")
        self.assertEqual(len(fake.calls), len(fake.finished))

    def test_without_flag_runs_no_parity(self):
        fake = Fake()
        self.main(fake, [])
        self.assertFalse(any(is_parity(c) for c, _ in fake.calls))
        self.assertEqual(len(fake.calls), 12)

    def test_quiet_gate_releases_only_after_pool_drains(self):
        gate_seen_during_test = []
        gate_seen_after_test = []
        test_done = threading.Event()
        parity_saw_gate_absent = threading.Event()

        def hold(command):
            if is_parity(command):
                gate = Path(command[command.index("--quiet-gate-file") + 1])
                gate_seen_during_test.append(gate.exists())
                parity_saw_gate_absent.set()
                self.assertTrue(test_done.wait(5))
                deadline = threading.Event()
                for _ in range(100):
                    if gate.exists():
                        break
                    deadline.wait(0.02)
                gate_seen_after_test.append(gate.exists())
            elif command[1] == "test":
                self.assertTrue(parity_saw_gate_absent.wait(5))
                test_done.set()

        fake = Fake(hold=hold)
        self.main(fake, ["--run-parity"])
        self.assertEqual(gate_seen_during_test, [False])
        self.assertEqual(gate_seen_after_test, [True])

    def test_quiet_gate_releases_on_pool_failure(self):
        parity_started = threading.Event()
        gate_released = []

        def hold(command):
            if is_parity(command):
                gate = Path(command[command.index("--quiet-gate-file") + 1])
                parity_started.set()
                deadline = threading.Event()
                for _ in range(100):
                    if gate.exists():
                        break
                    deadline.wait(0.02)
                gate_released.append(gate.exists())
            elif command[1] == "test":
                self.assertTrue(parity_started.wait(5))

        fake = Fake(fail=lambda c: c[1] == "test", hold=hold)
        with self.assertRaises(subprocess.CalledProcessError):
            self.main(fake, ["--run-parity"])
        self.assertEqual(gate_released, [True])

    def test_parity_wait_for_quiet_gate_states_and_timeout_warning(self):
        parity_path = Path(__file__).resolve().parents[2] / "updater" / "pion" / "parity_test.py"
        p_spec = importlib.util.spec_from_file_location("updater_parity_test", parity_path)
        parity_mod = importlib.util.module_from_spec(p_spec)
        p_spec.loader.exec_module(parity_mod)

        for state in ("ready", "abort"):
            gate = self.temp / f"gate-{state}.ready"
            gate.write_text(f"{state}\n", encoding="utf-8")
            err = io.StringIO()
            with redirect_stderr(err):
                self.assertEqual(parity_mod.wait_for_quiet_gate(gate, timeout_s=1.0, poll_s=0.01), state)
            self.assertEqual(err.getvalue(), "")

        missing = self.temp / "gate-missing.ready"
        err = io.StringIO()
        with redirect_stderr(err):
            self.assertEqual(parity_mod.wait_for_quiet_gate(missing, timeout_s=0.02, poll_s=0.005), "timeout")
        self.assertIn("WARNING: quiet gate", err.getvalue())
        self.assertIn("proceeding with early-exit check", err.getvalue())

    def test_parity_abort_consumes_early_exit_oracle_and_passes_finish(self):
        repo_root = Path(__file__).resolve().parents[2]
        parity_path = repo_root / "updater" / "pion" / "parity_test.py"
        p_spec = importlib.util.spec_from_file_location("updater_parity_test_abort", parity_path)
        parity_mod = importlib.util.module_from_spec(p_spec)
        p_spec.loader.exec_module(parity_mod)

        # Load the real Windows launcher oracle and keep the two values exercised by check_windows_launcher + abort.
        launcher_oracle = json.loads(
            (repo_root / "updater/pion/testdata/go-oracle/windows/check_windows_launcher.1.json").read_text(encoding="utf-8")
        )
        oracle = parity_mod.Oracle()
        oracle.calls["check_windows_launcher"] = {
            "value:go-launcher-subsystem": list(launcher_oracle["value:go-launcher-subsystem"]),
            "value:launch:early-exit": list(launcher_oracle["value:launch:early-exit"]),
        }

        dummy_bin = self.temp / "dummy.exe"
        dummy_bin.write_bytes(b"MZ")
        gate = self.temp / "quiet-abort.ready"
        gate.write_text("abort\n", encoding="utf-8")
        args = SimpleNamespace(
            pion_bin=str(dummy_bin),
            launcher_bin=str(dummy_bin),
            launcher_release_bin=str(dummy_bin),
            setup_bin=str(dummy_bin),
            machine_setup_bin=str(dummy_bin),
            quiet_gate_file=str(gate),
        )
        run_dir = self.temp / "parity-run"
        run_dir.mkdir()

        def selective_run_concurrently(fns, workers=None):
            # Execute windows_parity's 5-way pool, skip the 6 non-early-exit Windows subprocess cases in check_windows_launcher.
            return [fn() for fn in fns] if workers == 5 else []

        err = io.StringIO()
        with mock.patch.object(parity_mod, "ORACLE", oracle), \
                mock.patch.object(parity_mod, "windows_delta_oracle"), \
                mock.patch.object(parity_mod, "check_windows_legacy_cleanup", return_value=0), \
                mock.patch.object(parity_mod, "check_windows_setup_host", return_value=0), \
                mock.patch.object(parity_mod, "check_windows_release_tool", return_value=0), \
                mock.patch.object(parity_mod, "check_setup_engine", return_value=0), \
                mock.patch.object(parity_mod, "check_updater_commands", return_value=0), \
                mock.patch.object(parity_mod, "check_windows_launcher_resources", return_value=0), \
                mock.patch.object(parity_mod, "build_fake_process", return_value=dummy_bin), \
                mock.patch.object(parity_mod, "pe_subsystem", return_value=2), \
                mock.patch.object(parity_mod, "run_concurrently", side_effect=selective_run_concurrently), \
                redirect_stderr(err):
            total = parity_mod.windows_parity(args, run_dir)
            oracle.finish()

        self.assertEqual(total, 1)
        self.assertIn("signaled abort; skipping deferred early-exit check", err.getvalue())


if __name__ == "__main__":
    unittest.main(verbosity=2)
