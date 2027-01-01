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

    def test_classify_permission_prompt_distinguishes_zan_gpu_and_chrome_fallback(self):
        # Zan GPU permission card exposes Block + Allow + top-right Dismiss.
        zan_card = extended_smoke.classify_permission_prompt(
            {"Allow": ["a"], "Block": ["b"], "Dismiss": ["d"]}
        )
        self.assertEqual(zan_card, {"mode": "zan-gpu", "allow": "a", "block": "b"})

        # Partial Zan card without Block yet is not ready.
        self.assertIsNone(
            extended_smoke.classify_permission_prompt({"Allow": ["a"], "Dismiss": ["d"]})
        )

        # Legacy Chromium Views bubble without Dismiss classifies as chrome-fallback.
        fallback = extended_smoke.classify_permission_prompt(
            {"Allow": ["a"], "Don't allow": ["b"]}
        )
        self.assertEqual(fallback, {"mode": "chrome-fallback", "allow": "a", "block": "b"})

        # Ambiguous Allow button fails loud.
        with self.assertRaises(RuntimeError):
            extended_smoke.classify_permission_prompt({"Allow": ["a1", "a2"], "Block": ["b"]})

    def test_classify_permission_prompt_windows_rejects_cross_window_mixing_and_ambiguity(self):
        # Allow-only window A + Block/Dismiss window B must return None (not chrome-fallback or zan-gpu).
        self.assertIsNone(
            extended_smoke.classify_permission_prompt_windows([
                ("win-a", {"Allow": ["a"]}, False),
                ("win-b", {"Block": ["b"], "Dismiss": ["d"]}, False),
            ])
        )

        # Allow+Don't allow in one window and Block+Dismiss in another must stay chrome-fallback without merging.
        split_prompt = extended_smoke.classify_permission_prompt_windows([
            ("win-chrome", {"Allow": ["a"], "Don't allow": ["b"]}, True),
            ("win-other", {"Block": ["b2"], "Dismiss": ["d"]}, False),
        ])
        self.assertEqual(
            split_prompt,
            {"mode": "chrome-fallback", "window": "win-chrome", "allow": "a", "block": "b"},
        )

        # Two concurrent prompt windows must raise instead of picking arbitrarily.
        with self.assertRaises(RuntimeError):
            extended_smoke.classify_permission_prompt_windows([
                ("win-zan", {"Allow": ["a1"], "Block": ["b1"], "Dismiss": ["d1"]}, False),
                ("win-chrome", {"Allow": ["a2"], "Don't allow": ["b2"]}, True),
            ])

    def test_require_matching_permission_prompt_rejects_mode_and_window_drift(self):
        initial = {"mode": "zan-gpu", "window": "win-zan", "allow": "a1", "block": "b1"}
        same = {"mode": "zan-gpu", "window": "win-zan", "allow": "a2", "block": "b2"}
        self.assertEqual(
            extended_smoke.require_matching_permission_prompt(initial, same, "allow"),
            "a2",
        )
        with self.assertRaises(AssertionError):
            extended_smoke.require_matching_permission_prompt(
                initial,
                {"mode": "chrome-fallback", "window": "win-zan", "allow": "a2", "block": "b2"},
                "allow",
            )
        with self.assertRaises(AssertionError):
            extended_smoke.require_matching_permission_prompt(
                initial,
                {"mode": "zan-gpu", "window": "win-other", "allow": "a2", "block": "b2"},
                "allow",
            )

    def test_assert_permission_unsettled_before_click_rejects_zero_click_settlement(self):
        extended_smoke.assert_permission_unsettled_before_click("default", None, "127.0.0.1")
        with self.assertRaises(AssertionError):
            extended_smoke.assert_permission_unsettled_before_click("granted", "granted", "127.0.0.1")
        with self.assertRaises(AssertionError):
            extended_smoke.assert_permission_unsettled_before_click("default", "granted", "127.0.0.1")

    def test_collect_ax_window_buttons_skips_nested_child_ax_window(self):
        # macOS AppKit exposes attached permission popups both inside the parent
        # browser window's AXChildren and as their own top-level AXWindows entry.
        tree = {
            "parent": ("AXWindow", ["toolbar", "popup"], "Address Bar Page 2 - Zan", None, "parent"),
            "toolbar": ("AXGroup", [], "Toolbar", None, "parent"),
            "popup": ("AXWindow", ["allow", "block", "dismiss"], "Show notifications", None, "popup"),
            "allow": ("AXButton", [], "Allow", None, "popup"),
            "block": ("AXButton", [], "Block", None, "popup"),
            "dismiss": ("AXButton", [], "Dismiss", None, "popup"),
        }
        labels = ("Allow", "Block", "Dismiss")
        parent_found = extended_smoke.collect_ax_window_buttons(
            "parent", labels, read_node=tree.__getitem__
        )
        popup_found = extended_smoke.collect_ax_window_buttons(
            "popup", labels, read_node=tree.__getitem__
        )
        self.assertEqual(parent_found, {"Allow": [], "Block": [], "Dismiss": []})
        self.assertEqual(popup_found, {"Allow": ["allow"], "Block": ["block"], "Dismiss": ["dismiss"]})
        prompt = extended_smoke.classify_permission_prompt_windows([
            ("parent", parent_found, False),
            ("popup", popup_found, False),
        ])
        self.assertEqual(
            prompt,
            {"mode": "zan-gpu", "window": "popup", "allow": "allow", "block": "block"},
        )

    def test_collect_ax_window_buttons_resolves_owner_via_ax_parent_when_ax_window_is_none(self):
        # On macOS, Invar MBA11yElement buttons omit AXWindow (None) while their
        # AXParent chain leads to the hosting popup NSView/NSWindow, and Chromium
        # also exposes the popup's content subtree under the parent browser window
        # without an intermediate AXWindow node.
        tree = {
            "parent": ("AXWindow", ["host_group"], "Address Bar Page 2 - Zan", None, "parent", None),
            "host_group": ("AXGroup", ["mb_view"], None, None, "parent", "parent"),
            "popup": ("AXWindow", ["mb_view"], "", None, "popup", None),
            "mb_view": ("AXGroup", ["card"], None, None, "popup", "popup"),
            "card": ("AXGroup", ["allow", "block", "dismiss"], None, None, None, "mb_view"),
            "allow": ("AXButton", [], None, "Allow", None, "card"),
            "block": ("AXButton", [], None, "Block", None, "card"),
            "dismiss": ("AXButton", [], None, "Dismiss", None, "card"),
        }
        labels = ("Allow", "Block", "Dismiss")
        parent_found = extended_smoke.collect_ax_window_buttons(
            "parent", labels, read_node=tree.__getitem__
        )
        popup_found = extended_smoke.collect_ax_window_buttons(
            "popup", labels, read_node=tree.__getitem__
        )
        self.assertEqual(parent_found, {"Allow": [], "Block": [], "Dismiss": []})
        self.assertEqual(popup_found, {"Allow": ["allow"], "Block": ["block"], "Dismiss": ["dismiss"]})
        prompt = extended_smoke.classify_permission_prompt_windows([
            ("popup", popup_found, False),
            ("parent", parent_found, False),
        ])
        self.assertEqual(
            prompt,
            {"mode": "zan-gpu", "window": "popup", "allow": "allow", "block": "block"},
        )

    def test_permission_prompt_mode_rejects_chrome_fallback_on_0_6_14_and_newer(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest = Path(tmp) / "engine-manifest.json"
            manifest.write_text(json.dumps({"appVersion": "0.6.14"}), encoding="utf-8")
            expected_mode = extended_smoke.expected_permission_prompt_mode(
                manifest_path=manifest, env={}
            )
            self.assertEqual(expected_mode, "zan-gpu")

            fallback_prompt = {"mode": "chrome-fallback", "allow": "a", "block": "b"}
            with self.assertRaises(extended_smoke.SmokeFailure) as ctx:
                extended_smoke.assert_permission_prompt_mode(fallback_prompt, expected_mode)
            self.assertIn(
                "expected mode=zan-gpu for appVersion>=0.6.14, got mode=chrome-fallback",
                str(ctx.exception),
            )
            self.assertIn("silent fallback to native bubble is forbidden", str(ctx.exception))

            extended_smoke.assert_permission_prompt_mode(
                {"mode": "zan-gpu", "allow": "a", "block": "b"}, expected_mode
            )

    def test_permission_prompt_mode_allows_chrome_fallback_on_0_6_13(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest = Path(tmp) / "engine-manifest.json"
            manifest.write_text(json.dumps({"appVersion": "0.6.13"}), encoding="utf-8")
            expected_mode = extended_smoke.expected_permission_prompt_mode(
                manifest_path=manifest, env={}
            )
            self.assertIsNone(expected_mode)

            fallback_prompt = {"mode": "chrome-fallback", "allow": "a", "block": "b"}
            extended_smoke.assert_permission_prompt_mode(fallback_prompt, expected_mode)

            override_mode = extended_smoke.expected_permission_prompt_mode(
                manifest_path=manifest,
                env={"ZAN_REQUIRE_PERMISSION_PROMPT_MODE": "ZAN-GPU"},
            )
            self.assertEqual(override_mode, "zan-gpu")
            with self.assertRaises(extended_smoke.SmokeFailure):
                extended_smoke.assert_permission_prompt_mode(fallback_prompt, override_mode)

    def test_permission_prompt_mode_fails_closed_on_missing_or_malformed_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            missing = Path(tmp) / "does-not-exist.json"
            for env in ({}, {"ZAN_REQUIRE_PERMISSION_PROMPT_MODE": "ZAN-GPU"}):
                with self.assertRaises(extended_smoke.SmokeFailure):
                    extended_smoke.expected_permission_prompt_mode(manifest_path=missing, env=env)

            manifest = Path(tmp) / "engine-manifest.json"
            manifest.write_bytes(b"\xff\xfe\x00invalid-utf8")
            for env in ({}, {"ZAN_REQUIRE_PERMISSION_PROMPT_MODE": "ZAN-GPU"}):
                with self.assertRaises(extended_smoke.SmokeFailure):
                    extended_smoke.expected_permission_prompt_mode(manifest_path=manifest, env=env)

            manifest.write_text("{not-json", encoding="utf-8")
            for env in ({}, {"ZAN_REQUIRE_PERMISSION_PROMPT_MODE": "ZAN-GPU"}):
                with self.assertRaises(extended_smoke.SmokeFailure):
                    extended_smoke.expected_permission_prompt_mode(manifest_path=manifest, env=env)

            manifest.write_text(json.dumps({}), encoding="utf-8")
            with self.assertRaises(extended_smoke.SmokeFailure):
                extended_smoke.expected_permission_prompt_mode(manifest_path=manifest, env={})

            for bad_version in (
                None,
                "",
                False,
                0,
                "0.6.13garbage",
                "0.6.13\n",
                "\uff10.\uff16.\uff11\uff13",
                "0.6.13-rc_1",
            ):
                manifest.write_text(json.dumps({"appVersion": bad_version}), encoding="utf-8")
                with self.subTest(bad_version=bad_version):
                    with self.assertRaises(extended_smoke.SmokeFailure):
                        extended_smoke.expected_permission_prompt_mode(manifest_path=manifest, env={})

    def test_permission_prompt_mode_forbids_env_relaxation(self):
        with tempfile.TemporaryDirectory() as tmp:
            manifest = Path(tmp) / "engine-manifest.json"
            manifest.write_text(json.dumps({"appVersion": "0.6.14"}), encoding="utf-8")
            for bad_env in ("none", "ANY", "off", "0", "chrome-fallback", "invalid"):
                with self.subTest(bad_env=bad_env):
                    with self.assertRaises(extended_smoke.SmokeFailure):
                        extended_smoke.expected_permission_prompt_mode(
                            manifest_path=manifest,
                            env={"ZAN_REQUIRE_PERMISSION_PROMPT_MODE": bad_env},
                        )

    def test_permission_prompt_mode_honors_custom_manifest_path_over_repo_root(self):
        with tempfile.TemporaryDirectory() as tmp:
            custom_manifest = Path(tmp) / "custom-manifest.json"
            custom_manifest.write_text(json.dumps({"appVersion": "0.6.14-rc.1"}), encoding="utf-8")
            self.assertEqual(
                extended_smoke.expected_permission_prompt_mode(manifest_path=custom_manifest, env={}),
                "zan-gpu",
            )
            previous = extended_smoke._ACTIVE_MANIFEST_PATH
            extended_smoke._ACTIVE_MANIFEST_PATH = custom_manifest
            try:
                self.assertEqual(extended_smoke.expected_permission_prompt_mode(env={}), "zan-gpu")
            finally:
                extended_smoke._ACTIVE_MANIFEST_PATH = previous


if __name__ == "__main__":
    unittest.main()
