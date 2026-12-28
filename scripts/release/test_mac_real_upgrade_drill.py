#!/usr/bin/env python3
"""Offline unit tests for scripts/release/mac_real_upgrade_drill.py."""
from __future__ import annotations

import base64
import contextlib
import json
import os
import plistlib
import signal
import sqlite3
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


class TestStagedOrPausedFeedIsSkipped(unittest.TestCase):
    GOOD = {
        "version": "0.5.13", "rolloutPercent": 100,
        "platforms": {"darwin-arm64": {"archive": {"url": "releases/0.5.13/Zan-0.5.13-darwin-arm64.tar.gz"}, "deltas": [{"fromVersion": "0.5.12"}]}},
    }

    def test_skip_reason_only_for_a_valid_feed_that_is_staged_or_paused(self) -> None:
        pre = lambda **over: drill.validate_live_feed_preflight({**self.GOOD, **over}, "0.5.12", "0.5.13")
        self.assertEqual((pre()["ok"], pre()["skipReason"]), (True, ""))
        for over, reason in (
            ({"rolloutPercent": 10}, "live latest.json rolloutPercent=10, expected 100"),
            ({"paused": True}, "live latest.json is paused"),
            ({"paused": True, "rolloutPercent": 1}, "live latest.json is paused; live latest.json rolloutPercent=1, expected 100"),
        ):
            res = pre(**over)
            self.assertEqual((res["ok"], res["skipReason"]), (False, reason))
        # A feed that is wrong in any other way fails as before, staged or not.
        for over in ({"rolloutPercent": 0}, {"rolloutPercent": 101}, {"rolloutPercent": True}, {"rolloutPercent": "50"},
                     {"rolloutPercent": 10, "version": "0.5.14"}, {"paused": True, "platforms": {}}, {"paused": "yes"}):
            res = pre(**over)
            self.assertEqual((res["ok"], res["skipReason"]), (False, ""), over)

    def test_main_writes_a_skipped_report_and_exits_zero_without_touching_the_host(self) -> None:
        envelope = json.dumps({"signed": base64.b64encode(json.dumps({**self.GOOD, "rolloutPercent": 25}).encode()).decode()}).encode()
        resp = mock.MagicMock()
        resp.__enter__.return_value.read.return_value = envelope
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "report.json"
            with mock.patch.object(drill.urllib.request, "urlopen", return_value=resp), \
                 mock.patch.object(drill.sys, "platform", "darwin"), \
                 mock.patch.object(drill, "probe_keychain_status", side_effect=AssertionError("the drill must not start")), \
                 mock.patch.object(drill.tempfile, "mkdtemp", side_effect=AssertionError("the drill must not start")):
                rc = drill.main(["--base-version", "0.5.12", "--target-version", "0.5.13", "--report-out", str(out)])
            rep = json.loads(out.read_text(encoding="utf-8"))
        self.assertEqual(rc, 0)
        self.assertEqual((rep["skipped"], rep["overallPassed"], rep["skipReason"]), (True, False, "live latest.json rolloutPercent=25, expected 100"))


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

        def run_case(pid: int, waits: list[int | Exception], *, call_exc: Exception | None = None) -> tuple[tuple[int, bool], list[str], list]:
            events: list[str] = []
            cdp = FakeCdp(events, call_exc=call_exc)
            proc = FakeProc(pid, waits, events)
            tracked: list = [proc]
            with mock.patch.object(drill.os, "kill", side_effect=lambda p, sig: events.append(f"kill:{p}:{signal.Signals(sig).name}")):
                res = drill._close_browser_clean(proc, cdp, pid, app, tracked, wait_residual=False)  # type: ignore[arg-type]
            return res, events, tracked

        # Path A: Browser.close causes clean rc=0 exit within 8s -> no SIGTERM sent.
        res_a, ev_a, tr_a = run_case(1234, [0])
        self.assertEqual(res_a, (0, False))
        self.assertEqual(ev_a, ["call:Browser.close", "close", "wait:8.0"])
        self.assertEqual(tr_a, [])

        # Path B: Browser.close times out after 8s -> falls back to SIGTERM and waits 10s.
        res_b, ev_b, tr_b = run_case(5678, [subprocess.TimeoutExpired("Chromium", 8.0), -signal.SIGTERM])
        self.assertEqual(res_b, (-signal.SIGTERM, True))
        self.assertEqual(ev_b, ["call:Browser.close", "close", "wait:8.0", "kill:5678:SIGTERM", "wait:10.0"])
        self.assertEqual(tr_b, [])

        # Path C: Browser.close raises TimeoutError -> still runs close -> wait(8.0) -> SIGTERM -> wait(10.0).
        res_c, ev_c, tr_c = run_case(
            9012,
            [subprocess.TimeoutExpired("Chromium", 8.0), 128 + signal.SIGTERM],
            call_exc=TimeoutError("cdp timeout"),
        )
        self.assertEqual(res_c, (128 + signal.SIGTERM, True))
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
            mock.patch.object(drill, "_close_browser_clean", return_value=(0, False)),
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
                    mock.patch.object(drill, "_close_browser_clean", return_value=(0, False)),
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
                    mock.patch.object(drill, "probe_keychain_status", return_value={"supported": True, "statusRc": 0, "unlocked": True}),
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
            self.assertIn("keychainInfo", rep["preflight"])
            self.assertEqual(rep["preflight"]["keychainModeRequested"], "auto")
            self.assertEqual(rep["preflight"]["keychainModeUsed"], "real")
            self.assertEqual(rep["preflight"]["keychainAlignment"], "real-aligned")
            self.assertIn("afterBaseline", rep["paths"]["coldLaunch"]["cookieCheckpoints"])
            self.assertIn("afterBaseline", rep["paths"]["relaunch"]["cookieCheckpoints"])
            self.assertIn("beforeRelaunch", rep["paths"]["relaunch"]["cookieCheckpoints"])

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
                    mock.patch.object(drill, "probe_keychain_status", return_value={"supported": True, "statusRc": 0, "unlocked": True}),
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


