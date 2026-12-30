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


class _FakeComError(Exception):
    def __init__(self, hresult):
        super().__init__(f"COMError({hresult})")
        self.hresult = hresult


def _make_edit(get_focus):
    class _Element:
        @property
        def CurrentHasKeyboardFocus(self):
            return get_focus()

    return types.SimpleNamespace(element_info=types.SimpleNamespace(element=_Element()))


class FocusControlBehaviorTest(unittest.TestCase):
    def test_waits_for_delayed_focus_before_returning(self):
        now = [0.0]
        focused = [False]

        def sleep(dt):
            now[0] += dt
            if now[0] >= 0.075:
                focused[0] = True

        ctrl = _make_edit(lambda: focused[0])
        result = win_uia.focus_control(
            lambda: ctrl,
            lambda _initial=None, **_kw: ctrl,
            initial=ctrl,
            timeout=2.0,
            sleep=sleep,
            clock=lambda: now[0],
            com_error_type=_FakeComError,
        )
        self.assertIs(result, ctrl)
        self.assertTrue(focused[0])

    def test_recovers_from_transient_uia_error_by_reresolving(self):
        now = [0.0]
        stale_ctrl = _make_edit(lambda: (_ for _ in ()).throw(_FakeComError(win_uia.TRANSIENT_UIA_HRESULT)))
        fresh_ctrl = _make_edit(lambda: True)

        def sleep(dt):
            now[0] += dt

        result = win_uia.focus_control(
            lambda: fresh_ctrl,
            lambda initial=None, **_kw: initial if initial is not None else fresh_ctrl,
            initial=stale_ctrl,
            timeout=2.0,
            sleep=sleep,
            clock=lambda: now[0],
            com_error_type=_FakeComError,
        )
        self.assertIs(result, fresh_ctrl)

    def test_reclicks_when_initial_click_leaves_field_unfocused(self):
        now = [0.0]
        focused = [False]
        clicks = [0]

        def click_fn(_initial=None, **_kw):
            clicks[0] += 1
            if clicks[0] >= 2:
                focused[0] = True
            return ctrl

        ctrl = _make_edit(lambda: focused[0])

        def sleep(dt):
            now[0] += dt

        result = win_uia.focus_control(
            lambda: ctrl,
            click_fn,
            initial=ctrl,
            timeout=2.0,
            retry_click_after=0.5,
            sleep=sleep,
            clock=lambda: now[0],
            com_error_type=_FakeComError,
        )
        self.assertIs(result, ctrl)
        self.assertTrue(focused[0])

    def test_raises_on_focus_timeout_and_propagates_non_transient_error(self):
        now = [0.0]
        unfocused = _make_edit(lambda: False)

        def sleep(dt):
            now[0] += dt

        with self.assertRaisesRegex(RuntimeError, "keyboard focus"):
            win_uia.focus_control(
                lambda: unfocused,
                lambda _initial=None, **_kw: unfocused,
                initial=unfocused,
                timeout=0.2,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )

        fatal_ctrl = _make_edit(lambda: (_ for _ in ()).throw(_FakeComError(-2147467259)))
        with self.assertRaises(_FakeComError):
            win_uia.focus_control(
                lambda: fatal_ctrl,
                lambda _initial=None, **_kw: fatal_ctrl,
                initial=fatal_ctrl,
                timeout=2.0,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )

    def test_timeout_during_blocking_resolve_or_focus_check_aborts_without_typing(self):
        now = [0.0]
        typed = []
        stale_ctrl = _make_edit(lambda: (_ for _ in ()).throw(_FakeComError(win_uia.TRANSIENT_UIA_HRESULT)))
        focused_ctrl = _make_edit(lambda: True)

        def slow_resolve():
            now[0] += 1.0
            return focused_ctrl

        def sleep(dt):
            now[0] += dt

        with self.assertRaisesRegex(RuntimeError, "keyboard focus"):
            win_uia.focus_control(
                slow_resolve,
                lambda initial=None, **_kw: initial if initial is not None else slow_resolve(),
                initial=stale_ctrl,
                timeout=0.5,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )
            typed.append("Toggle Sidebar")
        self.assertEqual(typed, [])

        now[0] = 0.0

        def slow_focus_check():
            now[0] += 1.0
            return True

        slow_ctrl = _make_edit(slow_focus_check)
        with self.assertRaisesRegex(RuntimeError, "keyboard focus"):
            win_uia.focus_control(
                lambda: slow_ctrl,
                lambda _initial=None, **_kw: slow_ctrl,
                initial=slow_ctrl,
                timeout=0.5,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )
            typed.append("Toggle Sidebar")
        self.assertEqual(typed, [])

    def test_reclick_recovers_from_transient_uia_com_error(self):
        now = [0.0]
        focused = [False]
        stage = ["initial"]
        ctrl = _make_edit(lambda: focused[0])

        def flaky_click(_initial=None, **_kw):
            if stage[0] == "initial":
                stage[0] = "reclick_transient_error"
                return ctrl
            if stage[0] == "reclick_transient_error":
                stage[0] = "reclick_ok"
                raise _FakeComError(win_uia.TRANSIENT_UIA_HRESULT)
            focused[0] = True
            return ctrl

        def sleep(dt):
            now[0] += dt

        result = win_uia.focus_control(
            lambda: ctrl,
            flaky_click,
            initial=ctrl,
            timeout=2.0,
            retry_click_after=0.5,
            sleep=sleep,
            clock=lambda: now[0],
            com_error_type=_FakeComError,
        )
        self.assertIs(result, ctrl)
        self.assertTrue(focused[0])

    def test_slow_resolve_past_timeout_suppresses_click_and_text_for_initial_and_reclick(self):
        # Case 1: initial click's resolve_fn exceeds timeout -> 0 clicks, 0 text.
        now = [0.0]
        sent_clicks = []
        typed = []
        ctrl = _make_edit(lambda: True)

        def slow_initial_resolve():
            now[0] += 1.0
            return ctrl

        def sleep(dt):
            now[0] += dt

        with self.assertRaisesRegex(RuntimeError, "Timed out waiting to click"):
            win_uia.focus_control(
                slow_initial_resolve,
                lambda candidate_el=None, *, deadline=None, clock=None: win_uia.click_resolved_control(
                    slow_initial_resolve,
                    lambda _el: (10, 20),
                    lambda pt: sent_clicks.append(pt),
                    initial=candidate_el,
                    sleep=sleep,
                    clock=clock,
                    deadline=deadline,
                    com_error_type=_FakeComError,
                    action="text input",
                ),
                initial=None,
                timeout=0.5,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )
            typed.append("Toggle Sidebar")
        self.assertEqual(sent_clicks, [])
        self.assertEqual(typed, [])

        # Case 2: initial click succeeds unfocused, re-click's resolve_fn exceeds timeout -> no re-click, 0 text.
        now[0] = 0.0
        reclick_clicks = []
        unfocused_ctrl = _make_edit(lambda: False)

        def slow_reclick_resolve():
            now[0] += 1.0
            return ctrl

        with self.assertRaisesRegex(RuntimeError, "Timed out waiting to click"):
            win_uia.focus_control(
                slow_reclick_resolve,
                lambda candidate_el=None, *, deadline=None, clock=None: win_uia.click_resolved_control(
                    slow_reclick_resolve,
                    lambda _el: (10, 20),
                    lambda pt: reclick_clicks.append((candidate_el is None, pt)),
                    initial=candidate_el,
                    sleep=sleep,
                    clock=clock,
                    deadline=deadline,
                    com_error_type=_FakeComError,
                    action="text input",
                ),
                initial=unfocused_ctrl,
                timeout=0.8,
                retry_click_after=0.5,
                sleep=sleep,
                clock=lambda: now[0],
                com_error_type=_FakeComError,
            )
            typed.append("Toggle Sidebar")
        self.assertEqual(reclick_clicks, [(False, (10, 20))])
        self.assertEqual(typed, [])


if __name__ == "__main__":
    unittest.main()
