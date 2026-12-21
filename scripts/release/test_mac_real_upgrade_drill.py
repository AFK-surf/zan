#!/usr/bin/env python3
"""Offline unit tests for scripts/release/mac_real_upgrade_drill.py."""
from __future__ import annotations

import base64
import json
import os
import plistlib
import signal
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mac_real_upgrade_drill as drill


class TestPreflightAndValidation(unittest.TestCase):
    def test_valid_versions_and_feed_allowlist(self) -> None:
        self.assertEqual(drill.validate_version("0.5.12"), "0.5.12")
        self.assertEqual(drill.validate_version("0.5.14-rc.1"), "0.5.14-rc.1")
        self.assertEqual(
            drill.mac_archive_url("https://zan.bz/r/", "0.5.12"),
            "https://zan.bz/r/releases/0.5.12/Zan-0.5.12-darwin-arm64.tar.gz",
        )
        self.assertEqual(
            drill.latest_feed_url("https://zan-surf.pages.dev/r/"),
            "https://zan-surf.pages.dev/r/latest.json",
        )

    def test_invalid_versions_and_feed_urls_rejected(self) -> None:
        for bad in ("", "0.5", "../0.5.12", "v0.5.12", "0.5.12/evil"):
            with self.assertRaises(ValueError):
                drill.validate_version(bad)
        for bad_url in ("http://zan.bz/r", "https://zan.bz/r?x=1", "https://evil.example/r", "file:///tmp"):
            with self.assertRaises(ValueError):
                drill.validate_feed_base_url(bad_url)

    def test_signed_envelope_preflight_cases(self) -> None:
        def make_env(manifest: dict) -> str:
            return json.dumps({"signed": base64.b64encode(json.dumps(manifest).encode("utf-8")).decode("ascii")})

        good = {
            "version": "0.5.13",
            "paused": False,
            "rolloutPercent": 100,
            "platforms": {
                "darwin-arm64": {
                    "archive": {"url": "https://zan.bz/r/releases/0.5.13/Zan-0.5.13-darwin-arm64.tar.gz", "size": 180_000_000},
                    "deltas": [{"fromVersion": "0.5.12", "size": 12345}],
                }
            },
        }
        parsed = drill.parse_signed_manifest(make_env(good))
        self.assertTrue(drill.validate_live_feed_preflight(parsed, "0.5.12", "0.5.13")["ok"])

        for bad_rollout in (0, 50, 99, 101, True, "100"):
            self.assertFalse(drill.validate_live_feed_preflight({**good, "rolloutPercent": bad_rollout}, "0.5.12", "0.5.13")["ok"])

        self.assertFalse(drill.validate_live_feed_preflight({**good, "paused": True}, "0.5.12", "0.5.13")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight({**good, "version": "0.5.14"}, "0.5.12", "0.5.13")["ok"])

        no_delta = {**good, "platforms": {"darwin-arm64": {"archive": good["platforms"]["darwin-arm64"]["archive"], "deltas": [{"fromVersion": "0.5.11", "size": 999}]}}}
        self.assertFalse(drill.validate_live_feed_preflight(no_delta, "0.5.12", "0.5.13", allow_full_fallback=False)["ok"])
        self.assertTrue(drill.validate_live_feed_preflight(no_delta, "0.5.12", "0.5.13", allow_full_fallback=True)["ok"])

        missing_archive = {**good, "platforms": {"darwin-arm64": {"deltas": [{"fromVersion": "0.5.12", "size": 999}]}}}
        self.assertFalse(drill.validate_live_feed_preflight(missing_archive, "0.5.12", "0.5.13", allow_full_fallback=True)["ok"])

    def test_invalid_envelope_rejected(self) -> None:
        with self.assertRaises(ValueError):
            drill.parse_signed_manifest("{}")
        with self.assertRaises(ValueError):
            drill.parse_signed_manifest(json.dumps({"signed": base64.b64encode(b"[]").decode("ascii")}))