class TestCookieStoreDiagnosticsAndKeychainProbe(unittest.TestCase):
    @staticmethod
    def _create_cookie_db(db_path: Path, rows: list[tuple[str, str, bytes, str]]) -> None:
        db_path.parent.mkdir(parents=True, exist_ok=True)
        conn = sqlite3.connect(str(db_path))
        try:
            conn.execute(
                "CREATE TABLE cookies ("
                "name TEXT NOT NULL, host_key TEXT NOT NULL, "
                "encrypted_value BLOB NOT NULL, value TEXT NOT NULL)"
            )
            conn.executemany(
                "INSERT INTO cookies (name, host_key, encrypted_value, value) VALUES (?, ?, ?, ?)",
                rows,
            )
            conn.commit()
        finally:
            conn.close()

    def test_inspect_cookie_store_empty_profile(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            snap = drill.inspect_cookie_store(Path(tmp))
            for rel in ("Default/Cookies", "Default/Network/Cookies"):
                st = snap["stores"][rel]
                self.assertFalse(st["exists"])
                self.assertEqual(st["sizeBytes"], 0)
                self.assertFalse(st["walExists"])
                self.assertFalse(st["journalExists"])
                self.assertEqual(st["rowCount"], 0)
                self.assertEqual(st["rows"], [])
                self.assertNotIn("error", st)
            self.assertEqual(snap["localState"], {"exists": False, "osCryptKeys": []})

    def test_inspect_cookie_store_v10_v11_prefixes_wal_and_no_secret_leak(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            secret_plain = "SUPER_SECRET_PLAIN_COOKIE_987654"
            secret_cipher_tail = b"TOP_SECRET_CIPHERTEXT_PAYLOAD_XYZ"
            secret_unknown_bytes = b"\xde\xad\xbe\xef" + secret_cipher_tail
            secret_os_crypt_val = "BASE64_ENCRYPTED_MASTER_KEY_DO_NOT_LEAK"

            legacy_db = profile / "Default" / "Cookies"
            self._create_cookie_db(
                legacy_db,
                [
                    ("legacy_v11", "127.0.0.1", b"v11" + secret_cipher_tail, ""),
                    ("legacy_unknown", "127.0.0.1", secret_unknown_bytes, ""),
                ],
            )

            net_db = profile / "Default" / "Network" / "Cookies"
            self._create_cookie_db(
                net_db,
                [
                    ("zan_adr010_js", "127.0.0.1", b"v10" + secret_cipher_tail, ""),
                    ("zan_adr010_http", "127.0.0.1", b"", secret_plain),
                ],
            )
            # Keep an open WAL writer connection to verify isolated snapshot works with live -wal.
            wal_conn = sqlite3.connect(str(net_db))
            try:
                wal_conn.execute("PRAGMA journal_mode=WAL")
                wal_conn.execute("PRAGMA wal_autocheckpoint=0")
                wal_conn.execute(
                    "INSERT INTO cookies (name, host_key, encrypted_value, value) VALUES (?, ?, ?, ?)",
                    ("zan_wal_cookie", "127.0.0.1", b"v10" + secret_cipher_tail, ""),
                )
                wal_conn.commit()
                legacy_before = sorted(p.name for p in legacy_db.parent.iterdir())
                net_before = sorted(p.name for p in net_db.parent.iterdir())

                (profile / "Local State").write_text(
                    json.dumps({"os_crypt": {"encrypted_key": secret_os_crypt_val, "audit_enabled": True}}),
                    encoding="utf-8",
                )

                snap = drill.inspect_cookie_store(profile)
                # Isolated snapshot must not create any -shm/-wal/-journal files in the source profile directories.
                self.assertEqual(sorted(p.name for p in legacy_db.parent.iterdir()), legacy_before)
                self.assertEqual(sorted(p.name for p in net_db.parent.iterdir()), net_before)
            finally:
                wal_conn.close()

            serialized = json.dumps(snap)
            self.assertNotIn(secret_plain, serialized)
            self.assertNotIn(secret_cipher_tail.decode("ascii"), serialized)
            self.assertNotIn(secret_os_crypt_val, serialized)
            self.assertNotIn("deadbe", serialized.lower())
            self.assertNotIn("763130", serialized)
            self.assertNotIn("763131", serialized)

            legacy = snap["stores"]["Default/Cookies"]
            self.assertTrue(legacy["exists"])
            self.assertGreater(legacy["sizeBytes"], 0)
            self.assertFalse(legacy["walExists"])
            self.assertFalse(legacy["journalExists"])
            self.assertNotIn("error", legacy)
            self.assertEqual(legacy["rowCount"], 2)
            self.assertEqual(
                legacy["rows"],
                [
                    {
                        "name": "legacy_unknown",
                        "hostKey": "127.0.0.1",
                        "encFormat": "unknown",
                        "encLen": len(secret_unknown_bytes),
                        "plainLen": 0,
                    },
                    {
                        "name": "legacy_v11",
                        "hostKey": "127.0.0.1",
                        "encFormat": "v11",
                        "encLen": 3 + len(secret_cipher_tail),
                        "plainLen": 0,
                    },
                ],
            )

            net = snap["stores"]["Default/Network/Cookies"]
            self.assertTrue(net["exists"])
            self.assertGreater(net["sizeBytes"], 0)
            self.assertTrue(net["walExists"])
            self.assertFalse(net["journalExists"])
            self.assertNotIn("error", net)
            self.assertEqual(net["rowCount"], 3)
            self.assertEqual(
                net["rows"],
                [
                    {
                        "name": "zan_adr010_http",
                        "hostKey": "127.0.0.1",
                        "encFormat": "empty",
                        "encLen": 0,
                        "plainLen": len(secret_plain),
                    },
                    {
                        "name": "zan_adr010_js",
                        "hostKey": "127.0.0.1",
                        "encFormat": "v10",
                        "encLen": 3 + len(secret_cipher_tail),
                        "plainLen": 0,
                    },
                    {
                        "name": "zan_wal_cookie",
                        "hostKey": "127.0.0.1",
                        "encFormat": "v10",
                        "encLen": 3 + len(secret_cipher_tail),
                        "plainLen": 0,
                    },
                ],
            )
            self.assertEqual(snap["localState"], {"exists": True, "osCryptKeys": ["audit_enabled", "encrypted_key"]})

    def test_inspect_cookie_store_corrupt_and_unreadable_fallback(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            corrupt_net = profile / "Default" / "Network" / "Cookies"
            corrupt_net.parent.mkdir(parents=True, exist_ok=True)
            corrupt_net.write_bytes(b"not a valid sqlite database file at all")
            Path(f"{corrupt_net}-journal").write_bytes(b"j")

            bad_schema = profile / "Default" / "Cookies"
            conn = sqlite3.connect(str(bad_schema))
            try:
                conn.execute("CREATE TABLE other (id INTEGER)")
                conn.commit()
            finally:
                conn.close()

            (profile / "Local State").write_text("{broken json", encoding="utf-8")

            with mock.patch.object(drill.time, "sleep"):
                snap = drill.inspect_cookie_store(profile)

            self.assertTrue(snap["stores"]["Default/Network/Cookies"]["exists"])
            self.assertTrue(snap["stores"]["Default/Network/Cookies"]["journalExists"])
            self.assertIn("error", snap["stores"]["Default/Network/Cookies"])
            self.assertEqual(snap["stores"]["Default/Network/Cookies"]["rowCount"], 0)
            self.assertTrue(snap["stores"]["Default/Cookies"]["exists"])
            self.assertIn("error", snap["stores"]["Default/Cookies"])
            self.assertTrue(snap["localState"]["exists"])
            self.assertEqual(snap["localState"]["osCryptKeys"], [])
            self.assertIn("error", snap["localState"])

    def test_probe_keychain_status_darwin_and_non_darwin(self) -> None:
        with mock.patch.object(drill.sys, "platform", "linux"):
            self.assertEqual(drill.probe_keychain_status(), {"supported": False, "platform": "linux"})

        def make_fake_cdll(rc: int, status_bits: int) -> object:
            class FakeFn:
                def __call__(self, _kc: object, out_ptr: object) -> int:
                    out_ptr._obj.value = status_bits  # type: ignore[attr-defined]
                    return rc

            class FakeLib:
                def __init__(self) -> None:
                    self.SecKeychainGetStatus = FakeFn()

            return FakeLib()

        with (
            mock.patch.object(drill.sys, "platform", "darwin"),
            mock.patch.object(drill.ctypes, "CDLL", return_value=make_fake_cdll(0, 0x7)),
        ):
            res = drill.probe_keychain_status()
            self.assertEqual(res, {"supported": True, "statusRc": 0, "unlocked": True})

        with (
            mock.patch.object(drill.sys, "platform", "darwin"),
            mock.patch.object(drill.ctypes, "CDLL", return_value=make_fake_cdll(0, 0x6)),
        ):
            res_locked = drill.probe_keychain_status()
            self.assertEqual(res_locked, {"supported": True, "statusRc": 0, "unlocked": False})

        with (
            mock.patch.object(drill.sys, "platform", "darwin"),
            mock.patch.object(drill.ctypes, "CDLL", return_value=make_fake_cdll(-25294, 0x1)),
        ):
            res_rc = drill.probe_keychain_status()
            self.assertEqual(res_rc, {"supported": True, "statusRc": -25294, "unlocked": False})

        with (
            mock.patch.object(drill.sys, "platform", "darwin"),
            mock.patch.object(drill.ctypes, "CDLL", side_effect=OSError("dlopen failed")),
        ):
            res_err = drill.probe_keychain_status()
            self.assertTrue(res_err["supported"])
            self.assertIn("OSError", res_err["error"])

    def test_verify_upgraded_persistence_error_includes_cookie_checkpoints_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp) / "profile"
            self._create_cookie_db(
                profile / "Default" / "Network" / "Cookies",
                [("zan_adr010_http", "127.0.0.1", b"v10encrypted_bytes", "")],
            )
            checkpoints = {"afterBaseline": drill.inspect_cookie_store(profile)}

            # Simulate cookies wiped after relaunch before afterVerify runs.
            conn = sqlite3.connect(str(profile / "Default" / "Network" / "Cookies"))
            try:
                conn.execute("DELETE FROM cookies")
                conn.commit()
            finally:
                conn.close()

            baseline = {
                "httpCookie": "http_abc",
                "jsCookie": "js_abc",
                "localStorage": "ls_abc",
                "indexedDb": "idb_abc",
                "bookmarkPresent": True,
                "historyPresent": True,
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "crashDumps": [],
            }
            disk_ok = {
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "bookmarkPresent": True,
                "historyPresent": True,
                "crashDumps": [],
            }
            web_missing_cookies = {
                "httpCookie": "",
                "jsCookie": "",
                "localStorage": "ls_abc",
                "indexedDb": "idb_abc",
            }
            fake_server = mock.Mock(seed_url="http://127.0.0.1:9999/seed")
            flushed: list[str] = []
            with (
                mock.patch.object(drill, "_launch_chromium", return_value=(mock.Mock(), mock.Mock(), 42)),
                mock.patch.object(drill, "_verify_web_persistence", return_value=web_missing_cookies),
                mock.patch.object(drill, "_close_browser_clean", return_value=(0, False)),
                mock.patch.object(drill, "read_disk_persistence", return_value=disk_ok),
            ):
                with self.assertRaises(RuntimeError) as ctx:
                    drill._verify_upgraded_persistence(
                        "Path 2", Path("/tmp/Zan.app"), profile, fake_server, "bm", baseline, [],
                        cookie_checkpoints=checkpoints,
                        on_checkpoint=lambda: flushed.append("afterVerify" if "afterVerify" in checkpoints else "missing"),
                    )
            msg = str(ctx.exception)
            self.assertEqual(flushed, ["afterVerify"])
            self.assertIn("Path 2: persistence mismatch", msg)
            self.assertNotIn("http_abc", msg)
            self.assertNotIn("js_abc", msg)
            self.assertIn("cookieCheckpoints:", msg)
            self.assertIn("afterBaseline", msg)
            self.assertIn("fmt=v10", msg)
            self.assertNotIn("763130", msg)
            self.assertIn("afterVerify", msg)
            self.assertIn("rows:0", msg)
            self.assertIn("afterVerify", checkpoints)
            self.assertEqual(checkpoints["afterVerify"]["stores"]["Default/Network/Cookies"]["rowCount"], 0)

    def test_initial_reports_include_cookie_checkpoints(self) -> None:
        self.assertEqual(drill.initial_cold_launch_report()["cookieCheckpoints"], {})
        self.assertEqual(drill.initial_relaunch_report(simulate_lingering_requested=True)["cookieCheckpoints"], {})

    def test_resolve_keychain_mode_and_launch_args(self) -> None:
        unlocked = {"supported": True, "statusRc": 0, "unlocked": True}
        locked = {"supported": True, "statusRc": 0, "unlocked": False}
        err_rc = {"supported": True, "statusRc": -25294, "unlocked": False}

        self.assertEqual(drill.resolve_keychain_mode("auto", unlocked), "real")
        self.assertEqual(drill.resolve_keychain_mode("auto", locked), "mock")
        self.assertEqual(drill.resolve_keychain_mode("auto", err_rc), "mock")
        self.assertEqual(drill.resolve_keychain_mode("auto", {}), "mock")
        self.assertEqual(drill.resolve_keychain_mode("auto", {"supported": True, "error": "OSError"}), "mock")
        self.assertEqual(drill.resolve_keychain_mode("auto", {"statusRc": False, "unlocked": True}), "mock")
        self.assertEqual(drill.resolve_keychain_mode("auto", {"statusRc": 0, "unlocked": 1}), "mock")
        self.assertEqual(drill.resolve_keychain_mode("real", locked), "real")
        self.assertEqual(drill.resolve_keychain_mode("mock", unlocked), "mock")
        with self.assertRaises(ValueError):
            drill.resolve_keychain_mode("invalid", unlocked)

        app, profile = Path("/tmp/Zan.app"), Path("/tmp/profile")
        real_args = drill.build_chromium_launch_args(app, profile, use_mock_keychain=False)
        mock_args = drill.build_chromium_launch_args(app, profile, use_mock_keychain=True)
        self.assertNotIn("--use-mock-keychain", real_args)
        self.assertIn("--use-mock-keychain", mock_args)
        self.assertEqual(real_args[0], str(app / "Contents" / "MacOS" / "Chromium"))
        self.assertIn(f"--user-data-dir={profile}", real_args)
        self.assertIn("--no-first-run", real_args)
        self.assertIn("--zan-no-onboarding", real_args)

        self.assertEqual(drill.parse_args([]).keychain_mode, "auto")
        self.assertEqual(drill.parse_args(["--keychain-mode", "real"]).keychain_mode, "real")
        self.assertEqual(drill.parse_args(["--keychain-mode", "mock"]).keychain_mode, "mock")
        with self.assertRaises(SystemExit):
            drill.parse_args(["--keychain-mode", "bogus"])

    def test_write_report_atomic_and_finalize_io_error_does_not_mask_primary_error(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            rep_path = tmp_path / "sub" / "report.json"
            drill._write_report(rep_path, {"ok": True, "step": 1})
            self.assertEqual(json.loads(rep_path.read_text(encoding="utf-8")), {"ok": True, "step": 1})
            self.assertEqual([p.name for p in rep_path.parent.iterdir()], ["report.json"])

            # Failed atomic replace must preserve previous report and clean up temp file.
            with mock.patch.object(drill.os, "replace", side_effect=OSError("disk full")):
                with self.assertRaises(OSError):
                    drill._write_report(rep_path, {"ok": False, "step": 2})
            self.assertEqual(json.loads(rep_path.read_text(encoding="utf-8")), {"ok": True, "step": 1})
            self.assertEqual([p.name for p in rep_path.parent.iterdir()], ["report.json"])

            # In run_drill, an OSError while writing the failure report must NOT mask the primary RuntimeError.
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

            work_dir = tmp_path / "work"
            work_dir.mkdir()
            ns = drill.parse_args(["--report-out", str(rep_path)])
            with contextlib.ExitStack() as stack:
                for p in (
                    mock.patch.object(drill.sys, "platform", "darwin"),
                    mock.patch.object(drill.urllib.request, "urlopen", return_value=FakeResp()),
                    mock.patch.object(drill.tempfile, "mkdtemp", return_value=str(work_dir)),
                    mock.patch.object(drill, "LocalDrillServer", return_value=mock.Mock()),
                    mock.patch.object(drill, "probe_keychain_status", return_value={"supported": True, "statusRc": 0, "unlocked": True}),
                    mock.patch.object(drill, "_download_file", side_effect=RuntimeError("primary boom")),
                    mock.patch.object(drill, "_write_report", side_effect=OSError("ro fs")),
                ):
                    stack.enter_context(p)
                with self.assertRaisesRegex(RuntimeError, r"primary boom") as ctx:
                    drill.run_drill(ns)
                self.assertTrue(getattr(ctx.exception, "_report_written", False))

            # CLI main() with an unwritable report path (e.g. a directory) must still propagate the primary error.
            dir_report_path = tmp_path / "is-a-directory"
            dir_report_path.mkdir()
            with mock.patch.object(drill.sys, "platform", "darwin"):
                with self.assertRaisesRegex(RuntimeError, r"--relaunch-updater not found"):
                    drill.main(["--relaunch-updater", "/nonexistent/zan-updater", "--report-out", str(dir_report_path)])

    def test_unlocked_keychain_rejects_mock_mode_and_redacts_cookie_values_in_errors(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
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

            ns = drill.parse_args(["--keychain-mode", "mock", "--report-out", str(tmp_path / "rep.json")])
            with (
                mock.patch.object(drill.sys, "platform", "darwin"),
                mock.patch.object(drill.urllib.request, "urlopen", return_value=FakeResp()),
                mock.patch.object(drill, "probe_keychain_status", return_value={"supported": True, "statusRc": 0, "unlocked": True}),
            ):
                with self.assertRaisesRegex(RuntimeError, r"--keychain-mode=mock cannot align"):
                    drill.run_drill(ns)

            # Error redaction: mismatch and baseline failure messages must never include secret cookie values.
            secret_http = "HTTP_SECRET_VALUE_SHOULD_NOT_APPEAR"
            secret_js = "JS_SECRET_VALUE_SHOULD_NOT_APPEAR"
            baseline = {
                "httpCookie": secret_http,
                "jsCookie": secret_js,
                "localStorage": "ls_secret",
                "indexedDb": "idb_secret",
                "bookmarkPresent": True,
                "historyPresent": True,
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "crashDumps": [],
            }
            res = drill.compare_persistence_snapshots(baseline, {**baseline, "httpCookie": "WRONG_HTTP_VAL", "jsCookie": ""})
            self.assertFalse(res["ok"])
            joined = " ".join(res["mismatches"])
            self.assertIn("httpCookie: mismatch", joined)
            self.assertIn("jsCookie: missing", joined)
            self.assertNotIn(secret_http, joined)
            self.assertNotIn("WRONG_HTTP_VAL", joined)
            self.assertNotIn(secret_js, joined)

            fake_server = mock.Mock(
                seed_url="http://127.0.0.1:9999/seed",
                http_cookie_val=secret_http,
                js_cookie_val=secret_js,
                ls_val="ls_secret",
                idb_val="idb_secret",
            )
            disk_ok = {
                "preferencesZanSeed": dict(drill.DEFAULT_ZAN_PREFS),
                "preferencesZanSha256": "a" * 64,
                "bookmarkPresent": True,
                "historyPresent": True,
                "crashDumps": [],
            }
            with (
                mock.patch.object(drill, "seed_profile_files"),
                mock.patch.object(drill, "_launch_chromium", return_value=(mock.Mock(), mock.Mock(), 42)),
                mock.patch.object(drill, "_verify_web_persistence", return_value={"httpCookie": "BAD_HTTP", "jsCookie": secret_js, "localStorage": "ls_secret", "indexedDb": "idb_secret"}),
                mock.patch.object(drill, "_close_browser_clean", return_value=(0, False)),
                mock.patch.object(drill, "read_disk_persistence", return_value=disk_ok),
            ):
                with self.assertRaises(RuntimeError) as ctx:
                    drill._seed_and_capture_baseline("Path 2", Path("/tmp/Zan.app"), tmp_path / "p", fake_server, "bm", [])
            err_msg = str(ctx.exception)
            self.assertIn("httpCookie", err_msg)
            self.assertNotIn(secret_http, err_msg)
            self.assertNotIn(secret_js, err_msg)
            self.assertNotIn("BAD_HTTP", err_msg)


if __name__ == "__main__":
    unittest.main()
