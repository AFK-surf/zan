#!/usr/bin/env python3
"""Offline unit tests for scripts/release/mac_real_upgrade_drill.py."""
from __future__ import annotations

import base64
import contextlib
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
        self.assertTrue(ns.simulate_lingering_crashpad)
        self.assertFalse(ns.keep_work)

    def test_build_report_schema(self) -> None:
        rep = drill.build_report(
            base_version="0.5.14",
            target_version="0.5.15",
            feed_base_url="https://zan.bz/r",
            relaunch_updater_source="override",
            cold_launch={"passed": True, "persistencePassed": True},
            relaunch={
                "passed": True,
                "persistencePassed": True,
                "relaunchTrigger": "cli_override_updater",
                "persistenceVerifiedFields": list(drill.PERSISTENCE_VERIFIED_FIELDS),
            },
            elapsed_sec=12.345,
        )
        self.assertEqual(rep["schemaVersion"], 1)
        self.assertTrue(rep["overallPassed"])
        self.assertEqual(rep["pathsPassed"], "2/2")
        self.assertEqual(rep["persistenceVerified"], "2/2")
        self.assertEqual(rep["relaunchUpdaterSource"], "override")
        self.assertEqual(rep["paths"]["relaunch"]["relaunchTrigger"], "cli_override_updater")
        self.assertEqual(rep["paths"]["relaunch"]["persistenceVerifiedFields"], list(drill.PERSISTENCE_VERIFIED_FIELDS))
        self.assertEqual(rep["elapsedSec"], 12.35)


