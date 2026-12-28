"""Unit tests for Crashpad annotation extraction and Windows open_settings scoping."""
import io
import json
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"
sys.path.insert(0, str(REAL_BROWSER_DIR))

import crash_artifacts


def _load_profiles():
    with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
        import profiles
        return profiles


def _build_synthetic_minidump(
    *,
    thread=5540,
    code=0x0517A7ED,
    simple_annotations=None,
    module_objects=None,
):
    buf = bytearray()

    def align4():
        while len(buf) % 4:
            buf.append(0)

    def append_utf8(text):
        align4()
        rva = len(buf)
        raw = text.encode("utf8")
        buf.extend(struct.pack("<I", len(raw)))
        buf.extend(raw)
        return rva

    # Header (24 bytes) + 2 stream directory entries (24 bytes)
    dir_rva = 24
    buf.extend(b"\x00" * (24 + 24))

    # Exception stream (kind = 6)
    exc_rva = len(buf)
    buf.extend(struct.pack("<3I", thread, 0, code))
    exc_len = len(buf) - exc_rva

    # Simple annotations dictionary
    sa_rva = sa_len = 0
    if simple_annotations:
        pairs = [(append_utf8(k), append_utf8(v)) for k, v in simple_annotations.items()]
        align4()
        sa_rva = len(buf)
        buf.extend(struct.pack("<I", len(pairs)))
        for k_rva, v_rva in pairs:
            buf.extend(struct.pack("<II", k_rva, v_rva))
        sa_len = len(buf) - sa_rva

    # Module annotation objects
    ml_rva = ml_len = 0
    if module_objects:
        objs = []
        for name, kind, value in module_objects:
            name_rva = append_utf8(name)
            val_rva = append_utf8(value) if isinstance(value, str) else append_utf8(value.decode("latin1"))
            objs.append((name_rva, kind, 0, val_rva))
        align4()
        ao_rva = len(buf)
        buf.extend(struct.pack("<I", len(objs)))
        for entry in objs:
            buf.extend(struct.pack("<IHHI", *entry))
        ao_len = len(buf) - ao_rva

        align4()
        mod_rva = len(buf)
        buf.extend(struct.pack("<7I", 1, 0, 0, 0, 0, ao_len, ao_rva))
        mod_len = len(buf) - mod_rva

        align4()
        ml_rva = len(buf)
        buf.extend(struct.pack("<I", 1))
        buf.extend(struct.pack("<3I", 0, mod_len, mod_rva))
        ml_len = len(buf) - ml_rva

    # MinidumpCrashpadInfo (52 bytes)
    align4()
    cp_rva = len(buf)
    buf.extend(struct.pack("<I", 1))  # version
    buf.extend(b"\x00" * 32)  # report_id + client_id
    buf.extend(struct.pack("<4I", sa_len, sa_rva, ml_len, ml_rva))
    cp_len = len(buf) - cp_rva

    # Fill header and stream directory
    struct.pack_into("<4s5I", buf, 0, b"MDMP", 0xA793, 2, dir_rva, 0, 1797554301)
    struct.pack_into("<3I", buf, dir_rva, 6, exc_len, exc_rva)
    struct.pack_into("<3I", buf, dir_rva + 12, crash_artifacts.CRASHPAD_INFO_STREAM, cp_len, cp_rva)
    return bytes(buf)


