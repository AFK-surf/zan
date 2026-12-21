#!/usr/bin/env python3
"""Cross-platform unit tests for scripts/release/adr010_real_upgrade_drill.py."""
from __future__ import annotations

import base64
import json
import sqlite3
import tempfile
import unittest
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import adr010_real_upgrade_drill as drill


class TestUrlManifestAndParams(unittest.TestCase):
    def test_valid_versions_and_allowlisted_urls(self) -> None:
        self.assertEqual(drill.validate_version("0.5.11"), "0.5.11")
        self.assertEqual(drill.validate_version("0.5.13-rc.1"), "0.5.13-rc.1")
        self.assertEqual(
            drill.setup_download_url("https://zan.bz/r/", "0.5.12"),
            "https://zan.bz/r/releases/0.5.12/Zan-Setup-0.5.12-win32-x64.exe",
        )
        self.assertEqual(drill.latest_feed_url("https://zan-surf.pages.dev/r/"), "https://zan-surf.pages.dev/r/latest.json")

    def test_invalid_versions_and_non_allowlisted_urls_rejected(self) -> None:
        for bad_ver in ("", "../0.5.11", "0.5", "0.5.11/evil"):
            with self.assertRaises(ValueError):
                drill.validate_version(bad_ver)
        for bad_url in ("http://zan.bz/r", "https://zan.bz/r?x=1", "https://evil.example/r", "file:///tmp"):
            with self.assertRaises(ValueError):
                drill.validate_feed_base_url(bad_url)

    def test_live_feed_preflight(self) -> None:
        manifest = {
            "version": "0.5.13",
            "rolloutPercent": 100,
            "platforms": {"win32-x64": {"deltas": [{"fromVersion": "0.5.12", "size": 1024}]}},
        }
        env = json.dumps({"signed": base64.b64encode(json.dumps(manifest).encode()).decode()})
        parsed = drill.parse_signed_manifest(env)
        self.assertTrue(drill.validate_live_feed_preflight(parsed, "0.5.12", "0.5.13")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight(parsed, "0.5.12", "0.5.14")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight(parsed, "0.5.11", "0.5.13", allow_full_fallback=False)["ok"])
        self.assertTrue(drill.validate_live_feed_preflight(parsed, "0.5.11", "0.5.13", allow_full_fallback=True)["ok"])

    def test_adr011_live_feed_preflight_and_cli_defaults(self) -> None:
        manifest = {
            "version": "0.5.15",
            "winInstallLayout": "machine-application-v1",
            "rolloutPercent": 100,
            "platforms": {
                "win32-x64": {
                    "installer": {
                        "url": "releases/0.5.15/Zan-Setup-0.5.15-win32-x64.exe",
                        "sha256": "020f1175c924cf3cf40a958bb0dc64896e8ebeffec2ff116266ac12e60886597",
                        "size": 173827576,
                    }
                }
            },
        }
        # ADR-011 0.5.14 -> 0.5.15 has no Windows delta and must pass preflight without --allow-full-fallback
        res = drill.validate_live_feed_preflight(manifest, "0.5.14", "0.5.15", allow_full_fallback=False)
        self.assertTrue(res["ok"], res)
        self.assertEqual(res["winInstallLayout"], drill.WIN_LAYOUT_APP_V1)
        self.assertIsNone(res["matchingDelta"])
        self.assertEqual(res["installerSha256"], "020f1175c924cf3cf40a958bb0dc64896e8ebeffec2ff116266ac12e60886597")

        # Missing installer.sha256, invalid installer.url, bool or !=100 rolloutPercent,
        # non-increasing version, and unknown winInstallLayout must fail
        no_sha = json.loads(json.dumps(manifest))
        del no_sha["platforms"]["win32-x64"]["installer"]["sha256"]
        self.assertFalse(drill.validate_live_feed_preflight(no_sha, "0.5.14", "0.5.15")["ok"])
        for bad_url in ("", "http://evil.example/a.exe", "file:///C:/a.exe", "../escape.exe", "/abs/a.exe", "releases/0.5.15/a.exe?x=1"):
            m_url = json.loads(json.dumps(manifest))
            m_url["platforms"]["win32-x64"]["installer"]["url"] = bad_url
            self.assertFalse(drill.validate_live_feed_preflight(m_url, "0.5.14", "0.5.15")["ok"], bad_url)
        for good_url in ("https://zan.bz/r/releases/0.5.15/Zan-Setup-0.5.15-win32-x64.exe", "http://127.0.0.1:8080/setup.exe"):
            m_url = json.loads(json.dumps(manifest))
            m_url["platforms"]["win32-x64"]["installer"]["url"] = good_url
            self.assertTrue(drill.validate_live_feed_preflight(m_url, "0.5.14", "0.5.15")["ok"], good_url)

        self.assertFalse(drill.validate_live_feed_preflight(dict(manifest, rolloutPercent=True), "0.5.14", "0.5.15")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight(dict(manifest, rolloutPercent=101), "0.5.14", "0.5.15")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight(manifest, "0.5.15", "0.5.15")["ok"])
        self.assertFalse(drill.validate_live_feed_preflight(manifest, "0.5.16", "0.5.15")["ok"])
        unknown_layout = dict(manifest, winInstallLayout="machine-future-v3")
        self.assertFalse(drill.validate_live_feed_preflight(unknown_layout, "0.5.14", "0.5.15", allow_full_fallback=True)["ok"])
        with self.assertRaises(ValueError):
            drill.detect_target_win_layout(unknown_layout)
        self.assertEqual(drill.detect_target_win_layout({}), drill.WIN_LAYOUT_VERSIONED_V2)
        self.assertEqual(drill.detect_target_win_layout({"winInstallLayout": ""}), drill.WIN_LAYOUT_VERSIONED_V2)

        args = drill.parse_args([])
        self.assertEqual((args.base_version, args.target_version), ("0.5.14", "0.5.15"))


