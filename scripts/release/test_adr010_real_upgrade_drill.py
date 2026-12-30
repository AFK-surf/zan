#!/usr/bin/env python3
"""Cross-platform unit tests for scripts/release/adr010_real_upgrade_drill.py."""
from __future__ import annotations

import base64
import hashlib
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

    def test_staged_or_paused_feed_is_skipped_not_failed(self) -> None:
        good = {"version": "0.5.13", "rolloutPercent": 100, "platforms": {"win32-x64": {"deltas": [{"fromVersion": "0.5.12", "size": 1024}]}}}
        pre = lambda **over: drill.validate_live_feed_preflight({**good, **over}, "0.5.12", "0.5.13")
        self.assertEqual((pre()["ok"], pre()["skipReason"]), (True, ""))
        for over, reason in (
            ({"rolloutPercent": 10}, "live latest.json rolloutPercent=10, expected 100"),
            ({"paused": True}, "live latest.json is paused"),
            ({"paused": True, "rolloutPercent": 99}, "live latest.json is paused; live latest.json rolloutPercent=99, expected 100"),
        ):
            res = pre(**over)
            self.assertEqual((res["ok"], res["skipReason"]), (False, reason))
        # A feed that is wrong in any other way fails as before, staged or not.
        for over in ({"rolloutPercent": 0}, {"rolloutPercent": 101}, {"rolloutPercent": True}, {"rolloutPercent": 10, "version": "0.5.14"}, {"paused": True, "platforms": {}}):
            res = pre(**over)
            self.assertEqual((res["ok"], res["skipReason"]), (False, ""), over)
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "report.json"
            rep = drill.skip_staged_feed(out, "0.5.12", "0.5.13", pre(paused=True))
            self.assertEqual(json.loads(out.read_text(encoding="utf-8")), rep)
        self.assertEqual((rep["skipped"], rep["overallPassed"], rep["skipReason"]), (True, False, "live latest.json is paused"))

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
        self.assertEqual((args.base_version, args.target_version), ("0.5.15", "0.5.16"))


class TestLayoutServiceAndFallback(unittest.TestCase):
    def _write_app(self, root: Path, app_dir: str, version: str, *, chrome: bool = True, shell_dll: bool = True) -> None:
        d = root / app_dir
        d.mkdir(parents=True, exist_ok=True)
        if chrome:
            (d / "chrome.exe").write_bytes(b"MZ")
        if shell_dll:
            (d / "zan_remote.dll").write_bytes(b"DLL")
            (d / "zan_invar_gpu.dll").write_bytes(b"DLL")
        (d / "zan-version.json").write_text(json.dumps({"version": version}), encoding="utf-8")

    def _write_root_bins(self, root: Path) -> None:
        for name in drill.ROOT_BINARIES:
            (root / name).write_bytes(b"MZ")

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

            # Residual Application.old*, Application.staging*, APP-* (case-insensitive), or missing Windows UI DLLs rejected
            for bad_dir in ("Application.old", "Application.old1", "Application.staging.2", "APP-0.5.14"):
                (root / bad_dir).mkdir()
                self.assertFalse(drill.validate_adr011_layout(root, "0.5.15", "0.5.15")["ok"], bad_dir)
                (root / bad_dir).rmdir()
            (root / "Application" / "zan_remote.dll").unlink()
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
        # 0.5.29+ 0-UAC ZanUpdateService: expect_service=True requires rc=0, valid UpdateInboxName, and exact matching single dir
        valid_inbox = "ZanUpdateInbox-0123456789abcdef0123456789abcdef"
        self.assertTrue(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=[valid_inbox], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=1060, task_query_rc=1, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=[valid_inbox], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=0, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=[valid_inbox], expect_service=True)["ok"])
        # Missing/malformed UpdateInboxName or missing/mismatched/multiple inbox dirs fail under expect_service=True
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=None, residual_inbox_dirs=[], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value="ZanUpdateInbox-short", residual_inbox_dirs=["ZanUpdateInbox-short"], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=[], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=["ZanUpdateInbox-fedcba9876543210fedcba9876543210"], expect_service=True)["ok"])
        self.assertFalse(drill.validate_adr011_retirement(service_query_rc=0, task_query_rc=1, update_inbox_reg_value=valid_inbox, residual_inbox_dirs=[valid_inbox, "ZanUpdateInbox-extra"], expect_service=True)["ok"])
        self.assertFalse(drill.version_registers_update_service("0.5.27"))
        self.assertFalse(drill.version_registers_update_service("0.5.28"))
        self.assertTrue(drill.version_registers_update_service("0.5.29"))
        self.assertTrue(drill.version_registers_update_service("0.5.30"))
        # <0.5.29 incremental updater upgrading to 0.5.29 does not register ZanUpdateService; 0.5.29 -> 0.5.30+ does.
        self.assertFalse(drill.expect_service_after_adr011_upgrade(base_version="0.5.27", target_version="0.5.29", base_is_v2=False))
        self.assertFalse(drill.expect_service_after_adr011_upgrade(base_version="0.5.28", target_version="0.5.29", base_is_v2=False))
        self.assertTrue(drill.expect_service_after_adr011_upgrade(base_version="0.5.29", target_version="0.5.30", base_is_v2=False))
        self.assertTrue(drill.expect_service_after_adr011_upgrade(base_version="0.5.30", target_version="0.5.31", base_is_v2=False))
        # Full-installer fallback runs target Setup.exe /S directly, so 0.5.27 -> 0.5.29 registers ZanUpdateService.
        self.assertTrue(drill.expect_service_after_adr011_upgrade(base_version="0.5.27", target_version="0.5.29", base_is_v2=False, full_fallback_observed=True))
        self.assertFalse(drill.expect_service_after_adr011_upgrade(base_version="0.5.27", target_version="0.5.28", base_is_v2=False, full_fallback_observed=True))
        # Legacy v2 handoff runs target Setup.exe /S directly.
        self.assertFalse(drill.expect_service_after_adr011_upgrade(base_version="0.5.14", target_version="0.5.28", base_is_v2=True))
        self.assertTrue(drill.expect_service_after_adr011_upgrade(base_version="0.5.14", target_version="0.5.29", base_is_v2=True))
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
        self.assertTrue(drill.validate_windows_integration(pf_zan, "0.5.15", {**good_reg, "UpdateInboxName": valid_inbox}, good_lnk, expect_service=True)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", good_reg, good_lnk, expect_service=True)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", {**good_reg, "UpdateInboxName": "ZanUpdateInbox-bad"}, good_lnk, expect_service=True)["ok"])
        self.assertFalse(drill.validate_windows_integration(pf_zan, "0.5.15", good_reg, {**good_lnk, "desktopZan": r"C:\Program Files\Zan\app-0.5.14\chrome.exe"})["ok"])

        # Silent uninstall zero-residue assertions: ONLY service_query_rc=1060 passes (0 and 5 must fail)
        self.assertTrue(drill.validate_uninstall_zero_residue(
            install_root_exists=False, service_query_rc=1060, task_query_rc=1,
            residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=True,
        )["ok"])
        for bad_rc in (0, 5):
            self.assertFalse(drill.validate_uninstall_zero_residue(
                install_root_exists=False, service_query_rc=bad_rc, task_query_rc=1,
                residual_reg_keys=[], residual_shortcuts=[], residual_inbox_dirs=[], profile_intact=True,
            )["ok"])

        # v2 -> 0.5.29+ service handoff retains ZanUpdateService (STOPPED exit=0 + watermark == target_version, never rc=1060)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "install"
            root.mkdir()
            wm_path = Path(td) / "watermark.json"
            stopped_out = "        STATE              : 1  STOPPED\n        WIN32_EXIT_CODE    : 0  (0x0)\n        SERVICE_EXIT_CODE  : 0  (0x0)\n"
            running_out = "        STATE              : 4  RUNNING\n        WIN32_EXIT_CODE    : 0  (0x0)\n        SERVICE_EXIT_CODE  : 0  (0x0)\n"
            calls = []

            def fake_runner(cmd, **_kw):
                calls.append(cmd)
                if len(calls) == 1:
                    return drill.subprocess.CompletedProcess(cmd, 0, running_out, "")
                wm_path.write_text(json.dumps({"highWaterVersion": "0.5.29"}), encoding="utf-8")
                return drill.subprocess.CompletedProcess(cmd, 0, stopped_out, "")

            res = drill._wait_for_service_removal(
                root, target_version="0.5.29", watermark_path=wm_path,
                timeout_s=5.0, expect_service=True, runner=fake_runner, sleep_fn=lambda _s: None,
            )
            self.assertFalse(res["scmRemoved"])
            self.assertTrue(res["serviceRetained"])
            self.assertEqual(res["watermarkVersion"], "0.5.29")

            # Unexpected rc=1060 when expect_service=True fails immediately
            with self.assertRaisesRegex(RuntimeError, "unexpectedly vanished"):
                drill._wait_for_service_removal(
                    root, target_version="0.5.29", watermark_path=wm_path,
                    timeout_s=5.0, expect_service=True,
                    runner=lambda cmd, **_kw: drill.subprocess.CompletedProcess(cmd, 1060, "", "not found"),
                    sleep_fn=lambda _s: None,
                )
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
        adr011_rep = drill.build_report(
            base_version="0.5.14", target_version="0.5.15",
            package_source_url="https://zan.bz/r", path1=ok_path, path2=ok_path, path3=ok_path,
            target_layout=drill.WIN_LAYOUT_APP_V1,
        )
        self.assertTrue(adr011_rep["overallPassed"])
        self.assertEqual(adr011_rep["packageSourceUrl"], "https://zan.bz/r")
        self.assertEqual(adr011_rep["serviceFeedUrls"], list(drill.ALLOWED_FEED_BASE_URLS))
        self.assertEqual(adr011_rep["targetLayout"], drill.WIN_LAYOUT_APP_V1)
        self.assertEqual(adr011_rep["versions"], {"base": "0.5.14", "target": "0.5.15"})
        self.assertIn("path1_base_install_and_baseline", adr011_rep["paths"])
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
                        base_version="0.5.15", target_version="0.5.16",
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
            self.assertTrue(rep["paths"]["path1_base_install_and_baseline"]["passed"])

            bad_out = Path(tmp) / "bad_args.json"
            with self.assertRaises(SystemExit):
                drill.main(["--report-out", str(bad_out), "--unknown-flag"])
            bad_rep = json.loads(bad_out.read_text(encoding="utf-8"))
            self.assertFalse(bad_rep["overallPassed"])
            self.assertIn("SystemExit", bad_rep["error"])


