#!/usr/bin/env python3
"""Cross-platform behavior unit tests for scripts/release/win_release_verify.py."""
from __future__ import annotations

import base64
import json
import socket
import struct
import sys
import tempfile
import threading
import unittest
import uuid
import zipfile
from pathlib import Path
from typing import Any

sys.path.insert(0, str(Path(__file__).resolve().parent))
import win_release_verify as verify


def _pack_win_crashpad_metadata(records: list[dict[str, object]]) -> bytes:
    """Pack authentic Chromium CrashReportDatabaseWin metadata (16B header + N*56B records + UTF-8 string table)."""
    # 'CPAD' as little-endian uint32 (0x43504144 -> b"DAPC").
    header = struct.pack("<4sIII", b"DAPC", 1, len(records), 0)
    string_table = bytearray()

    def add_str(s: str) -> int:
        off = len(string_table)
        string_table.extend(s.encode("utf-8") + b"\x00")
        return off

    record_bytes: list[bytes] = []
    for rec in records:
        uid = uuid.UUID(str(rec["uuid"]))
        fp_idx = add_str(str(rec.get("file_name", f"{uid}.dmp")))
        id_idx = add_str(str(rec.get("remote_id", "")))
        body = struct.pack(
            "<IIqqiiB7x",
            fp_idx,
            id_idx,
            int(rec.get("creation_time", 1735000000)),
            int(rec.get("last_attempt_time", 1735000005)),
            int(rec.get("upload_attempts", 1)),
            int(rec.get("state", 0)),
            int(rec.get("attributes", 0)),
        )
        assert len(uid.bytes_le + body) == 56
        record_bytes.append(uid.bytes_le + body)
    return header + b"".join(record_bytes) + bytes(string_table)


def _pack_minidump_with_pid(pid: int | None, *, declared_size: int = 12) -> bytes:
    """Pack minimal Windows MDMP with MiscInfoStream (StreamType=15) carrying ProcessId."""
    if pid is None:
        return struct.pack("<4sIII16x", b"MDMP", 0xA793, 0, 32)
    header = struct.pack("<4sIII16x", b"MDMP", 0xA793, 1, 32)
    directory = struct.pack("<III", 15, 12, 44)
    misc_info = struct.pack("<III", declared_size, 0x1, pid)
    return header + directory + misc_info


class _FakeCdpWebSocket:
    """Minimal in-memory WebSocket double supporting blink.user_timing tracing and spare-renderer simulation."""

    def __init__(
        self,
        crash_event: dict[str, Any] | None = None,
        *,
        navigate_raises: bool = False,
        pre_navigate_event: dict[str, Any] | None = None,
        on_page_enable: Any = None,
        on_runtime_eval: Any = None,
        target_pid: int = 7777,
        spare_pid: int = 19271,
    ):
        self._crash_event = crash_event
        self._navigate_raises = navigate_raises
        self._pre_navigate_event = pre_navigate_event
        self._on_page_enable = on_page_enable
        self._on_runtime_eval = on_runtime_eval
        self._target_pid = target_pid
        self._spare_pid = spare_pid
        self._target_url = "about:blank"
        self._last_mark = ""
        self._queue: list[str] = []

    def send_text(self, text: str) -> None:
        msg = json.loads(text)
        req_id, method, params = msg["id"], msg["method"], msg.get("params") or {}
        if method == "Target.createTarget":
            self._target_url = params.get("url", "about:blank")
            self._queue.append(json.dumps({"id": req_id, "result": {"targetId": "target-1"}}))
        elif method == "Target.attachToTarget":
            self._queue.append(json.dumps({"id": req_id, "result": {"sessionId": "session-1"}}))
        elif method == "Page.enable":
            if self._on_page_enable is not None:
                self._on_page_enable()
            if self._pre_navigate_event is not None:
                self._queue.append(json.dumps(self._pre_navigate_event))
            self._queue.append(json.dumps({"id": req_id, "result": {}}))
        elif method in ("Inspector.enable", "Tracing.start", "Target.detachFromTarget"):
            self._queue.append(json.dumps({"id": req_id, "result": {}}))
        elif method == "Tracing.end":
            # Emit trace event for our mark on target_pid (e.g. recycled spare 19151), plus noise on spare_pid.
            self._queue.append(json.dumps({"method": "Tracing.dataCollected", "params": {"value": [
                {"name": "unrelated-mark", "pid": self._spare_pid},
                {"name": self._last_mark, "pid": self._target_pid},
            ]}}))
            self._queue.append(json.dumps({"method": "Tracing.tracingComplete", "params": {}}))
            self._queue.append(json.dumps({"id": req_id, "result": {}}))
        elif method == "Runtime.evaluate":
            expr = str(params.get("expression", ""))
            if "document.readyState" in expr:
                self._queue.append(json.dumps({"id": req_id, "result": {"result": {"value": f"complete|{self._target_url}"}}}))
            elif "performance.mark(" in expr:
                self._last_mark = expr.split('performance.mark("', 1)[1].split('"', 1)[0]
                self._queue.append(json.dumps({"id": req_id, "result": {"result": {"value": 2}}}))
            else:
                if self._on_runtime_eval is not None:
                    self._on_runtime_eval()
                self._queue.append(json.dumps({"id": req_id, "result": {"result": {"value": 2}}}))
        elif method == "Page.navigate":
            if self._crash_event is not None:
                self._queue.append(json.dumps(self._crash_event))
            if self._navigate_raises:
                self._queue.append(json.dumps({"id": req_id, "error": {"code": -32000, "message": "Target closed"}}))
            else:
                self._queue.append(json.dumps({"id": req_id, "result": {"frameId": "f1"}}))

    def recv_text(self, timeout: float | None = None) -> str:
        if not self._queue:
            raise TimeoutError("no more messages")
        return self._queue.pop(0)

    def close(self) -> None:
        return


