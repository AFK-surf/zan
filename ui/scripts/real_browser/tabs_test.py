"""Offline unit tests for batched control lookup, mute-state, and selection checks in tabs.py."""
from pathlib import Path
import sys
import types
import unittest
from unittest import mock

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

import tabs  # noqa: E402


class _BatchDesktop:
    def __init__(self, mapping):
        self._mapping = mapping

    def find_many(self, specs):
        return {spec: list(self._mapping.get(spec, ())) for spec in specs}


class _LegacyDesktop:
    def __init__(self, mapping):
        self._mapping = mapping

    def find(self, label, **kwargs):
        key = (label, kwargs.get("role") or kwargs.get("control_type"))
        return list(self._mapping.get(key, ()))


def _tab_item(selected):
    return types.SimpleNamespace(
        iface_selection_item=types.SimpleNamespace(CurrentIsSelected=selected)
    )


class FindManyAndMuteStateTest(unittest.TestCase):
    def test_find_many_empty_specs_returns_empty_mapping(self):
        desktop = _BatchDesktop({})
        self.assertEqual(tabs.find_many(desktop, ()), {})

    def test_find_many_maps_platform_types_and_deduplicates_specs(self):
        with mock.patch.object(tabs.sys, "platform", "win32"):
            desktop = _BatchDesktop({
                ("Top Address Toolbar: Shown", "Button"): ["sw"],
                ("Dismiss Context Menu", None): ["dm"],
            })
            result = tabs.find_many(
                desktop,
                (
                    ("Top Address Toolbar: Shown", "Switch"),
                    ("Dismiss Context Menu", None),
                    ("Top Address Toolbar: Shown", "Switch"),
                ),
            )
            self.assertEqual(
                result,
                {
                    ("Top Address Toolbar: Shown", "Switch"): ["sw"],
                    ("Dismiss Context Menu", None): ["dm"],
                },
            )

        with mock.patch.object(tabs.sys, "platform", "darwin"):
            desktop = _BatchDesktop({
                ("Top Address Toolbar: Shown", "AXCheckBox"): ["sw-mac"],
                ("Top Address Toolbar", "AXToolbar"): ["tb-mac"],
            })
            result = tabs.find_many(
                desktop,
                (("Top Address Toolbar: Shown", "Switch"), ("Top Address Toolbar", "ToolBar")),
            )
            self.assertEqual(
                result,
                {
                    ("Top Address Toolbar: Shown", "Switch"): ["sw-mac"],
                    ("Top Address Toolbar", "ToolBar"): ["tb-mac"],
                },
            )

    def test_find_many_falls_back_when_desktop_has_no_batch_method(self):
        with mock.patch.object(tabs.sys, "platform", "win32"):
            desktop = _LegacyDesktop({
                ("Close Settings", None): ["close-el"],
                ("Mute Tab", "Button"): ["mute-el"],
            })
            result = tabs.find_many(desktop, (("Close Settings", None), ("Mute Tab", "Button")))
            self.assertEqual(
                result,
                {
                    ("Close Settings", None): ["close-el"],
                    ("Mute Tab", "Button"): ["mute-el"],
                },
            )

    def test_mute_states_classification_and_negative_cases(self):
        with mock.patch.object(tabs.sys, "platform", "win32"):
            desktop = _BatchDesktop({
                ("Unmute Tab", "Button"): ["menu-unmute"],
                ("Unmute Alpha", "Button"): ["spk-unmute"],
            })
            states = tabs.mute_states(desktop, ("Alpha", "Tab"))
            self.assertEqual(states["Tab"], ("Unmute Tab", "menu-unmute"))
            self.assertEqual(states["Alpha"], ("Unmute Alpha", "spk-unmute"))

            # Negative: both Mute and Unmute present simultaneously.
            both = _BatchDesktop({
                ("Unmute Tab", "Button"): ["u"],
                ("Mute Tab", "Button"): ["m"],
            })
            self.assertEqual(tabs.mute_state(both, "Tab"), ("Mute Tab and Unmute Tab", None))

            # Negative: only old Mute present.
            old_only = _BatchDesktop({("Mute Tab", "Button"): ["m"]})
            self.assertEqual(tabs.mute_state(old_only, "Tab"), ("Mute Tab", None))

            # Negative: neither present -> absent.
            absent = _BatchDesktop({})
            self.assertEqual(tabs.mute_state(absent, "Tab"), ("absent", None))

            # Negative: duplicate Unmute controls -> ambiguous.
            ambiguous = _BatchDesktop({("Unmute Tab", "Button"): ["u1", "u2"]})
            self.assertEqual(tabs.mute_state(ambiguous, "Tab"), ("ambiguous", None))

    def test_find_many_ignores_auto_created_magicmock_method(self):
        desktop = mock.MagicMock()
        desktop.find.return_value = []
        result = tabs.find_many(desktop, (("Filter Settings", None), ("Close Settings", None)))
        self.assertEqual(result, {("Filter Settings", None): [], ("Close Settings", None): []})

    def test_win_selected_pair_distinguishes_missing_from_ambiguous(self):
        with mock.patch.object(tabs.sys, "platform", "win32"):
            ok = _BatchDesktop({
                ("Control", "TabItem"): [_tab_item(True)],
                ("Fixture", "TabItem"): [_tab_item(False)],
            })
            self.assertTrue(tabs.win_selected_pair(ok, "Control", "Fixture"))

            # Missing control is retryable (returns False).
            missing = _BatchDesktop({("Control", "TabItem"): [_tab_item(True)]})
            self.assertFalse(tabs.win_selected_pair(missing, "Control", "Fixture"))

            # Duplicate match raises immediately (same ambiguity contract as Browser.control).
            dup_active = _BatchDesktop({
                ("Control", "TabItem"): [_tab_item(True), _tab_item(True)],
                ("Fixture", "TabItem"): [_tab_item(False)],
            })
            with self.assertRaisesRegex(RuntimeError, r"Ambiguous visible native control: Control"):
                tabs.win_selected_pair(dup_active, "Control", "Fixture")

            dup_inactive = _BatchDesktop({
                ("Control", "TabItem"): [_tab_item(True)],
                ("Fixture", "TabItem"): [_tab_item(False), _tab_item(False)],
            })
            with self.assertRaisesRegex(RuntimeError, r"Ambiguous visible native control: Fixture"):
                tabs.win_selected_pair(dup_inactive, "Control", "Fixture")


if __name__ == "__main__":
    unittest.main()