class TestStatusPendingRelaunchAndExit(unittest.TestCase):
    def test_updater_status_delta_and_fallback(self) -> None:
        delta = {
            "state": "staged_app",
            "currentVersion": "0.5.12",
            "availableVersion": "0.5.13",
            "layer": "delta",
            "downloadedBytes": 12_000_000,
            "fullArchiveBytes": 180_000_000,
        }
        self.assertTrue(drill.evaluate_updater_status(delta, "0.5.12", "0.5.13")["ok"])
        self.assertFalse(drill.evaluate_updater_status({**delta, "downloadedBytes": 200_000_000}, "0.5.12", "0.5.13")["ok"])

        full = {**delta, "layer": "full", "downloadedBytes": 180_000_000}
        self.assertFalse(drill.evaluate_updater_status(full, "0.5.12", "0.5.13", allow_full_fallback=False)["ok"])
        res_fb = drill.evaluate_updater_status(full, "0.5.12", "0.5.13", allow_full_fallback=True)
        self.assertTrue(res_fb["ok"])
        self.assertTrue(res_fb["fullFallbackObserved"])

    def test_pending_update_validation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            staged = Path(tmp) / "Zan.app"
            staged.mkdir()
            self.assertTrue(drill.evaluate_pending_update({"version": "0.5.13", "stagedPath": str(staged)}, "0.5.13")["ok"])
            self.assertFalse(drill.evaluate_pending_update({"version": "0.5.12", "stagedPath": str(staged)}, "0.5.13")["ok"])
            self.assertFalse(drill.evaluate_pending_update({"version": "0.5.13", "stagedPath": str(staged / "missing")}, "0.5.13")["ok"])

    def test_relaunch_diagnostics_and_wait_pid(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp) / "Zan.app"
            app.mkdir()
            ok_diag = {"ok": True, "error": "", "applyError": "", "appliedTarget": str(app), "waitPid": 4242}
            self.assertTrue(drill.evaluate_relaunch_diagnostics(ok_diag, app, expected_wait_pid=4242)["ok"])
            self.assertFalse(drill.evaluate_relaunch_diagnostics(ok_diag, app, expected_wait_pid=9999)["ok"])
            self.assertFalse(drill.evaluate_relaunch_diagnostics({**ok_diag, "waitPid": True}, app, expected_wait_pid=1)["ok"])

            busy_diag = {**ok_diag, "applyError": "other processes are still running inside target app bundle"}
            self.assertFalse(drill.evaluate_relaunch_diagnostics(busy_diag, app, expected_wait_pid=4242)["ok"])

            not_ok = {**ok_diag, "ok": False, "error": "timed out waiting for pid"}
            self.assertFalse(drill.evaluate_relaunch_diagnostics(not_ok, app, expected_wait_pid=4242)["ok"])

            wrong_target = {**ok_diag, "appliedTarget": str(Path(tmp) / "Other.app")}
            self.assertFalse(drill.evaluate_relaunch_diagnostics(wrong_target, app, expected_wait_pid=4242)["ok"])

    def test_clean_sigterm_exit_and_codesign_identity(self) -> None:
        for ok_rc in (0, -signal.SIGTERM, 128 + signal.SIGTERM):
            self.assertTrue(drill.is_clean_sigterm_exit(ok_rc))
        for bad_rc in (1, 2, -signal.SIGKILL, -signal.SIGSEGV, 137):
            self.assertFalse(drill.is_clean_sigterm_exit(bad_rc))

        good_cs = "Executable=/tmp/Zan.app/Contents/MacOS/Chromium\nIdentifier=surf.afk.zan\nTeamIdentifier=D9AAN3VJK8\n"
        self.assertTrue(drill.has_expected_codesign_identity(good_cs))
        self.assertFalse(drill.has_expected_codesign_identity("Identifier=surf.afk.zan.other\nTeamIdentifier=D9AAN3VJK8\n"))
        self.assertFalse(drill.has_expected_codesign_identity("Identifier=surf.afk.zan\nTeamIdentifier=OTHER\n"))

    def test_close_browser_clean_prefers_cdp_close_and_falls_back_to_sigterm(self) -> None:
        class FakeCdp:
            def __init__(self, events: list[str], *, call_exc: Exception | None = None) -> None:
                self.events = events
                self.call_exc = call_exc

            def call(self, method: str) -> dict:
                self.events.append(f"call:{method}")
                if self.call_exc is not None:
                    raise self.call_exc
                return {}

            def close(self) -> None:
                self.events.append("close")

        class FakeProc:
            def __init__(self, pid: int, waits: list[int | Exception], events: list[str]) -> None:
                self.pid = pid
                self._waits = list(waits)
                self.events = events

            def wait(self, timeout: float) -> int:
                self.events.append(f"wait:{timeout}")
                nxt = self._waits.pop(0)
                if isinstance(nxt, Exception):
                    raise nxt
                return nxt

        app = Path("/tmp/Zan.app")

        def run_case(pid: int, waits: list[int | Exception], *, call_exc: Exception | None = None) -> tuple[int, list[str], list]:
            events: list[str] = []
            cdp = FakeCdp(events, call_exc=call_exc)
            proc = FakeProc(pid, waits, events)
            tracked: list = [proc]
            with mock.patch.object(drill.os, "kill", side_effect=lambda p, sig: events.append(f"kill:{p}:{signal.Signals(sig).name}")):
                rc = drill._close_browser_clean(proc, cdp, pid, app, tracked, wait_residual=False)  # type: ignore[arg-type]
            return rc, events, tracked

        # Path A: Browser.close causes clean rc=0 exit within 8s -> no SIGTERM sent.
        rc_a, ev_a, tr_a = run_case(1234, [0])
        self.assertEqual(rc_a, 0)
        self.assertEqual(ev_a, ["call:Browser.close", "close", "wait:8.0"])
        self.assertEqual(tr_a, [])

        # Path B: Browser.close times out after 8s -> falls back to SIGTERM and waits 10s.
        rc_b, ev_b, tr_b = run_case(5678, [subprocess.TimeoutExpired("Chromium", 8.0), -signal.SIGTERM])
        self.assertEqual(rc_b, -signal.SIGTERM)
        self.assertEqual(ev_b, ["call:Browser.close", "close", "wait:8.0", "kill:5678:SIGTERM", "wait:10.0"])
        self.assertEqual(tr_b, [])

        # Path C: Browser.close raises TimeoutError -> still runs close -> wait(8.0) -> SIGTERM -> wait(10.0).
        rc_c, ev_c, tr_c = run_case(
            9012,
            [subprocess.TimeoutExpired("Chromium", 8.0), 128 + signal.SIGTERM],
            call_exc=TimeoutError("cdp timeout"),
        )
        self.assertEqual(rc_c, 128 + signal.SIGTERM)
        self.assertEqual(ev_c, ["call:Browser.close", "close", "wait:8.0", "kill:9012:SIGTERM", "wait:10.0"])
        self.assertEqual(tr_c, [])

        # Path D: first wait(8.0) exits with -SIGTERM or 143 without us sending SIGTERM -> must fail.
        for bad_rc in (-signal.SIGTERM, 128 + signal.SIGTERM):
            with self.assertRaises(RuntimeError):
                run_case(3456, [bad_rc])