class TestVersionUrlAndSums(unittest.TestCase):
    def test_valid_versions_and_allowlisted_feed_urls(self) -> None:
        self.assertEqual(verify.validate_version("0.6.6"), "0.6.6")
        self.assertEqual(verify.validate_version("0.6.7-rc.1"), "0.6.7-rc.1")
        self.assertEqual(
            verify.release_asset_url("https://zan.bz/r/", "0.6.6", "SHA256SUMS.txt"),
            "https://zan.bz/r/releases/0.6.6/SHA256SUMS.txt",
        )
        self.assertEqual(
            verify.release_asset_url("https://zan-surf.pages.dev/r", "0.6.6", "Zan-0.6.6-win32-x64.zip"),
            "https://zan-surf.pages.dev/r/releases/0.6.6/Zan-0.6.6-win32-x64.zip",
        )

    def test_invalid_versions_and_non_allowlisted_urls_rejected(self) -> None:
        for bad_ver in ("", "0.6", "../0.6.6", "0.6.6/evil", "v0.6.6"):
            with self.assertRaises(ValueError):
                verify.validate_version(bad_ver)
        for bad_url in (
            "http://zan.bz/r",
            "https://zan.bz/r?x=1",
            "https://zan.bz/r#frag",
            "https://evil.example/r",
            "file:///tmp",
        ):
            with self.assertRaises(ValueError):
                verify.validate_feed_base_url(bad_url)
        with self.assertRaises(ValueError):
            verify.release_asset_url("https://zan.bz/r", "0.6.6", "../SHA256SUMS.txt")

    def test_parse_sha256sums_valid_and_invalid(self) -> None:
        raw = (
            "\ufeff"
            "b0f72b4b3c719a114660ad2359f0d0c6bf2192d1da7ca1b1804b2f94486400b4  Zan-0.6.6-darwin-arm64.dmg\n"
            "1C8C9237298FC52B91D3ED0D041CD7A0A8FC61F79F32CFCA896F7EA910640782 *Zan-0.6.6-win32-x64.zip\n\n"
        )
        parsed = verify.parse_sha256sums(raw)
        self.assertEqual(
            parsed["Zan-0.6.6-win32-x64.zip"],
            "1c8c9237298fc52b91d3ed0d041cd7a0a8fc61f79f32cfca896f7ea910640782",
        )
        for bad in (
            "",
            "not-a-hash  Zan-0.6.6-win32-x64.zip\n",
            "1c8c9237298fc52b91d3ed0d041cd7a0a8fc61f79f32cfca896f7ea910640782  ../evil.zip\n",
            "1c8c9237298fc52b91d3ed0d041cd7a0a8fc61f79f32cfca896f7ea910640782  dup.zip\n"
            "1c8c9237298fc52b91d3ed0d041cd7a0a8fc61f79f32cfca896f7ea910640782  dup.zip\n",
        ):
            with self.assertRaises(ValueError):
                verify.parse_sha256sums(bad)