class TestLayoutServiceAndFallback(unittest.TestCase):
    def _write_app(self, root: Path, app_dir: str, version: str, *, chrome: bool = True, shell_dll: bool = True) -> None:
        d = root / app_dir
        d.mkdir(parents=True, exist_ok=True)
        if chrome:
            (d / "chrome.exe").write_bytes(b"MZ")
        if shell_dll:
            (d / "zan_invar_shell.dll").write_bytes(b"DLL")
        (d / "zan-version.json").write_text(json.dumps({"version": version}), encoding="utf-8")

    def _write_root_bins(self, root: Path) -> None:
        for name in drill.ROOT_BINARIES:
            (root / name).write_bytes(b"MZ")

    def test_v1_layout_validation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_app(root, "Application", "0.5.11")
            self._write_root_bins(root)
            (root / ".zan-installed").write_text("zan=0.5.11\r\nlayout=machine-application-v1\r\n", encoding="utf-8")
            self.assertTrue(drill.validate_v1_layout(root, "0.5.11", "0.5.11", forbid_current_json=True)["ok"])
            (root / "current.json").write_text("{}", encoding="utf-8")
            self.assertFalse(drill.validate_v1_layout(root, "0.5.11", "0.5.11", forbid_current_json=True)["ok"])
            (root / "current.json").unlink()
            (root / ".zan-staging").write_text("zan=0.5.12\r\n", encoding="utf-8")
            self.assertFalse(drill.validate_v1_layout(root, "0.5.11", "0.5.11", forbid_current_json=True)["ok"])
            (root / ".zan-staging").unlink()
            (root / "zan-updater.exe").unlink()
            self.assertFalse(drill.validate_v1_layout(root, "0.5.11", "0.5.11", forbid_current_json=True)["ok"])

    def test_v2_layout_strict_checks(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_app(root, "app-0.5.12", "0.5.12")
            self._write_root_bins(root)
            (root / "current.json").write_text(
                json.dumps({"version": "0.5.12", "appDir": "app-0.5.12", "updatedAt": "2026-12-20T00:00:00Z"}),
                encoding="utf-8",
            )
            (root / ".zan-installed").write_text(
                "zan=0.5.12\r\nlayout=machine-versioned-v2\r\napp=app-0.5.12\r\nowned=app-0.5.12\r\n",
                encoding="utf-8",
            )
            self.assertTrue(drill.validate_v2_layout(root, "0.5.12", "0.5.12", require_shell_dll=True)["ok"])

            # zan= version mismatch rejected
            (root / ".zan-installed").write_text(
                "zan=0.5.11\r\nlayout=machine-versioned-v2\r\napp=app-0.5.12\r\nowned=app-0.5.12\r\n",
                encoding="utf-8",
            )
            self.assertFalse(drill.validate_v2_layout(root, "0.5.12", "0.5.12")["ok"])
            (root / ".zan-installed").write_text(
                "zan=0.5.12\r\nlayout=machine-versioned-v2\r\napp=app-0.5.12\r\nowned=app-0.5.12\r\n",
                encoding="utf-8",
            )
            # .zan-staging residual rejected
            (root / ".zan-staging").write_text("zan=0.5.13\r\n", encoding="utf-8")
            self.assertFalse(drill.validate_v2_layout(root, "0.5.12", "0.5.12")["ok"])
            (root / ".zan-staging").unlink()
            # missing root Uninstall.exe rejected
            (root / "Uninstall.exe").unlink()
            self.assertFalse(drill.validate_v2_layout(root, "0.5.12", "0.5.12")["ok"])

    def test_path3_fallback_resolution(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_app(root, "app-0.5.13", "0.5.13")
            (root / "app-0.5.99-drill.abcd").mkdir()
            (root / "current.json").write_text(
                json.dumps({"version": "0.5.99-drill.abcd", "appDir": "app-0.5.99-drill.abcd", "updatedAt": "2026-12-20T00:00:00Z"}),
                encoding="utf-8",
            )
            (root / ".zan-installed").write_text(
                "zan=0.5.13\r\nlayout=machine-versioned-v2\r\napp=app-0.5.13\r\nowned=app-0.5.13\r\n",
                encoding="utf-8",
            )
            self.assertIsNone(drill.resolve_expected_active_app(root, strict_current=True))
            self.assertEqual(drill.resolve_expected_active_app(root, strict_current=False), "app-0.5.13")

    def test_service_dacl_trigger_and_sc_queryex(self) -> None:
        good = "D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;CCLCLORP;;;IU)"
        self.assertTrue(drill.validate_service_dacl(good)["ok"])
        self.assertFalse(drill.validate_service_dacl("D:(A;;LC;;;IU)")["ok"])
        self.assertFalse(drill.validate_service_dacl("D:(A;;CCLCLORPWP;;;IU)")["ok"])
        self.assertFalse(drill.validate_service_dacl(good + "(A;;LC;;;AU)")["ok"])

        self.assertTrue(drill.validate_trigger_result({"nonAdminTrigger": True, "stopDeniedExitCode": 5, "startExitCode": 0})["ok"])
        self.assertFalse(drill.validate_trigger_result({"nonAdminTrigger": False, "stopDeniedExitCode": 5, "startExitCode": 0})["ok"])
        self.assertFalse(drill.validate_trigger_result({"nonAdminTrigger": True, "stopDeniedExitCode": 5, "startExitCode": 1056})["ok"])
        self.assertFalse(drill.validate_trigger_result({"nonAdminTrigger": True, "stopDeniedExitCode": 0, "startExitCode": 0})["ok"])

        q = drill.parse_sc_queryex("STATE : 1  STOPPED\nWIN32_EXIT_CODE : 0  (0x0)\nSERVICE_EXIT_CODE : 0  (0x0)\n")
        self.assertEqual((q["stateName"], q["win32ExitCode"], q["serviceExitCode"]), ("STOPPED", 0, 0))

    def test_updater_status_delta_vs_full_fallback(self) -> None:
        delta_st = {"state": "staged_app", "currentVersion": "0.5.12", "availableVersion": "0.5.13", "layer": "delta"}
        full_st = {"state": "staged_app", "currentVersion": "0.5.12", "availableVersion": "0.5.13", "layer": "full"}
        wrong_cur = {"state": "staged_app", "currentVersion": "0.5.11", "availableVersion": "0.5.13", "layer": "delta"}
        missing_cur = {"state": "staged_app", "availableVersion": "0.5.13", "layer": "delta"}
        empty_cur = {"state": "staged_app", "currentVersion": "", "availableVersion": "0.5.13", "layer": "delta"}
        self.assertTrue(drill.evaluate_updater_status(delta_st, "0.5.12", "0.5.13")["ok"])
        res_full_def = drill.evaluate_updater_status(full_st, "0.5.12", "0.5.13", allow_full_fallback=False)
        self.assertFalse(res_full_def["ok"])
        self.assertTrue(res_full_def["fullFallbackObserved"])
        self.assertTrue(drill.evaluate_updater_status(full_st, "0.5.12", "0.5.13", allow_full_fallback=True)["ok"])
        self.assertFalse(drill.evaluate_updater_status(wrong_cur, "0.5.12", "0.5.13")["ok"])
        self.assertFalse(drill.evaluate_updater_status(missing_cur, "0.5.12", "0.5.13")["ok"])
        self.assertFalse(drill.evaluate_updater_status(empty_cur, "0.5.12", "0.5.13")["ok"])

    def test_downgrade_classification(self) -> None:
        ok = drill.classify_downgrade_result(17, "0.5.13", "0.5.13", "app-0.5.13", "0.5.13")
        self.assertTrue(ok["ok"], ok)
        self.assertEqual(ok["behavior"], "safe_downgrade_refused")
        self.assertFalse(drill.classify_downgrade_result(0, "0.5.13", "0.5.12", "app-0.5.12", "0.5.12")["ok"])

        ok_adr011 = drill.classify_downgrade_result(17, "0.5.15", "0.5.15", "Application", "0.5.15", expected_app_dir="Application")
        self.assertTrue(ok_adr011["ok"], ok_adr011)
        self.assertFalse(drill.classify_downgrade_result(17, "0.5.15", "0.5.15", "app-0.5.14", "0.5.15", expected_app_dir="Application")["ok"])

    def test_adr011_layout_retirement_integration_and_uninstall(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._write_app(root, "Application", "0.5.15")
            self._write_root_bins(root)
            (root / ".zan-installed").write_text("zan=0.5.15\r\nlayout=machine-application-v1\r\n", encoding="utf-8")

            # Clean idle migration (no app-0.5.14, no owned=, strict resolves to Application)
            ok = drill.validate_adr011_layout(root, "0.5.15", "0.5.15", require_shell_dll=True)
            self.assertTrue(ok["ok"], ok)
            self.assertEqual(drill.resolve_expected_active_app(root, strict_current=True), "Application")

            # Unexpected residual app-0.5.14 rejected unless explicitly allowed & tracked in owned=
            self._write_app(root, "app-0.5.14", "0.5.14")
            self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15")["ok"])
            self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15", allowed_busy_legacy_apps=("app-0.5.14",))["ok"])
            (root / ".zan-installed").write_text(
                "zan=0.5.15\r\nlayout=machine-application-v1\r\nowned=app-0.5.14\r\n", encoding="utf-8"
            )
            self.assertTrue(drill.validate_adr011_layout(root, "0.5.15", "0.5.15", allowed_busy_legacy_apps=("app-0.5.14",))["ok"])
            # Removing busy dir without clearing owned= fails stale check
            for f in (root / "app-0.5.14").iterdir():
                f.unlink()
            (root / "app-0.5.14").rmdir()
            self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15")["ok"])
            (root / ".zan-installed").write_text("zan=0.5.15\r\nlayout=machine-application-v1\r\n", encoding="utf-8")

            # Residual Application.old*, Application.staging*, APP-* (case-insensitive), or missing zan_invar_shell.dll rejected
            for bad_dir in ("Application.old", "Application.old1", "Application.staging.2", "APP-0.5.14"):
                (root / bad_dir).mkdir()
                self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15")["ok"], bad_dir)
                (root / bad_dir).rmdir()
            (root / "Application" / "zan_invar_shell.dll").unlink()
            self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15", require_shell_dll=True)["ok"])

            # ProgramData/Zan/Updater stage-*/apply-* detection preserves watermark.json
            upd_data = root / "Updater"
            upd_data.mkdir()
            (upd_data / "watermark.json").write_text(json.dumps({"highWaterVersion": "0.5.15"}), encoding="utf-8")
            self.assertEqual(drill._list_residual_updater_stages(upd_data), [])
            (upd_data / "stage-abc").mkdir()
            (upd_data / "apply-123").mkdir()
            self.assertEqual(drill._list_residual_updater_stages(upd_data), ["apply-123", "stage-abc"])

        # Retirement assertions (including empty-string UpdateInboxName, schtasks rc=5 / Access Denied, and updater stages)
        self.assertTrue(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value=None, residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=None, residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=0, update_inbox_reg_value=None, residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=5, update_inbox_reg_value=None, residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, task_query_stderr="ERROR: Access is denied.", update_inbox_reg_value=None, residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value="", residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value="ZanUpdateInbox-abc", residual_inbox_dirs=[])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value=None, residual_inbox_dirs=["ZanUpdateInbox-abc"])["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value=None, residual_inbox_dirs=[], residual_updater_stages=["stage-abc"])["ok"])

        # Windows registry & shortcut integration assertions (including empty-string UpdateInboxName rejection)
        pf_zan = Path(r"C:\Program Files\Zan")
        good_reg = {
            "DisplayVersion": "0.5.15",
            "InstallLocation": r"C:\Program Files\Zan",
            "UpdateInboxName": None,
            "StartMenuInternetCommand": r'"C:\Program Files\Zan\ZanLauncher.exe"',
            "ZanHTMLCommand": r'"C:\Program Files\Zan\ZanLauncher.exe" --single-argument %1',
            "RegisteredApplicationsZan": r"Software\Clients\StartMenuInternet\Zan\Capabilities",
        }
        good_lnk = {
            "startMenuZan": r"C:\Program Files\Zan\ZanLauncher.exe",
            "desktopZan": r"C:\Program Files\Zan\ZanLauncher.exe",
            "startMenuUninstall": r"C:\Program Files\Zan\Uninstall.exe",
        }
        self.assertTrue(drill.validate_windows_integration(pf_zan, "0.5.15", good_reg, good_lnk)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", {**good_reg, "UpdateInboxName": ""}, good_lnk)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", {**good_reg, "UpdateInboxName": "ZanUpdateInbox-1"}, good_lnk)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", good_reg, {**good_lnk, "desktopZan": r"C:\Program Files\Zan\app-0.5.14\chrome.exe"})["ok"])

        # Silent uninstall zero-residue assertions
        self.assertTrue(drill.validate_uninstall_zero_residue(
            install_root_exists=False, service_query_rc=1060, task_query_rc=1,
            residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=True,
        )["ok"])
        self.assertFalse(drill.validate_uninstall_zero_residue(
            install_root_exists=True, service_query_rc=1060, task_query_rc=1,
            residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=True,
        )["ok"])
        self.assertFalse(drill.validate_uninstall_zero_residue(
            install_root_exists=False, service_query_rc=1060, task_query_rc=5,
            residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=True,
        )["ok"])
        self.assertFalse(drill.validate_uninstall_zero_residue(
            install_root_exists=False, service_query_rc=1060, task_query_rc=1,
            residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=False,
        )["ok"])

    def test_wait_for_service_removal_rejects_failures_and_watermark_mismatch(self) -> None:
        class FakeProc:
            def __init__(self, rc: int, out: str = "", err: str = ""):
                self.returncode, self.stdout, self.stderr = rc, out, err

        stopped_ok = FakeProc(0, "STATE : 1  STOPPED\nWIN32_EXIT_CODE : 0  (0x0)\nSERVICE_EXIT_CODE : 0  (0x0)\n")
        stopped_err = FakeProc(0, "STATE : 1  STOPPED\nWIN32_EXIT_CODE : 1066  (0x42a)\nSERVICE_EXIT_CODE : 1  (0x1)\n")
        gone = FakeProc(1060, "", "FAILED 1060")

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inst, wm = root / "Zan", root / "watermark.json"
            inst.mkdir()
            wm.write_text(json.dumps({"highWaterVersion": "0.5.15"}), encoding="utf-8")

            # Happy path: STOPPED (0, 0) -> 1060 with matching watermark
            seq = iter([stopped_ok, gone])
            res = drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, runner=lambda *a, **kw: next(seq), sleep_fn=lambda _s: None)
            self.assertTrue(res["scmRemoved"])
            self.assertEqual(res["watermarkVersion"], "0.5.15")

            # 1. STOPPED with WIN32_EXIT_CODE=1066 / SERVICE_EXIT_CODE=1 -> 1060 must fail
            seq = iter([stopped_err, gone])
            with self.assertRaises(RuntimeError):
                drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, runner=lambda *a, **kw: next(seq), sleep_fn=lambda _s: None)

            # 2. Initial updater-status.json == error -> 1060 (unchanged from pre_status_raw) must fail
            err_json = json.dumps({"state": "error", "message": "stale error"})
            (inst / "updater-status.json").write_text(err_json, encoding="utf-8")
            with self.assertRaises(RuntimeError):
                drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, pre_status_raw=err_json, runner=lambda *a, **kw: gone, sleep_fn=lambda _s: None)

            # 3. updater-status.json written with error between trigger and 1060 must fail
            (inst / "updater-status.json").write_text(json.dumps({"state": "up_to_date"}), encoding="utf-8")
            pre = (inst / "updater-status.json").read_text(encoding="utf-8")
            def write_err_then_gone(*_a, **_kw):
                (inst / "updater-status.json").write_text(json.dumps({"state": "error", "message": "apply failed"}), encoding="utf-8")
                return gone
            with self.assertRaises(RuntimeError):
                drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, pre_status_raw=pre, runner=write_err_then_gone, sleep_fn=lambda _s: None)
            (inst / "updater-status.json").unlink()

            # 4. watermark.json missing or wrong highWaterVersion must fail
            wm.write_text(json.dumps({"highWaterVersion": "0.5.14"}), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, runner=lambda *a, **kw: gone, sleep_fn=lambda _s: None)
            wm.unlink()
            with self.assertRaises(RuntimeError):
                drill._wait_for_service_removal(inst, target_version="0.5.15", watermark_path=wm, runner=lambda *a, **kw: gone, sleep_fn=lambda _s: None)


