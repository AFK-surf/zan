"""Mock host, real JSONL and Crashpad files. No browser dependencies."""
from contextlib import redirect_stdout
import io
import json
import os
import runpy
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPTS = Path(__file__).resolve().parent / "real_browser"
sys.path.insert(0, str(SCRIPTS))
import crash_artifacts
import frame_intervals
import userdata


def drag(start, end):
    # Deliberately disjoint uptime and wall clocks.
    return (start, 10_000_000 + start), (end, 10_000_000 + end)


class DiagnosticsTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.logs = self.root / "Diagnostics/v1"
        self.logs.mkdir(parents=True)

    def rows(self, *rows, name="remote-0.jsonl"):
        (self.logs / name).write_text("".join(json.dumps(r) + "\n" for r in rows), encoding="utf8")

    def frames(self, *times):
        self.rows(*([1, 2, 0, seq, stamp] for seq, stamp in enumerate(times, 1)))

    def test_boundary_uses_native_clock_even_with_another_monotonic_origin(self):
        with patch.object(frame_intervals, "time") as clock:
            clock.clock_gettime_ns.return_value = 3000123456789
            clock.time_ns.return_value = 9876543210123
            self.assertEqual(frame_intervals.boundary(), (3000123456, 9876543210))
            clock.clock_gettime_ns.assert_called_once_with(clock.CLOCK_UPTIME_RAW)

    def test_ignore_idle_time_and_reconstruct_across_rollover(self):
        self.rows([1, 2, 0, 1, 10], [2, 2, 0, 2, 3000010], name="remote-6-previous.jsonl")
        self.rows([3, 2, 0, 3, 4000009], [4, 2, 0, 4, 6000000])
        frame_intervals.check(self.root, drag(3000000, 4100000))

    def test_stall_at_either_edge_or_in_the_middle(self):
        for times in ((1000001, 1100000), (100, 1000100), (10, 100000)):
            with self.subTest(times=times), self.assertRaisesRegex(AssertionError, "froze"):
                self.frames(*times)
                frame_intervals.check(self.root, drag(1, 1200000))

    def test_missing_incomplete_or_disordered_evidence(self):
        for times in ((), (100,), (100, 90)):
            with self.subTest(times=times), self.assertRaises(AssertionError):
                self.frames(*times)
                frame_intervals.check(self.root, drag(1, 1000))
        for row in ([1, 2, 0, 3, 200], [1, 3, 0, 2, 200], [1, 2, 0, True, 200]):
            self.rows([1, 2, 0, 1, 100], row)
            with self.assertRaises(AssertionError):
                frame_intervals.check(self.root, drag(1, 1000))

    def test_drag_overlap_including_late_report_and_truncated_timestamp(self):
        # UTC drag [10,500,000 .. 11,500,000] us. Late event starts exactly at release.
        for utc, us, fails in ((10499, 100000, False), (10500, 100000, True),
                               (10900, 150000, True), (11600, 100000, True),
                               (11600, 99999, False), (15000, 161268, False)):
            with self.subTest(utc=utc, us=us):
                self.rows([1, 2, 0, 1, 600000], [2, 2, 0, 2, 1400000], [utc, 1, 1, 3, us])
                if fails:
                    with self.assertRaisesRegex(AssertionError, "Slot starvation.*slots=3"):
                        frame_intervals.check(self.root, drag(500000, 1500000))
                else:
                    frame_intervals.check(self.root, drag(500000, 1500000))

    def test_one_second_and_same_surface_repeat_boundaries(self):
        self.rows([1, 2, 1, 3, 999999], [999, 3, 1, 3, 161268], [1002, 2, 1, 3, 100000])
        frame_intervals.check(self.root)
        self.rows([1, 1, 1, 3, 1000000])
        with self.assertRaisesRegex(AssertionError, "elapsed_us=1000000"):
            frame_intervals.check(self.root)
        self.rows([1001, 2, 1, 3, 150000])
        self.rows([1, 2, 1, 3, 120000], name="remote-6-previous.jsonl")
        with self.assertRaisesRegex(AssertionError, "elapsed_us=150000"):
            frame_intervals.check(self.root)

    def test_encode_image_and_both_rebind_paths_always_fail(self):
        for kind, name in ((2, "encode_failed"), (3, "image_failed"), (4, "resize_failed"),
                           (5, "restart_failed")):
            with self.subTest(kind=kind), self.assertRaisesRegex(AssertionError, name):
                self.rows([1, 0 if kind == 5 else 2, kind, 4, 0])
                frame_intervals.check(self.root)

    def test_summary_precedes_failure_and_includes_all_events(self):
        self.rows([10002, 2, 1, 3, 100000], [10003, 2, 2, 4, 0],
                  [10004, 2, 0, 1, 5000], [10005, 2, 0, 2, 300000])
        out = io.StringIO()
        with redirect_stdout(out), self.assertRaisesRegex(AssertionError, "encode_failed"):
            frame_intervals.check(self.root, drag(1000, 400000))
        self.assertIn("max_gap_us=295000", out.getvalue())
        self.assertIn("events=2", out.getvalue())
        self.assertIn("Slot starvation at 10002", out.getvalue())
        self.assertIn("encode_failed at 10003", out.getvalue())
        self.assertIn("'during_drag': 1", out.getvalue())
        self.assertIn("'encode_failed': 1", out.getvalue())

    def test_trace_requires_drag_boundaries(self):
        with self.assertRaisesRegex(AssertionError, "Missing sidebar drag"):
            frame_intervals.check(self.root, require_drag=True)

    def test_failed_member_keeps_only_crashpad_before_removal(self):
        env = {"RUNNER_TEMP": str(self.root), "ZAN_CAPTURE_CRASHPAD": "true"}
        dump = struct.pack("<4s7I", b"MDMP", 0, 1, 32, 0, 123, 0, 0)
        dump += struct.pack("<6I", 6, 12, 44, 42, 0, 0xc0000005)
        with patch.dict(os.environ, env), self.assertRaisesRegex(ValueError, "member failed"):
            with userdata.scratch("zan-layout-member-") as fixture:
                reports = fixture / "Crashpad/reports"
                reports.mkdir(parents=True)
                (reports / "a.dmp").write_bytes(dump)
                (reports / "settings.dat").write_text("private")
                foreign = fixture / "unrelated.dmp"
                foreign.write_bytes(b"outside")
                if os.name != "nt":
                    (reports / "link.dmp").symlink_to(foreign)
                raise ValueError("member failed")
        self.assertFalse(fixture.exists())
        dest = self.root / "zan-crashes" / fixture.name
        self.assertEqual(sorted(p.name for p in dest.iterdir()), ["0-a.dmp", "summary.json"])
        self.assertEqual((dest / "0-a.dmp").read_bytes(), dump)
        report, = json.loads((dest / "summary.json").read_text())["reports"]
        self.assertEqual((report["thread"], report["exception"]), (42, "0xc0000005"))

    def test_timeout_and_nested_sidebar_profile(self):
        fixture = self.root / "zan-fixtures/zan-sidebar-123"
        db = fixture / "user-data/Crashpad"
        for folder in ("pending", "reports"):
            (db / folder).mkdir(parents=True)
            (db / folder / "a.dmp").write_bytes(b"MDMP")
        env = dict(os.environ, RUNNER_TEMP=str(self.root), SUITE="profiles",
                   GITHUB_RUN_ID="1", GITHUB_RUN_ATTEMPT="2", GITHUB_SHA="abc")
        subprocess.run([sys.executable, str(SCRIPTS / "crash_artifacts.py")], env=env, check=True)
        output = self.root / "zan-crashes"
        self.assertEqual(json.loads((output / "desktop.json").read_text())["dumps"], 2)
        summary = json.loads((output / fixture.name / "summary.json").read_text())
        self.assertTrue(all("incomplete" in r["status"] for r in summary["reports"]))

    def test_timeout_scan_preserves_summary_after_partial_cleanup(self):
        fixture = self.root / "zan-fixtures/zan-layout-member-123"
        reports = fixture / "Crashpad/reports"
        reports.mkdir(parents=True)
        dump = reports / "crash.dmp"
        dump.write_bytes(b"MDMP")
        (fixture / "LOCK").touch()
        output = self.root / "zan-crashes"
        crash_artifacts.collect(fixture, output)
        summary = output / fixture.name / "summary.json"
        saved = summary.read_bytes()
        self.assertEqual(len(json.loads(saved)["reports"]), 1)
        dump.unlink()
        env = dict(os.environ, RUNNER_TEMP=str(self.root), SUITE="layout",
                   GITHUB_RUN_ID="1", GITHUB_RUN_ATTEMPT="2", GITHUB_SHA="abc")
        subprocess.run([sys.executable, str(SCRIPTS / "crash_artifacts.py")], env=env, check=True)
        self.assertEqual(summary.read_bytes(), saved)
        self.assertEqual(json.loads((output / "desktop.json").read_text())["dumps"], 1)

    def test_node_probe_preserves_dump_and_fails(self):
        profile = self.root / "zan-native-e2e-123/user-data"
        db = profile / "Crashpad/reports"
        db.mkdir(parents=True)
        (db / "last.dmp").write_bytes(b"MDMP")
        script = str(SCRIPTS / "crashpad.py")
        with patch.dict(os.environ, RUNNER_TEMP=str(self.root), ZAN_CAPTURE_CRASHPAD="true"), \
                patch.dict(sys.modules, psutil=object()), patch.object(sys, "argv", [script, str(profile)]), \
                self.assertRaisesRegex(RuntimeError, "Crash dumps in isolated profile"):
            runpy.run_path(script, run_name="__main__")
        self.assertEqual((self.root / "zan-crashes/zan-native-e2e-123/0-last.dmp").read_bytes(), b"MDMP")

    def test_success_does_no_collection(self):
        with patch.dict(os.environ, RUNNER_TEMP=str(self.root), ZAN_CAPTURE_CRASHPAD="true"):
            with userdata.scratch("zan-profiles-") as fixture:
                self.assertTrue(fixture.is_dir())
        self.assertFalse(fixture.exists())
        self.assertFalse((self.root / "zan-crashes").exists())


if __name__ == "__main__":
    unittest.main()