class TestAuthenticodeAndTasklist(unittest.TestCase):
    def test_authenticode_parsing_and_non_empty_publisher_enforcement(self) -> None:
        good = json.dumps({
            "status": "Valid",
            "publisher": verify.DEFAULT_PUBLISHER,
            "thumbprint": "ABCDEF123456",
        })
        res = verify.parse_authenticode_result(good)
        self.assertTrue(res["ok"], res)
        self.assertEqual(res["thumbprint"], "ABCDEF123456")

        # Empty or whitespace expected_publisher must fail closed, never bypass publisher verification.
        self.assertFalse(verify.parse_authenticode_result(good, expected_publisher="")["ok"])
        self.assertFalse(verify.parse_authenticode_result(good, expected_publisher="   ")["ok"])
        self.assertEqual(verify.resolve_expected_publisher(""), verify.DEFAULT_PUBLISHER)
        self.assertEqual(verify.resolve_expected_publisher("   "), verify.DEFAULT_PUBLISHER)
        self.assertEqual(verify.resolve_expected_publisher(None), verify.DEFAULT_PUBLISHER)
        self.assertEqual(verify.resolve_expected_publisher("  Custom Signer  "), "Custom Signer")

        bad_status = json.dumps({"status": "NotSigned", "publisher": verify.DEFAULT_PUBLISHER, "thumbprint": ""})
        self.assertFalse(verify.parse_authenticode_result(bad_status)["ok"])

        bad_pub = json.dumps({"status": "Valid", "publisher": "Untrusted Corp", "thumbprint": "1234"})
        self.assertFalse(verify.parse_authenticode_result(bad_pub)["ok"])

        self.assertFalse(verify.parse_authenticode_result("")["ok"])
        self.assertFalse(verify.parse_authenticode_result("not json")["ok"])

    def test_tasklist_csv_parsing(self) -> None:
        no_tasks = "INFO: No tasks are running which match the specified criteria.\r\n"
        self.assertEqual(verify.parse_tasklist_csv(no_tasks), [])

        mixed = (
            '"chrome.exe","1001","Console","1","45,000 K"\r\n'
            '"Zan-Sync.exe","4242","Console","1","12,000 K"\r\n'
            '"zan-sync.exe","4243","Console","1","12,100 K"\r\n'
        )
        self.assertEqual(verify.parse_tasklist_csv(mixed), [4242, 4243])


