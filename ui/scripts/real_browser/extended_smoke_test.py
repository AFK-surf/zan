"""Offline unit tests for extended_smoke contracts."""
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

import address_search  # noqa: E402
import extended_smoke  # noqa: E402


class ExtendedSmokeHelpersTest(unittest.TestCase):
    def test_build_tone_wav_produces_valid_pcm_clip_at_least_five_seconds(self):
        wav = address_search.build_tone_wav(duration_s=6.0, sample_rate=8000, freq_hz=440.0)
        self.assertEqual(wav[:4], b"RIFF")
        self.assertEqual(wav[8:12], b"WAVE")
        self.assertEqual(wav[12:16], b"fmt ")
        audio_format, channels, sample_rate, _, _, bits_per_sample = struct.unpack("<HHIIHH", wav[20:36])
        self.assertEqual((audio_format, channels, sample_rate, bits_per_sample), (1, 1, 8000, 8))
        self.assertEqual(wav[36:40], b"data")
        (data_size,) = struct.unpack("<I", wav[40:44])
        self.assertEqual(data_size, len(wav) - 44)
        self.assertGreaterEqual(data_size / sample_rate, 5.0)
        pcm = wav[44:44 + 200]
        self.assertGreater(max(pcm) - min(pcm), 40)

    def test_shortcut_labels_match_platform_conventions(self):
        self.assertEqual(
            extended_smoke.shortcut_labels("darwin"),
            ("Toggle Sidebar: ⌘ S", "Toggle Sidebar: ⇧ ⌘ Y"),
        )
        self.assertEqual(
            extended_smoke.shortcut_labels("win32"),
            ("Toggle Sidebar: Ctrl Shift S", "Toggle Sidebar: Ctrl Shift Y"),
        )

    def test_read_auto_archive_pref_handles_valid_missing_and_malformed_state(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            self.assertIsNone(extended_smoke.read_auto_archive_pref(profile))

            prefs = profile / "Default" / "Preferences"
            prefs.parent.mkdir(parents=True)
            prefs.write_text(json.dumps({"zan": {}}), encoding="utf-8")
            self.assertIsNone(extended_smoke.read_auto_archive_pref(profile))

            prefs.write_text(json.dumps({"zan": {"auto_archive_tabs_after": "12h"}}), encoding="utf-8")
            self.assertEqual(extended_smoke.read_auto_archive_pref(profile), "12h")


if __name__ == "__main__":
    unittest.main()