class CrashArtifactsTest(unittest.TestCase):
    def test_describe_extracts_allowlisted_crashpad_annotations(self):
        raw = _build_synthetic_minidump(
            simple_annotations={
                "prod": "Zan",
                "ver": "160.0.8195.19-devel",
                "variations": "ignored-field",
            },
            module_objects=[
                ("ptype", 1, "browser"),
                ("DumpWithoutCrashing-file", 1, r"ui\shell_dialogs\base_shell_dialog_win.cc"),
                ("DumpWithoutCrashing-line", 1, "77"),
                (
                    "Logging-DUMP_WILL_BE_CHECK_MESSAGE",
                    1,
                    "base_shell_dialog_win.cc:77: Check failed: !owner || owner == GetAncestor(owner, GA_ROOT). ",
                ),
                ("binary-blob", 2, "not-a-string"),
                ("unlisted-key", 1, "should-not-appear"),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            dump = Path(tmp) / "test.dmp"
            dump.write_bytes(raw)
            report = crash_artifacts.describe(dump)
        self.assertEqual(report["exception"], "0x0517a7ed")
        self.assertEqual(report["thread"], 5540)
        ann = report["annotations"]
        self.assertEqual(ann["prod"], "Zan")
        self.assertEqual(ann["ptype"], "browser")
        self.assertEqual(ann["DumpWithoutCrashing-file"], r"ui\shell_dialogs\base_shell_dialog_win.cc")
        self.assertEqual(ann["DumpWithoutCrashing-line"], "77")
        self.assertIn("GetAncestor(owner, GA_ROOT)", ann["Logging-DUMP_WILL_BE_CHECK_MESSAGE"])
        self.assertNotIn("variations", ann)
        self.assertNotIn("binary-blob", ann)
        self.assertNotIn("unlisted-key", ann)

    def test_collect_writes_summary_and_prints_annotations(self):
        raw = _build_synthetic_minidump(
            simple_annotations={"prod": "Zan"},
            module_objects=[
                ("ptype", 1, "browser"),
                ("DumpWithoutCrashing-file", 1, r"ui\shell_dialogs\base_shell_dialog_win.cc"),
                ("DumpWithoutCrashing-line", 1, "77"),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            fixture = Path(tmp) / "zan-layout-member-test"
            reports_dir = fixture / "Crashpad" / "reports"
            reports_dir.mkdir(parents=True)
            (reports_dir / "abc.dmp").write_bytes(raw)
            out = Path(tmp) / "out"
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                crash_artifacts.collect(fixture, out)
            summary = json.loads((out / fixture.name / "summary.json").read_text(encoding="utf8"))
            self.assertEqual(summary["reports"][0]["annotations"]["ptype"], "browser")
            printed = stdout.getvalue()
            self.assertIn("exception=0x0517a7ed", printed)
            self.assertIn("ptype=browser", printed)
            self.assertIn("DumpWithoutCrashing-line=77", printed)

    def test_log_fatal_check_message_is_kept_and_printed_as_one_line(self):
        check = "viz_process_transport_factory.cc:533: Check failed: context_provider. "
        stack = "\n#0 0x7ff6a1b2c3d4 (zan.dll+0x1c3d4)\n#1 0x7ff6a1b2c5e6 (zan.dll+0x1c5e6)"
        raw = _build_synthetic_minidump(
            module_objects=[
                ("Logging-FATAL_MILESTONE", 1, "159"),
                ("LOG_FATAL", 1, check + stack),
                ("LOG_FATAL_EXTRA", 1, "should-not-appear"),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            fixture = Path(tmp) / "zan-gpu-test"
            reports_dir = fixture / "Crashpad" / "reports"
            reports_dir.mkdir(parents=True)
            (reports_dir / "abc.dmp").write_bytes(raw)
            out = Path(tmp) / "out"
            stdout = io.StringIO()
            with redirect_stdout(stdout):
                crash_artifacts.collect(fixture, out)
            ann = json.loads((out / fixture.name / "summary.json").read_text(encoding="utf8"))["reports"][0]["annotations"]
        self.assertEqual(ann["LOG_FATAL"], (check + stack).strip())
        self.assertEqual(ann["Logging-FATAL_MILESTONE"], "159")
        self.assertNotIn("LOG_FATAL_EXTRA", ann)
        line = next(l for l in stdout.getvalue().splitlines() if "abc.dmp" in l)
        self.assertIn("LOG_FATAL=" + check.strip(), line)
        self.assertNotIn("#0", stdout.getvalue())

    def test_open_settings_scopes_windows_menu_item_and_invokes(self):
        profiles = _load_profiles()
        browser = object.__new__(profiles.Browser)
        browser.click = mock.Mock()
        browser._wait_for_settled_settings = mock.Mock()
        with mock.patch.object(profiles.sys, "platform", "win32"), \
                mock.patch.object(profiles.TRACE, "finish"):
            browser.open_settings()
        self.assertEqual(
            browser.click.call_args_list,
            [
                mock.call("Zan Menu", control_type="Button"),
                mock.call("Settings", control_type="MenuItem", invoke=True),
            ],
        )
        browser._wait_for_settled_settings.assert_called_once_with()

    def test_control_forwards_control_type_only_when_specified(self):
        profiles = _load_profiles()
        browser = object.__new__(profiles.Browser)
        browser.proc = mock.Mock()
        browser.desktop = mock.Mock()
        with mock.patch.object(profiles, "until", lambda _desc, fn, _proc: fn()):
            with mock.patch.object(profiles.sys, "platform", "win32"):
                browser.desktop.find.return_value = ["menu_item"]
                got = browser.control("Settings", control_type="MenuItem")
                self.assertEqual(got, "menu_item")
                browser.desktop.find.assert_called_once_with("Settings", control_type="MenuItem")
                browser.desktop.find.reset_mock()
                browser.desktop.find.return_value = ["btn"]
                got2 = browser.control("Create New")
                self.assertEqual(got2, "btn")
                browser.desktop.find.assert_called_once_with("Create New")
            browser.desktop.find.reset_mock()
            with mock.patch.object(profiles.sys, "platform", "darwin"):
                browser.desktop.find.return_value = ["ax_menu_item"]
                got = browser.control("Settings", control_type="MenuItem")
                self.assertEqual(got, "ax_menu_item")
                browser.desktop.find.assert_called_once_with("Settings", role="AXMenuItem")
                browser.desktop.find.reset_mock()
                browser.desktop.find.return_value = ["ax_btn"]
                got2 = browser.control("Create New")
                self.assertEqual(got2, "ax_btn")
                browser.desktop.find.assert_called_once_with("Create New")


if __name__ == "__main__":
    unittest.main()
