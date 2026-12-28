#!/usr/bin/env python3
"""Unit tests for `pin_sync_two_profiles.py` and MockGoogleState two-account server."""

from contextlib import contextmanager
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


class _FakeBrowser:
    def __init__(self, data_dir: Path, profile_id: str, events: list):
        self.data_dir = data_dir
        self.profile_id = profile_id
        self.events = events
        self.proc = None
        self._last_url = None
        self._pending_profile_name = None

    def settings(self):
        self.events.append((self.profile_id, "settings"))

    def fill(self, label, value):
        self.events.append((self.profile_id, "fill", label, value))
        if label == "New Profile Name":
            self._pending_profile_name = value

    def submit(self, label):
        self.events.append((self.profile_id, "submit", label))
        if label == "New Profile Name" and self._pending_profile_name:
            local_state = self.data_dir / "Local State"
            local_state.write_text(
                json.dumps(
                    {
                        "profile": {
                            "info_cache": {
                                "Default": {"name": "Default"},
                                "Profile 1": {"name": self._pending_profile_name},
                            }
                        }
                    }
                ),
                encoding="utf-8",
            )

    def control(self, label, *, control_type=None):
        self.events.append((self.profile_id, "control", label, control_type))
        return label

    def cdp(self, method, **params):
        self.events.append((self.profile_id, "cdp", method, params))
        if method == "Target.createTarget":
            self._last_url = params["url"]
        return {"targetId": "t1"}

    def check(self, stage):
        self.events.append((self.profile_id, "check", stage))


class _FakeProfilesGate:
    def __init__(self, root: Path, events: list):
        self.root = root
        self.events = events

    @contextmanager
    def scratch(self, _prefix):
        data_dir = self.root / "userdata"
        (data_dir / "Zan" / "profiles").mkdir(parents=True, exist_ok=True)
        yield data_dir

    @contextmanager
    def launch(self, _exe, data_dir, _override, *, profile_id=None):
        self.events.append((profile_id, "launch"))
        yield _FakeBrowser(data_dir, profile_id, self.events)

    def close_settings(self, browser, _desc):
        self.events.append((browser.profile_id, "close_settings"))

    def until(self, desc, observe, _proc=None, _seconds=15):
        val = observe()
        if not val:
            raise AssertionError(f"fake until failed: {desc}")
        return val

    def names_on_disk(self, data_dir):
        data = json.loads((data_dir / "Local State").read_text(encoding="utf-8"))
        return {k: v["name"] for k, v in data["profile"]["info_cache"].items()}

    def only_id(self, names, target):
        others = {k: v for k, v in names.items() if k != "Default"}
        return next(iter(others)) if list(others.values()) == [target] else None


class _FakeTabsMod:
    def __init__(self, events: list):
        self.events = events

    def open_tab_context_menu(self, browser, _until, title, *, pinned):
        self.events.append((browser.profile_id, "context_menu", title, pinned))

    def settled_tab_row(self, browser, _until, title, *, pinned):
        self.events.append((browser.profile_id, "settled_tab_row", title, pinned))

    def choose(self, browser, _until, action):
        self.events.append((browser.profile_id, "choose", action))
        path = browser.data_dir / "Zan" / "profiles" / f"{browser.profile_id}.json"
        store = json.loads(path.read_text(encoding="utf-8")) if path.exists() else {}
        if action == "Pin Tab":
            pid = f"pin-{browser.profile_id.lower().replace(' ', '-')}"
            store.setdefault("pinnedTabs", []).append(
                {"id": pid, "url": browser._last_url}
            )
        elif action == "Unpin Tab":
            removed = store.get("pinnedTabs", [])
            store["pinnedTabs"] = []
            tombs = store.setdefault("syncTombstones", {}).setdefault("pinnedTabs", [])
            for item in removed:
                tombs.append({"id": item["id"], "deleted_at_ms": 1700000000000.0})
        path.write_text(json.dumps(store), encoding="utf-8")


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
            "/bin/zan-sync", "http://127.0.0.1:8080", Path("/tmp/d"), "default", Path("/tmp/k")
        )
        self.assertIn("--token-url", argv)
        self.assertIn("--api-base", argv)
        self.assertIn("--upload-base", argv)
        with self.assertRaises(ValueError):
            probe.run_real_browser_probe("/bin/echo", "", with_mock_google=True)

    def test_run_real_browser_probe_four_launch_flow(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_exe = root / "zan-bin"
            fake_exe.write_text("#!/bin/sh\n", encoding="utf-8")
            events = []
            gate = _FakeProfilesGate(root, events)
            tabs = _FakeTabsMod(events)

            @contextmanager
            def fake_candidate(exe, lib):
                yield exe, lib

            profile_b_id, pin_a_id, pin_b_id = probe.run_real_browser_probe(
                str(fake_exe),
                "",
                with_mock_google=False,
                profiles_gate=gate,
                tabs_mod=tabs,
                candidate_ctx=fake_candidate,
            )
            self.assertEqual(profile_b_id, "Profile 1")
            self.assertEqual(pin_a_id, "pin-default")
            self.assertEqual(pin_b_id, "pin-profile-1")
            launches = [e[0] for e in events if e[1] == "launch"]
            self.assertEqual(launches, ["Default", "Profile 1", "Default", "Profile 1"])
            choices = [(e[0], e[2]) for e in events if e[1] == "choose"]
            self.assertEqual(
                choices,
                [
                    ("Default", "Pin Tab"),
                    ("Profile 1", "Pin Tab"),
                    ("Default", "Unpin Tab"),
                ],
            )


if __name__ == "__main__":
    unittest.main()