class TestProcessMatchingPlistAndArgs(unittest.TestCase):
    def test_bundle_and_crashpad_matching_with_spaces_and_symlinks(self) -> None:
        with tempfile.TemporaryDirectory(prefix="zan drill space ") as tmp:
            real_tmp = Path(tmp).resolve()
            app = real_tmp / "Zan Copy.app"
            app.mkdir()
            alias = real_tmp / "var-alias"
            alias.symlink_to(real_tmp)
            alias_app = alias / "Zan Copy.app"
            ps_out = "\n".join(
                [
                    f"  101 {alias_app}/Contents/MacOS/Chromium",
                    f"  102 {alias_app}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler",
                    f"  103 {real_tmp}/Zan Copy.app.backup/Contents/MacOS/Chromium",
                    f"  104 {app}/Contents/MacOS/chrome_crashpad_handler",
                    "  105 /usr/bin/python3",
                ]
            )
            self.assertEqual(drill.find_bundle_pids(ps_out, app, self_pid=101), [102, 104])
            self.assertEqual(drill.find_bundle_pids(ps_out, app, only_crashpad=True, self_pid=999), [102])
            self.assertTrue(
                drill.verify_stopped_crashpad_state(
                    f"T  {alias_app}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler",
                    app,
                )
            )
            self.assertFalse(
                drill.verify_stopped_crashpad_state(
                    f"S  {alias_app}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler",
                    app,
                )
            )
            self.assertFalse(drill.verify_stopped_crashpad_state(f"T  {app}/Contents/MacOS/Chromium", app))

            # Post-RENAME_SWAP: XNU proc_pidpath updates comm to the backup directory inside work_dir.
            backup_cp = real_tmp / "path2" / ".Zan.app.backup-abc123" / "Zan.app" / "Contents" / "Frameworks" / "Chromium Framework.framework" / "Versions" / "159.0" / "Helpers" / "chrome_crashpad_handler"
            lstart = "Mon Dec 21 10:55:00 2026"
            self.assertTrue(
                drill.verify_stopped_crashpad_state(
                    f"T  {backup_cp}", real_tmp, expected_lstart=lstart, actual_lstart=lstart
                )
            )
            self.assertFalse(
                drill.verify_stopped_crashpad_state(
                    f"T  {backup_cp}", real_tmp, expected_lstart=lstart, actual_lstart="Mon Dec 21 10:59:00 2026"
                )
            )
            self.assertFalse(
                drill.verify_stopped_crashpad_state(
                    f"T  /unrelated/Zan.app/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler",
                    real_tmp,
                    expected_lstart=lstart,
                    actual_lstart=lstart,
                )
            )

    def test_relaunched_browser_matching_excludes_helpers_old_pid_and_unrelated(self) -> None:
        with tempfile.TemporaryDirectory(prefix="zan drill ") as tmp:
            root = Path(tmp).resolve()
            app = root / "Zan.app"
            udd = root / "user profile"
            app.mkdir()
            udd.mkdir()
            alias = root / "alias"
            alias.symlink_to(root)
            ps_comm = "\n".join(
                [
                    f"  301 {app}/Contents/MacOS/Chromium",
                    f"  302 {alias}/Zan.app/Contents/MacOS/Chromium",
                    f"  303 {app}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/Chromium Helper.app/Contents/MacOS/Chromium Helper",
                    "  304 /usr/bin/python3",
                ]
            )
            args_map = {
                301: f"{app}/Contents/MacOS/Chromium --user-data-dir={udd}",
                302: f"{alias}/Zan.app/Contents/MacOS/Chromium --user-data-dir={alias}/user profile --no-first-run",
                303: f"{app}/Contents/Frameworks/Helpers/Chromium Helper --user-data-dir={udd}",
                304: f"/usr/bin/python3 script.py --user-data-dir={udd}",
            }
            # 301 is old_browser_pid, 303 is a helper, 304 is unrelated python3 with same --user-data-dir
            self.assertEqual(
                drill.find_relaunched_browser_pids(ps_comm, app, udd, old_browser_pid=301, args_lookup=args_map.get, self_pid=999),
                [302],
            )
            # Only helper / unrelated present -> empty list (triggers failure in drill)
            ps_only_helper = "\n".join(ps_comm.splitlines()[2:])
            self.assertEqual(
                drill.find_relaunched_browser_pids(ps_only_helper, app, udd, old_browser_pid=301, args_lookup=args_map.get, self_pid=999),
                [],
            )

    def test_info_plist_version_and_cli_args(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            app = Path(tmp) / "Zan.app"
            contents = app / "Contents"
            contents.mkdir(parents=True)
            with (contents / "Info.plist").open("wb") as f:
                plistlib.dump({"CFBundleShortVersionString": "0.5.13", "CFBundleExecutable": "Chromium"}, f)
            self.assertEqual(drill.read_info_plist_version(app), "0.5.13")

            with (contents / "Info.plist").open("wb") as f:
                plistlib.dump({"CFBundleExecutable": "Chromium"}, f)
            with self.assertRaises(ValueError):
                drill.read_info_plist_version(app)

        ns = drill.parse_args(["--base-version", "0.5.12", "--target-version", "0.5.13", "--relaunch-updater", "/tmp/u"])
        self.assertEqual((ns.base_version, ns.target_version, ns.relaunch_updater), ("0.5.12", "0.5.13", "/tmp/u"))
        self.assertFalse(ns.allow_full_fallback)
        self.assertFalse(ns.keep_work)

    def test_build_report_schema(self) -> None:
        rep = drill.build_report(
            base_version="0.5.12",
            target_version="0.5.13",
            feed_base_url="https://zan.bz/r",
            relaunch_updater_source="override",
            cold_launch={"passed": True, "persistencePassed": True},
            relaunch={"passed": True, "persistencePassed": True},
            elapsed_sec=12.345,
        )
        self.assertEqual(rep["schemaVersion"], 1)
        self.assertTrue(rep["overallPassed"])
        self.assertEqual(rep["pathsPassed"], "2/2")
        self.assertEqual(rep["persistenceVerified"], "2/2")
        self.assertEqual(rep["relaunchUpdaterSource"], "override")
        self.assertEqual(rep["elapsedSec"], 12.35)


if __name__ == "__main__":
    unittest.main()
