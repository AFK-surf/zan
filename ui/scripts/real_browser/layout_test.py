"""Offline unit tests for layout.probe_target launch-title race handling."""
from pathlib import Path
import sys
import unittest

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

import layout  # noqa: E402


class _FakeProc:
    def __init__(self, returncode=None):
        self.returncode = returncode

    def poll(self):
        return self.returncode


class _FakeBrowser:
    def __init__(self, responses, *, title="Origin", proc=None):
        self.launch_title = title
        self.proc = _FakeProc() if proc is None else proc
        self._responses = list(responses)

    def cdp(self, method, **params):
        if method != "Target.getTargets":
            raise AssertionError(f"Unexpected CDP method: {method}")
        if not self._responses:
            return {"targetInfos": []}
        response = self._responses.pop(0) if len(self._responses) > 1 else self._responses[0]
        if callable(response):
            return response()
        return {"targetInfos": response}


def _fake_clock(*, overshoot=0.0):
    now = [0.0]

    def clock():
        return now[0]

    def sleep(dt):
        now[0] += dt + overshoot

    return clock, sleep


def _forbid_sleep(dt):
    raise AssertionError(f"Unexpected sleep({dt})")


def _forbid_cdp():
    raise AssertionError("Unexpected live Target.getTargets poll")


class ProbeTargetTest(unittest.TestCase):
    def test_waits_for_title_commit_after_transient_untitled(self):
        expected_url = layout.probe_url("Origin")
        browser = _FakeBrowser([
            [{"type": "page", "title": "Untitled", "url": "about:blank", "targetId": "t1"}],
            [{"type": "page", "title": "Untitled", "url": expected_url, "targetId": "t1"}],
            [{"type": "page", "title": "Origin", "url": expected_url, "targetId": "t1"}],
        ])
        clock, sleep = _fake_clock()

        target_id = layout.probe_target(browser, timeout=1.0, clock=clock, sleep=sleep)

        self.assertEqual(target_id, "t1")

    def test_times_out_when_launch_page_never_appears(self):
        browser = _FakeBrowser([
            [{"type": "page", "title": "Untitled", "url": "about:blank", "targetId": "t1"}],
        ])
        clock, sleep = _fake_clock()

        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 0"):
            layout.probe_target(browser, timeout=0.1, clock=clock, sleep=sleep)

    def test_fails_immediately_when_multiple_launch_pages_match(self):
        expected_url = layout.probe_url("Origin")
        browser = _FakeBrowser([
            [
                {"type": "page", "title": "Origin", "url": expected_url, "targetId": "t1"},
                {"type": "page", "title": "Origin", "url": expected_url, "targetId": "t2"},
            ],
            [{"type": "page", "title": "Origin", "url": expected_url, "targetId": "t1"}],
        ])
        clock, sleep = _fake_clock()

        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 2"):
            layout.probe_target(browser, timeout=5.0, clock=clock, sleep=sleep)

    def test_fails_immediately_on_launch_url_mismatch(self):
        expected_url = layout.probe_url("Origin")
        browser = _FakeBrowser([
            [{"type": "page", "title": "Origin", "url": "https://example.com/", "targetId": "t1"}],
            [{"type": "page", "title": "Origin", "url": expected_url, "targetId": "t1"}],
        ])
        clock, sleep = _fake_clock()

        with self.assertRaisesRegex(AssertionError, r"Wrong launch URL for 'Origin': https://example\.com/"):
            layout.probe_target(browser, timeout=5.0, clock=clock, sleep=sleep)

    def test_explicit_targets_checks_synchronously_without_polling(self):
        expected_url = layout.probe_url("Origin")
        browser = _FakeBrowser([_forbid_cdp])
        clock, _ = _fake_clock()

        good = [{"type": "page", "title": "Origin", "url": expected_url, "targetId": "t-explicit"}]
        self.assertEqual(
            layout.probe_target(browser, targets=good, timeout=5.0, clock=clock, sleep=_forbid_sleep),
            "t-explicit",
        )
        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 0"):
            layout.probe_target(browser, targets=[], timeout=5.0, clock=clock, sleep=_forbid_sleep)
        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 2"):
            layout.probe_target(browser, targets=[good[0], good[0]], timeout=5.0, clock=clock, sleep=_forbid_sleep)
        with self.assertRaisesRegex(AssertionError, r"Wrong launch URL for 'Origin': about:blank"):
            layout.probe_target(
                browser,
                targets=[{"type": "page", "title": "Origin", "url": "about:blank", "targetId": "t-bad"}],
                timeout=5.0,
                clock=clock,
                sleep=_forbid_sleep,
            )

    def test_fails_immediately_when_browser_process_exited(self):
        exited = _FakeProc(returncode=137)
        browser = _FakeBrowser([_forbid_cdp], proc=exited)
        clock, _ = _fake_clock()

        with self.assertRaisesRegex(RuntimeError, r"Browser exited \(137\) waiting for launch page 'Origin'"):
            layout.probe_target(browser, timeout=5.0, clock=clock, sleep=_forbid_sleep)

    def test_fails_when_browser_exits_mid_wait_at_deadline(self):
        proc = _FakeProc(returncode=None)

        def crash_on_poll():
            proc.returncode = -11
            return {"targetInfos": []}

        browser = _FakeBrowser([crash_on_poll], proc=proc)
        clock, _ = _fake_clock()

        with self.assertRaisesRegex(RuntimeError, r"Browser exited \(-11\) waiting for launch page 'Origin'"):
            layout.probe_target(browser, timeout=0.0, clock=clock, sleep=_forbid_sleep)

    def test_fails_when_browser_exits_before_matching_cdp_return(self):
        expected_url = layout.probe_url("Origin")
        proc = _FakeProc(returncode=None)

        def exit_with_matching_page():
            proc.returncode = 23
            return {
                "targetInfos": [
                    {"type": "page", "title": "Origin", "url": expected_url, "targetId": "t-exit"},
                ],
            }

        browser = _FakeBrowser([exit_with_matching_page], proc=proc)
        clock, _ = _fake_clock()

        with self.assertRaisesRegex(RuntimeError, r"Browser exited \(23\) waiting for launch page 'Origin'"):
            layout.probe_target(browser, timeout=5.0, clock=clock, sleep=_forbid_sleep)

    def test_zero_timeout_probes_once_without_sleeping(self):
        expected_url = layout.probe_url("Origin")
        clock, _ = _fake_clock()

        ready = _FakeBrowser([
            [{"type": "page", "title": "Origin", "url": expected_url, "targetId": "t-now"}],
        ])
        self.assertEqual(
            layout.probe_target(ready, timeout=0.0, clock=clock, sleep=_forbid_sleep),
            "t-now",
        )

        not_ready = _FakeBrowser([
            [{"type": "page", "title": "Untitled", "url": "about:blank", "targetId": "t-now"}],
        ])
        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 0"):
            layout.probe_target(not_ready, timeout=0.0, clock=clock, sleep=_forbid_sleep)

    def test_late_wakeup_past_deadline_does_not_issue_extra_cdp_poll(self):
        browser = _FakeBrowser([
            [{"type": "page", "title": "Untitled", "url": "about:blank", "targetId": "t1"}],
            _forbid_cdp,
        ])
        clock, sleep = _fake_clock(overshoot=0.5)

        with self.assertRaisesRegex(AssertionError, r"Expected one launch page for 'Origin', found 0"):
            layout.probe_target(browser, timeout=0.1, clock=clock, sleep=sleep)


