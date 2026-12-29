"""Offline unit tests for atc_routing seeding and cleanup invariants."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

_REAL_BROWSER_DIR = str(Path(__file__).resolve().parent)
if _REAL_BROWSER_DIR not in sys.path:
    sys.path.insert(0, _REAL_BROWSER_DIR)

import atc_routing  # noqa: E402


class _FakeProc:
    def __init__(self, *, exit_on_quit=True, returncode=0):
        self.pid = 42424
        self.exit_on_quit = exit_on_quit
        self.returncode = None
        self._final_rc = returncode
        self.killed = False
        self.waited = False

    def poll(self):
        return self.returncode

    def mark_exited(self):
        self.returncode = self._final_rc

    def kill(self):
        self.killed = True
        self.returncode = -9

    def wait(self, timeout=None):
        self.waited = True
        return self.returncode


class AtcRoutingTest(unittest.TestCase):
    def test_seed_atc_profile_writes_valid_spaces_and_rule(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            out = atc_routing.seed_atc_profile(profile)
            self.assertEqual(out, profile / "Zan" / "global.json")
            data = json.loads(out.read_text(encoding="utf-8"))
            self.assertEqual(
                [(s["id"], s["name"], s["profileId"]) for s in data["spaces"]],
                [
                    ("s-default", "DefaultSpace", "Default"),
                    ("s-work", "WorkSpace", "Default"),
                ],
            )
            self.assertEqual(len(data["atcRules"]), 1)
            rule = data["atcRules"][0]
            self.assertTrue(rule["enabled"])
            self.assertEqual(rule["targetSpaceId"], "s-work")
            self.assertEqual(rule["matchType"], "contains")
            self.assertEqual(rule["pattern"], "/atc-work")

    def test_run_atc_routing_cleanup_passes_handler_and_profile_on_success_and_exception(self):
        for should_fail in (False, True):
            proc = _FakeProc()
            handler_sentinel = object()
            wind_down_calls = []
            no_dumps_calls = []
            state = {"routed": False}

            class _FakeDesktop:
                def __init__(self, pid):
                    self.pid = pid

                def quit_browser(self):
                    proc.mark_exited()

            def _dispatch(exe, profile, url):
                if should_fail:
                    raise RuntimeError("injected dispatch failure")
                state["routed"] = True

            def _control_present(desktop, label, control_type):
                if label == "Address Bar":
                    return True
                if not state["routed"]:
                    return label == "Hide Pinned Tabs of DefaultSpace"
                return label in ("Hide Pinned Tabs of WorkSpace", atc_routing.ATC_TARGET_TITLE)

            def _wait(desc, observe, p=None, seconds=15):
                val = observe()
                if not val:
                    raise RuntimeError(f"Timed out waiting for {desc}")
                return val

            deps = {
                "DesktopInput": _FakeDesktop,
                "environment": lambda profile: {},
                "verify_handler": lambda pid, profile: handler_sentinel,
                "wind_down": lambda h, prof: wind_down_calls.append((h, prof)),
                "no_dumps": lambda prof: no_dumps_calls.append(prof),
                "Popen": lambda args, env=None: proc,
                "dispatch_external_url": _dispatch,
                "control_present": _control_present,
            }

            if should_fail:
                with self.assertRaisesRegex(RuntimeError, "injected dispatch failure"):
                    atc_routing.run_atc_routing(
                        Path("/fake/chrome"),
                        None,
                        _wait,
                        "http://127.0.0.1:9999/",
                        platform="win32",
                        _deps=deps,
                    )
                # Original exception preserved, browser process forcibly reaped, wind_down got (handler, profile).
                self.assertTrue(proc.killed)
                self.assertTrue(proc.waited)
            else:
                outcome = atc_routing.run_atc_routing(
                    Path("/fake/chrome"),
                    None,
                    _wait,
                    "http://127.0.0.1:9999/",
                    platform="win32",
                    _deps=deps,
                )
                self.assertEqual(outcome, "passed")
                self.assertFalse(proc.killed)

            self.assertEqual(len(wind_down_calls), 1)
            self.assertIs(wind_down_calls[0][0], handler_sentinel)
            self.assertIsInstance(wind_down_calls[0][1], Path)
            self.assertEqual(len(no_dumps_calls), 1)
            self.assertEqual(no_dumps_calls[0], wind_down_calls[0][1])


if __name__ == "__main__":
    unittest.main()