PROFILE = r"C:\Users\RUNNER~1\AppData\Local\Temp\zan-drill\profile"
STAGED = PROFILE + r"\updates\staged"
DELTA_SHA = "551bcdddd93d6b82e54b112049f09842de2b382db84a8af74a90fd7ff5acb473"
TREE_SHA = "e6dac2a296d54ed5f3114bdd1b9eb7e3773a3bd061f83f1651d3eee298b18fe9"
INSTALLER_SHA = "275c667f363e06c773ed78633ea5483546e3023329f39637bc6553a0a013e858"
PREFLIGHT = {"matchingDelta": {"fromVersion": "0.5.15", "sha256": DELTA_SHA, "size": 47375433}, "treeSha256": TREE_SHA,
             "installerSha256": INSTALLER_SHA, "installerSize": 173852400}


def _delta_offer(**over):
    pending = {
        "version": "0.5.16", "fromVersion": "0.5.15", "deltaFromVersion": "0.5.15", "method": "installer",
        "installPath": r"C:\Program Files\Zan", "treeSha256": TREE_SHA, "installerSha256": DELTA_SHA,
        "stagedPath": STAGED + r"\Zan-Delta-0.5.16-from-0.5.15-win32-x64.zdelta",
        "envelopePath": STAGED + r"\Zan-Delta-0.5.16-latest.json",
        "downloadedBytes": 47375433, "fullArchiveBytes": 173852400,
    }
    status = {"state": "staged_app", "currentVersion": "0.5.15", "availableVersion": "0.5.16", "layer": "delta",
              "downloadedBytes": 47375433, "fullArchiveBytes": 173852400}
    pending.update(over.pop("pending", {}))
    status.update(over.pop("status", {}))
    return pending, status


def _eval_offer(pending, status, **kw):
    return drill.evaluate_machine_delta_pending(pending, status, "0.5.15", "0.5.16", install_root=r"C:\Program Files\Zan",
                                                profile=PROFILE, preflight=kw.pop("preflight", PREFLIGHT), **kw)


class FakeKey:
    def __init__(self, reg, path):
        self.reg, self.path = reg, path

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False

    def Close(self):
        pass


class FakeWinreg:
    HKEY_CURRENT_USER, KEY_READ, KEY_WRITE, REG_SZ = "HKCU", 1, 2, 1

    def __init__(self, *, deny_open=False, fail_set=False):
        self.keys: dict[str, str | None] = {}
        self.deny_open, self.fail_set = deny_open, fail_set

    def OpenKey(self, hive, path, _res, _access):
        if self.deny_open:
            raise PermissionError(5, "Access is denied")
        if path not in self.keys:
            raise FileNotFoundError(2, "not found")
        return FakeKey(self, path)

    def CreateKeyEx(self, hive, path, _res, _access):
        self.keys.setdefault(path, None)
        return FakeKey(self, path)

    def SetValueEx(self, key, _name, _res, _typ, value):
        if self.fail_set:
            raise OSError(1, "write failed")
        self.keys[key.path] = value

    def DeleteKey(self, hive, path):
        if path not in self.keys:
            raise FileNotFoundError(2, "not found")
        del self.keys[path]


def _snap(**over):
    snap = {
        "tree": {"Application": "dir", "Application/chrome.exe": "a" * 64, "Application/zan-version.json": "b" * 64,
                 "ZanLauncher.exe": "c" * 64, "zan-updater.exe": "d" * 64, "Uninstall.exe": "e" * 64, ".zan-installed": "f" * 64},
        "registry": {"DisplayVersion": "0.5.15", "EstimatedSize": "512000", "InstallLocation": r"C:\Program Files\Zan"},
        "bundleVersion": "0.5.15", "markerVersion": "0.5.15",
        "watermark": {"state": "missing", "sha256": "", "parsed": None}, "rootResidue": [], "updaterStages": [],
    }
    for k, v in over.items():
        snap[k] = {**snap[k], **v} if isinstance(v, dict) and k in ("tree", "registry") else v
    return snap