class _WinBatchDesktop:
    def __init__(self, snapshots, *, views_visible=False):
        self._snapshots = list(snapshots)
        self._views_visible = views_visible

    def _current(self):
        if not self._snapshots:
            return {}
        return self._snapshots.pop(0) if len(self._snapshots) > 1 else self._snapshots[0]

    def find_many(self, specs):
        snap = self._current()
        return {spec: list(snap.get(spec, ())) for spec in specs}

    def views_address_visible(self):
        return self._views_visible


class _MacBatchDesktop:
    """Mirrors mac.DesktopInput: provides find_many (matching role/title only) without views_address_visible,
    so native_toolbar must rely on native_address_visible() to enforce AXHidden and AXSize."""

    def __init__(self, *, address_bar_host=True, toolbar_hidden=False, toolbar_size=(100, 25)):
        self._address_bar_host = address_bar_host
        self._toolbar_hidden = toolbar_hidden
        self._toolbar_size = toolbar_size

    def find_many(self, specs):
        out = {spec: [] for spec in specs}
        if ("Top Address Toolbar", "AXToolbar") in out:
            out[("Top Address Toolbar", "AXToolbar")] = ["ax-toolbar"]
        if self._address_bar_host and ("Address Bar Host", None) in out:
            out[("Address Bar Host", None)] = ["ax-host"]
        return out

    def find(self, label, **kwargs):
        if label == "Address Bar Host" and self._address_bar_host:
            return ["ax-host"]
        return []

    def native_address_visible(self):
        w, h = self._toolbar_size
        return (not self._toolbar_hidden) and w > 0 and h > 0


