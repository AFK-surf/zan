"""Mock host tests for exact fixture, origin, phase and request order."""
from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

from runtime_inventory import ActionTrace, TABLE, check_debt, check_receipts, check_tree, direct_methods, table


class ReceiptsTest(unittest.TestCase):
    def test_frozen_gaps_and_unique_cases(self):
        rows = TABLE.read_text(encoding="utf8").splitlines()
        reviewed = table(rows)
        check_debt(reviewed, reviewed)
        for old, new in [("gap:historical", "exempt:changed"), ("setTabMuted", "setTabMuted,toggleSidebar"),
                         ("case_create", "gap:historical")]:
            with self.subTest(old=old), self.assertRaises(ValueError):
                check_debt(table([line.replace(old, new) for line in rows]), reviewed)
        with self.assertRaises(ValueError):
            table([line.replace("case_create", "case_delete") for line in rows])
        with self.assertRaises(ValueError):
            table(["case_a\tunknown\tButton/Test\t0\tactivate\texecuteCommand"])
        with self.assertRaises(ValueError):
            check_receipts(reviewed, set())
        with self.assertRaises(ValueError):
            check_tree([], reviewed)

    def test_receipts_by_platform(self):
        rows = TABLE.read_text(encoding="utf8").splitlines()
        reviewed = table([
            "case_app_menu_new_tab\tapp-menu\tMenuItem/Open a New Tab\t0\tactivate\topenCommandOverlay"
            if line == "gap:historical\tapp-menu\tMenuItem/Open a New Tab\t0\tactivate\topenCommandOverlay"
            else line
            for line in rows
        ])
        everything = {(case, *key, methods) for key, (case, methods) in reviewed.items() if case.startswith("case_")}
        menu = {r for r in everything if r[1] == "app-menu"}
        self.assertIn("case_app_menu_new_tab", {r[0] for r in menu})
        # Windows shows the Zan Menu: its case must be observed there.
        check_receipts(reviewed, everything, platform="win32")
        with self.assertRaises(ValueError):
            check_receipts(reviewed, everything - menu, platform="win32")
        # macOS has no Zan Menu: its case is neither expected nor accepted there.
        check_receipts(reviewed, everything - menu, platform="darwin")
        with self.assertRaises(ValueError):
            check_receipts(reviewed, everything, platform="darwin")
        # With no platform every case is expected (as before).
        check_receipts(reviewed, everything)
        with self.assertRaises(ValueError):
            check_receipts(reviewed, everything - menu)

    def test_late_direct_write_before_next_input_and_at_shutdown(self):
        for last in (False, True):
            with self.subTest(last=last), TemporaryDirectory() as profile:
                browser = SimpleNamespace(profile=Path(profile), proc=None)
                path = browser.profile / "native-actions.tsv"
                trace = ActionTrace()
                trace.reviewed = table(["case_one\tsidebar\tButton/Reload\t0\tactivate\texecuteCommand"])
                def click():
                    return trace.input(browser, "case_one", "sidebar", "Button", "Reload",
                                       lambda _, read, proc: self.assertTrue(read()))
                path.write_bytes(b"sidebar\tdirect\tpriorInput\n")
                with click():
                    with path.open("ab") as stream:
                        stream.write(b"sidebar\tdirect\texecuteCommand\n")
                self.assertFalse(trace.observed)
                with path.open("ab") as stream:
                    stream.write(b"sidebar\tdirect\ttoggleSidebar\n")
                with self.assertRaisesRegex(AssertionError, "toggleSidebar"):
                    if last:
                        trace.check_complete()
                    else:
                        with click():
                            self.fail("Second input ran before checking the previous one")

    def test_transient_plumbing_is_no_action(self):
        rows = ["sidebar\tdirect\tsetSidebarTransientOpen", "sidebar\tdirect\topenCommandOverlay",
                "sidebar\tdirect\tsetSidebarTransientOpen"]
        self.assertEqual(direct_methods(rows, "sidebar"), ["openCommandOverlay"])
        self.assertEqual(direct_methods(rows + ["sidebar\tdirect\ttoggleSidebar"], "sidebar"),
                         ["openCommandOverlay", "toggleSidebar"])
        self.assertEqual(
            direct_methods(
                ["overlay\tdirect\texecuteCommand", "overlay\tdirect\toverlayClose",
                 "overlay\tdirect\toverlayGlassRegion"],
                "overlay",
            ),
            ["executeCommand", "overlayClose"],
        )
        state, label = "app-menu", "Open a New Tab"
        for extra, ok in (("", True), ("toggleSidebar", False)):
            with self.subTest(extra=extra), TemporaryDirectory() as profile:
                browser = SimpleNamespace(profile=Path(profile), proc=None)
                path = browser.profile / "native-actions.tsv"
                trace = ActionTrace()
                trace.reviewed = table([f"case_one\t{state}\tMenuItem/{label}\t0\tactivate\topenCommandOverlay"])

                def wait(description, observe, proc):
                    if not observe():
                        raise TimeoutError(description)

                def press():
                    with trace.input(browser, "case_one", state, "MenuItem", label, wait):
                        with path.open("a", encoding="utf8") as stream:
                            # (the menu closing as its row is pressed: the host told before and after the action)
                            stream.write("sidebar\tdirect\tsetSidebarTransientOpen\n")
                            stream.write("sidebar\tdirect\topenCommandOverlay\n")
                            stream.write("sidebar\tdirect\tsetSidebarTransientOpen\n")
                            if extra:
                                stream.write(f"sidebar\tdirect\t{extra}\n")
                    trace.finish()

                if ok:
                    press()
                    self.assertEqual(len(trace.observed), 1)
                else:
                    with self.assertRaisesRegex(AssertionError, extra):
                        press()

        for extra, ok in (("", True), ("createTab", False)):
            with self.subTest(overlay_extra=extra), TemporaryDirectory() as profile:
                browser = SimpleNamespace(profile=Path(profile), proc=None)
                path = browser.profile / "native-actions.tsv"
                trace = ActionTrace()
                trace.reviewed = table(
                    ["case_hist\tsettings-chromium\tButton/Open History\t0\tactivate\texecuteCommand,overlayClose"]
                )

                def wait(description, observe, proc):
                    if not observe():
                        raise TimeoutError(description)

                def press():
                    with trace.input(browser, "case_hist", "settings-chromium", "Button", "Open History", wait):
                        with path.open("a", encoding="utf8") as stream:
                            stream.write("overlay\tdirect\texecuteCommand\n")
                            stream.write("overlay\tdirect\toverlayClose\n")
                            stream.write("overlay\tdirect\toverlayGlassRegion\n")
                            if extra:
                                stream.write(f"overlay\tdirect\t{extra}\n")
                    trace.finish()

                if ok:
                    press()
                    self.assertEqual(len(trace.observed), 1)
                else:
                    with self.assertRaisesRegex(AssertionError, extra):
                        press()

    def test_toast_dispatch_changes(self):
        for methods in ("openDownloads", "toastAction,toastAction"):
            with self.subTest(methods=methods), self.assertRaises(ValueError):
                check_tree(["ZAN_ENTRY\ttoast\tButton/Switch to tab\t0\tactivate\t" + methods],
                           {key: row for key, row in table(TABLE.read_text(encoding="utf8").splitlines()).items()
                            if key[0] == "toast"})

    def test_actual_trace_reader(self):
        for state, origin, label, methods in [
            ("page-menu", "context_menu", "Inspect", "pageMenuActivate"),
            ("toast", "toast", "Switch to tab", "toastAction"),
            ("sidebar", "sidebar", "Reload", "executeCommand"),
            ("settings-create", "overlay", "Close Settings", "overlayClose"),
            ("settings-profiles", "overlay", "Open History", "executeCommand,overlayClose"),
            ("new-tab-page", "ntp", "Sibling", "activateTab"),
        ]:
            with self.subTest(state=state, label=label), TemporaryDirectory() as profile:
                browser = SimpleNamespace(profile=Path(profile), proc=None)
                path = browser.profile / "native-actions.tsv"
                trace = ActionTrace()
                trace.reviewed = table([f"case_one\t{state}\tButton/{label}\t0\tactivate\t{methods}"])

                def wait(description, observe, proc):
                    if not observe():
                        raise TimeoutError(description)

                def exercise(surface, phase, commands):
                    with trace.input(browser, "case_one", state, "Button", label, wait):
                        with path.open("a", encoding="utf8") as stream:
                            for command in commands.split(","):
                                stream.write(f"{surface}\t{phase}\t{command}\n")

                with self.assertRaises(TimeoutError):
                    exercise("sidebar" if origin != "sidebar" else "overlay", "direct", methods)
                with self.assertRaises(TimeoutError):
                    exercise(origin, "reply", methods)
                with self.assertRaises(AssertionError):
                    exercise(origin, "direct", methods + ",extra")
                if "," in methods:
                    with self.assertRaises(AssertionError):
                        exercise(origin, "direct", "overlayClose,executeCommand")
                self.assertFalse(trace.observed)
                exercise(origin, "direct", methods)
                self.assertFalse(trace.observed)
                trace.check_complete()
                with self.assertRaises(AssertionError):
                    exercise(origin, "direct", methods)

    def test_enter_in_a_name_field(self):
        with TemporaryDirectory() as profile:
            browser = SimpleNamespace(profile=Path(profile), proc=None)
            path = browser.profile / "native-actions.tsv"
            trace = ActionTrace()
            trace.reviewed = table(TABLE.read_text(encoding="utf8").splitlines())
            label = "New Profile Name"
            self.assertEqual(trace.role("case_create", "settings-create", label, "enter"), "TextField")
            with self.assertRaises(ValueError):
                trace.role("case_create", "settings-create", label)
            trace.reviewed = {key: row for key, row in trace.reviewed.items() if row[0] == "case_create"}
            with trace.input(browser, "case_create", "settings-create", "TextField", label,
                             lambda _, read, proc: self.assertTrue(read()), action="enter"):
                with path.open("a", encoding="utf8") as stream:
                    stream.write("overlay\tdirect\tcreateProfile\n")
            trace.check_complete()
            self.assertEqual(trace.observed, {("case_create", "settings-create", "TextField/" + label, "0", "enter",
                                               "createProfile")})


    def test_launch_require_sidebar_drag_gate(self):
        import sys
        from unittest import mock

        fake_ws = SimpleNamespace(create_connection=lambda *_a, **_k: SimpleNamespace(close=lambda: None))
        with mock.patch.dict(sys.modules, {"websocket": sys.modules.get("websocket") or fake_ws, "psutil": sys.modules.get("psutil") or SimpleNamespace()}):
            import profiles

        eng_ver = Path("engine/VERSION").read_text(encoding="utf8").strip()

        def run_once(require_sidebar_drag):
            with TemporaryDirectory() as tmp:
                profile = Path(tmp)
                class FakeProc:
                    pid = 12345
                    stdin = None
                    def poll(self): return 0
                    def wait(self, timeout=12): return 0
                    def __enter__(self): return self
                    def __exit__(self, *_a): return False
                proc = FakeProc()
                browser = SimpleNamespace(
                    profile=profile,
                    proc=proc,
                    drag_interval=None,
                    cdp=lambda method, *_a, **_k: {"product": "Chrome/" + eng_ver} if method == "Browser.getVersion" else {},
                    control=lambda *_a, **_k: None,
                    check=lambda *_a, **_k: None,
                    desktop=SimpleNamespace(
                        focus=lambda: None,
                        sidebar_buttons=lambda _l: [object()],
                    ),
                )
                with mock.patch.object(profiles.sys, "platform", "darwin"), \
                        mock.patch.object(profiles.TRACE, "enabled", True), \
                        mock.patch.object(profiles, "read", lambda _p: "12345\n/devtools/browser/test\n"), \
                        mock.patch.object(profiles, "reap_stale_handlers", lambda *_a, **_k: None), \
                        mock.patch.object(profiles, "wind_down", lambda *_a, **_k: None), \
                        mock.patch.object(profiles, "no_dumps", lambda *_a, **_k: None), \
                        mock.patch.object(profiles, "environment", lambda *_a, **_k: {}), \
                        mock.patch.object(profiles, "verify_handler", lambda *_a, **_k: None), \
                        mock.patch.object(profiles, "until", lambda _d, f, *_a: f()), \
                        mock.patch.object(profiles, "Browser", lambda *_a, **_k: browser), \
                        mock.patch.object(profiles.subprocess, "Popen", lambda *_a, **_k: proc), \
                        mock.patch.object(profiles, "websocket", fake_ws), \
                        mock.patch.dict(profiles.sys.modules, {"mac": SimpleNamespace(DesktopInput=lambda _p: browser.desktop)}), \
                        mock.patch.object(profiles.frame_intervals, "check", wraps=profiles.frame_intervals.check) as fi_check:
                    with profiles.launch(Path("/bin/true"), profile, Path("/tmp/lib"), require_sidebar_drag=require_sidebar_drag):
                        pass
                    return fi_check.call_count

        with self.assertRaisesRegex(AssertionError, "Missing sidebar drag interval"):
            run_once(True)
        self.assertEqual(run_once(False), 1)

if __name__ == "__main__":
    unittest.main()