class TestPersistenceAndReport(unittest.TestCase):
    def test_seed_read_and_compare_persistence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            url, name = "http://127.0.0.1:41234/seed", "Zan ADR-010 Bookmark"
            drill.seed_profile_files(profile, url, name)
            hist = profile / "Default" / "History"
            conn = sqlite3.connect(str(hist))
            conn.execute("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT, title TEXT, visit_count INTEGER)")
            conn.execute("INSERT INTO urls (url, title, visit_count) VALUES (?, ?, ?)", (url, "Seed", 1))
            conn.commit()
            conn.close()

            disk = drill.read_disk_persistence(profile, url, name, url)
            self.assertTrue(disk["bookmarkPresent"])
            self.assertTrue(disk["historyPresent"])
            self.assertFalse(drill.read_disk_persistence(profile, url, "Wrong Name", url)["bookmarkPresent"])

            base = {"httpCookie": "h1", "jsCookie": "j1", "localStorage": "l1", "indexedDb": "i1", **disk}
            # New unrelated default key in newer version must not false-fail when seeded prefs match
            newer = dict(base, preferencesZanSha256="different_full_sha")
            ok_diff = drill.compare_persistence_snapshots(base, newer)
            self.assertTrue(ok_diff["ok"])
            self.assertFalse(ok_diff["preferencesZanSha256Matched"])

            broken = dict(base, preferencesZanSeed={**drill.DEFAULT_ZAN_PREFS, "sidebar_mode": "changed"}, crashDumps=["Crashpad/a.dmp"])
            bad_diff = drill.compare_persistence_snapshots(base, broken)
            self.assertFalse(bad_diff["ok"])
            self.assertEqual(len(bad_diff["mismatches"]), 2)

            # Login Data sentinel seeding, reading, and mismatch detection
            login_db = profile / "Default" / "Login Data"
            lconn = sqlite3.connect(str(login_db))
            lconn.execute("CREATE TABLE meta (key LONGVARCHAR NOT NULL UNIQUE PRIMARY KEY, value LONGVARCHAR)")
            lconn.execute("CREATE TABLE logins (id INTEGER PRIMARY KEY, origin_url VARCHAR NOT NULL)")
            lconn.commit()
            lconn.close()
            drill.seed_login_data_sentinel(profile, "login_nonce_123")
            disk_with_login = drill.read_disk_persistence(profile, url, name, url)
            self.assertTrue(disk_with_login["loginDataPresent"])
            self.assertEqual(disk_with_login["loginDataSentinel"], "login_nonce_123")
            base_login = {"httpCookie": "h1", "jsCookie": "j1", "localStorage": "l1", "indexedDb": "i1", **disk_with_login}
            self.assertTrue(drill.compare_persistence_snapshots(base_login, dict(base_login))["ok"])
            self.assertFalse(drill.compare_persistence_snapshots(base_login, dict(base_login, loginDataSentinel="wrong"))["ok"])
            self.assertFalse(drill.compare_persistence_snapshots(base_login, dict(base_login, loginDataPresent=False))["ok"])

            # Profile intact check verifies real sentinel files, not just an empty directory
            self.assertTrue(drill.is_profile_intact(profile, expected_login_sentinel="login_nonce_123"))
            self.assertFalse(drill.is_profile_intact(profile, expected_login_sentinel="wrong"))
            with tempfile.TemporaryDirectory() as empty_tmp:
                self.assertFalse(drill.is_profile_intact(Path(empty_tmp)))

    def test_report_schema_and_ws_roundtrip(self) -> None:
        ok_path = {"passed": True, "persistencePassed": True}
        rep = drill.build_report(
            legacy_version="0.5.11", base_version="0.5.12", target_version="0.5.13",
            package_source_url="https://zan.bz/r", path1=ok_path, path2=ok_path, path3=ok_path,
        )
        self.assertTrue(rep["overallPassed"])
        self.assertEqual(rep["packageSourceUrl"], "https://zan.bz/r")
        self.assertEqual(rep["serviceFeedUrls"], list(drill.ALLOWED_FEED_BASE_URLS))
        adr011_rep = drill.build_report(
            legacy_version="0.5.11", base_version="0.5.14", target_version="0.5.15",
            package_source_url="https://zan.bz/r", path1=ok_path, path2=ok_path, path3=ok_path,
            target_layout=drill.WIN_LAYOUT_APP_V1,
        )
        self.assertTrue(adr011_rep["overallPassed"])
        self.assertEqual(adr011_rep["targetLayout"], drill.WIN_LAYOUT_APP_V1)
        self.assertIn("path2_adr011_upgrade_handoff", adr011_rep["paths"])
        self.assertIn("path3_downgrade_refusal_and_uninstall", adr011_rep["paths"])
        for size in (12, 300, 70000):
            payload = ("x" * size).encode("utf-8")
            frame = drill.encode_ws_client_frame(payload, mask_key=b"\x12\x34\x56\x78")
            pos = 0

            def read_exact(n: int) -> bytes:
                nonlocal pos
                chunk = frame[pos : pos + n]
                pos += n
                return chunk

            fin, opcode, decoded = drill.decode_ws_frame(read_exact)
            self.assertTrue(fin and opcode == 0x1 and decoded == payload)

    def test_dirty_host_rejected_without_ownership_marker(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            inst, pd, marker = root / "PF_Zan", root / "PD_Zan", root / "owned.marker"
            inst.mkdir()
            with self.assertRaises(RuntimeError):
                drill.ensure_clean_host(inst, pd, platform="linux")
            self.assertFalse(marker.exists())
            inst.rmdir()

            class FakeProc:
                def __init__(self, rc: int):
                    self.returncode, self.stdout, self.stderr = rc, "", ""

            # Residual ProgramData inbox directory also rejected
            inbox = root / "ZanUpdateInbox-abcdef0123456789"
            inbox.mkdir()
            with self.assertRaises(RuntimeError):
                drill.ensure_clean_host(inst, pd, platform="linux")
            inbox.rmdir()

            # On Windows: clean requires sc query rc==1060 and schtasks rc==1 (not 0 or 5/access denied)
            drill.ensure_clean_host(inst, pd, platform="win32", runner=lambda cmd, **kw: FakeProc(1060 if cmd[0] == "sc.exe" else 1))
            with self.assertRaises(RuntimeError):
                drill.ensure_clean_host(inst, pd, platform="win32", runner=lambda cmd, **kw: FakeProc(0 if cmd[0] == "sc.exe" else 1))
            with self.assertRaises(RuntimeError):
                drill.ensure_clean_host(inst, pd, platform="win32", runner=lambda cmd, **kw: FakeProc(1060 if cmd[0] == "sc.exe" else 0))
            with self.assertRaises(RuntimeError):
                drill.ensure_clean_host(inst, pd, platform="win32", runner=lambda cmd, **kw: FakeProc(1060 if cmd[0] == "sc.exe" else 5))

    def test_cmdline_flag_whole_quoted_and_sqlite_closed(self) -> None:
        # Whole-quoted arg with spaces (as produced by launcher.pion), value-quoted, and unquoted
        self.assertEqual(
            drill.extract_cmdline_flag(r'chrome.exe "--user-data-dir=C:\Users\Test User\profile dir" --lang=en-US', "--user-data-dir="),
            r"C:\Users\Test User\profile dir",
        )
        self.assertEqual(
            drill.extract_cmdline_flag(r'chrome.exe --database="C:\a b\Crashpad" --type=crashpad-handler', "--database="),
            r"C:\a b\Crashpad",
        )
        self.assertEqual(drill.extract_cmdline_flag(r"chrome.exe --database=C:\plain\Crashpad", "--database="), r"C:\plain\Crashpad")

        # Verify SQLite connection is explicitly closed before TemporaryDirectory cleanup
        with tempfile.TemporaryDirectory() as tmp:
            hist = Path(tmp) / "History"
            conn = sqlite3.connect(str(hist))
            conn.execute("CREATE TABLE urls (id INTEGER PRIMARY KEY, url TEXT, title TEXT, visit_count INTEGER)")
            conn.execute("INSERT INTO urls (url, title, visit_count) VALUES (?, ?, ?)", ("http://127.0.0.1/seed", "S", 1))
            conn.commit()
            conn.close()
            closed_flags: list[bool] = []
            orig_connect = drill.sqlite3.connect

            class TrackedConn:
                def __init__(self, inner):
                    self._inner = inner

                def execute(self, *a, **kw):
                    return self._inner.execute(*a, **kw)

                def close(self):
                    closed_flags.append(True)
                    return self._inner.close()

            drill.sqlite3.connect = lambda *a, **kw: TrackedConn(orig_connect(*a, **kw))  # type: ignore[assignment]
            try:
                self.assertTrue(drill._query_history_url(hist, "http://127.0.0.1/seed"))
            finally:
                drill.sqlite3.connect = orig_connect  # type: ignore[assignment]
            self.assertEqual(closed_flags, [True])

    def test_crashpad_query_failure_and_timeout_raise(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            (profile / "Crashpad").mkdir()

            class FakeProc:
                def __init__(self, rc: int, out: str):
                    self.returncode, self.stdout, self.stderr = rc, out, ""

            with self.assertRaises(RuntimeError):
                drill._win_query_flag_pids("--database=", profile / "Crashpad", "crashpad", runner=lambda *a, **kw: FakeProc(1, ""))
            with self.assertRaises(RuntimeError):
                drill._win_query_flag_pids("--database=", profile / "Crashpad", "crashpad", runner=lambda *a, **kw: FakeProc(0, "not-json"))
            with self.assertRaises(RuntimeError):
                drill._win_wait_crashpad_wind_down(profile, timeout_s=0.05, query_fn=lambda: [9999])
            with self.assertRaises(RuntimeError):
                drill._win_verify_crashpad_running(profile, timeout_s=0.05, query_fn=lambda: [])

    def test_handle_single_close_and_wait_failed_no_terminate(self) -> None:
        class FakeCdp:
            def call(self, *_a, **_kw):
                return {}

            def close(self):
                return None

        class FakeK32:
            def __init__(self, wait_rc: int):
                self.wait_rc, self.closed, self.terminated = wait_rc, 0, 0

            def WaitForSingleObject(self, _h, _ms):
                return self.wait_rc

            def TerminateProcess(self, _h, _code):
                self.terminated += 1
                return 1

            def GetExitCodeProcess(self, _h, out_ptr):
                out_ptr._obj.value = 0
                return 1

            def CloseHandle(self, _h):
                self.closed += 1
                return 1

        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            (profile / "Crashpad").mkdir()
            # WAIT_FAILED must close handle once and NEVER call TerminateProcess
            k_fail = FakeK32(drill.WAIT_FAILED)
            s_fail = drill.BrowserSession(FakeCdp(), 123, 777, "chrome.exe")
            with self.assertRaises(RuntimeError):
                drill._graceful_close_browser(s_fail, profile, kernel32=k_fail, wait_crashpad=lambda _p: None)
            self.assertEqual((k_fail.closed, k_fail.terminated), (1, 0))
            self.assertIsNone(s_fail.proc_handle)
            # Re-entering close after failure must be a no-op (no double CloseHandle)
            drill._graceful_close_browser(s_fail, profile, kernel32=k_fail, wait_crashpad=lambda _p: None)
            self.assertEqual(k_fail.closed, 1)

            # WAIT_TIMEOUT terminates via owned handle and closes once
            k_to = FakeK32(drill.WAIT_TIMEOUT)
            s_to = drill.BrowserSession(FakeCdp(), 124, 778, "chrome.exe")
            with self.assertRaises(RuntimeError):
                drill._graceful_close_browser(s_to, profile, kernel32=k_to, wait_crashpad=lambda _p: None)
            self.assertEqual((k_to.closed, k_to.terminated), (1, 1))

    def test_cleanup_error_flips_report_red_and_bad_args_write_report(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "rep.json"
            ok_path = {"passed": True, "persistencePassed": True}
            # Entry-level regression: all 3 paths pass, cleanup raises -> main() MUST raise (non-zero) and JSON overallPassed==False
            orig_run = drill.run_drill

            def fake_run(args):
                return drill.run_with_cleanup(
                    Path(args.report_out),
                    lambda: None,
                    lambda: (_ for _ in ()).throw(RuntimeError("uninstall failed")),
                    lambda perr, cerr: drill.build_report(
                        legacy_version="0.5.11", base_version="0.5.12", target_version="0.5.13",
                        package_source_url="https://zan.bz/r", path1=ok_path, path2=ok_path, path3=ok_path,
                        error=f"{perr}; {cerr}".strip("; "),
                    ),
                )

            drill.run_drill = fake_run  # type: ignore[assignment]
            try:
                with self.assertRaises(RuntimeError):
                    drill.main(["--report-out", str(out)])
            finally:
                drill.run_drill = orig_run  # type: ignore[assignment]
            rep = json.loads(out.read_text(encoding="utf-8"))
            self.assertFalse(rep["overallPassed"])
            self.assertIn("uninstall failed", rep["error"])
            self.assertTrue(rep["paths"]["path1_v1_to_v2_handoff"]["passed"])

            bad_out = Path(tmp) / "bad_args.json"
            with self.assertRaises(SystemExit):
                drill.main(["--report-out", str(bad_out), "--unknown-flag"])
            bad_rep = json.loads(bad_out.read_text(encoding="utf-8"))
            self.assertFalse(bad_rep["overallPassed"])
            self.assertIn("SystemExit", bad_rep["error"])


if __name__ == "__main__":
    unittest.main()