class _LayoutBrowser:
    def __init__(self, desktop):
        self.desktop = desktop
        self.proc = _FakeProc()

    def click(self, label, **kwargs):
        pass


def _step_until(max_iters=10):
    def _until(description, observe, proc=None, seconds=15):
        for _ in range(max_iters):
            val = observe()
            if val:
                return val
        raise RuntimeError(f"Timed out waiting for {description}")
    return _until


def _run_native_toolbar(browser, shown, *, max_iters=10):
    orig_wait = layout.wait_stable
    try:
        def immediate_wait(_browser, _until, description, observe, *, settle=.5):
            return _step_until(max_iters=max_iters)(description, observe)
        layout.wait_stable = immediate_wait
        layout.native_toolbar(browser, _step_until(max_iters=max_iters), shown)
    finally:
        layout.wait_stable = orig_wait


class LayoutSwitchAndToolbarTest(unittest.TestCase):
    def test_switch_value_rejects_ambiguous_snapshot_and_waits_for_unique_match(self):
        switch_type = "AXCheckBox" if sys.platform == "darwin" else "Button"
        shown = (layout.TOOLBAR + "Shown", switch_type)
        hidden = (layout.TOOLBAR + "Hidden", switch_type)
        desktop = _WinBatchDesktop([
            {shown: ["a"], hidden: ["b"]},  # ambiguous: must keep waiting
            {shown: ["a"]},                 # wrong value when expected=False
            {hidden: ["b"]},                # unique expected match
        ])
        browser = _LayoutBrowser(desktop)

        actual = layout.switch_value(
            browser, _step_until(), layout.TOOLBAR, "Shown", "Hidden", expected=False
        )

        self.assertFalse(actual)

    def test_native_toolbar_hidden_rejects_persistent_invalid_states(self):
        tb_type = "AXToolbar" if sys.platform == "darwin" else "ToolBar"
        close_key = ("Close Settings", None)
        host_key = ("Address Bar Host", None)
        tb_key = ("Top Address Toolbar", tb_type)

        invalid_cases = (
            ("Settings still open", {close_key: ["c"], host_key: ["h"]}, False),
            ("Address Bar Host missing", {}, False),
            ("Invar Top Address Toolbar visible", {host_key: ["h"], tb_key: ["t"]}, False),
            ("Views native address bar visible", {host_key: ["h"]}, True),
        )
        for label, snap, views_visible in invalid_cases:
            with self.subTest(label):
                browser = _LayoutBrowser(_WinBatchDesktop([snap], views_visible=views_visible))
                with self.assertRaisesRegex(RuntimeError, r"native top address toolbar visible=False"):
                    _run_native_toolbar(browser, False, max_iters=3)

        # Clean hidden state succeeds.
        clean = _LayoutBrowser(_WinBatchDesktop([{host_key: ["h"]}], views_visible=False))
        _run_native_toolbar(clean, False, max_iters=3)

    def test_native_toolbar_macos_hidden_or_zero_width_toolbar_rejected_as_visible(self):
        from unittest import mock

        for label, hidden, size in (
            ("AXHidden=True 100x25", True, (100, 25)),
            ("AXHidden=False 0x25", False, (0, 25)),
        ):
            with self.subTest(label), mock.patch.object(sys, "platform", "darwin"):
                desktop = _MacBatchDesktop(toolbar_hidden=hidden, toolbar_size=size)
                browser = _LayoutBrowser(desktop)
                with self.assertRaisesRegex(RuntimeError, r"native top address toolbar visible=True"):
                    _run_native_toolbar(browser, True, max_iters=3)
                _run_native_toolbar(browser, False, max_iters=3)

    def test_wait_for_settled_settings_rejects_duplicate_filter_outside_settings_panel(self):
        import types
        from unittest import mock

        class _Rect:
            def __init__(self, left, top, right, bottom):
                self.left, self.top, self.right, self.bottom = left, top, right, bottom

        class _Node:
            def __init__(self, rect):
                self._rect = rect

            def rectangle(self):
                return self._rect

        panel = _Node(_Rect(100, 100, 800, 600))
        inside_filter = _Node(_Rect(120, 120, 400, 150))
        outside_filter = _Node(_Rect(10, 10, 90, 40))

        desktop = _WinBatchDesktop([
            {
                ("Settings", "Window"): [panel],
                ("Filter Settings", "Edit"): [inside_filter, outside_filter],
            }
        ])

        optional_stubs = {}
        for mod_name in ("websocket", "psutil"):
            if mod_name not in sys.modules:
                optional_stubs[mod_name] = types.ModuleType(mod_name)
        with mock.patch.dict(sys.modules, optional_stubs):
            import profiles

            browser = profiles.Browser(_FakeProc(), Path("."), None, desktop, "Probe")
            with mock.patch.object(sys, "platform", "win32"):
                with self.assertRaisesRegex(RuntimeError, r"Ambiguous visible native control: Filter Settings"):
                    browser._wait_for_settled_settings()

    def test_stored_spaces_handles_install_sync_only_global_json(self):
        import json
        import tempfile
        import types
        from unittest import mock

        optional_stubs = {}
        for mod_name in ("websocket", "psutil"):
            if mod_name not in sys.modules:
                optional_stubs[mod_name] = types.ModuleType(mod_name)
        with mock.patch.dict(sys.modules, optional_stubs):
            import profiles

            with tempfile.TemporaryDirectory() as tmp:
                profile = Path(tmp)
                browser = types.SimpleNamespace(profile=profile)
                global_json = profile / "Zan" / "global.json"
                global_json.parent.mkdir(parents=True)
                global_json.write_text(
                    json.dumps({"installSync": {"migrated": True, "featureEnabled": False}}),
                    encoding="utf-8",
                )
                self.assertEqual(profiles.stored_spaces(browser), {})

                global_json.write_text(json.dumps({"spaces": None}), encoding="utf-8")
                self.assertEqual(profiles.stored_spaces(browser), {})

                global_json.write_text(
                    json.dumps({
                        "spaces": [
                            {"id": "s1", "name": "Work"},
                            {"id": []},
                            {"id": {}},
                            {"id": ""},
                            "not-a-dict",
                        ]
                    }),
                    encoding="utf-8",
                )
                self.assertEqual(
                    profiles.stored_spaces(browser),
                    {"s1": {"id": "s1", "name": "Work"}},
                )


if __name__ == "__main__":
    unittest.main()
