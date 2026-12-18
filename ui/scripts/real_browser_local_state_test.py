"""Unit tests for reading Profile names from Chromium's Local State after a clean shutdown."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"
sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import profiles


def local_state(directory, names):
    cache = {key: {"name": name} for key, name in names.items()}
    (directory / "Local State").write_text(json.dumps({"profile": {"info_cache": cache}}), encoding="utf8")


class OnlyIdTest(unittest.TestCase):
    def test_the_one_secondary_profile_with_that_name(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED}
        self.assertEqual(profiles.only_id(names, profiles.RENAMED), "Profile 1")

    def test_none_until_the_rename_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan", "Profile 1": profiles.NAME}, profiles.RENAMED))

    def test_none_before_the_created_profile_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan"}, profiles.NAME))

    def test_none_when_another_secondary_profile_exists(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.NAME, "Profile 2": profiles.NAME}
        self.assertIsNone(profiles.only_id(names, profiles.NAME))
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED, "Profile 2": "Other"}
        self.assertIsNone(profiles.only_id(names, profiles.RENAMED))

    def test_default_never_counts_as_the_secondary_profile(self):
        self.assertIsNone(profiles.only_id({"Default": profiles.NAME}, profiles.NAME))


class NamesOnDiskTest(unittest.TestCase):
    def test_reads_every_profile_name_by_id(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})
            self.assertEqual(profiles.names_on_disk(directory),
                             {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})

    def test_waits_out_a_briefly_held_file(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "Your Zan", "Profile 1": profiles.NAME})
            real = profiles.read
            calls = []

            def held_once(path):
                calls.append(path)
                return None if len(calls) == 1 else real(path)

            with mock.patch.object(profiles, "read", held_once), mock.patch.object(profiles.time, "sleep"):
                self.assertEqual(profiles.names_on_disk(directory)["Profile 1"], profiles.NAME)
            self.assertEqual(len(calls), 2)

    def test_missing_default_profile_fails(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Profile 1": profiles.NAME})
            with self.assertRaisesRegex(RuntimeError, "Default Profile missing"):
                profiles.names_on_disk(directory)

    def test_absent_local_state_times_out(self):
        with tempfile.TemporaryDirectory() as raw:
            clock = iter(range(0, 100, 5))
            with mock.patch.object(profiles.time, "monotonic", lambda: next(clock)), \
                    mock.patch.object(profiles.time, "sleep"):
                with self.assertRaisesRegex(RuntimeError, "Local State after shutdown"):
                    profiles.names_on_disk(Path(raw))


class TraceDeleteTest(unittest.TestCase):
    """Under the action trace the deleted Profile's ID comes from the committed rename."""

    def test_waits_for_the_renamed_entry_then_for_its_removal(self):
        commits = iter([
            {"Default": "Your Zan", "Profile 1": profiles.NAME},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan"},
        ])
        seen = []

        def catalog(_profile):
            names = next(commits)
            seen.append(names)
            return {key: {"name": name} for key, name in names.items()}

        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        with mock.patch.object(profiles, "catalog", catalog), mock.patch.object(profiles.time, "sleep"), \
                mock.patch.object(profiles.TRACE, "enabled", False):
            profiles.case_delete(browser)
        self.assertEqual(len(seen), 4)
        browser.check.assert_called_once_with("delete")


if __name__ == "__main__":
    unittest.main()
