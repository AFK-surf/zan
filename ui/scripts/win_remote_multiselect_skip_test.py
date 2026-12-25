"""Offline unit tests for skipping multiselect on Windows remote host for 0.5.27."""
from pathlib import Path
from unittest import mock
import sys
import unittest

REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"
if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import profiles


class ShouldRunMultiselectTest(unittest.TestCase):
    def test_darwin_runs_multiselect_when_included(self):
        self.assertTrue(profiles.should_run_multiselect(True, "darwin", False))
        self.assertTrue(profiles.should_run_multiselect(True, "darwin", True))

    def test_win32_non_remote_runs_multiselect_when_included(self):
        self.assertTrue(profiles.should_run_multiselect(True, "win32", False))

    def test_win32_remote_skips_multiselect(self):
        self.assertFalse(profiles.should_run_multiselect(True, "win32", True))

    def test_excluded_multiselect_is_always_false(self):
        for platform in ("darwin", "win32", "linux"):
            for win_remote in (False, True):
                self.assertFalse(profiles.should_run_multiselect(False, platform, win_remote))


if __name__ == "__main__":
    unittest.main()