class TestAntiFalseGreenHardening(unittest.TestCase):
    def test_verify_codesign_fails_when_spctl_nonzero(self) -> None:
        app = Path("/tmp/Zan.app")
        good_verify = subprocess.CompletedProcess(["codesign"], 0, stdout="", stderr="")
        good_dvv = subprocess.CompletedProcess(
            ["codesign"], 0, stdout="", stderr="Identifier=surf.afk.zan\nTeamIdentifier=D9AAN3VJK8\n"
        )
        good_spctl = subprocess.CompletedProcess(
            ["spctl"], 0, stdout="origin=Developer ID Application: AFK AI, Inc. (D9AAN3VJK8)\n",
            stderr="/tmp/Zan.app: accepted\nsource=Notarized Developer ID\n",
        )
        bad_spctl = subprocess.CompletedProcess(
            ["spctl"], 3, stdout="", stderr="/tmp/Zan.app: rejected\nsource=Unnotarized Developer ID\n"
        )

        with mock.patch.object(drill.subprocess, "run", side_effect=[good_verify, good_dvv, good_spctl]):
            res = drill._verify_codesign(app)
        self.assertEqual(res["verified"], True)
        self.assertEqual(res["spctlRc"], 0)
        self.assertIn("accepted", res["spctlOutput"])
        self.assertIn("origin=Developer ID Application: AFK AI, Inc.", res["spctlOutput"])

        with mock.patch.object(drill.subprocess, "run", side_effect=[good_verify, good_dvv, bad_spctl]):
            with self.assertRaisesRegex(RuntimeError, r"spctl assessment failed.*rc=3"):
                drill._verify_codesign(app)

        # Even with rc=0, reject not accepted / unaccepted / contradictory rejected / wrong target.
        for bad_out in (
            "/tmp/Zan.app: not accepted\n",
            "/tmp/Zan.app: unaccepted\n",
            "/tmp/Zan.app: accepted\n/tmp/Zan.app: rejected\n",
            "/tmp/Other.app: accepted\n",
        ):
            with self.subTest(bad_out=bad_out):
                self.assertFalse(drill.is_spctl_accepted(app, bad_out))
                bad_rc0 = subprocess.CompletedProcess(["spctl"], 0, stdout="", stderr=bad_out)
                with mock.patch.object(drill.subprocess, "run", side_effect=[good_verify, good_dvv, bad_rc0]):
                    with self.assertRaisesRegex(RuntimeError, r"spctl assessment failed.*rc=0"):
                        drill._verify_codesign(app)

        bad_identity = subprocess.CompletedProcess(
            ["codesign"], 0, stdout="", stderr="Identifier=surf.afk.zan\nTeamIdentifier=WRONGTEAM\n"
        )
        with mock.patch.object(drill.subprocess, "run", side_effect=[good_verify, bad_identity]):
            with self.assertRaisesRegex(RuntimeError, r"unexpected codesign identity"):
                drill._verify_codesign(app)

    def test_path2_persistence_missing_or_tampered_must_fail(self) -> None:
        baseline = {
            "httpCookie": "http_abc123",
            "jsCookie": "js_abc123",
            "localStorage": "ls_abc123",
            "indexedDb": "idb_abc123",
            "bookmarkPresent": True,
            "historyPresent": True,
            "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
            "preferencesZanSha256": "a" * 64,
            "crashDumps": [],
        }
        ok = drill.compare_persistence_snapshots(baseline, dict(baseline))
        self.assertTrue(ok["ok"])
        self.assertEqual(ok["verifiedFields"], list(drill.PERSISTENCE_VERIFIED_FIELDS))

        # Every individual field missing or tampered must fail (anti-false-green).
        tampered_cases = [
            ("httpCookie", ""),
            ("httpCookie", "http_wrong"),
            ("jsCookie", ""),
            ("jsCookie", "js_wrong"),
            ("localStorage", ""),
            ("localStorage", "ls_wrong"),
            ("indexedDb", ""),
            ("indexedDb", "idb_wrong"),
            ("bookmarkPresent", False),
            ("historyPresent", False),
            ("preferencesZanSeed", {**drill.DEFAULT_ZAN_PREFS, "sidebar_mode": "zen"}),
            ("preferencesZanSha256", "b" * 64),
            ("crashDumps", ["Crashpad/pending/crash.dmp"]),
            ("crashDumps", None),
            ("crashDumps", False),
            ("crashDumps", {}),
            ("crashDumps", ""),
        ]
        for field, bad_val in tampered_cases:
            with self.subTest(field=field, bad_val=bad_val):
                actual = {**baseline, field: bad_val}
                res = drill.compare_persistence_snapshots(baseline, actual)
                self.assertFalse(res["ok"])
                self.assertEqual(res["verifiedFields"], [])
                self.assertTrue(any(field in m for m in res["mismatches"]))

        # Missing crashDumps key must fail (explicit empty list [] required).
        missing_dumps = {k: v for k, v in baseline.items() if k != "crashDumps"}
        res_missing_dumps = drill.compare_persistence_snapshots(baseline, missing_dumps)
        self.assertFalse(res_missing_dumps["ok"])
        self.assertTrue(any("crashDumps" in m for m in res_missing_dumps["mismatches"]))

        # Even if both baseline and actual are empty for a required web field, it must fail.
        empty_both = drill.compare_persistence_snapshots({**baseline, "httpCookie": ""}, {**baseline, "httpCookie": ""})
        self.assertFalse(empty_both["ok"])

        # End-to-end Path 2 persistence helper must raise on tampered web storage / cookies.
        app, profile = Path("/tmp/Zan.app"), Path("/tmp/profile")
        fake_server = mock.Mock(seed_url="http://127.0.0.1:9999/seed")
        tracked: list = []
        disk_ok = {
            "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
            "preferencesZanSha256": "a" * 64,
            "bookmarkPresent": True,
            "historyPresent": True,
            "crashDumps": [],
        }
        web_ok = {
            "httpCookie": "http_abc123",
            "jsCookie": "js_abc123",
            "localStorage": "ls_abc123",
            "indexedDb": "idb_abc123",
        }
        with (
            mock.patch.object(drill, "_launch_chromium", return_value=(mock.Mock(), mock.Mock(), 42)),
            mock.patch.object(drill, "_close_browser_clean", return_value=0),
            mock.patch.object(drill, "read_disk_persistence", return_value=disk_ok),
        ):
            with mock.patch.object(drill, "_verify_web_persistence", return_value=web_ok):
                _, _, fields = drill._verify_upgraded_persistence("Path 2", app, profile, fake_server, "bm", baseline, tracked)
                self.assertEqual(fields, list(drill.PERSISTENCE_VERIFIED_FIELDS))

            with mock.patch.object(drill, "_verify_web_persistence", return_value={**web_ok, "indexedDb": ""}):
                with self.assertRaisesRegex(RuntimeError, r"Path 2: persistence mismatch.*indexedDb"):
                    drill._verify_upgraded_persistence("Path 2", app, profile, fake_server, "bm", baseline, tracked)

        # _seed_and_capture_baseline must also reject non-list or missing crashDumps.
        fake_seed_server = mock.Mock(
            seed_url="http://127.0.0.1:9999/seed",
            http_cookie_val="http_abc123",
            js_cookie_val="js_abc123",
            ls_val="ls_abc123",
            idb_val="idb_abc123",
        )
        for bad_disk in (
            {**disk_ok, "crashDumps": False},
            {k: v for k, v in disk_ok.items() if k != "crashDumps"},
        ):
            with self.subTest(bad_disk_crashDumps=bad_disk.get("crashDumps", "<missing>")):
                with (
                    mock.patch.object(drill, "seed_profile_files"),
                    mock.patch.object(drill, "_launch_chromium", return_value=(mock.Mock(), mock.Mock(), 42)),
                    mock.patch.object(drill, "_verify_web_persistence", return_value=web_ok),
                    mock.patch.object(drill, "_close_browser_clean", return_value=0),
                    mock.patch.object(drill, "read_disk_persistence", return_value=bad_disk),
                ):
                    with self.assertRaisesRegex(RuntimeError, r"Path 2: baseline persistence failed"):
                        drill._seed_and_capture_baseline("Path 2", app, profile, fake_seed_server, "bm", [])

    def test_cli_flag_boundaries_and_relaunch_trigger(self) -> None:
        # Defaults: 0.5.14 -> 0.5.15, lingering crashpad enabled by default even on bundle updater.
        default_ns = drill.parse_args([])
        self.assertEqual(default_ns.base_version, "0.5.14")
        self.assertEqual(default_ns.target_version, "0.5.15")
        self.assertEqual(default_ns.relaunch_updater, "")
        self.assertTrue(default_ns.simulate_lingering_crashpad)
        self.assertEqual(drill.relaunch_trigger_for_updater(default_ns.relaunch_updater), "cli_bundle_updater")

        # Explicit positive / negative / override-order boundaries.
        self.assertTrue(drill.parse_args(["--simulate-lingering-crashpad"]).simulate_lingering_crashpad)
        self.assertFalse(drill.parse_args(["--no-simulate-lingering-crashpad"]).simulate_lingering_crashpad)
        self.assertFalse(
            drill.parse_args(["--relaunch-updater", "/tmp/u", "--no-simulate-lingering-crashpad"]).simulate_lingering_crashpad
        )
        self.assertEqual(drill.relaunch_trigger_for_updater("/tmp/u"), "cli_override_updater")
        self.assertFalse(
            drill.parse_args(["--simulate-lingering-crashpad", "--no-simulate-lingering-crashpad"]).simulate_lingering_crashpad
        )
        self.assertTrue(
            drill.parse_args(["--no-simulate-lingering-crashpad", "--simulate-lingering-crashpad"]).simulate_lingering_crashpad
        )

        # Unknown flag rejected by argparse.
        with self.assertRaises(SystemExit):
            drill.parse_args(["--unknown-drill-flag"])

        # Missing --relaunch-updater binary must fail immediately before network preflight and write honest report.
        with tempfile.TemporaryDirectory() as tmp:
            report_path = Path(tmp) / "missing-updater-report.json"
            with mock.patch.object(drill.sys, "platform", "darwin"):
                with self.assertRaisesRegex(RuntimeError, r"--relaunch-updater not found"):
                    drill.main(["--relaunch-updater", "/nonexistent/zan-updater-missing", "--report-out", str(report_path)])
            rep = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertFalse(rep["overallPassed"])
            self.assertEqual(rep["paths"]["coldLaunch"]["persistenceVerifiedFields"], [])
            relaunch_rep = rep["paths"]["relaunch"]
            self.assertEqual(relaunch_rep["relaunchTrigger"], "")
            self.assertTrue(relaunch_rep["lingeringCrashpadRequested"])
            self.assertFalse(relaunch_rep["lingeringCrashpadSimulated"])
            self.assertFalse(relaunch_rep["lingeringCrashpadVerified"])
            self.assertEqual(relaunch_rep["persistenceVerifiedFields"], [])

    def test_error_and_residual_process_must_fail(self) -> None:
        app = Path("/tmp/Zan.app")

        class FakeCdp:
            def call(self, _method: str) -> dict:
                return {}

            def close(self) -> None:
                pass

        class FakeProc:
            def __init__(self, pid: int, rc: int) -> None:
                self.pid = pid
                self._rc = rc

            def wait(self, timeout: float) -> int:
                return self._rc

        # Residual processes after clean Browser.close must raise.
        tracked = [FakeProc(1111, 0)]
        with mock.patch.object(drill, "_wait_no_bundle_pids", return_value=[2222, 2223]):
            with self.assertRaisesRegex(RuntimeError, r"Residual processes remained.*2222"):
                drill._close_browser_clean(tracked[0], FakeCdp(), 1111, app, tracked, wait_residual=True)  # type: ignore[arg-type]

        # Abnormal exit code on browser close must raise.
        for bad_rc in (1, -signal.SIGSEGV, -signal.SIGKILL):
            tracked_bad = [FakeProc(3333, bad_rc)]
            with self.assertRaisesRegex(RuntimeError, r"Chromium exited abnormally"):
                drill._close_browser_clean(tracked_bad[0], FakeCdp(), 3333, app, tracked_bad, wait_residual=False)  # type: ignore[arg-type]

        # _terminate_bundle_pid with allow_sigkill=False returns False if process refuses SIGTERM.
        with (
            mock.patch.object(drill, "_pid_in_bundle", return_value=True),
            mock.patch.object(drill.os, "kill") as kill_mock,
            mock.patch.object(drill, "_wait_pid_exit", return_value=False),
        ):
            self.assertFalse(drill._terminate_bundle_pid(4444, app, timeout_s=0.1, allow_sigkill=False))
            kill_mock.assert_called_once_with(4444, signal.SIGTERM)

        # Report overallPassed must be False whenever error is non-empty or persistencePassed is False.
        rep_err = drill.build_report(
            base_version="0.5.14",
            target_version="0.5.15",
            feed_base_url="https://zan.bz/r",
            relaunch_updater_source="bundle",
            cold_launch={"passed": True, "persistencePassed": True},
            relaunch={"passed": True, "persistencePassed": True},
            error="cleanup: residual pid 9999",
        )
        self.assertFalse(rep_err["overallPassed"])

        rep_no_persist = drill.build_report(
            base_version="0.5.14",
            target_version="0.5.15",
            feed_base_url="https://zan.bz/r",
            relaunch_updater_source="bundle",
            cold_launch={"passed": True, "persistencePassed": True},
            relaunch={"passed": True, "persistencePassed": False},
        )
        self.assertFalse(rep_no_persist["overallPassed"])
        self.assertEqual(rep_no_persist["persistenceVerified"], "1/2")

    def test_sigstop_helper_early_exit_cleanup_survives_ps_timeout(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp).resolve()
            report_path = tmp_path / "timeout-cleanup-report.json"
            work_dir = tmp_path / "work"
            work_dir.mkdir()
            app1 = work_dir / "path1" / "Zan.app"
            app2 = work_dir / "path2" / "Zan.app"
            app1.mkdir(parents=True)
            app2.mkdir(parents=True)

            manifest = {
                "version": "0.5.15",
                "paused": False,
                "rolloutPercent": 100,
                "platforms": {
                    "darwin-arm64": {
                        "archive": {"url": "https://zan.bz/r/releases/0.5.15/Zan-0.5.15-darwin-arm64.tar.gz", "size": 100},
                        "deltas": [{"fromVersion": "0.5.14", "size": 10}],
                    }
                },
            }
            envelope = json.dumps({"signed": base64.b64encode(json.dumps(manifest).encode("utf-8")).decode("ascii")}).encode("utf-8")

            class FakeResp:
                def __enter__(self) -> "FakeResp":
                    return self

                def __exit__(self, *_a: object) -> None:
                    return None

                def read(self) -> bytes:
                    return envelope

            fake_server = mock.Mock()
            fake_server.seed_url = "http://127.0.0.1:9999/seed"
            fake_server.http_cookie_val = "http_x"
            fake_server.js_cookie_val = "js_x"
            fake_server.ls_val = "ls_x"
            fake_server.idb_val = "idb_x"

            baseline = {
                "httpCookie": "http_x",
                "jsCookie": "js_x",
                "localStorage": "ls_x",
                "indexedDb": "idb_x",
                "bookmarkPresent": True,
                "historyPresent": True,
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "crashDumps": [],
            }
            chk_ok = {"status": {"downloadedBytes": 10, "fullArchiveBytes": 100}, "statusEval": {"layer": "delta"}}
            cs_ok = {"verified": True, "spctlRc": 0, "spctlOutput": "Zan.app: accepted"}

            early_helper = mock.Mock(pid=7001, returncode=2)
            early_helper.poll.return_value = 2
            live_browser = mock.Mock(pid=6001)
            live_browser.poll.return_value = None

            cp1, cp2, other_pid = 8101, 8102, 8199
            lstart = "Mon Dec 21 22:00:00 2026"
            cp_comm = f"{app2}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler"
            other_comm = f"{app2}/Contents/MacOS/Chromium"
            ps_calls = {"output": 0, "pid_field": 0}
            kill_events: list[tuple[int, int]] = []
            terminated_pids: list[int] = []

            def fake_ps_output(_fmt: str) -> str:
                ps_calls["output"] += 1
                if ps_calls["output"] == 1:
                    return f"  {cp1} {cp_comm}\n  {cp2} {cp_comm}\n"
                if ps_calls["output"] == 2:
                    raise subprocess.TimeoutExpired(["/bin/ps", "-axo", "pid=,comm="], 15)
                # Directory fallback scan returns both unconfirmed cp1 (must be skipped!) and normal other_pid.
                return f"  {cp1} {cp_comm}\n  {other_pid} {other_comm}\n"

            def fake_ps_pid_field(pid: int, fmt: str) -> str:
                ps_calls["pid_field"] += 1
                # During initial SIGSTOP capture (lstart + identity lstart/comm for cp1 & cp2 = 6 calls), return valid crashpad identity.
                if ps_calls["pid_field"] <= 6:
                    return lstart if fmt == "lstart=" else cp_comm
                # During finally cleanup: first check for cp1 times out; cp2 still gets verified and resumed!
                if pid == cp1:
                    raise subprocess.TimeoutExpired(["/bin/ps", "-p", str(pid), "-o", fmt], 10)
                if pid == cp2:
                    return lstart if fmt == "lstart=" else cp_comm
                return ""

            def fake_kill(pid: int, sig: int) -> None:
                kill_events.append((pid, sig))

            def fake_terminate(pid: int, _root: Path, **_kw: object) -> bool:
                terminated_pids.append(pid)
                return True

            ns = drill.parse_args(["--report-out", str(report_path)])
            with contextlib.ExitStack() as stack:
                for p in (
                    mock.patch.object(drill.sys, "platform", "darwin"),
                    mock.patch.object(drill.urllib.request, "urlopen", return_value=FakeResp()),
                    mock.patch.object(drill.tempfile, "mkdtemp", return_value=str(work_dir)),
                    mock.patch.object(drill, "LocalDrillServer", return_value=fake_server),
                    mock.patch.object(drill, "_download_file", return_value={"bytes": 100}),
                    mock.patch.object(drill, "_unpack_app", side_effect=[app1, app2]),
                    mock.patch.object(drill, "read_info_plist_version", side_effect=["0.5.14", "0.5.15", "0.5.14"]),
                    mock.patch.object(drill, "_verify_codesign", return_value=cs_ok),
                    mock.patch.object(drill, "_seed_and_capture_baseline", return_value=baseline),
                    mock.patch.object(drill, "_run_updater_check", return_value=chk_ok),
                    mock.patch.object(drill, "_verify_upgraded_persistence", return_value=({}, baseline, list(drill.PERSISTENCE_VERIFIED_FIELDS))),
                    mock.patch.object(drill, "_launch_chromium", return_value=(live_browser, mock.Mock(), 6001)),
                    mock.patch.object(drill, "_ps_output", side_effect=fake_ps_output),
                    mock.patch.object(drill, "_ps_pid_field", side_effect=fake_ps_pid_field),
                    mock.patch.object(drill, "_pid_alive", return_value=True),
                    mock.patch.object(drill, "_wait_pid_exit", return_value=True),
                    mock.patch.object(drill, "_terminate_bundle_pid", side_effect=fake_terminate),
                    mock.patch.object(drill.os, "kill", side_effect=fake_kill),
                    mock.patch.object(drill.subprocess, "Popen", return_value=early_helper),
                    mock.patch.object(drill.time, "sleep"),
                ):
                    stack.enter_context(p)
                with self.assertRaisesRegex(RuntimeError, r"relaunch helper exited before browser quit"):
                    drill.run_drill(ns)

            # Both cp1 and cp2 were SIGSTOP'd; cp1 timed out during cleanup without aborting cp2's SIGCONT,
            # and directory fallback scan skipped unconfirmed cp1 (no SIGTERM/SIGKILL) while cleaning other_pid.
            self.assertIn((cp1, signal.SIGSTOP), kill_events)
            self.assertIn((cp2, signal.SIGSTOP), kill_events)
            self.assertNotIn((cp1, signal.SIGCONT), kill_events)
            self.assertIn((cp2, signal.SIGCONT), kill_events)
            self.assertNotIn(cp1, terminated_pids)
            self.assertIn(other_pid, terminated_pids)
            # Server closed, work_dir removed, and report records cleanup error + overallPassed == False.
            fake_server.close.assert_called_once()
            self.assertFalse(work_dir.exists())
            rep = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertFalse(rep["overallPassed"])
            self.assertIn("cleanup:", rep["error"])
            self.assertIn(f"SIGCONT {cp1}", rep["error"])
            self.assertTrue(rep["paths"]["relaunch"]["lingeringCrashpadSimulated"])
            self.assertFalse(rep["paths"]["relaunch"]["lingeringCrashpadVerified"])
            self.assertEqual(rep["paths"]["relaunch"]["relaunchTrigger"], "cli_bundle_updater")

    def test_sigstop_refused_if_pid_replaced_by_chromium_before_pause(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp).resolve()
            report_path = tmp_path / "replaced-pid-report.json"
            work_dir = tmp_path / "work"
            work_dir.mkdir()
            app1 = work_dir / "path1" / "Zan.app"
            app2 = work_dir / "path2" / "Zan.app"
            app1.mkdir(parents=True)
            app2.mkdir(parents=True)

            manifest = {
                "version": "0.5.15",
                "paused": False,
                "rolloutPercent": 100,
                "platforms": {
                    "darwin-arm64": {
                        "archive": {"url": "https://zan.bz/r/releases/0.5.15/Zan-0.5.15-darwin-arm64.tar.gz", "size": 100},
                        "deltas": [{"fromVersion": "0.5.14", "size": 10}],
                    }
                },
            }
            envelope = json.dumps({"signed": base64.b64encode(json.dumps(manifest).encode("utf-8")).decode("ascii")}).encode("utf-8")

            class FakeResp:
                def __enter__(self) -> "FakeResp":
                    return self

                def __exit__(self, *_a: object) -> None:
                    return None

                def read(self) -> bytes:
                    return envelope

            fake_server = mock.Mock(
                seed_url="http://127.0.0.1:9999/seed",
                http_cookie_val="http_x",
                js_cookie_val="js_x",
                ls_val="ls_x",
                idb_val="idb_x",
            )
            baseline = {
                "httpCookie": "http_x",
                "jsCookie": "js_x",
                "localStorage": "ls_x",
                "indexedDb": "idb_x",
                "bookmarkPresent": True,
                "historyPresent": True,
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "crashDumps": [],
            }
            chk_ok = {"status": {"downloadedBytes": 10, "fullArchiveBytes": 100}, "statusEval": {"layer": "delta"}}
            cs_ok = {"verified": True, "spctlRc": 0, "spctlOutput": f"{app1}: accepted"}
            cp_comm = f"{app2}/Contents/Frameworks/Chromium Framework.framework/Versions/159.0/Helpers/chrome_crashpad_handler"
            chromium_comm = f"{app2}/Contents/MacOS/Chromium"
            live_browser = mock.Mock(pid=6001)
            live_browser.poll.return_value = None
            kill_events: list[tuple[int, int]] = []

            ns = drill.parse_args(["--report-out", str(report_path)])
            with contextlib.ExitStack() as stack:
                for p in (
                    mock.patch.object(drill.sys, "platform", "darwin"),
                    mock.patch.object(drill.urllib.request, "urlopen", return_value=FakeResp()),
                    mock.patch.object(drill.tempfile, "mkdtemp", return_value=str(work_dir)),
                    mock.patch.object(drill, "LocalDrillServer", return_value=fake_server),
                    mock.patch.object(drill, "_download_file", return_value={"bytes": 100}),
                    mock.patch.object(drill, "_unpack_app", side_effect=[app1, app2]),
                    mock.patch.object(drill, "read_info_plist_version", side_effect=["0.5.14", "0.5.15", "0.5.14"]),
                    mock.patch.object(drill, "_verify_codesign", return_value=cs_ok),
                    mock.patch.object(drill, "_seed_and_capture_baseline", return_value=baseline),
                    mock.patch.object(drill, "_run_updater_check", return_value=chk_ok),
                    mock.patch.object(drill, "_verify_upgraded_persistence", return_value=({}, baseline, list(drill.PERSISTENCE_VERIFIED_FIELDS))),
                    mock.patch.object(drill, "_launch_chromium", return_value=(live_browser, mock.Mock(), 6001)),
                    mock.patch.object(drill, "_ps_output", side_effect=[f"  8201 {cp_comm}\n", "", "", ""]),
                    # By the time we verify identity before SIGSTOP, PID 8201's comm is Chromium (not crashpad!).
                    mock.patch.object(drill, "_ps_pid_field", side_effect=lambda _pid, fmt: "Mon Dec 21 22:00:00 2026" if fmt == "lstart=" else chromium_comm),
                    mock.patch.object(drill.os, "kill", side_effect=lambda pid, sig: kill_events.append((pid, sig))),
                ):
                    stack.enter_context(p)
                with self.assertRaisesRegex(RuntimeError, r"failed chrome_crashpad_handler identity check.*before SIGSTOP"):
                    drill.run_drill(ns)

            self.assertEqual(kill_events, [])
            rep = json.loads(report_path.read_text(encoding="utf-8"))
            self.assertFalse(rep["overallPassed"])
            self.assertFalse(rep["paths"]["relaunch"]["lingeringCrashpadSimulated"])
            self.assertEqual(rep["paths"]["relaunch"]["relaunchTrigger"], "")


if __name__ == "__main__":
    unittest.main()
