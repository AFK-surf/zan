#!/usr/bin/env python3
"""Pure-data behavior tests for Windows UIA filtering and matching helpers."""

from __future__ import annotations

import types
import unittest

import win_uia


def _rect(left=0, top=0, right=100, bottom=30):
    return types.SimpleNamespace(left=left, top=top, right=right, bottom=bottom)


class WinUiaPolicyTest(unittest.TestCase):
    def test_rect_nonempty_and_visibility_filtering(self):
        self.assertTrue(win_uia.rect_nonempty(_rect(10, 20, 11, 21)))
        self.assertFalse(win_uia.rect_nonempty(None))
        self.assertFalse(win_uia.rect_nonempty(_rect(10, 20, 10, 40)))
        self.assertFalse(win_uia.rect_nonempty(_rect(10, 20, 40, 20)))
        self.assertFalse(win_uia.rect_nonempty(_rect(40, 20, 10, 40)))

        raw = [
            ("Visible", "Button", False, _rect(0, 0, 80, 28), "p1"),
            ("Offscreen", "Button", True, _rect(0, 0, 80, 28), "p2"),
            ("ZeroWidth", "Button", False, _rect(10, 10, 10, 40), "p3"),
            ("ZeroHeight", "Button", False, _rect(10, 10, 80, 10), "p4"),
            ("NoRect", "Group", False, None, "p5"),
            (None, "Button", False, _rect(0, 0, 20, 20), "p6"),
        ]

        strict = win_uia.filter_cached_entries(raw, require_nonempty_rect=True)
        self.assertEqual(strict, [("Visible", "Button", "p1"), ("", "Button", "p6")])

        relaxed = win_uia.filter_cached_entries(raw, require_nonempty_rect=False)
        self.assertEqual(
            [item[2] for item in relaxed],
            ["p1", "p3", "p4", "p5", "p6"],
        )

    def test_match_specs_groups_by_label_and_optional_control_type(self):
        entries = [
            ("Extensions", "Button", "btn-ext"),
            ("Extensions", "MenuItem", "menu-ext"),
            ("Top Address Toolbar", "ToolBar", "tb"),
            ("Unrelated", "Button", "other"),
        ]
        specs = (
            ("Extensions", None),
            ("Extensions", "Button"),
            ("Extensions", "MenuItem"),
            ("Top Address Toolbar", "ToolBar"),
            ("Missing", "Button"),
            ("Extensions", "Button"),  # duplicate spec preserves single key
        )
        matched = win_uia.match_specs(specs, entries, wrap=lambda payload: ("wrapped", payload))
        self.assertEqual(
            matched[("Extensions", None)],
            [("wrapped", "btn-ext"), ("wrapped", "menu-ext")],
        )
        self.assertEqual(matched[("Extensions", "Button")], [("wrapped", "btn-ext")])
        self.assertEqual(matched[("Extensions", "MenuItem")], [("wrapped", "menu-ext")])
        self.assertEqual(matched[("Top Address Toolbar", "ToolBar")], [("wrapped", "tb")])
        self.assertEqual(matched[("Missing", "Button")], [])
        self.assertIs(matched[("Extensions", None)][0], matched[("Extensions", "Button")][0])

    def test_settings_tab_buttons_and_rename_profile_filters(self):
        entries = [
            ("Filter Settings", "Edit", "edit-filter"),
            ("Filter Settings", "Button", "wrong-role"),
            ("Close Settings", "Button", "btn-close"),
            ("Tab A", "TabItem", "tab-a"),
            ("New Tab", "Button", "btn-new-tab"),
            ("Divider", "Group", "grp-divider"),
            ("Rename Profile Work", "Button", "btn-rename-work"),
            ("Rename Profile Personal", "MenuItem", "not-a-button"),
        ]

        settings = win_uia.filter_settings_entries(
            {"Filter Settings": "Edit", "Close Settings": "Button"}, entries
        )
        self.assertEqual(
            settings,
            [
                ("Filter Settings", "Edit", "edit-filter"),
                ("Close Settings", "Button", "btn-close"),
            ],
        )

        tabs = win_uia.filter_tab_button_entries(entries)
        self.assertEqual(
            tabs,
            [
                ("Filter Settings", "wrong-role"),
                ("Close Settings", "btn-close"),
                ("Tab A", "tab-a"),
                ("New Tab", "btn-new-tab"),
                ("Rename Profile Work", "btn-rename-work"),
            ],
        )

        self.assertEqual(win_uia.extract_rename_profile_names(entries), ["Work"])


if __name__ == "__main__":
    unittest.main()
