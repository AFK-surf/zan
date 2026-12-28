"""Unit tests for engineVersion minimum-version gating in profiles.py."""
from pathlib import Path
import sys
import types
import unittest

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent / "real_browser")
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

# Allow running offline without real-browser pip dependencies.
sys.modules.setdefault("websocket", types.ModuleType("websocket"))
sys.modules.setdefault("psutil", types.ModuleType("psutil"))

import profiles  # noqa: E402


class TestProfilesMinEngineVersion(unittest.TestCase):
    def test_accepts_dev_engine_prefix(self):
        self.assertTrue(
            profiles.meets_min_engine_version("dev-722102fc0bae32ff-m159.0.8154.113")
        )

    def test_accepts_semver_at_or_above_minimum(self):
        self.assertTrue(
            profiles.meets_min_engine_version("0.5.29-m159.0.8154.113")
        )
        self.assertTrue(
            profiles.meets_min_engine_version("0.4.5-m159.0.8154.113")
        )

    def test_rejects_semver_below_minimum(self):
        self.assertFalse(
            profiles.meets_min_engine_version("0.4.4-m159.0.8154.113")
        )


if __name__ == "__main__":
    unittest.main()
