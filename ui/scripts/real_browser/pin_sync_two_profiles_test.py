#!/usr/bin/env python3
"""Unit tests for `pin_sync_two_profiles.py` store isolation & fixture helpers."""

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

    def test_fixture_server_serves_profile_pages(self):
        with probe.two_profile_fixture_server() as (url_a, url_b):
            body_a = urllib.request.urlopen(url_a, timeout=5).read().decode("utf-8")
            body_b = urllib.request.urlopen(url_b, timeout=5).read().decode("utf-8")
            self.assertIn(probe.TITLE_A, body_a)
            self.assertIn(probe.TITLE_B, body_b)


if __name__ == "__main__":
    unittest.main()
