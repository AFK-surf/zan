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


if __name__ == "__main__":
    unittest.main()
