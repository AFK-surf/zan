#!/usr/bin/env python3
"""Unit tests for `pin_sync_two_profiles.py` and MockGoogleState two-account checks."""

import json
from pathlib import Path
import sys
import tempfile
import unittest
import urllib.request

REAL_BROWSER_DIR = Path(__file__).resolve().parent
if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

import pin_sync_two_profiles as probe  # noqa: E402


class PinSyncTwoProfilesTest(unittest.TestCase):
    def test_store_isolation_and_tombstone_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pdir = root / "Zan" / "profiles"
            pdir.mkdir(parents=True)
            url_a = "http://127.0.0.1:9999/p1-pin"
            url_b = "http://127.0.0.1:9999/p2-pin"
            (pdir / "Default.json").write_text(
                json.dumps({"pinnedTabs": [{"id": "pin-a", "url": url_a}]}),
                encoding="utf-8",
            )
            (pdir / "Profile 1.json").write_text(
                json.dumps({"pinnedTabs": [{"id": "pin-b", "url": url_b}]}),
                encoding="utf-8",
            )
            pin_a_id, pin_b_id = probe.verify_two_profile_pin_isolation(
                root, "Default", "Profile 1", url_a, url_b
            )
            self.assertEqual(pin_a_id, "pin-a")
            self.assertEqual(pin_b_id, "pin-b")

            (pdir / "Default.json").write_text(
                json.dumps(
                    {
                        "pinnedTabs": [],
                        "syncTombstones": {
                            "pinnedTabs": [
                                {"id": "pin-a", "deleted_at_ms": 1700000000000.0}
                            ]
                        },
                    }
                ),
                encoding="utf-8",
            )
            probe.verify_unpin_tombstone_and_isolation(
                root, "Default", "Profile 1", pin_a_id, url_a, url_b
            )

    def test_fixture_and_mock_google_two_account_servers(self):
        with probe.two_profile_fixture_server() as (url_a, url_b):
            body_a = urllib.request.urlopen(url_a, timeout=5).read().decode("utf-8")
            body_b = urllib.request.urlopen(url_b, timeout=5).read().decode("utf-8")
            self.assertIn(probe.TITLE_A, body_a)
            self.assertIn(probe.TITLE_B, body_b)

        with probe.mock_google_sync_server() as (base_url, state, _mod):
            fid_a = state.add_file(
                "zan_profile_a.json", b'{"pins":["a"]}', email="a@example.com"
            )
            fid_b = state.add_file(
                "zan_profile_b.json", b'{"pins":["b"]}', email="b@example.com"
            )
            self.assertNotEqual(fid_a, fid_b)
            self.assertIn(fid_a, state.account_files("a@example.com"))
            self.assertNotIn(fid_b, state.account_files("a@example.com"))
            self.assertIn(fid_b, state.account_files("b@example.com"))
            self.assertTrue(base_url.startswith("http://127.0.0.1:"))

        argv = probe.zan_sync_mock_cli_args(
            "/bin/zan-sync",
            "http://127.0.0.1:8080",
            Path("/tmp/d"),
            "default",
            Path("/tmp/k"),
        )
        self.assertIn("--token-url", argv)
        self.assertIn("--api-base", argv)
        self.assertIn("--upload-base", argv)
        self.assertEqual(
            probe.validate_loopback_base_url("http://127.0.0.1:8080/"),
            "http://127.0.0.1:8080",
        )
        self.assertEqual(
            probe.validate_loopback_base_url("http://[::1]:65535"),
            "http://[::1]:65535",
        )
        for bad in (
            "http://localhost:8080",
            "https://127.0.0.1:8080",
            "http://127.0.0.2:8080",
            "http://127.0.0.1:0",
            "http://127.0.0.1:8080?x=1",
        ):
            with self.assertRaises(ValueError):
                probe.validate_loopback_base_url(bad)

    def test_with_mock_google_requires_existing_zan_sync_bin(self):
        with self.assertRaises(ValueError):
            probe.run_real_browser_probe(
                "/nonexistent/zan", "", with_mock_google=True, zan_sync_bin=""
            )
        with self.assertRaises(ValueError):
            probe.run_real_browser_probe(
                "/nonexistent/zan",
                "",
                with_mock_google=True,
                zan_sync_bin="/nonexistent/zan-sync",
            )

    def test_verify_mock_google_spaces_isolation_strict_checks(self):
        url_a = "http://127.0.0.1:1/p1-pin"
        url_b = "http://127.0.0.1:1/p2-pin"
        with probe.mock_google_sync_server() as (_base_url, state, _mod):
            # Missing uploads -> fail closed
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )
            # Valid exact v1/devices/<id>/spaces.json with unique positive deleted_at_ms
            state.add_file(
                "v1/devices/dev-a/spaces.json",
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-a", "deleted_at_ms": 1700000000000}]}
                ).encode("utf-8"),
                email="a@example.com",
            )
            state.add_file(
                "v1/devices/dev-b/spaces.json",
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-b", "url": url_b}]}
                ).encode("utf-8"),
                email="b@example.com",
            )
            self.assertEqual(
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                ),
                (1, 1),
            )
            # Cross-account URL leak in a non-spaces file must fail
            state.add_file(
                "v1/devices/dev-a/tabs.json",
                json.dumps({"tabs": [{"url": url_b}]}).encode("utf-8"),
                email="a@example.com",
            )
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )

    def test_verify_mock_google_rejects_non_positive_tombstone(self):
        url_a = "http://127.0.0.1:1/p1-pin"
        url_b = "http://127.0.0.1:1/p2-pin"
        with probe.mock_google_sync_server() as (_base_url, state, _mod):
            state.add_file(
                "v1/devices/dev-a/spaces.json",
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-a", "deleted_at_ms": 0}]}
                ).encode("utf-8"),
                email="a@example.com",
            )
            state.add_file(
                "v1/devices/dev-b/spaces.json",
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-b", "url": url_b}]}
                ).encode("utf-8"),
                email="b@example.com",
            )
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )

    def test_historical_cross_account_leak_overwritten_by_clean_tombstone_still_fails(self):
        url_a = "http://127.0.0.1:1/p1-pin"
        url_b = "http://127.0.0.1:1/p2-pin"
        with probe.mock_google_sync_server() as (_base_url, state, _mod):
            fid_a = state.add_file(
                "v1/devices/dev-a/spaces.json",
                json.dumps({"pinnedTabs": [{"id": "pin-b", "url": url_b}]}).encode("utf-8"),
                email="a@example.com",
            )
            state.patch_file(
                fid_a,
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-a", "deleted_at_ms": 1700000000000}]}
                ).encode("utf-8"),
                email="a@example.com",
            )
            state.add_file(
                "v1/devices/dev-b/spaces.json",
                json.dumps({"pinnedTabs": [{"id": "pin-b", "url": url_b}]}).encode("utf-8"),
                email="b@example.com",
            )
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )

    def test_duplicate_device_spaces_files_rejected(self):
        url_a = "http://127.0.0.1:1/p1-pin"
        url_b = "http://127.0.0.1:1/p2-pin"
        with probe.mock_google_sync_server() as (_base_url, state, _mod):
            for _ in range(2):
                state.add_file(
                    "v1/devices/dev-a/spaces.json",
                    json.dumps(
                        {"pinnedTabs": [{"id": "pin-a", "deleted_at_ms": 1700000000000}]}
                    ).encode("utf-8"),
                    email="a@example.com",
                )
            state.add_file(
                "v1/devices/dev-b/spaces.json",
                json.dumps({"pinnedTabs": [{"id": "pin-b", "url": url_b}]}).encode("utf-8"),
                email="b@example.com",
            )
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )


    def test_escaped_json_historical_leak_overwritten_by_v3_tombstone_still_fails(self):
        url_a = "http://127.0.0.1:1/p1-pin"
        url_b = "http://127.0.0.1:1/p2-pin"
        escaped_url_b = "\\u0068ttp://127.0.0.1:1/p2-pin"
        with probe.mock_google_sync_server() as (_base_url, state, _mod):
            fid_a = state.add_file(
                "v1/devices/dev-a/spaces.json",
                json.dumps({"pinnedTabs": [{"id": "pin-a", "url": url_a}]}).encode("utf-8"),
                email="a@example.com",
            )
            # v2 leaks JSON-escaped url_b; v3 overwrites with clean Account A tombstone.
            state.patch_file(
                fid_a,
                f'{{"pinnedTabs":[{{"id":"pin-x","url":"{escaped_url_b}"}}]}}'.encode("utf-8"),
                email="a@example.com",
            )
            state.patch_file(
                fid_a,
                json.dumps(
                    {"pinnedTabs": [{"id": "pin-a", "deleted_at_ms": 1700000000000}]}
                ).encode("utf-8"),
                email="a@example.com",
            )
            state.add_file(
                "v1/devices/dev-b/spaces.json",
                json.dumps({"pinnedTabs": [{"id": "pin-b", "url": url_b}]}).encode("utf-8"),
                email="b@example.com",
            )
            with self.assertRaises(AssertionError):
                probe.verify_mock_google_spaces_isolation(
                    state, "dev-a", "dev-b", "pin-a", "pin-b", url_a, url_b
                )

    def test_mock_drive_media_range_206_and_416(self):
        import urllib.error
        import urllib.request

        payload = b'{"line":1}\n{"line":2}\n'
        with probe.mock_google_sync_server() as (base_url, state, _mod):
            state.tokens["tok_range"] = "range@example.com"
            fid = state.add_file("v1/history/dev-a.jsonl", payload, email="range@example.com")
            url = f"{base_url}/drive/v3/files/{fid}?alt=media"
            req_206 = urllib.request.Request(
                url,
                headers={"Authorization": "Bearer tok_range", "Range": "bytes=11-"},
            )
            with urllib.request.urlopen(req_206, timeout=5) as resp:
                self.assertEqual(resp.status, 206)
                self.assertEqual(
                    resp.headers.get("Content-Range"),
                    f"bytes 11-{len(payload) - 1}/{len(payload)}",
                )
                self.assertEqual(resp.read(), b'{"line":2}\n')

            req_416 = urllib.request.Request(
                url,
                headers={
                    "Authorization": "Bearer tok_range",
                    "Range": f"bytes={len(payload)}-",
                },
            )
            with self.assertRaises(urllib.error.HTTPError) as ctx:
                urllib.request.urlopen(req_416, timeout=5)
            self.assertEqual(ctx.exception.code, 416)
            self.assertEqual(
                ctx.exception.headers.get("Content-Range"),
                f"bytes */{len(payload)}",
            )
            ctx.exception.close()


if __name__ == "__main__":
    unittest.main()