class TestSyncSilenceEvaluation(unittest.TestCase):
    def test_sync_silence_passes_when_clean(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp) / "profile"
            (profile / "Default").mkdir(parents=True)
            (profile / "Default" / "Preferences").write_text("{}", encoding="utf-8")
            res = verify.evaluate_sync_silence(profile, observed_sync_pids=[], poll_count=30, hold_seconds=15.0)
            self.assertTrue(res["ok"], res)
            self.assertFalse(res["browserExitedEarly"])
            self.assertFalse(res["syncDirExists"])
            self.assertEqual(res["syncLogFiles"], [])

    def test_sync_silence_fails_when_browser_exits_early_during_hold(self) -> None:
        now = [100.0]
        alive_checks = [True, True, False]

        def fake_clock() -> float:
            return now[0]

        def fake_sleep(dt: float) -> None:
            now[0] += dt

        hold = verify.run_sync_hold_window(
            hold_seconds=15.0,
            is_browser_alive=lambda: alive_checks.pop(0) if alive_checks else False,
            poll_sync_pids=lambda: [],
            sleep_fn=fake_sleep,
            clock_fn=fake_clock,
        )
        self.assertTrue(hold["browserExitedEarly"])
        self.assertEqual(hold["pollCount"], 2)
        self.assertAlmostEqual(hold["holdSeconds"], 1.0, places=2)

        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp) / "profile"
            profile.mkdir(parents=True)
            res = verify.evaluate_sync_silence(
                profile,
                observed_sync_pids=hold["observedSyncPids"],
                poll_count=hold["pollCount"],
                hold_seconds=hold["holdSeconds"],
                browser_exited_early=hold["browserExitedEarly"],
            )
            self.assertFalse(res["ok"])
            self.assertTrue(res["browserExitedEarly"])

    def test_sync_silence_fails_on_dir_file_process_or_zero_polls(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p1 = Path(tmp) / "p1"
            (p1 / "sync").mkdir(parents=True)
            self.assertFalse(verify.evaluate_sync_silence(p1, observed_sync_pids=[], poll_count=30, hold_seconds=15.0)["ok"])

            p2 = Path(tmp) / "p2"
            (p2 / "logs").mkdir(parents=True)
            (p2 / "logs" / "Zan-Sync-helper.log").write_text("started\n", encoding="utf-8")
            (p2 / "Default").mkdir(parents=True)
            (p2 / "Default" / "zan_sync_history_state.json").write_text("{}", encoding="utf-8")
            (p2 / "Default" / "Zan-Sync-Cache").mkdir()
            (p2 / "Default" / "zan_sync_tmp").mkdir()
            r2 = verify.evaluate_sync_silence(p2, observed_sync_pids=[], poll_count=30, hold_seconds=15.0)
            self.assertFalse(r2["ok"])
            self.assertEqual(
                r2["syncLogFiles"],
                [
                    "Default/Zan-Sync-Cache",
                    "Default/zan_sync_history_state.json",
                    "Default/zan_sync_tmp",
                    "logs/Zan-Sync-helper.log",
                ],
            )

            p3 = Path(tmp) / "p3"
            p3.mkdir(parents=True)
            self.assertFalse(verify.evaluate_sync_silence(p3, observed_sync_pids=[8812], poll_count=30, hold_seconds=15.0)["ok"])
            self.assertFalse(verify.evaluate_sync_silence(p3, observed_sync_pids=[], poll_count=0, hold_seconds=0.0)["ok"])


class TestCrashVersionMetaCdpAndCrashpad(unittest.TestCase):
    def test_version_meta_redacts_to_host_only_and_drops_path_tokens_and_secrets(self) -> None:
        raw = json.dumps({
            "version": "0.6.6",
            "engineVersion": "159.0.8154.113",
            "crashEnvironment": "production",
            "crashUploadUrl": "https://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=TOPSECRETKEY123",
            "googleApiKey": "AIzaFakeSecretKeyValue12345678901234567",
            "googleOAuthClientSecret": "GOCSPX-topsecret",
        })
        meta = verify.validate_crash_version_meta(raw)
        self.assertTrue(meta["ok"], meta)
        self.assertEqual(meta["crashUploadUrlRedacted"], "https://o99999.ingest.us.sentry.io")

        # Non-Sentry collector with synthetic path token also redacts to host-only.
        custom_meta = verify.validate_crash_version_meta(json.dumps({
            "version": "0.6.6",
            "crashUploadUrl": "https://crash.example.com/PATH_TOKEN_SECRET_999/minidump/?sentry_key=TOPSECRETKEY123",
        }))
        self.assertTrue(custom_meta["ok"], custom_meta)
        self.assertEqual(custom_meta["crashUploadUrlRedacted"], "https://crash.example.com")

        report = verify.build_report(
            version="0.6.6",
            feed_base_url="https://zan.bz/r",
            run_crash_probe=True,
            package_info={"sha256Matched": True},
            authenticode_info={"chromeExe": {"ok": True}},
            sync_silence={"ok": True},
            crash_probe=verify.evaluate_crash_probe(
                version_meta=custom_meta,
                crash_triggered=True,
                crashpad_state={"totalDumps": 1, "uploadConfirmed": True, "completedCount": 1},
                wait_seconds=5.0,
                second_launch_flush_used=False,
            ),
        )
        serialized = json.dumps(meta) + json.dumps(custom_meta) + json.dumps(report)
        for secret in ("PATH_TOKEN_SECRET_999", "minidump", "12345", "TOPSECRETKEY123", "sentry_key", "AIzaFakeSecretKeyValue", "GOCSPX-topsecret"):
            self.assertNotIn(secret, serialized)

    def test_version_meta_rejects_empty_http_loopback_private_and_missing_sentry_key(self) -> None:
        for bad_url in (
            "",
            "http://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=abc",
            "https://127.0.0.1:8443/api/1/minidump/?sentry_key=abc",
            "https://127.0.0.2/api/1/minidump/?sentry_key=abc",
            "https://127.1/api/1/minidump/?sentry_key=abc",
            "https://100.64.0.1/api/1/minidump/?sentry_key=abc",
            "https://localhost/api/1/minidump/?sentry_key=abc",
            "https://localhost./api/1/minidump/?sentry_key=abc",
            "https://10.0.0.5/api/1/minidump/?sentry_key=abc",
            "https://user:pass@o99999.ingest.us.sentry.io/api/1/minidump/?sentry_key=abc",
            "https://o99999.ingest.us.sentry.io/api/12345/minidump/",
            "https://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=",
            "https://o99999.ingest.us.sentry.io/api/12345/other/?sentry_key=abc",
            "https://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=abc#frag",
            "https://o99.ingest.us.sentry.io:70000/api/1/minidump/?sentry_key=abc",
        ):
            meta = verify.validate_crash_version_meta(json.dumps({"version": "0.6.6", "crashUploadUrl": bad_url}))
            self.assertFalse(meta["ok"], bad_url)

    def test_build_crash_probe_env_clears_disable_and_override_vars(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cp = Path(tmp) / "Crashpad"
            env = verify.build_crash_probe_env(
                {
                    "PATH": "C:\\Windows",
                    "ZAN_DISABLE_CRASH_UPLOAD": "1",
                    "chrome_headless": "1",
                    "CHROME_CRASHPAD_SERVER_URL": "http://127.0.0.1:9999/mock",
                    "KEEP_ME": "yes",
                },
                cp,
            )
            lower_keys = {k.lower() for k in env}
            self.assertNotIn("zan_disable_crash_upload", lower_keys)
            self.assertNotIn("chrome_headless", lower_keys)
            self.assertNotIn("chrome_crashpad_server_url", lower_keys)
            self.assertEqual(env["KEEP_ME"], "yes")
            self.assertEqual(env["BREAKPAD_DUMP_LOCATION"], str(cp.resolve()))

    def test_cdp_trigger_renderer_crash_requires_matching_target_crashed_event(self) -> None:
        cdp_ok = verify.CdpClient(_FakeCdpWebSocket(
            crash_event={"method": "Inspector.targetCrashed", "sessionId": "session-1", "params": {}},
            navigate_raises=True,
        ))
        self.assertEqual(cdp_ok.trigger_renderer_crash(timeout_s=0.2), (True, 7777))

        cdp_target_ok = verify.CdpClient(_FakeCdpWebSocket(
            crash_event={"method": "Target.targetCrashed", "params": {"targetId": "target-1", "status": "crashed"}},
        ))
        self.assertEqual(cdp_target_ok.trigger_renderer_crash(timeout_s=0.2), (True, 7777))

        cdp_no_crash = verify.CdpClient(_FakeCdpWebSocket(crash_event=None))
        self.assertEqual(cdp_no_crash.trigger_renderer_crash(timeout_s=0.1), (False, 7777))

        cdp_other = verify.CdpClient(_FakeCdpWebSocket(
            crash_event={"method": "Inspector.targetCrashed", "sessionId": "other-session", "params": {}},
        ))
        self.assertEqual(cdp_other.trigger_renderer_crash(timeout_s=0.1), (False, 7777))

    def test_stage2_rejects_pre_navigate_crash_event_and_unrelated_pid_reports(self) -> None:
        pre_uid = "22222222-3333-4444-8555-666666666666"
        other_uid = "33333333-4444-4555-8666-777777777777"
        target_uid = "44444444-5555-4666-8777-888888888888"
        good_meta = verify.validate_crash_version_meta(json.dumps({
            "version": "0.6.6",
            "crashUploadUrl": "https://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=abc",
        }))

        # Case A: Page.enable emits stale crash event + uploaded report; Page.navigate fails -> MUST FAIL.
        with tempfile.TemporaryDirectory() as tmp:
            cp = Path(tmp) / "Crashpad"
            (cp / "reports").mkdir(parents=True)

            def write_pre_report() -> None:
                (cp / "reports" / f"{pre_uid}.dmp").write_bytes(_pack_minidump_with_pid(7777))
                (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                    {"uuid": pre_uid, "remote_id": "pre-evt", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                ]))

            baseline: set[str] = set()
            cdp_a = verify.CdpClient(_FakeCdpWebSocket(
                pre_navigate_event={"method": "Inspector.targetCrashed", "sessionId": "session-1", "params": {}},
                on_page_enable=write_pre_report, crash_event=None, navigate_raises=True,
            ))
            triggered, tpid = cdp_a.trigger_renderer_crash(
                timeout_s=0.1, on_before_navigate=lambda: baseline.update(verify.list_crashpad_report_ids(cp)),
            )
            self.assertFalse(triggered)
            self.assertFalse(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=triggered,
                crashpad_state=verify.inspect_crashpad_db(cp, baseline_report_ids=baseline, expected_process_id=tpid),
                wait_seconds=1.0, second_launch_flush_used=False,
            )["ok"])

        # Case B: Recycled spare renderer PID (19151) vs newly spawned spare renderer PID (19271):
        # trace must bind 19151, reject 19271's uploaded report, and accept only 19151's uploaded report.
        with tempfile.TemporaryDirectory() as tmp:
            cp = Path(tmp) / "Crashpad"
            (cp / "reports").mkdir(parents=True)

            def write_unrelated_during_eval() -> None:
                (cp / "reports" / f"{other_uid}.dmp").write_bytes(_pack_minidump_with_pid(19271))
                (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                    {"uuid": other_uid, "remote_id": "spare-evt", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                ]))

            cdp_b = verify.CdpClient(_FakeCdpWebSocket(
                on_runtime_eval=write_unrelated_during_eval,
                crash_event={"method": "Inspector.targetCrashed", "sessionId": "session-1", "params": {}},
                target_pid=19151, spare_pid=19271,
            ))
            triggered_b, tpid_b = cdp_b.trigger_renderer_crash("http://127.0.0.1:12345/verify", timeout_s=0.2)
            self.assertEqual((triggered_b, tpid_b), (True, 19151))
            # Missing expected_process_id must never confirm upload.
            self.assertFalse(verify.inspect_crashpad_db(cp, expected_process_id=None)["uploadConfirmed"])
            # Truncated MiscInfoStream (declares 24B when only 12B remain) must return None.
            self.assertIsNone(verify.parse_minidump_process_id(_pack_minidump_with_pid(19151, declared_size=24)))

            state_b = verify.inspect_crashpad_db(cp, expected_process_id=tpid_b)
            self.assertFalse(state_b["uploadConfirmed"])
            self.assertFalse(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=triggered_b,
                crashpad_state=state_b, wait_seconds=1.0, second_launch_flush_used=False,
            )["ok"])

            # Case C: Target PID 19151 report is skipped while spare PID 19271 is uploaded -> MUST FAIL;
            # then when target PID 19151 report is uploaded -> MUST PASS (even if .dmp removed after cache).
            pid_cache: dict[str, int | None] = {}
            (cp / "reports" / f"{target_uid}.dmp").write_bytes(_pack_minidump_with_pid(19151))
            (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                {"uuid": other_uid, "remote_id": "spare-evt", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                {"uuid": target_uid, "remote_id": "", "state": 2, "attributes": 0},
            ]))
            st_skip = verify.inspect_crashpad_db(cp, expected_process_id=19151, report_pid_cache=pid_cache)
            self.assertFalse(st_skip["uploadConfirmed"])
            self.assertEqual(pid_cache[target_uid], 19151)
            self.assertFalse(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=True, crashpad_state=st_skip, wait_seconds=1.0, second_launch_flush_used=False,
            )["ok"])

            (cp / "reports" / f"{target_uid}.dmp").unlink()
            (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                {"uuid": other_uid, "remote_id": "spare-evt", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                {"uuid": target_uid, "remote_id": "target-evt", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
            ]))
            st_ok = verify.inspect_crashpad_db(cp, expected_process_id=19151, report_pid_cache=pid_cache)
            self.assertTrue(st_ok["uploadConfirmed"])
            self.assertEqual(st_ok["remoteReportIds"], ["target-evt"])
            self.assertTrue(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=True, crashpad_state=st_ok, wait_seconds=1.0, second_launch_flush_used=False,
            )["ok"])

    def test_socketpair_coalesced_baseline_race_partial_frame_and_send_failure(self) -> None:
        def ws_frame(obj: dict[str, Any]) -> bytes:
            p = json.dumps(obj).encode("utf-8")
            return (bytes([0x81, len(p)]) if len(p) < 126 else (bytes([0x81, 126]) + struct.pack("!H", len(p)))) + p

        def read_exact(sock: socket.socket, n: int) -> bytes:
            buf = bytearray()
            while len(buf) < n:
                if not (chunk := sock.recv(n - len(buf))):
                    raise EOFError
                buf.extend(chunk)
            return bytes(buf)

        def run_case(mode: str) -> tuple[bool, bool]:
            c_sock, s_sock = socket.socketpair()
            c_sock.settimeout(0.25)
            s_sock.settimeout(0.5)
            nav_seen = [False]
            crash_bytes = ws_frame({"method": "Inspector.targetCrashed", "sessionId": "s-1", "params": {}})

            def server() -> None:
                last_mark = ""
                try:
                    while True:
                        _, _, pl = verify.decode_ws_frame(lambda n: read_exact(s_sock, n))
                        req = json.loads(pl.decode("utf-8"))
                        rid, m, params = req["id"], req["method"], req.get("params") or {}
                        if m == "Target.createTarget":
                            s_sock.sendall(ws_frame({"id": rid, "result": {"targetId": "t-1"}}))
                        elif m == "Target.attachToTarget":
                            s_sock.sendall(ws_frame({"id": rid, "result": {"sessionId": "s-1"}}))
                        elif m in ("Inspector.enable", "Page.enable", "Tracing.start"):
                            extra = crash_bytes if (mode == "coalesced" and m == "Page.enable") else b""
                            s_sock.sendall(ws_frame({"id": rid, "result": {}}) + extra)
                        elif m == "Tracing.end":
                            s_sock.sendall(
                                ws_frame({"method": "Tracing.dataCollected", "params": {"value": [{"name": last_mark, "pid": 7777}]}})
                                + ws_frame({"method": "Tracing.tracingComplete", "params": {}})
                                + ws_frame({"id": rid, "result": {}})
                            )
                        elif m == "Runtime.evaluate":
                            expr = str(params.get("expression", ""))
                            if "document.readyState" in expr:
                                s_sock.sendall(ws_frame({"id": rid, "result": {"result": {"value": "complete|about:blank"}}}))
                            elif "performance.mark(" in expr:
                                last_mark = expr.split('performance.mark("', 1)[1].split('"', 1)[0]
                                s_sock.sendall(ws_frame({"id": rid, "result": {"result": {"value": 2}}}))
                            else:
                                extra = crash_bytes[:3] if mode == "partial" else b""
                                s_sock.sendall(ws_frame({"id": rid, "result": {"result": {"value": 2}}}) + extra)
                        elif m == "Page.navigate":
                            nav_seen[0] = True
                            s_sock.sendall(ws_frame({"id": rid, "error": {"code": -32000, "message": "Target closed"}}))
                        elif m == "Target.detachFromTarget":
                            s_sock.sendall(ws_frame({"id": rid, "result": {}}))
                            break
                except (EOFError, OSError):
                    pass
                finally:
                    s_sock.close()

            t = threading.Thread(target=server, daemon=True)
            t.start()
            try:
                cdp = verify.CdpClient(verify.MinimalWebSocket(c_sock))
                cb = (lambda: s_sock.sendall(crash_bytes)) if mode == "baseline_race" else None
                triggered, _ = cdp.trigger_renderer_crash(timeout_s=0.15, on_before_navigate=cb)
                return triggered, nav_seen[0]
            finally:
                c_sock.close()
                t.join(timeout=1.0)

        for mode in ("coalesced", "baseline_race", "partial"):
            triggered, nav_seen = run_case(mode)
            self.assertFalse(triggered, mode)
            self.assertFalse(nav_seen, mode)

        class _FailSendWs(_FakeCdpWebSocket):
            def send_text(self, text: str) -> None:
                if json.loads(text).get("method") == "Page.navigate":
                    raise OSError("broken pipe")
                super().send_text(text)

        self.assertFalse(verify.CdpClient(_FailSendWs(crash_event={"method": "Inspector.targetCrashed", "sessionId": "session-1", "params": {}})).trigger_renderer_crash(timeout_s=0.1)[0])

    def test_crashpad_win_56b_metadata_uploaded_vs_skipped_vs_pending_and_baseline(self) -> None:
        old_uid = "00000000-1111-4222-8333-444444444444"
        uid = "11111111-2222-4333-8444-555555555555"
        sentry_event_id = "a1b2c3d4e5f60718293a4b5c6d7e8f90"
        good_meta = verify.validate_crash_version_meta(
            json.dumps({
                "version": "0.6.6",
                "crashUploadUrl": "https://o99999.ingest.us.sentry.io/api/12345/minidump/?sentry_key=abc",
            })
        )
        with tempfile.TemporaryDirectory() as tmp:
            cp = Path(tmp) / "Crashpad"
            (cp / "reports").mkdir(parents=True)
            (cp / "reports" / f"{old_uid}.dmp").write_bytes(_pack_minidump_with_pid(7777))
            (cp / "reports" / f"{uid}.dmp").write_bytes(_pack_minidump_with_pid(7777))

            # 1. Skipped (state=2 kCompleted, attributes=0 -> bit 0 clear) MUST FAIL even if completed/<uuid>.dmp exists!
            (cp / "completed").mkdir(parents=True)
            (cp / "completed" / f"{uid}.dmp").write_bytes(_pack_minidump_with_pid(7777))
            (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                {"uuid": old_uid, "remote_id": "old-event", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                {"uuid": uid, "remote_id": "", "state": 2, "attributes": 0},
            ]))
            skipped_state = verify.inspect_crashpad_db(cp, baseline_report_ids={old_uid}, expected_process_id=7777)
            self.assertEqual(skipped_state["totalDumps"], 1)
            self.assertEqual(skipped_state["skippedCount"], 1)
            self.assertEqual(skipped_state["completedCount"], 0)
            self.assertFalse(skipped_state["uploadConfirmed"])
            self.assertFalse(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=True, crashpad_state=skipped_state,
                wait_seconds=45.0, second_launch_flush_used=True,
            )["ok"])

            # 2. Pending with upload_explicitly_requested (state=0, attributes=1<<1) MUST FAIL!
            (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                {"uuid": old_uid, "remote_id": "old-event", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                {"uuid": uid, "remote_id": "", "state": 0, "attributes": verify.CRASHPAD_ATTR_UPLOAD_EXPLICITLY_REQUESTED},
            ]))
            pending_state = verify.inspect_crashpad_db(cp, baseline_report_ids={old_uid}, expected_process_id=7777)
            self.assertEqual(pending_state["pendingCount"], 1)
            self.assertFalse(pending_state["uploadConfirmed"])
            self.assertFalse(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=True, crashpad_state=pending_state,
                wait_seconds=45.0, second_launch_flush_used=True,
            )["ok"])

            # 3. Uploaded (state=2, attributes bit 0 == 1 + remote_id) MUST PASS!
            (cp / "metadata").write_bytes(_pack_win_crashpad_metadata([
                {"uuid": old_uid, "remote_id": "old-event", "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
                {"uuid": uid, "remote_id": sentry_event_id, "state": 2, "attributes": verify.CRASHPAD_ATTR_UPLOADED},
            ]))
            uploaded_state = verify.inspect_crashpad_db(cp, baseline_report_ids={old_uid}, expected_process_id=7777)
            self.assertTrue(uploaded_state["uploadConfirmed"])
            self.assertEqual(uploaded_state["completedCount"], 1)
            self.assertEqual(uploaded_state["uploadedReportIds"], [uid])
            self.assertEqual(uploaded_state["remoteReportIds"], [sentry_event_id])
            self.assertTrue(verify.evaluate_crash_probe(
                version_meta=good_meta, crash_triggered=True, crashpad_state=uploaded_state,
                wait_seconds=12.5, second_launch_flush_used=False,
            )["ok"])


class TestZipExtractionAndReportBuilder(unittest.TestCase):
    def test_safe_extract_zip_locates_bundle_and_blocks_traversal(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            zpath = Path(tmp) / "good.zip"
            with zipfile.ZipFile(zpath, "w") as zf:
                zf.writestr("Zan/chrome.exe", b"MZ")
                zf.writestr("Zan/zan-sync.exe", b"MZ")
            bundle = verify.safe_extract_zip(zpath, Path(tmp) / "out")
            self.assertTrue((bundle / "chrome.exe").is_file())

            evil = Path(tmp) / "evil.zip"
            with zipfile.ZipFile(evil, "w") as zf:
                zf.writestr("../escape.txt", b"bad")
            with self.assertRaises(ValueError):
                verify.safe_extract_zip(evil, Path(tmp) / "out2")

    def test_build_report_overall_passed_semantics(self) -> None:
        pkg = {"sha256Matched": True}
        auth = {"chromeExe": {"ok": True}, "zanSyncExe": {"ok": True}}
        sync_ok = {"ok": True}
        rep_stage1 = verify.build_report(
            version="0.6.6", feed_base_url="https://zan.bz/r", run_crash_probe=False,
            package_info=pkg, authenticode_info=auth, sync_silence=sync_ok,
        )
        self.assertTrue(rep_stage1["overallPassed"])
        self.assertTrue(rep_stage1["crashProbe"]["skipped"])

        rep_crash_fail = verify.build_report(
            version="0.6.6", feed_base_url="https://zan.bz/r", run_crash_probe=True,
            package_info=pkg, authenticode_info=auth, sync_silence=sync_ok,
            crash_probe={"skipped": False, "ok": False},
        )
        self.assertFalse(rep_crash_fail["overallPassed"])

        args = verify.parse_args([])
        self.assertEqual((args.version, args.feed_base_url, args.run_crash_probe), ("", "https://zan.bz/r", False))

    def test_resolve_target_version_explicit_latest_and_malformed(self) -> None:
        called: list[str] = []

        def fake_fetch(url: str) -> str:
            called.append(url)
            signed = base64.b64encode(json.dumps({"version": "0.6.8", "platforms": {}}).encode("utf-8")).decode("ascii")
            return json.dumps({"signed": signed, "signature": "sig"})

        # Explicit --version skips latest.json fetch.
        self.assertEqual(verify.resolve_target_version("0.6.7", "https://zan.bz/r", fetch_text=fake_fetch), "0.6.7")
        self.assertEqual(called, [])

        # Empty / omitted --version fetches <feed_base_url>/latest.json and decodes signed.version.
        self.assertEqual(verify.resolve_target_version("", "https://zan.bz/r/", fetch_text=fake_fetch), "0.6.8")
        self.assertEqual(called, ["https://zan.bz/r/latest.json"])
        self.assertEqual(verify.resolve_target_version(None, "https://zan-surf.pages.dev/r", fetch_text=fake_fetch), "0.6.8")
        self.assertEqual(called[-1], "https://zan-surf.pages.dev/r/latest.json")

        # Malformed latest.json payloads must fail closed.
        bad_payloads = [
            "not-json",
            "[]",
            json.dumps({}),
            json.dumps({"signed": ""}),
            json.dumps({"signed": 123}),
            json.dumps({"signed": "!!!not-base64!!!"}),
            json.dumps({"signed": base64.b64encode(b"\xff\xfe").decode("ascii")}),
            json.dumps({"signed": base64.b64encode(b"not-json").decode("ascii")}),
            json.dumps({"signed": base64.b64encode(b"[]").decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": ""}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "v0.6.8"}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "00.6.8"}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "1.2.3-.."}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "1.2.3-01"}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "\uff10.\uff16.\uff18"}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": "../evil"}).encode("utf-8")).decode("ascii")}),
            json.dumps({"signed": base64.b64encode(json.dumps({"version": 608}).encode("utf-8")).decode("ascii")}),
        ]
        for raw in bad_payloads:
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                verify.parse_latest_json_version(raw)
        for bad_ver in ("00.6.8", "1.2.3-..", "1.2.3-01", "\uff10.\uff16.\uff18"):
            with self.subTest(bad_ver=bad_ver), self.assertRaises(ValueError):
                verify.validate_version(bad_ver)


if __name__ == "__main__":
    unittest.main()
