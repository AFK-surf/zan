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


class _SnapshotDesktop:
    def __init__(self, frames):
        self._frames = list(frames)
        self._index = 0

    def _current(self):
        return self._frames[min(self._index, len(self._frames) - 1)]

    def advance(self):
        self._index += 1

    def focus(self):
        return self._current().get("focused", True)

    def tab_buttons(self):
        return [(label, rect) for label, rect in self._current()["rows"]]

    @staticmethod
    def row_point(rect, height_fraction=0.5):
        x, y, w, h = rect
        return x + w * 0.4, y + h * height_fraction


def _drive_until(desktop, clock_step, max_polls=30):
    now = [0.0]

    def clock():
        return now[0]

    def until(description, observe, _proc):
        for _ in range(max_polls):
            value = observe()
            if value:
                return value
            now[0] += clock_step
            desktop.advance()
        raise RuntimeError(f"Timed out waiting for {description}")

    return until, clock


class SettledTabRowsTest(unittest.TestCase):
    def test_settled_tab_rows_waits_for_closing_tab_absence_before_returning_final_rows(self):
        # Distinct row rects during exit vs after exit so returning early while the
        # closing row is still present would return the pre-settle rects and fail.
        exiting_profile = (10.0, 200.0, 200.0, 40.0)
        exiting_fixture = (10.0, 260.0, 200.0, 40.0)
        settled_profile = (10.0, 200.0, 200.0, 40.0)
        settled_fixture = (10.0, 240.0, 200.0, 40.0)
        closing_frame = [
            ("New Tab", (10.0, 160.0, 200.0, 40.0)),
            ("Profile smoke", exiting_profile),
            ("Tab actions fixture", exiting_fixture),
            ("Audible mute fixture", (10.0, 240.0, 200.0, 20.0)),
        ]
        settled_frame = [
            ("New Tab", (10.0, 160.0, 200.0, 40.0)),
            ("Profile smoke", settled_profile),
            ("Tab actions fixture", settled_fixture),
        ]
        frames = [
            {"rows": closing_frame},
            {"rows": closing_frame},
            {"rows": closing_frame},
            {"rows": closing_frame},
            {"rows": closing_frame},
            {"rows": settled_frame},
        ]
        desktop = _SnapshotDesktop(frames)
        browser = types.SimpleNamespace(desktop=desktop, proc=None)
        until, clock = _drive_until(desktop, clock_step=0.05)

        found = tabs.settled_tab_rows(
            browser,
            until,
            ("Tab actions fixture", "Profile smoke"),
            pinned=False,
            absent=("Audible mute fixture",),
            clock=clock,
        )
        self.assertEqual(found["Profile smoke"], settled_profile)
        self.assertEqual(found["Tab actions fixture"], settled_fixture)

    def test_settled_tab_rows_rejects_persistent_absent_tab(self):
        frames = [
            {
                "rows": [
                    ("New Tab", (10.0, 160.0, 200.0, 40.0)),
                    ("Profile smoke", (10.0, 200.0, 200.0, 40.0)),
                    ("Tab actions fixture", (10.0, 240.0, 200.0, 40.0)),
                    ("Audible mute fixture", (10.0, 280.0, 200.0, 40.0)),
                ]
            }
        ]
        desktop = _SnapshotDesktop(frames)
        browser = types.SimpleNamespace(desktop=desktop, proc=None)
        until, clock = _drive_until(desktop, clock_step=0.05, max_polls=12)

        with self.assertRaisesRegex(RuntimeError, r"Timed out waiting for .* settled in unpinned tabs"):
            tabs.settled_tab_rows(
                browser,
                until,
                ("Tab actions fixture", "Profile smoke"),
                pinned=False,
                absent=("Audible mute fixture",),
                clock=clock,
            )

    def test_settled_tab_rows_resets_when_divider_shifts_or_focus_drops(self):
        # Rows sit at pre-settle coordinates while divider shifts and focus drops,
        # then settle at final coordinates; an early return would expose stale rects.
        pre_profile = (10.0, 200.0, 200.0, 40.0)
        pre_fixture = (10.0, 240.0, 200.0, 40.0)
        final_profile = (10.0, 204.0, 200.0, 40.0)
        final_fixture = (10.0, 244.0, 200.0, 40.0)

        def make_frame(new_tab_y, profile_rect, fixture_rect, focused=True):
            return {
                "focused": focused,
                "rows": [
                    ("New Tab", (10.0, new_tab_y, 200.0, 40.0)),
                    ("Profile smoke", profile_rect),
                    ("Tab actions fixture", fixture_rect),
                ],
            }

        frames = [
            make_frame(150.0, pre_profile, pre_fixture),
            make_frame(150.0, pre_profile, pre_fixture),
            make_frame(150.0, pre_profile, pre_fixture),
            make_frame(160.0, pre_profile, pre_fixture),  # divider moved -> resets stability
            make_frame(160.0, pre_profile, pre_fixture),  # would settle early on pre_* if divider were ignored
            make_frame(160.0, pre_profile, pre_fixture),
            make_frame(160.0, pre_profile, pre_fixture, focused=False),  # focus lost -> resets stability
            make_frame(160.0, pre_profile, pre_fixture),  # would settle early on pre_* if focus were ignored
            make_frame(160.0, final_profile, final_fixture),
        ]
        desktop = _SnapshotDesktop(frames)
        browser = types.SimpleNamespace(desktop=desktop, proc=None)
        until, clock = _drive_until(desktop, clock_step=0.05)

        found = tabs.settled_tab_rows(
            browser,
            until,
            ("Tab actions fixture", "Profile smoke"),
            pinned=False,
            clock=clock,
        )
        self.assertEqual(found["Profile smoke"], final_profile)
        self.assertEqual(found["Tab actions fixture"], final_fixture)

    def test_settled_tab_row_rejects_empty_snapshot_as_unsettled_baseline(self):
        # Persistent empty AX snapshot (e.g. AXWindows/Tabs temporarily unreadable)
        # must never be mistaken for a settled baseline without the closing tab.
        empty_desktop = _SnapshotDesktop([{"rows": []}])
        empty_browser = types.SimpleNamespace(desktop=empty_desktop, proc=None)
        until, clock = _drive_until(empty_desktop, clock_step=0.05, max_polls=10)

        with self.assertRaisesRegex(RuntimeError, r"Timed out waiting for Profile smoke settled in unpinned tabs"):
            tabs.settled_tab_row(
                empty_browser,
                until,
                "Profile smoke",
                pinned=False,
                absent=("Audible mute fixture",),
                clock=clock,
            )

        # Transient empty snapshot resets stability and only returns the settled baseline row.
        stale_profile = (10.0, 200.0, 200.0, 40.0)
        settled_profile = (10.0, 204.0, 200.0, 40.0)
        recover_desktop = _SnapshotDesktop([
            {"rows": [("New Tab", (10.0, 160.0, 200.0, 40.0)), ("Profile smoke", stale_profile)]},
            {"rows": [("New Tab", (10.0, 160.0, 200.0, 40.0)), ("Profile smoke", stale_profile)]},
            {"rows": []},
            {"rows": [("New Tab", (10.0, 160.0, 200.0, 40.0)), ("Profile smoke", settled_profile)]},
        ])
        recover_browser = types.SimpleNamespace(desktop=recover_desktop, proc=None)
        until_r, clock_r = _drive_until(recover_desktop, clock_step=0.05)

        row = tabs.settled_tab_row(
            recover_browser,
            until_r,
            "Profile smoke",
            pinned=False,
            absent=("Audible mute fixture",),
            clock=clock_r,
        )
        self.assertEqual(row, settled_profile)

    def test_settled_tab_rows_rejects_row_on_wrong_side_of_new_tab_divider(self):
        frames = [
            {
                "rows": [
                    ("New Tab", (10.0, 220.0, 200.0, 40.0)),
                    ("Profile smoke", (10.0, 180.0, 200.0, 40.0)),
                    ("Tab actions fixture", (10.0, 260.0, 200.0, 40.0)),
                ]
            }
        ]
        desktop = _SnapshotDesktop(frames)
        browser = types.SimpleNamespace(desktop=desktop, proc=None)
        until, clock = _drive_until(desktop, clock_step=0.05, max_polls=10)

        with self.assertRaisesRegex(RuntimeError, r"Timed out waiting for .* settled in unpinned tabs"):
            tabs.settled_tab_rows(
                browser,
                until,
                ("Tab actions fixture", "Profile smoke"),
                pinned=False,
                clock=clock,
            )


if __name__ == "__main__":
    unittest.main()