class TestAdr011DeltaAndExtension(unittest.TestCase):
    def test_preflight_requires_delta_for_adr011_base(self) -> None:
        win = {"installer": {"url": "releases/0.5.16/Zan-Setup-0.5.16-win32-x64.exe", "sha256": "2" * 64, "size": 173852400}, "treeSha256": TREE_SHA}
        m = {"version": "0.5.16", "winInstallLayout": drill.WIN_LAYOUT_APP_V1, "rolloutPercent": 100, "platforms": {"win32-x64": win}}
        self.assertFalse(drill.validate_live_feed_preflight(m, "0.5.15", "0.5.16")["ok"])
        self.assertTrue(drill.validate_live_feed_preflight(m, "0.5.15", "0.5.16", allow_full_fallback=True)["ok"])
        with_delta = json.loads(json.dumps(m))
        with_delta["platforms"]["win32-x64"]["deltas"] = [{"fromVersion": "0.5.15", "size": 47375433}]
        res = drill.validate_live_feed_preflight(with_delta, "0.5.15", "0.5.16")
        self.assertTrue(res["ok"], res)
        self.assertEqual((res["matchingDelta"]["fromVersion"], res["treeSha256"], res["installerSize"], res["revokedKeyIds"]), ("0.5.15", TREE_SHA, 173852400, []))
        self.assertEqual(drill.validate_live_feed_preflight(dict(with_delta, revokedKeyIds=["k1"]), "0.5.15", "0.5.16")["revokedKeyIds"], ["k1"])
        self.assertEqual(drill.validate_live_feed_preflight(dict(with_delta, revokedKeyIds="k1"), "0.5.15", "0.5.16")["revokedKeyIds"], [])

    def test_real_machine_delta_offer_accepted(self) -> None:
        res = _eval_offer(*_delta_offer())
        self.assertTrue(res["ok"], res)
        self.assertEqual((res["layer"], res["applyFlag"], res["downloadedBytes"]), ("delta", "--delta", 47375433))
        # case/slash differences in the same paths are not a mismatch
        self.assertTrue(_eval_offer(*_delta_offer(pending={"installPath": "c:/program files/zan/"}))["ok"])

    def test_non_delta_offers_rejected(self) -> None:
        full = {"pending": {"deltaFromVersion": "", "stagedPath": STAGED + r"\Zan-Setup-0.5.16-win32-x64.exe",
                            "envelopePath": STAGED + r"\Zan-Setup-0.5.16-latest.json", "installerSha256": INSTALLER_SHA, "downloadedBytes": 173852400},
                "status": {"layer": "full", "downloadedBytes": 173852400}}
        self.assertFalse(_eval_offer(*_delta_offer(**json.loads(json.dumps(full))))["ok"])
        fb = _eval_offer(*_delta_offer(**full), allow_full_fallback=True)
        self.assertTrue(fb["ok"], fb)
        self.assertEqual((fb["layer"], fb["applyFlag"], fb["fullFallbackObserved"]), ("full", "--installer", True))
        other_profile = r"C:\Users\x\AppData\Local\Zan\User Data\updates\staged"
        for bad in (
            {"status": {"layer": "full"}},                                   # zdelta path but status says full
            {"pending": {"deltaFromVersion": "0.5.14"}},                     # delta from the wrong base
            {"pending": {"method": "delta"}},                                # not the v0.5.15 machine carrier
            {"pending": {"version": "0.5.17"}},
            {"pending": {"downloadedBytes": 173852400}, "status": {"downloadedBytes": 173852400}},
            {"pending": {"downloadedBytes": 0}, "status": {"downloadedBytes": 0}},
            {"pending": {"downloadedBytes": 47375432}, "status": {"downloadedBytes": 47375432}},  # != signed delta size
            {"pending": {"installerSha256": "0" * 64}},                      # != signed delta sha256
            {"pending": {"installerSha256": ""}},
            {"pending": {"treeSha256": ""}},
            {"pending": {"treeSha256": "1" * 64}},
            {"pending": {"installPath": r"C:\Program Files\Other"}},
            {"pending": {"stagedPath": other_profile + r"\Zan-Delta-0.5.16-from-0.5.15-win32-x64.zdelta"}},  # another profile's offer
            {"pending": {"envelopePath": other_profile + r"\Zan-Delta-0.5.16-latest.json"}},
            {"pending": {"envelopePath": ""}},
            {"status": {"downloadedBytes": 1}},                              # status/pending cross-check
            {"status": {"fullArchiveBytes": 1}},
            {"status": {"state": "up_to_date"}},
            {"status": {"currentVersion": "0.5.16"}},
        ):
            self.assertFalse(_eval_offer(*_delta_offer(**json.loads(json.dumps(bad))))["ok"], bad)
        self.assertFalse(_eval_offer(*_delta_offer(), preflight=dict(PREFLIGHT, matchingDelta=None))["ok"])
        # Envelope must match the layer: a delta offer never carries a Zan-Setup-*-latest.json and vice versa.
        self.assertFalse(_eval_offer(*_delta_offer(pending={"envelopePath": STAGED + r"\Zan-Setup-0.5.16-latest.json"}))["ok"])
        mixed = json.loads(json.dumps(full))
        mixed["pending"]["envelopePath"] = STAGED + r"\Zan-Delta-0.5.16-latest.json"
        self.assertFalse(_eval_offer(*_delta_offer(**mixed), allow_full_fallback=True)["ok"])
        # pending and status both rewritten to a wrong full size still fail against the signed installer size.
        self.assertFalse(_eval_offer(*_delta_offer(pending={"fullArchiveBytes": 999999999}, status={"fullArchiveBytes": 999999999}))["ok"])
        self.assertFalse(_eval_offer(*_delta_offer(), preflight=dict(PREFLIGHT, installerSize=None))["ok"])
        self.assertFalse(_eval_offer(*_delta_offer(), preflight=dict(PREFLIGHT, treeSha256=""))["ok"])

    def test_explicit_check_offer_is_isolated_from_browser_profile(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            browser, updater = Path(tmp) / "profile", Path(tmp) / "updater-check-profile"
            (browser / "updates" / "staged").mkdir(parents=True)
            updater.mkdir()
            # A launcher-started background check staged an offer in the browser profile; the explicit check did not.
            (browser / "updates" / "pending.json").write_text(json.dumps(_delta_offer()[0]), encoding="utf-8")
            with self.assertRaises(RuntimeError):
                drill.read_explicit_check_offer(updater)
            (updater / "updates").mkdir()
            (updater / "updates" / "pending.json").write_text('{"version":"0.5.16"}', encoding="utf-8")
            self.assertEqual(json.loads(drill.read_explicit_check_offer(updater)), {"version": "0.5.16"})
        # Even if its content were copied, an offer staged under the browser profile is not the explicit check's.
        browser_staged = r"C:\t\profile\updates\staged"
        res = drill.evaluate_machine_delta_pending(*_delta_offer(pending={
            "stagedPath": browser_staged + r"\Zan-Delta-0.5.16-from-0.5.15-win32-x64.zdelta", "envelopePath": browser_staged + r"\Zan-Delta-0.5.16-latest.json"}),
            "0.5.15", "0.5.16", install_root=r"C:\Program Files\Zan", profile=r"C:\t\updater-check-profile", preflight=PREFLIGHT)
        self.assertFalse(res["ok"])
        self.assertEqual(drill._updater_time_secs("2026-12-21T20:30:00Z"), 1797885000)
        self.assertEqual(drill._updater_time_secs("garbage"), -1)

    def test_post_apply_status(self) -> None:
        before = _delta_offer()[1]
        same = dict(before, state="staged_app")
        self.assertTrue(drill.validate_post_apply_status(same, "0.5.16", base_is_v2=False, status_before=before)["ok"])
        self.assertTrue(drill.validate_post_apply_status({"state": "up_to_date", "currentVersion": "0.5.16"}, "0.5.16", base_is_v2=False, status_before=before)["ok"])
        for bad in ({"state": "error", "message": "x"}, dict(same, availableVersion="0.5.17"), dict(same, layer="full"),
                    dict(same, downloadedBytes=173852400), dict(same, fullArchiveBytes=1), dict(same, currentVersion="0.5.14"),
                    {"state": "up_to_date", "currentVersion": "0.5.15"}, {"state": "idle"}):
            self.assertFalse(drill.validate_post_apply_status(bad, "0.5.16", base_is_v2=False, status_before=before)["ok"], bad)
        self.assertFalse(drill.validate_post_apply_status(same, "0.5.16", base_is_v2=False, status_before=None)["ok"])
        self.assertFalse(drill.validate_post_apply_status({"state": "staged_app"}, "0.5.15", base_is_v2=True)["ok"])
        self.assertTrue(drill.validate_post_apply_status({"state": "idle"}, "0.5.15", base_is_v2=True)["ok"])

    def test_busy_refusal_must_be_rc3_and_leave_base_untouched(self) -> None:
        snap = _snap()
        ok = drill.evaluate_busy_refusal(3, snap, _snap(), "0.5.15")
        self.assertTrue(ok["ok"], ok)
        self.assertEqual((ok["busyRefusalExitCode"], ok["treeEntries"]), (3, 7))
        self.assertFalse(drill.evaluate_busy_refusal(0, snap, _snap(), "0.5.15")["ok"])
        self.assertFalse(drill.evaluate_busy_refusal(4, snap, _snap(), "0.5.15")["ok"])
        self.assertFalse(drill.evaluate_busy_refusal(3, _snap(tree={}) | {"tree": {}}, _snap() | {"tree": {}}, "0.5.15")["ok"])
        for label, after in (
            ("same-version root exe replaced", _snap(tree={"zan-updater.exe": "9" * 64})),
            ("Application file replaced", _snap(tree={"Application/chrome.exe": "9" * 64})),
            (".zan-installed owned= edited", _snap(tree={".zan-installed": "8" * 64})),
            ("new .staging-app-123", _snap(tree={".staging-app-123": "dir"})),
            ("new Application.staging", _snap(tree={"Application.staging": "dir"})),
            ("file removed", {**_snap(), "tree": {k: v for k, v in _snap()["tree"].items() if k != "Uninstall.exe"}}),
            ("DisplayVersion", _snap(registry={"DisplayVersion": "0.5.16"})),
            ("EstimatedSize", _snap(registry={"EstimatedSize": "600000"})),
            ("missing watermark became {}", _snap(watermark={"state": "valid", "sha256": "4" * 64, "parsed": {}})),
            ("watermark high water moved", _snap(watermark={"state": "valid", "sha256": "4" * 64, "parsed": {"highWaterVersion": "0.5.16", "revokedKeyIds": ["k1"]}})),
            ("watermark corrupt", _snap(watermark={"state": "corrupt", "sha256": "4" * 64, "parsed": None})),
            ("bundle version", _snap(bundleVersion="0.5.16")),
            ("updater stage", _snap(updaterStages=["stage-abc"])),
        ):
            self.assertFalse(drill.evaluate_busy_refusal(3, snap, after, "0.5.15")["ok"], label)
        # The only allowed watermark write: persisting newly root-authorized key revocations.
        revoked = _snap(watermark={"state": "valid", "sha256": "4" * 64, "parsed": {"revokedKeyIds": ["k1"]}})
        res = drill.evaluate_busy_refusal(3, snap, revoked, "0.5.15", allowed_revocations=["k1"])
        self.assertTrue(res["ok"] and res["watermarkRevocationOnlyChange"], res)
        self.assertFalse(drill.evaluate_busy_refusal(3, snap, revoked, "0.5.15")["ok"])  # manifest revokes nothing
        for ids in ("abc", ["k1", ""], ["k1", " k2"], ["k1", 7], ["k1", "k9"]):
            bad_wm = _snap(watermark={"state": "valid", "sha256": "5" * 64, "parsed": {"revokedKeyIds": ids}})
            self.assertTrue(drill.refusal_watermark_error(snap["watermark"], bad_wm["watermark"], ["k1", "abc"]), ids)
            self.assertFalse(drill.evaluate_busy_refusal(3, snap, bad_wm, "0.5.15", allowed_revocations=["k1", "abc"])["ok"], ids)
        for bad_allowed in ("k1", ["k1", ""], ["k1", " k2"], ["k1", 7], None):
            self.assertTrue(drill.refusal_watermark_error(snap["watermark"], revoked["watermark"], bad_allowed), bad_allowed)
            self.assertTrue(drill.refusal_watermark_error(snap["watermark"], snap["watermark"], bad_allowed), bad_allowed)
            self.assertFalse(drill.evaluate_busy_refusal(3, snap, revoked, "0.5.15", allowed_revocations=bad_allowed)["ok"], bad_allowed)
        tgt = _snap(bundleVersion="0.5.16", markerVersion="0.5.16", registry={"DisplayVersion": "0.5.16"})
        self.assertFalse(drill.evaluate_busy_refusal(3, tgt, _snap(bundleVersion="0.5.16", markerVersion="0.5.16", registry={"DisplayVersion": "0.5.16"}), "0.5.15")["ok"])

    def test_busy_refusal_legacy_status_file_scoped_to_068_069_exact_json(self) -> None:
        def _base_snap(ver: str, **over):
            return _snap(bundleVersion=ver, markerVersion=ver, registry={"DisplayVersion": ver}, **over)

        # 1. Exact busy JSON in added root updater-status.json is allowed ONLY for released bases 0.6.8 and 0.6.9.
        for base_ver, target_ver in (("0.6.8", "0.6.9"), ("0.6.9", "0.6.10")):
            before = _base_snap(base_ver)
            good_raw = json.dumps({"stage": "busy", "code": 3, "version": target_ver}) + "\n"
            good_after = _base_snap(
                base_ver,
                tree={"updater-status.json": hashlib.sha256(good_raw.encode("utf-8")).hexdigest()},
                updaterStatusRaw=good_raw,
            )
            res = drill.evaluate_busy_refusal(3, before, good_after, base_ver, target_version=target_ver)
            self.assertTrue(res["ok"] and res["legacyBusyStatusOnlyChange"], res)

            # 2. Content mismatch, extra/missing fields, non-file entry, missing target_version, or any other tree change fails.
            for label, bad_after, bad_target in (
                ("wrong stage", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=json.dumps({"stage": "swap", "code": 3, "version": target_ver})), target_ver),
                ("wrong code", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=json.dumps({"stage": "busy", "code": 15, "version": target_ver})), target_ver),
                ("bool code", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=json.dumps({"stage": "busy", "code": True, "version": target_ver})), target_ver),
                ("wrong version", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=json.dumps({"stage": "busy", "code": 3, "version": "0.6.99"})), target_ver),
                ("extra key", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=json.dumps({"stage": "busy", "code": 3, "version": target_ver, "extra": 1})), target_ver),
                ("duplicate key", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=f'{{"stage":"busy","code":15,"code":3,"version":"{target_ver}"}}'), target_ver),
                ("invalid json", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw="{bad"), target_ver),
                ("missing raw", _base_snap(base_ver, tree={"updater-status.json": "1" * 64}, updaterStatusRaw=None), target_ver),
                ("symlink", _base_snap(base_ver, tree={"updater-status.json": "link"}, updaterStatusRaw=good_raw), target_ver),
                ("directory", _base_snap(base_ver, tree={"updater-status.json": "dir"}, updaterStatusRaw=good_raw), target_ver),
                ("other file added", _base_snap(base_ver, tree={"updater-status.json": "1" * 64, "extra.txt": "2" * 64}, updaterStatusRaw=good_raw), target_ver),
                ("empty target_version", good_after, ""),
            ):
                bad = drill.evaluate_busy_refusal(3, before, bad_after, base_ver, target_version=bad_target)
                self.assertFalse(bad["ok"], f"{base_ver} {label}: {bad}")
                self.assertFalse(bad["legacyBusyStatusOnlyChange"], f"{base_ver} {label}: {bad}")

        # 3. 0.6.10+ (and non-0.6.8/0.6.9 bases) strictly reject updater-status.json even with exact busy JSON.
        for strict_base, strict_target in (("0.6.10", "0.6.11"), ("0.6.7", "0.6.8")):
            before = _base_snap(strict_base)
            raw = json.dumps({"stage": "busy", "code": 3, "version": strict_target}) + "\n"
            after = _base_snap(
                strict_base,
                tree={"updater-status.json": hashlib.sha256(raw.encode("utf-8")).hexdigest()},
                updaterStatusRaw=raw,
            )
            res = drill.evaluate_busy_refusal(3, before, after, strict_base, target_version=strict_target)
            self.assertFalse(res["ok"], f"{strict_base}: {res}")
            self.assertFalse(res["legacyBusyStatusOnlyChange"], f"{strict_base}: {res}")

        # End-to-end snapshot_machine_state -> run_busy_refusal_step reads updater-status.json from disk.
        import subprocess as sp
        with tempfile.TemporaryDirectory() as tmp:
            root, data, prof = Path(tmp) / "Zan", Path(tmp) / "Updater", Path(tmp) / "prof"
            (root / "Application").mkdir(parents=True)
            data.mkdir()
            (prof / "updates").mkdir(parents=True)
            (prof / "updates" / "state.json").write_text(json.dumps({"revokedKeyIds": []}), encoding="utf-8")
            (root / "Application" / "zan-version.json").write_text('{"version":"0.6.8"}', encoding="utf-8")
            (root / ".zan-installed").write_text("layout=machine-application-v1\r\nzan=0.6.8\r\n", encoding="utf-8")
            (root / "zan-updater.exe").write_bytes(b"MZ")

            def _run_write_busy(cmd: list[str]) -> sp.CompletedProcess:
                (root / "updater-status.json").write_text('{"stage":"busy","code":3,"version":"0.6.9"}\n', encoding="utf-8")
                return sp.CompletedProcess(cmd, 3, "", "zan-updater: Zan is running\n")

            chk, _ = drill.run_busy_refusal_step(
                ["zan-updater.exe", "machine-apply"], "0.6.8", prof, target_version="0.6.9",
                snapshot_fn=lambda: drill.snapshot_machine_state(root, data, {"DisplayVersion": "0.6.8"}),
                run_fn=_run_write_busy,
            )
            self.assertTrue(chk["ok"] and chk["legacyBusyStatusOnlyChange"], chk)

    def test_busy_refusal_revocations_come_from_verified_state_json(self) -> None:
        def _wm(parsed: dict | None, state: str = "valid", sha: str = "4") -> dict:
            return _snap(watermark={"state": state, "sha256": sha * 64, "parsed": parsed})

        def _verified(raw: str | None) -> list[str]:
            with tempfile.TemporaryDirectory() as tmp:
                prof = Path(tmp)
                if raw is not None:
                    (prof / "updates").mkdir()
                    (prof / "updates" / "state.json").write_text(raw, encoding="utf-8")
                return drill.read_verified_check_revocations(prof)

        def _ids_err(res: dict) -> bool:
            return any("watermark revokedKeyIds" in e for e in res["errors"])

        hw = {"highWaterVersion": "0.5.15", "highWaterPublishedAt": "2026-12-20T00:00:00Z"}
        missing, k0 = _snap(), _wm(dict(hw, revokedKeyIds=["k0"]), sha="3")
        # state.json as the real updater writes it after verification; missing/null revokedKeyIds means none.
        self.assertEqual(_verified('\ufeff{"highWaterVersion":"0.5.16","revokedKeyIds":["k1","k2"],"deviceBucket":7}'), ["k1", "k2"])
        self.assertEqual(_verified('{"deviceBucket":7}'), [])
        self.assertEqual(_verified('{"revokedKeyIds":null}'), [])
        for raw in (None, "{nope", "[]", '"k1"', '{"revokedKeyIds":"k1"}', '{"revokedKeyIds":["k1",""]}', '{"revokedKeyIds":[" k1"]}', '{"revokedKeyIds":[1]}'):
            with self.assertRaises(ValueError, msg=raw):
                _verified(raw)

        # 1. The drill's real entry point: preflight claims ["k1"], the verified state.json says ["k2"] / [].
        preflight = {"revokedKeyIds": ["k1"]}  # never consulted by the busy-refusal check
        k1_written, k2_written = _wm({"revokedKeyIds": ["k1"]}), _wm({"revokedKeyIds": ["k2"]})
        with tempfile.TemporaryDirectory() as tmp:
            prof = Path(tmp)
            (prof / "updates").mkdir()
            state = prof / "updates" / "state.json"
            with self.assertRaises(ValueError):  # no verified state at all
                drill.evaluate_busy_refusal_for_updater_profile(3, missing, k1_written, "0.5.15", prof)
            state.write_text(json.dumps({"highWaterVersion": "0.5.16", "revokedKeyIds": ["k2"]}), encoding="utf-8")
            res = drill.evaluate_busy_refusal_for_updater_profile(3, missing, k1_written, "0.5.15", prof)
            self.assertFalse(res["ok"])
            self.assertTrue(_ids_err(res), res)
            self.assertFalse(drill.evaluate_busy_refusal_for_updater_profile(3, missing, _snap(), "0.5.15", prof)["ok"])
            res = drill.evaluate_busy_refusal_for_updater_profile(3, missing, k2_written, "0.5.15", prof)
            self.assertTrue(res["ok"] and res["verifiedRevocations"] == ["k2"], res)
            state.write_text(json.dumps({"highWaterVersion": "0.5.16", "revokedKeyIds": []}), encoding="utf-8")
            self.assertFalse(drill.evaluate_busy_refusal_for_updater_profile(3, missing, k1_written, "0.5.15", prof)["ok"])
            self.assertTrue(drill.evaluate_busy_refusal_for_updater_profile(3, missing, _snap(), "0.5.15", prof)["ok"])
            # Sanity: the same write would have passed had the preflight list been trusted.
            self.assertTrue(drill.evaluate_busy_refusal(3, missing, k1_written, "0.5.15", allowed_revocations=preflight["revokedKeyIds"])["ok"])

        k12 = _verified('{"revokedKeyIds":["k1","k2"]}')
        # 2. One verified revocation left out, with nothing else wrong.
        for base, after in ((missing, _wm({"revokedKeyIds": ["k1"]})), (k0, _wm(dict(hw, revokedKeyIds=["k0", "k1"])))):
            res = drill.evaluate_busy_refusal(3, base, after, "0.5.15", allowed_revocations=k12)
            self.assertFalse(res["ok"])
            self.assertTrue(_ids_err(res), res)
        # Unsorted or duplicated arrays are not what check_manifest_policy writes.
        for ids in (["k2", "k1"], ["k1", "k1", "k2"]):
            res = drill.evaluate_busy_refusal(3, missing, _wm({"revokedKeyIds": ids}), "0.5.15", allowed_revocations=k12)
            self.assertFalse(res["ok"], ids)
            self.assertTrue(_ids_err(res), ids)
        for base in (missing, k0):
            # 3. Nothing persisted at all although the verified manifest revokes new keys.
            res = drill.evaluate_busy_refusal(3, base, _snap(watermark=base["watermark"]), "0.5.15", allowed_revocations=k12)
            self.assertFalse(res["ok"])
            self.assertIn("did not persist verified revocations", res["errors"][0])
            # Undeclared extra ID, moved high water, extra key, non-valid state.
            self.assertFalse(drill.evaluate_busy_refusal(3, base, _wm(dict(hw, revokedKeyIds=["k0", "k1", "k2", "k9"])), "0.5.15", allowed_revocations=k12)["ok"])
            self.assertFalse(drill.evaluate_busy_refusal(3, base, _wm(dict(hw, highWaterVersion="0.5.16", revokedKeyIds=["k0", "k1", "k2"])), "0.5.15", allowed_revocations=k12)["ok"])
            self.assertFalse(drill.evaluate_busy_refusal(3, base, _wm(dict(hw, deviceBucket=1, revokedKeyIds=["k0", "k1", "k2"])), "0.5.15", allowed_revocations=k12)["ok"])
            self.assertFalse(drill.evaluate_busy_refusal(3, base, _wm(None, state="corrupt"), "0.5.15", allowed_revocations=k12)["ok"])
        # 4. Exact sorted union persisted, high water untouched.
        res = drill.evaluate_busy_refusal(3, missing, _wm({"revokedKeyIds": ["k1", "k2"]}), "0.5.15", allowed_revocations=k12)
        self.assertTrue(res["ok"] and res["watermarkRevocationOnlyChange"] and res["verifiedRevocations"] == ["k1", "k2"], res)
        self.assertFalse(drill.evaluate_busy_refusal(3, missing, _wm(dict(hw, revokedKeyIds=["k1", "k2"])), "0.5.15", allowed_revocations=k12)["ok"])
        self.assertTrue(drill.evaluate_busy_refusal(3, k0, _wm(dict(hw, revokedKeyIds=["k0", "k1", "k2"])), "0.5.15", allowed_revocations=k12)["ok"])
        self.assertFalse(drill.evaluate_busy_refusal(3, k0, _wm(dict(hw, revokedKeyIds=["k1", "k2"])), "0.5.15", allowed_revocations=k12)["ok"])
        # Verified revocations already in the watermark: it must stay byte-identical (missing -> {} is a change).
        self.assertTrue(drill.evaluate_busy_refusal(3, k0, _snap(watermark=k0["watermark"]), "0.5.15", allowed_revocations=["k0"])["ok"])
        self.assertFalse(drill.evaluate_busy_refusal(3, k0, _wm(dict(hw, revokedKeyIds=["k0"]), sha="5"), "0.5.15", allowed_revocations=["k0"])["ok"])
        self.assertFalse(drill.evaluate_busy_refusal(3, missing, _wm({}), "0.5.15", allowed_revocations=[])["ok"])
        # An unsorted baseline is rewritten sorted by the real updater even when the set is unchanged.
        unsorted = _wm(dict(hw, revokedKeyIds=["k1", "k0"]), sha="6")
        self.assertFalse(drill.evaluate_busy_refusal(3, unsorted, _snap(watermark=unsorted["watermark"]), "0.5.15", allowed_revocations=["k0"])["ok"])
        self.assertTrue(drill.evaluate_busy_refusal(3, unsorted, _wm(dict(hw, revokedKeyIds=["k0", "k1"])), "0.5.15", allowed_revocations=["k0"])["ok"])
        only_revoked = _wm({"revokedKeyIds": ["k0"]}, sha="8")
        self.assertTrue(drill.evaluate_busy_refusal(3, only_revoked, _snap(watermark=only_revoked["watermark"]), "0.5.15", allowed_revocations=["k0"])["ok"])
        self.assertTrue(drill.evaluate_busy_refusal(3, only_revoked, _wm({"revokedKeyIds": ["k0", "k1"]}), "0.5.15", allowed_revocations=["k1"])["ok"])
        # 5. Corrupt or invalid baseline left untouched still fails: no revocation exception, no silent pass.
        # machine_state.pion rejects {} / no high water without revocations / unpaired high water / unknown keys too.
        for bad_base in (_wm(None, state="corrupt", sha="7"), _wm({"revokedKeyIds": [7]}, sha="7"), _wm({"revokedKeyIds": "k1"}, sha="7"),
                         _wm({}, sha="7"), _wm({"revokedKeyIds": []}, sha="7"), _wm({"highWaterVersion": "0.5.15"}, sha="7"),
                         _wm({"highWaterPublishedAt": hw["highWaterPublishedAt"], "revokedKeyIds": ["k0"]}, sha="7"),
                         _wm(dict(hw, deviceBucket=1), sha="7")):
            for allowed in ([], ["k1"]):
                res = drill.evaluate_busy_refusal(3, bad_base, _snap(watermark=bad_base["watermark"]), "0.5.15", allowed_revocations=allowed)
                self.assertFalse(res["ok"], (bad_base, allowed))
                self.assertTrue(any("invalid baseline watermark" in e for e in res["errors"]), res)

    def test_run_busy_refusal_step_uses_verified_state_json(self) -> None:
        import subprocess as sp
        preflight = {"revokedKeyIds": ["k1"]}  # the step never sees it
        cmd = ["zan-updater.exe", "machine-apply", "--envelope", "e", "--delta", "d"]

        def _step(prof: Path, after_parsed: dict | None, rc: int = 3) -> tuple[dict, list]:
            snaps, calls = iter([_snap(), _snap() if after_parsed is None else _snap(watermark={"state": "valid", "sha256": "4" * 64, "parsed": after_parsed})]), []

            def run_fn(c: list[str]) -> sp.CompletedProcess:
                calls.append(c)
                return sp.CompletedProcess(c, rc, "", "busy\n")
            chk, proc = drill.run_busy_refusal_step(cmd, "0.5.15", prof, snapshot_fn=lambda: next(snaps), run_fn=run_fn)
            self.assertIs(proc.returncode, rc)
            return chk, calls

        with tempfile.TemporaryDirectory() as tmp:
            prof = Path(tmp)
            (prof / "updates").mkdir()
            state = prof / "updates" / "state.json"
            state.write_text(json.dumps({"revokedKeyIds": ["k2"]}), encoding="utf-8")
            chk, calls = _step(prof, {"revokedKeyIds": preflight["revokedKeyIds"]})
            self.assertEqual(calls, [cmd])
            self.assertFalse(chk["ok"])
            self.assertEqual(chk["stderr"], "busy")
            self.assertTrue(_step(prof, {"revokedKeyIds": ["k2"]})[0]["ok"])
            self.assertFalse(_step(prof, None)[0]["ok"])
            self.assertFalse(_step(prof, {"revokedKeyIds": ["k2"]}, rc=0)[0]["ok"])
            state.write_text(json.dumps({"revokedKeyIds": []}), encoding="utf-8")
            self.assertFalse(_step(prof, {"revokedKeyIds": ["k1"]})[0]["ok"])
            chk = _step(prof, None)[0]
            self.assertTrue(chk["ok"] and chk["verifiedRevocations"] == [] and "seconds" in chk, chk)

    def test_watermark_state_and_tree_snapshot(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            wm = Path(tmp) / "watermark.json"
            self.assertEqual(drill.read_watermark_state(wm)["state"], "missing")
            wm.write_text("{}", encoding="utf-8")
            self.assertEqual(drill.read_watermark_state(wm)["state"], "valid")
            wm.write_text("{nope", encoding="utf-8")
            self.assertEqual(drill.read_watermark_state(wm)["state"], "corrupt")
            root, data = Path(tmp) / "Zan", Path(tmp) / "Updater"
            (root / "Application").mkdir(parents=True)
            data.mkdir()
            (root / "Application" / "zan-version.json").write_text('{"version":"0.5.15"}', encoding="utf-8")
            (root / ".zan-installed").write_text("layout=machine-application-v1\r\nzan=0.5.15\r\n", encoding="utf-8")
            (root / "zan-updater.exe").write_bytes(b"MZ1")
            (data / "watermark.json").write_text('{"highWaterVersion":"0.5.15"}', encoding="utf-8")
            s1 = drill.snapshot_machine_state(root, data, {"DisplayVersion": "0.5.15"})
            self.assertEqual((s1["bundleVersion"], s1["markerVersion"], s1["watermark"]["state"]), ("0.5.15", "0.5.15", "valid"))
            self.assertEqual(s1["tree"]["Application"], "dir")
            self.assertEqual(s1["tree"]["zan-updater.exe"], hashlib.sha256(b"MZ1").hexdigest())
            (root / "zan-updater.exe").write_bytes(b"MZ2")
            (root / ".staging-app-123").mkdir()
            (data / "stage-1234").mkdir()
            s2 = drill.snapshot_machine_state(root, data, {"DisplayVersion": "0.5.15"})
            self.assertEqual(drill.diff_install_trees(s1["tree"], s2["tree"]), ["+.staging-app-123", "~zan-updater.exe"])
            self.assertEqual((s2["rootResidue"], s2["updaterStages"]), ([".staging-app-123"], ["stage-1234"]))

    def test_root_residue_classification(self) -> None:
        base = [("Application", True), ("ZanLauncher.exe", False), ("zan-updater.exe", False), (".zan-installed", False)]
        ok = drill.classify_root_update_residue(base + [("zan-updater.exe.old", False), ("zan-updater.exe.old1", False)])
        self.assertTrue(ok["ok"], ok)
        self.assertEqual(ok["deferredSelfBackups"], ["zan-updater.exe.old", "zan-updater.exe.old1"])
        for bad in (("Application.old", True), ("Application.old2", True), ("Application.staging", True), ("ZanLauncher.exe.old", False),
                    ("ZanLauncher.exe.new", False), (".zan-installed.new", False), (".zan-staging", False), ("zan-updater.exe.old", True),
                    ("updater-status.json", False), ("Updater-Status.JSON", False), ("updater-status.json", True),
                    ("updater-status.json.tmp", False), ("Updater-Status.json.TMP", True)):
            self.assertFalse(drill.classify_root_update_residue(base + [bad])["ok"], bad)

    def test_extension_files_id_and_native_host(self) -> None:
        self.assertEqual(drill.chromium_extension_id(drill.DRILL_EXTENSION_KEY), "abpdljomniinballoidplkffgmepkdij")
        self.assertEqual(drill.nmh_host_name("ABCDEF0123456789"), "surf.afk.zan.drill_nmh_abcdef0123456789")
        with self.assertRaises(RuntimeError):
            drill.nmh_host_name("bad-nonce")
        with tempfile.TemporaryDirectory() as tmp:
            host = drill.nmh_host_name("0011aabb")
            ext_id = drill.write_drill_extension(Path(tmp) / "ext", host)
            manifest = json.loads((Path(tmp) / "ext" / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["manifest_version"], 3)
            self.assertEqual(set(manifest["permissions"]), {"storage", "nativeMessaging"})
            self.assertEqual(manifest["background"], {"service_worker": "background.js"})
            self.assertIn(json.dumps(host), (Path(tmp) / "ext" / "drill.js").read_text(encoding="utf-8"))
            nmh = json.loads(drill.write_native_host(Path(tmp) / "nmh", host, ext_id, "0011aabb", sys.executable).read_text(encoding="utf-8"))
            self.assertEqual((nmh["name"], nmh["type"], nmh["allowed_origins"]), (host, "stdio", [f"chrome-extension://{ext_id}/"]))
            # The generated host really speaks the 4-byte length-prefixed NativeMessaging protocol.
            import struct, subprocess
            req = json.dumps({"ping": "ping_x"}).encode()
            out = subprocess.run([sys.executable, "-I", str(Path(tmp) / "nmh" / "nmh_echo.py")], input=struct.pack("<I", len(req)) + req, capture_output=True, timeout=30).stdout
            self.assertEqual(json.loads(out[4 : 4 + struct.unpack("<I", out[:4])[0]]), {"echo": "ping_x", "nonce": "0011aabb"})

    def test_extension_probe_and_disk_storage(self) -> None:
        good = {"id": "abpdljomniinballoidplkffgmepkdij", "manifestVersion": 3, "stored": "ext_n", "native": {"echo": "ping_n", "nonce": "n"}, "nativeError": ""}
        kw = {"ext_id": good["id"], "sentinel": "ext_n", "ping": "ping_n", "host_nonce": "n"}
        res = drill.evaluate_extension_probe(good, **kw)
        self.assertTrue(res["ok"], res)
        self.assertEqual(res["nativeMessagingEcho"], "ping_n|n")
        for bad in ({"id": "x" * 32}, {"manifestVersion": 2}, {"stored": ""}, {"native": None, "nativeError": "Specified native messaging host not found."},
                    {"native": {"echo": "ping_n", "nonce": "other"}}, {"native": {"echo": "", "nonce": "n"}}):
            self.assertFalse(drill.evaluate_extension_probe(dict(good, **bad), **kw)["ok"], bad)
        self.assertFalse(drill.evaluate_extension_probe(None, **kw)["ok"])
        with tempfile.TemporaryDirectory() as tmp:
            prof = Path(tmp)
            self.assertFalse(drill.extension_storage_has_sentinel(prof, good["id"], "ext_n"))
            self.assertEqual(drill.extension_storage_manifest(prof, good["id"]), {})
            store = prof / "Default" / "Local Extension Settings" / good["id"]
            store.mkdir(parents=True)
            (store / "000003.log").write_bytes(b'\x00\x01zanDrillSentinel"ext_other"')
            self.assertFalse(drill.extension_storage_has_sentinel(prof, good["id"], "ext_n"))
            (store / "000005.log").write_bytes(b'\x00\x01zanDrillSentinel"ext_n"')
            self.assertTrue(drill.extension_storage_has_sentinel(prof, good["id"], "ext_n"))
            before = drill.extension_storage_manifest(prof, good["id"])
            self.assertEqual(sorted(before), ["000003.log", "000005.log"])
            # A surviving sentinel byte is not enough: any file dropped or rewritten is a diff.
            (store / "000003.log").unlink()
            self.assertEqual(drill.diff_install_trees(before, drill.extension_storage_manifest(prof, good["id"])), ["-000003.log"])
            (store / "000003.log").write_bytes(b"rewritten")
            self.assertEqual(drill.diff_install_trees(before, drill.extension_storage_manifest(prof, good["id"])), ["~000003.log"])

    def test_compare_snapshots_flags_extension_loss_and_image_drift(self) -> None:
        base = {"httpCookie": "h", "jsCookie": "j", "localStorage": "l", "indexedDb": "i", "bookmarkPresent": True, "historyPresent": True,
                "extensionId": "abpdljomniinballoidplkffgmepkdij", "extensionStorageSentinel": "ext_n", "nativeMessagingEcho": "ping_n|n",
                "chromeImagePath": r"C:\Program Files\Zan\Application\chrome.exe"}
        self.assertTrue(drill.compare_persistence_snapshots(base, dict(base, chromeImagePath="c:/program files/zan/application/chrome.exe"))["ok"])
        for bad in ({"extensionId": ""}, {"extensionId": "b" * 32}, {"extensionStorageSentinel": ""}, {"nativeMessagingEcho": ""},
                    {"nativeMessagingEcho": "ping_n|other"}, {"chromeImagePath": r"C:\Program Files\Zan\app-0.5.16\chrome.exe"}, {"chromeImagePath": ""}):
            self.assertFalse(drill.compare_persistence_snapshots(base, dict(base, **bad))["ok"], bad)
        missing = dict(base)
        del missing["nativeMessagingEcho"]
        self.assertFalse(drill.compare_persistence_snapshots(base, missing)["ok"])
        v2 = {k: v for k, v in base.items() if k != "chromeImagePath"}
        self.assertTrue(drill.compare_persistence_snapshots(v2, dict(v2, chromeImagePath=r"C:\x\app-0.5.14\chrome.exe"))["ok"])

    def test_native_host_register_exact_key_rollback_and_cleanup(self) -> None:
        h1, h2 = drill.nmh_host_name("0011aabb"), drill.nmh_host_name("2233ccdd")
        reg = FakeWinreg()
        owned: list[str] = []
        k1 = drill._win_register_native_host(h1, Path(r"C:\t\a.json"), on_created=owned.append, reg=reg)
        k2 = drill._win_register_native_host(h2, Path(r"C:\t\b.json"), on_created=owned.append, reg=reg)
        self.assertEqual((owned, reg.keys[k1]), ([k1, k2], r"C:\t\a.json"))
        with self.assertRaises(RuntimeError):  # never take over an existing key
            drill._win_register_native_host(h1, Path(r"C:\t\c.json"), on_created=owned.append, reg=reg)
        with tempfile.TemporaryDirectory() as tmp:
            key_file = Path(tmp) / "zan-drill-nmh-key.txt"
            key_file.write_text(k1, encoding="utf-8")
            self.assertEqual(drill.cleanup_native_host(k1, reg=reg, key_file=key_file), {"key": k1, "removed": True})
            self.assertFalse(key_file.exists())
        self.assertEqual(list(reg.keys), [k2])  # the other run's key is untouched
        self.assertEqual(drill.cleanup_native_host("", reg=reg)["removed"], True)
        # Value write fails right after the key exists: ownership was recorded and the key is rolled back.
        bad = FakeWinreg(fail_set=True)
        seen: list[str] = []
        with self.assertRaises(OSError):
            drill._win_register_native_host(h1, Path(r"C:\t\a.json"), on_created=seen.append, reg=bad)
        self.assertEqual((seen, bad.keys), ([drill.NMH_HKCU_PARENT + "\\" + h1], {}))
        # Access denied is an error, never "already deleted".
        denied = FakeWinreg(deny_open=True)
        with self.assertRaises(PermissionError):
            drill._win_hkcu_key_exists(k1, reg=denied)
        with self.assertRaises(PermissionError):
            drill.cleanup_native_host(k1, reg=denied)
        with self.assertRaises(PermissionError):
            drill._win_register_native_host(h1, Path(r"C:\t\a.json"), on_created=seen.append, reg=denied)
        for evil in (drill.NMH_HKCU_PARENT + r"\com.1password.1password", r"Software\Google\Chrome", drill.NMH_HKCU_PARENT + "\\" + drill.NMH_NAME_PREFIX + r"x\sub",
                     drill.NMH_HKCU_PARENT + "\\" + drill.NMH_NAME_PREFIX + "Bad-Name"):
            with self.assertRaises(RuntimeError):
                drill._win_unregister_native_host(evil, reg=reg)

    def test_report_carries_summary(self) -> None:
        ok_path = {"passed": True, "persistencePassed": True}
        rep = drill.build_report(base_version="0.5.15", target_version="0.5.16", package_source_url="https://zan.bz/r",
                                 path1=ok_path, path2=ok_path, path3=ok_path, target_layout=drill.WIN_LAYOUT_APP_V1,
                                 summary={"layer": "delta", "busyRefusalExitCode": 3})
        self.assertEqual(rep["summary"], {"layer": "delta", "busyRefusalExitCode": 3})
        self.assertTrue(rep["overallPassed"])

if __name__ == "__main__":
    unittest.main()
