"""Offline unit tests for extended_smoke contracts and fail-closed host gates."""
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

    def test_pre_1629_win_host_gate_is_strictly_allowlisted_and_fail_closed(self):
        legacy_ver = "0.6.5-m159.0.8154.113"
        legacy_commit = "e49013cc6b03d69d6106ffaa9083820d08265e45"
        # macOS never falls back regardless of host version.
        self.assertFalse(
            extended_smoke.is_known_pre_1629_win_host(
                legacy_ver, legacy_commit, platform="darwin", env={}
            )
        )
        # Allowlisted ONLY when BOTH version AND commit match the legacy 0.6.5 Windows host.
        self.assertTrue(
            extended_smoke.is_known_pre_1629_win_host(
                legacy_ver, legacy_commit, platform="win32", env={}
            )
        )
        self.assertFalse(
            extended_smoke.is_known_pre_1629_win_host(
                legacy_ver,
                legacy_commit,
                platform="win32",
                env={"ZAN_REQUIRE_WIN_SHORTCUT_RECORDING": "1"},
            )
        )
        # Cross-conflicts, single missing field, v0.6.6+, dev, or unknown metadata MUST fail closed.
        for ver, commit in (
            ("0.6.6-m159.0.8154.113", legacy_commit),
            (legacy_ver, "abcdef1234567890"),
            (legacy_ver, None),
            (legacy_ver, ""),
            (None, legacy_commit),
            ("", legacy_commit),
            ("0.6.6-m159.0.8154.113", None),
            (None, "abcdef123456"),
            (None, None),
            ("unknown", None),
        ):
            self.assertFalse(
                extended_smoke.is_known_pre_1629_win_host(ver, commit, platform="win32", env={}),
                f"expected fail-closed False for ({ver!r}, {commit!r})",
            )

    def test_seed_custom_shortcuts_local_state_writes_and_preserves_existing_keys(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            out = extended_smoke.seed_custom_shortcuts_local_state(
                profile, {"toggleSidebar": "Ctrl+Shift+Y"}
            )
            self.assertEqual(out, profile / "Local State")
            self.assertEqual(
                json.loads(out.read_text(encoding="utf-8")),
                {"zan": {"custom_shortcuts": {"toggleSidebar": "Ctrl+Shift+Y"}}},
            )
            out.write_text(
                json.dumps({"profile": {"last_used": "Default"}, "zan": {"onboarding_seen": True}}),
                encoding="utf-8",
            )
            extended_smoke.seed_custom_shortcuts_local_state(
                profile, {"toggleSidebar": "Ctrl+Shift+Y"}
            )
            merged = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(merged["profile"], {"last_used": "Default"})
            self.assertTrue(merged["zan"]["onboarding_seen"])
            self.assertEqual(merged["zan"]["custom_shortcuts"], {"toggleSidebar": "Ctrl+Shift+Y"})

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
