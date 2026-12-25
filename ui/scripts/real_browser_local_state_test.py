"""Unit tests for reading Profile names from Chromium's Local State after a clean shutdown."""
import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

REAL_BROWSER_DIR = Path(__file__).resolve().parent / "real_browser"
sys.path.insert(0, str(REAL_BROWSER_DIR))

with mock.patch.dict(sys.modules, {"websocket": mock.MagicMock(), "psutil": mock.MagicMock()}):
    import crashpad
    import profiles
    import session_recovery


def local_state(directory, names):
    cache = {key: {"name": name} for key, name in names.items()}
    (directory / "Local State").write_text(json.dumps({"profile": {"info_cache": cache}}), encoding="utf8")


class OnlyIdTest(unittest.TestCase):
    def test_the_one_secondary_profile_with_that_name(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED}
        self.assertEqual(profiles.only_id(names, profiles.RENAMED), "Profile 1")

    def test_none_until_the_rename_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan", "Profile 1": profiles.NAME}, profiles.RENAMED))

    def test_none_before_the_created_profile_is_committed(self):
        self.assertIsNone(profiles.only_id({"Default": "Your Zan"}, profiles.NAME))

    def test_none_when_another_secondary_profile_exists(self):
        names = {"Default": "Your Zan", "Profile 1": profiles.NAME, "Profile 2": profiles.NAME}
        self.assertIsNone(profiles.only_id(names, profiles.NAME))
        names = {"Default": "Your Zan", "Profile 1": profiles.RENAMED, "Profile 2": "Other"}
        self.assertIsNone(profiles.only_id(names, profiles.RENAMED))

    def test_default_never_counts_as_the_secondary_profile(self):
        self.assertIsNone(profiles.only_id({"Default": profiles.NAME}, profiles.NAME))


class NamesOnDiskTest(unittest.TestCase):
    def test_reads_every_profile_name_by_id(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})
            self.assertEqual(profiles.names_on_disk(directory),
                             {"Default": "HandoffHome", "Profile 1": profiles.RENAMED})

    def test_waits_out_a_briefly_held_file(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Default": "Your Zan", "Profile 1": profiles.NAME})
            real = profiles.read
            calls = []

            def held_once(path):
                calls.append(path)
                return None if len(calls) == 1 else real(path)

            with mock.patch.object(profiles, "read", held_once), mock.patch.object(profiles.time, "sleep"):
                self.assertEqual(profiles.names_on_disk(directory)["Profile 1"], profiles.NAME)
            self.assertEqual(len(calls), 2)

    def test_missing_default_profile_fails(self):
        with tempfile.TemporaryDirectory() as raw:
            directory = Path(raw)
            local_state(directory, {"Profile 1": profiles.NAME})
            with self.assertRaisesRegex(RuntimeError, "Default Profile missing"):
                profiles.names_on_disk(directory)

    def test_absent_local_state_times_out(self):
        with tempfile.TemporaryDirectory() as raw:
            clock = iter(range(0, 100, 5))
            with mock.patch.object(profiles.time, "monotonic", lambda: next(clock)), \
                    mock.patch.object(profiles.time, "sleep"):
                with self.assertRaisesRegex(RuntimeError, "Local State after shutdown"):
                    profiles.names_on_disk(Path(raw))


class TraceDeleteTest(unittest.TestCase):
    """Under the action trace the deleted Profile's ID comes from the committed rename."""

    def test_waits_for_the_renamed_entry_then_for_its_removal(self):
        commits = iter([
            {"Default": "Your Zan", "Profile 1": profiles.NAME},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan", "Profile 1": profiles.RENAMED},
            {"Default": "Your Zan"},
        ])
        seen = []

        def catalog(_profile):
            names = next(commits)
            seen.append(names)
            return {key: {"name": name} for key, name in names.items()}

        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        with mock.patch.object(profiles, "catalog", catalog), mock.patch.object(profiles.time, "sleep"), \
                mock.patch.object(profiles.TRACE, "enabled", False):
            profiles.case_delete(browser)
        self.assertEqual(len(seen), 4)
        browser.check.assert_called_once_with("delete")


class LocalStateOverlapOrderTest(unittest.TestCase):
    """Profile Local State writes run before the ~13-15s single-window checks so the 10s timer overlaps."""

    def test_trace_schedules_create_and_rename_before_drag_and_delete_after(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")

        from contextlib import contextmanager

        @contextmanager
        def ctx(*a, **k):
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        with mock.patch.object(profiles.TRACE, "enabled", True), \
                mock.patch.object(profiles.TRACE, "check_complete", lambda: events.append("trace_complete")), \
                mock.patch.object(profiles, "scratch", tmp_ctx), \
                mock.patch.object(profiles, "launch", ctx), \
                mock.patch.object(profiles, "catalog", lambda _p: {}), \
                mock.patch.object(profiles, "names_on_disk", lambda _p: (events.append("names_on_disk"), {"Default": "Your Zan"})[1]), \
                mock.patch.object(profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]), \
                mock.patch.object(profiles, "case_rename", lambda _b, _c: events.append("rename")), \
                mock.patch.object(profiles, "case_drag_before", lambda _b: events.append("drag")), \
                mock.patch.object(profiles, "check_navigation", lambda _b, _u, **k: events.append("nav")), \
                mock.patch.object(profiles.app_menu, "check_pages", lambda _b, _u, **k: events.append("app_menu")), \
                mock.patch.object(profiles, "case_compact_spaces", lambda _b: events.append("compact_spaces")), \
                mock.patch.object(profiles, "case_switch", lambda _b, _o, _m: events.append("switch")), \
                mock.patch.object(profiles, "case_delete", lambda _b, _c=None, wait_disk=True: events.append(f"delete:{wait_disk}")):
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"))

        self.assertEqual(events, [
            "settings", "create:False", "rename", "click:Close Settings",
            "drag", "nav", "app_menu", "compact_spaces",
            "settings", "switch", "delete:False", "names_on_disk", "trace_complete",
        ])

    def test_profiles_schedules_create_before_check_tabs_and_reads_id_after(self):
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (events.append(f"profile_id:{name}"), "Profile 1" if name == profiles.NAME else "Default")[1]

        from contextlib import contextmanager

        @contextmanager
        def ctx(*a, **k):
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        @contextmanager
        def provider_ctx():
            yield ("http://127.0.0.1:0", None)

        disk_snapshots = iter([
            {"Default": "HandoffHome", "Profile 1": profiles.RENAMED},
            {"Default": "HandoffHome"},
        ])
        @contextmanager
        def recovery_ctx(*a, **k):
            events.append("recovery_phase1")
            yield lambda: events.append("recovery_finish")

        with mock.patch.object(profiles.TRACE, "enabled", False), \
                mock.patch.object(profiles, "recovery_session", recovery_ctx), \
                mock.patch.object(profiles, "search_provider", provider_ctx), \
                mock.patch.object(profiles, "only_page", lambda _b: {"targetId": "t1"}), \
                mock.patch.object(profiles, "check_search", lambda *a: events.append("search")), \
                mock.patch.object(profiles, "check_windows", lambda *a: events.append("windows")), \
                mock.patch.object(profiles, "check_navigation", lambda *a, **k: events.append("nav")), \
                mock.patch.object(profiles, "restore_control_page", lambda *a, **k: events.append("restore")), \
                mock.patch.object(profiles, "scratch", tmp_ctx), \
                mock.patch.object(profiles, "launch", ctx), \
                mock.patch.object(profiles, "catalog", lambda _p: {}), \
                mock.patch.object(profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]), \
                mock.patch.object(profiles, "check_tabs", lambda _b, _u: events.append("check_tabs")), \
                mock.patch.object(profiles, "switch_rename_editor", lambda _b, orig: (events.append("switch_editor"), "HandoffHome")[1]), \
                mock.patch.object(profiles, "case_rename", lambda _b, cid: events.append(f"rename:{cid}")), \
                mock.patch.object(profiles, "case_switch", lambda _b, _o, _m: events.append("switch")), \
                mock.patch.object(profiles, "names_on_disk", lambda _p: next(disk_snapshots)), \
                mock.patch.object(profiles, "case_delete", lambda _b, cid=None, wait_disk=True: events.append(f"delete:{cid}:{wait_disk}")), \
                mock.patch.object(profiles, "check_active_profile_path", lambda _b, pid: events.append(f"path:{pid}")), \
                mock.patch.object(profiles.subprocess, "run", lambda *a, **k: events.append("e2e")):
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"))

        self.assertLess(events.index("recovery_phase1"), events.index("create:False"))
        self.assertLess(events.index("create:False"), events.index("search"))
        self.assertLess(events.index("search"), events.index("windows"))
        self.assertLess(events.index("windows"), events.index("nav"))
        self.assertLess(events.index("nav"), events.index("restore"))
        self.assertLess(events.index("restore"), events.index("check_tabs"))
        self.assertLess(events.index("check_tabs"), events.index(f"profile_id:{profiles.NAME}"))
        self.assertLess(events.index("switch"), events.index("recovery_finish"))
        self.assertLess(events.index("recovery_finish"), events.index("delete:Profile 1:False"))
        self.assertIn("rename:Profile 1", events)
        self.assertIn("delete:Profile 1:False", events)


class Stage1BehaviorContractsTest(unittest.TestCase):
    """Contracts for A1b single-process CI orchestration, A2 control restore, A4 settle, and A5 drag steps."""

    def test_mac_drag_uses_20_steps_above_freeze_threshold(self):
        from contextlib import nullcontext
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        moved = [False]
        row_nodes = {"Row 1": object(), "Row 2": object()}
        browser.desktop.sidebar_buttons.side_effect = lambda label: [row_nodes[label]]
        browser.control.side_effect = lambda label, sidebar=False: row_nodes[label]

        def row_point(node, fraction=0.5):
            if node is row_nodes["Row 2"]:
                return (10, 80 if moved[0] else 200)
            return (10, 100 if fraction == 0.15 else 150)

        def fake_drag(_start, _end, **_k):
            moved[0] = True
            return 123

        browser.desktop.row_point.side_effect = row_point
        browser.desktop.find.return_value = []
        browser.desktop.drag.side_effect = fake_drag
        browser.cdp.side_effect = lambda method, **_k: (
            {"targetId": "t2"} if method == "Target.createTarget"
            else {"sessionId": "s1"} if method == "Target.attachToTarget"
            else {"targetInfos": [{"type": "page", "targetId": "t2", "title": "Row 2",
                                   "url": profiles.layout.probe_url("Row 2")}]} if method == "Target.getTargets"
            else {"result": {"value": False}}
        )

        def fake_until(desc, fn, *_a, **_k):
            for _ in range(5):
                val = fn()
                if val:
                    return val
            raise AssertionError(f"never settled: {desc}")

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles.TRACE, "enabled", True), \
                mock.patch.object(profiles.TRACE, "input", return_value=nullcontext()), \
                mock.patch.object(profiles.TRACE, "finish"), \
                mock.patch.object(profiles, "only_page", lambda _b: {"targetId": "t1"}), \
                mock.patch.object(profiles.frame_intervals, "boundary", return_value=456), \
                mock.patch.object(profiles, "until", side_effect=fake_until):
            profiles.case_drag_before(browser)
        browser.desktop.drag.assert_called_once_with((10, 200), (10, 100), steps=20)

    def test_native_toolbar_uses_250ms_settle_while_default_stays_500ms(self):
        observed = []
        polls = []
        browser = mock.MagicMock()
        browser.desktop.find.side_effect = lambda label: [object()] if label == "Address Bar Host" else []
        browser.desktop.native_address_visible.return_value = False
        orig_wait_stable = profiles.layout.wait_stable

        def spy(b, until, desc, obs, *, settle=0.5):
            observed.append((desc, settle))
            return orig_wait_stable(b, until, desc, obs, settle=settle)

        clock = [0.0]

        def fake_monotonic():
            t = clock[0]
            clock[0] += 0.3
            return t

        def fake_until(desc, fn, *_a, **_k):
            for step in range(1, 10):
                if fn():
                    polls.append((desc, step))
                    return True
            raise AssertionError(f"wait_stable did not settle: {desc}")

        with mock.patch.object(profiles.layout, "wait_stable", side_effect=spy), \
                mock.patch.object(profiles.layout.time, "monotonic", fake_monotonic):
            profiles.layout.native_toolbar(browser, fake_until, False)
            profiles.layout.wait_stable(browser, fake_until, "fullscreen", lambda: "fullscreen")
        self.assertEqual(observed, [
            ("native top address toolbar visible=False", 0.25),
            ("fullscreen", 0.5),
        ])
        self.assertEqual(polls, [
            ("native top address toolbar visible=False", 2),
            ("fullscreen", 3),
        ])

    def test_run_ci_suites_swaps_trace_library_once_and_restores_trace_state(self):
        import multiselect
        events = []

        def fake_check_profiles(b, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
            events.append(("profiles", profiles.TRACE.enabled, include_multiselect, include_e2e, smoke, b, lib))
            profiles.timed_case("trace.fake" if profiles.TRACE.enabled else "profiles.fake", lambda: None)

        def fake_multiselect(b, lib):
            events.append(("multiselect", profiles.TRACE.enabled, b, lib))

        def fake_sidebar(b, lib):
            events.append(("sidebar", profiles.TRACE.enabled, b, lib))
            profiles.timed_case("sidebar.fake", lambda: None)

        def fake_layout(b, lib):
            events.append(("layout", profiles.TRACE.enabled, b, lib))
            profiles.timed_case("layout.fake", lambda: None)

        def fake_swap(plat_name):
            def _swap(b, tlib):
                events.append((f"swap:{plat_name}", profiles.TRACE.enabled, b, tlib))
                return Path("/tmp/swapped")
            return _swap

        for plat in ("darwin", "win32"):
            events.clear()
            with mock.patch.object(profiles.sys, "platform", plat), \
                    mock.patch.object(profiles, "check_profiles", fake_check_profiles), \
                    mock.patch.object(multiselect, "run", fake_multiselect), \
                    mock.patch.object(profiles, "check_sidebar_actions", fake_sidebar), \
                    mock.patch.object(profiles, "layout_cases", fake_layout), \
                    mock.patch.object(profiles.mac_candidate, "swap_libraries", fake_swap("darwin")), \
                    mock.patch.object(profiles.win_candidate, "swap_libraries", fake_swap("win32")), \
                    mock.patch.object(profiles.TRACE, "configure",
                                      side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))):
                profiles.TRACE.enabled = False
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"))
                self.assertFalse(profiles.TRACE.enabled)
            self.assertEqual(events, [
                ("profiles", False, True, True, False, Path("/tmp/app"), Path("/tmp/ui")),
                ("sidebar", False, Path("/tmp/app"), Path("/tmp/ui")),
                ("layout", False, Path("/tmp/app"), Path("/tmp/ui")),
                (f"swap:{plat}", False, Path("/tmp/app"), Path("/tmp/trace")),
                ("profiles", True, False, False, False, Path("/tmp/app"), Path("/tmp/swapped")),
            ])

    def test_profiles_folds_multiselect_and_e2e_when_requested(self):
        import multiselect
        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (
            events.append(f"profile_id:{name}"),
            "Profile 1" if name == profiles.NAME else "Default",
        )[1]
        probe_url = profiles.layout.probe_url("Profile smoke")
        page_lists = iter([
            [
                {"type": "page", "targetId": "restored-smoke", "title": "Profile smoke", "url": probe_url},
                {"type": "page", "targetId": "restored-ver", "title": "About Version", "url": "chrome://version/"},
                {"type": "page", "targetId": "host-1", "title": "Profile smoke", "url": probe_url},
                {"type": "page", "targetId": "ver-1", "title": "About Version", "url": "chrome://version/"},
            ],
            [{"type": "page", "targetId": "restored-smoke", "title": "Profile smoke", "url": probe_url}],
        ])

        def fake_cdp(method, **params):
            events.append((method, params))
            if method == "Target.getTargets":
                return {"targetInfos": next(page_lists)}
            if method == "Target.closeTarget":
                return {"success": True}
            return {}

        browser.cdp.side_effect = fake_cdp

        from contextlib import contextmanager

        @contextmanager
        def ctx(*a, **k):
            events.append(("launch", k.get("dedicated_pgid"), k.get("verify_residuals")))
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        @contextmanager
        def provider_ctx():
            yield ("http://127.0.0.1:0", None)

        disk_snapshots = iter([
            {"Default": "HandoffHome", "Profile 1": profiles.RENAMED},
            {"Default": "HandoffHome"},
        ])
        @contextmanager
        def recovery_ctx(*a, **k):
            events.append("recovery_phase1")
            yield lambda: events.append("recovery_finish")

        from contextlib import ExitStack
        with ExitStack() as stack:
            for target, attr, repl in (
                (profiles.TRACE, "enabled", False),
                (profiles.e2e_checks, "verify_host_binary", lambda exe, lib: events.append(("host_check", exe, lib))),
                (profiles.e2e_checks, "verify_in_launch",
                 lambda _b, _u, tid, restore: (events.append(("e2e_inline", tid)), restore())),
                (profiles, "recovery_session", recovery_ctx),
                (profiles, "search_provider", provider_ctx),
                (profiles, "only_page", lambda _b: {"targetId": "t1"}),
                (profiles, "check_search", lambda *a: events.append("search")),
                (profiles, "check_windows", lambda *a: events.append("windows")),
                (profiles, "check_navigation", lambda *a, **k: events.append("nav")),
                (profiles, "restore_control_page",
                 lambda _b, tid, title="Profile smoke": events.append(("restore", tid, title))),
                (profiles, "scratch", tmp_ctx),
                (profiles, "launch", ctx),
                (profiles, "catalog", lambda _p: {}),
                (profiles, "case_create", lambda _b, persisted=True: events.append(f"create:{persisted}")),
                (profiles, "check_tabs", lambda _b, _u: events.append("check_tabs")),
                (profiles, "switch_rename_editor", lambda _b, orig: "HandoffHome"),
                (profiles, "case_rename", lambda _b, cid: events.append(f"rename:{cid}")),
                (profiles, "case_switch", lambda _b, _o, _m: events.append("switch")),
                (profiles, "names_on_disk", lambda _p: next(disk_snapshots)),
                (profiles, "case_delete", lambda _b, cid=None, wait_disk=True: events.append("delete")),
                (profiles, "check_active_profile_path", lambda _b, pid: (events.append(f"path:{pid}"), "ver-1")[1]),
                (multiselect, "Mac", lambda _d: "mac-driver"),
                (multiselect, "Windows", lambda _d: "win-driver"),
                (multiselect, "check", lambda _b, drv, _u, _p: events.append(("multiselect_check", drv))),
                (profiles.subprocess, "run", lambda *a, **k: events.append("e2e_subprocess")),
            ):
                stack.enter_context(mock.patch.object(target, attr, repl))
            browser.desktop.rename_profile_names.return_value = ["Your Zan"]
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"), include_multiselect=True, include_e2e=True)

        self.assertIn(("host_check", Path("/bin/true"), Path("/tmp/lib")), events)
        self.assertIn(("launch", True, True), events)
        self.assertIn(("e2e_inline", "t1"), events)
        self.assertNotIn("e2e_subprocess", events)
        self.assertIn(("Target.closeTarget", {"targetId": "restored-ver"}), events)
        self.assertIn(("Target.closeTarget", {"targetId": "host-1"}), events)
        self.assertIn(("Target.closeTarget", {"targetId": "ver-1"}), events)
        self.assertNotIn(("Target.closeTarget", {"targetId": "restored-smoke"}), events)
        self.assertIn(("restore", "restored-smoke", multiselect.TITLES[0]), events)
        self.assertIn(("multiselect_check", "mac-driver" if sys.platform == "darwin" else "win-driver"), events)
        self.assertLess(events.index("path:Default"), events.index(("Target.closeTarget", {"targetId": "ver-1"})))
        self.assertLess(events.index(("restore", "restored-smoke", multiselect.TITLES[0])),
                        events.index(("multiselect_check", "mac-driver" if sys.platform == "darwin" else "win-driver")))

    def test_browser_control_maps_control_type_on_macos(self):
        browser = profiles.Browser(mock.MagicMock(), Path("/tmp/p"), mock.MagicMock(), mock.MagicMock(), "t")
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = ["btn"]
        with mock.patch.object(profiles.sys, "platform", "darwin"):
            self.assertEqual(browser.control("Address Bar", control_type="Button"), "btn")
        browser.desktop.find.assert_called_with("Address Bar", role="AXButton")

    def test_extensions_narrows_sidebar_and_button_queries(self):
        import extensions
        from types import SimpleNamespace
        desktop = mock.MagicMock()
        desktop.find.side_effect = lambda label, **kw: [label]
        desktop.bounds.side_effect = lambda label: (0, 0, 200, 400) if label == "Sidebar" else (
            (10, 10, 30, 20) if label == "Reload" else (60, 10, 20, 20)
        )
        browser = mock.MagicMock(desktop=desktop)
        browser.proc.poll.return_value = None
        fake_mac = SimpleNamespace(attr=lambda _n, _a: "AXGroup")
        with mock.patch.dict(sys.modules, {"mac": fake_mac}), \
                mock.patch.object(extensions.sys, "platform", "darwin"):
            extensions.check_sidebar(browser, lambda _d, fn, _p: fn())
            self.assertEqual(extensions.button(browser, "Action", lambda _d, fn, _p: fn()), "Action")
        calls = desktop.find.call_args_list
        self.assertEqual(calls[0], mock.call("Sidebar", role="AXGroup"))
        self.assertEqual(calls[1], mock.call("Reload", roots=["Sidebar"], role="AXButton"))
        self.assertEqual(calls[2], mock.call(extensions.ACTION, roots=["Sidebar"], role="AXButton"))
        self.assertEqual(calls[3], mock.call("Action", role="AXButton"))

    def test_mac_attrs_batches_and_filters_ax_error_sentinels(self):
        import importlib
        err_sentinel = object()
        fake_ax = mock.MagicMock()
        fake_ax.AXValueGetTypeID.return_value = 99
        fake_ax.kAXValueTypeAXError = 5
        fake_ax.kAXValueCGPointType = 1
        fake_ax.kAXValueCGSizeType = 2
        fake_ax.AXValueGetType.side_effect = lambda v: 5 if v is err_sentinel else 1
        fake_ax.AXUIElementCopyMultipleAttributeValues.side_effect = [
            (0, ("AXButton", [], "Save", err_sentinel)),
            (0, (False, 0, "", None)),
            (-25202, None),
        ]
        fake_cf = mock.MagicMock()
        fake_cf.CFGetTypeID.side_effect = lambda v: 99 if v is err_sentinel else 1
        with mock.patch.dict(sys.modules, {
            "ApplicationServices": fake_ax,
            "CoreFoundation": fake_cf,
            "Quartz": mock.MagicMock(),
        }):
            sys.modules.pop("mac", None)
            mac = importlib.import_module("mac")
            try:
                self.assertEqual(mac.attrs("n1", ("AXRole", "AXChildren", "AXTitle", "AXDescription")),
                                 ("AXButton", [], "Save", None))
                self.assertEqual(mac.attrs("n2", ("AXHidden", "AXValue", "AXTitle", "AXHelp")),
                                 (False, 0, "", None))
                self.assertEqual(mac.attrs("n3", ("AXRole", "AXChildren")), (None, None))
                fake_ax.AXUIElementCopyMultipleAttributeValues.reset_mock()
                fake_ax.AXUIElementCopyMultipleAttributeValues.side_effect = [
                    (0, ("AXGroup", ["child"], "Root", "Desc")),
                    (0, ("AXButton", [], "Save", "Save btn")),
                ]
                desktop = object.__new__(mac.DesktopInput)
                desktop.app = "app"
                self.assertEqual(desktop.find("Save", roots=["root"], role="AXButton"), ["child"])
                self.assertEqual(fake_ax.AXUIElementCopyMultipleAttributeValues.call_count, 2)
                fake_ax.AXUIElementCopyAttributeValue.assert_not_called()
            finally:
                sys.modules.pop("mac", None)

    def test_e2e_checks_timeline_switches_and_zan_shell_guards(self):
        e2e_checks = profiles.e2e_checks
        with self.assertRaisesRegex(RuntimeError, "FORBIDDEN_ZAN_UI_SWITCH"):
            e2e_checks.assert_zero_zan_ui_switches(["--zan-invar-ui"])
        with self.assertRaisesRegex(RuntimeError, "FORBIDDEN_ZAN_UI_SWITCH"):
            e2e_checks.assert_zero_zan_ui_switches(["--zan-shell-dir=/tmp/x"])
        e2e_checks.assert_zero_zan_ui_switches(["--zan-invar-lib=/tmp/lib.dylib", "--no-first-run"])

        with self.assertRaisesRegex(RuntimeError, "zan-shell"):
            e2e_checks.assert_no_zan_shell_targets([{"url": "chrome://zan-shell.top-chrome/"}], "before")
        e2e_checks.assert_no_zan_shell_targets([{"url": "http://127.0.0.1:1/"}], "before")

        before = [{"type": "page", "targetId": "t1"}]
        after = [{"type": "page", "targetId": "t1"}, {"type": "page", "targetId": "t2"}]
        res = e2e_checks.assert_exact_new_tab_timeline(before, [after], ["t2"], [], 7, {"t2": 7})
        self.assertEqual(res, {"before": 1, "after": 2, "delta": 1, "addedTargetId": "t2", "windowId": 7})
        with self.assertRaisesRegex(RuntimeError, "expected 7"):
            e2e_checks.assert_exact_new_tab_timeline(before, [after], ["t2"], [], 7, {"t2": 8})
        with self.assertRaisesRegex(RuntimeError, "strictly 1"):
            e2e_checks.assert_exact_new_tab_timeline(before, [after], ["t2", "t3"], [], 7, {"t2": 7, "t3": 7})
        self.assertTrue(e2e_checks._is_ignorable_helper("crashpad_handler", ["/app/crashpad_handler"]))
        self.assertFalse(e2e_checks._is_ignorable_helper("chrome", ["/app/chrome", "--type=renderer"]))
        self.assertTrue(e2e_checks._matches_profile(["/app/chrome", "--user-data-dir=/tmp/p1/"], "/tmp/p1"))

    def test_e2e_verify_in_launch_pairs_set_discover_targets(self):
        e2e_checks = profiles.e2e_checks
        for was_discovering in (False, True):
            with self.subTest(was_discovering=was_discovering):
                discover_calls = []
                browser = mock.MagicMock()
                browser.event_handlers = []
                browser.discover_targets = was_discovering
                browser.proc.poll.return_value = None
                browser.desktop.find.return_value = [object()]
                state = {"page": "home", "added": False, "closed": False}

                def fake_cdp(method, **params):
                    if method == "Target.setDiscoverTargets":
                        discover_calls.append(params["discover"])
                        return {}
                    if method == "Browser.getWindowForTarget":
                        return {"windowId": 7}
                    if method == "Target.attachToTarget":
                        return {"sessionId": "s1"}
                    if method == "Page.navigate":
                        state["page"] = "docs" if "docs" in params["url"] else "home"
                        return {}
                    if method == "Runtime.evaluate":
                        return {"result": {"value": state["page"]}}
                    if method == "Target.getTargets":
                        infos = [{"type": "page", "targetId": "t1", "url": "http://127.0.0.1:1/"}]
                        if state["added"] and not state["closed"]:
                            infos.append({"type": "page", "targetId": "t2", "url": "http://127.0.0.1:1/?page=home"})
                        return {"targetInfos": infos}
                    if method == "Target.closeTarget":
                        state["closed"] = True
                        return {}
                    return {}

                def trigger():
                    state["added"] = True
                    for h in list(browser.event_handlers):
                        h({"method": "Target.targetCreated", "params": {"targetInfo": {"type": "page", "targetId": "t2"}}})

                class FakeServer:
                    server_address = ("127.0.0.1", 1)
                    def shutdown(self): pass

                class FakeThread:
                    def join(self): pass

                browser.cdp.side_effect = fake_cdp
                with mock.patch.object(e2e_checks, "_start_fixture_server", return_value=(FakeServer(), FakeThread(), 1)), \
                        mock.patch.object(e2e_checks.time, "sleep"):
                    e2e_checks.verify_in_launch(
                        browser, lambda _d, fn, _p, seconds=15: fn(), "t1",
                        restore=lambda: None, invoke_new_tab=trigger,
                    )
                self.assertEqual(discover_calls, [True] if was_discovering else [True, False])
                self.assertEqual(browser.event_handlers, [])

    def test_restore_control_page_navigates_and_waits_for_title(self):
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        calls = []

        def fake_cdp(method, **params):
            calls.append((method, params))
            if method == "Target.attachToTarget":
                return {"sessionId": "s1"}
            if method == "Target.getTargets":
                return {"targetInfos": [{
                    "type": "page", "targetId": "t1", "title": "Profile smoke",
                    "url": profiles.layout.probe_url("Profile smoke"),
                }]}
            return {}

        browser.cdp.side_effect = fake_cdp
        profiles.restore_control_page(browser, "t1", title="Profile smoke")
        self.assertIn(("Page.navigate", {"session": "s1", "url": profiles.layout.probe_url("Profile smoke")}), calls)
        self.assertIn(("Target.detachFromTarget", {"sessionId": "s1"}), calls)


class BoundedPollBackoffTest(unittest.TestCase):
    """Positive condition polls use 25ms->100ms bounded backoff without shortening timeouts."""

    def test_until_backs_off_from_25ms_to_100ms_and_never_overshoots_deadline(self):
        sleeps = []
        now = [0.0]

        def fake_monotonic():
            return now[0]

        def fake_sleep(dt):
            sleeps.append(round(dt, 6))
            now[0] += dt

        attempts = [0]

        def ready_on_seventh():
            attempts[0] += 1
            return "ok" if attempts[0] == 7 else None

        with mock.patch.object(profiles.time, "monotonic", fake_monotonic), \
                mock.patch.object(profiles.time, "sleep", fake_sleep):
            self.assertEqual(profiles.until("demo", ready_on_seventh, seconds=15), "ok")

        self.assertEqual(sleeps, [0.025, 0.0375, 0.05625, 0.084375, 0.1, 0.1])

        # Clamps final sleep to remaining deadline instead of overshooting.
        sleeps.clear()
        now[0] = 0.0
        with mock.patch.object(profiles.time, "monotonic", fake_monotonic), \
                mock.patch.object(profiles.time, "sleep", fake_sleep):
            with self.assertRaisesRegex(RuntimeError, "short"):
                profiles.until("short", lambda: None, seconds=0.05)
        self.assertEqual(sleeps, [0.025, 0.025])
        self.assertAlmostEqual(now[0], 0.05, places=6)

    def test_verify_handler_backs_off_and_preserves_12s_deadline(self):
        sleeps = []
        now = [0.0]

        def fake_monotonic():
            return now[0]

        def fake_sleep(dt):
            sleeps.append(round(dt, 6))
            now[0] += dt

        root = mock.MagicMock()
        root.is_running.return_value = True
        root.children.return_value = []
        root.create_time.return_value = 1.0

        with tempfile.TemporaryDirectory() as raw, \
                mock.patch.object(crashpad.psutil, "Process", return_value=root), \
                mock.patch.object(crashpad.psutil, "process_iter", return_value=[]), \
                mock.patch.object(crashpad.time, "monotonic", fake_monotonic), \
                mock.patch.object(crashpad.time, "sleep", fake_sleep):
            with self.assertRaisesRegex(RuntimeError, "No live Crashpad handler"):
                crashpad.verify_handler(1234, Path(raw))

        self.assertEqual(sleeps[:6], [0.025, 0.0375, 0.05625, 0.084375, 0.1, 0.1])
        self.assertAlmostEqual(now[0], 12.0, places=6)

    def test_environment_sets_disable_crash_upload_by_default_and_allows_override(self):
        with tempfile.TemporaryDirectory() as raw:
            profile = Path(raw)
            with mock.patch.dict(crashpad.os.environ, {}, clear=True):
                env = crashpad.environment(profile)
            self.assertEqual(env["ZAN_DISABLE_CRASH_UPLOAD"], "1")
            self.assertNotIn("CHROME_HEADLESS", env)
            self.assertEqual(env["BREAKPAD_DUMP_LOCATION"], str((profile.resolve() / "Crashpad")))

            with mock.patch.dict(crashpad.os.environ, {"ZAN_DISABLE_CRASH_UPLOAD": "1"}, clear=True):
                env_enabled = crashpad.environment(profile, disable_crash_upload=False)
            self.assertNotIn("ZAN_DISABLE_CRASH_UPLOAD", env_enabled)
            self.assertNotIn("CHROME_HEADLESS", env_enabled)


class InitialProfileNameAndFastDeleteTest(unittest.TestCase):
    """Avoid idling on Chromium's 10s Local State timer at startup and before immediate shutdown."""

    def test_initial_profile_name_prefers_disk_then_sole_ui_row(self):
        browser = mock.MagicMock()
        browser.desktop.rename_profile_names.return_value = ["Your Zan"]
        with mock.patch.object(profiles, "catalog", lambda _p: {"Default": {"name": "DiskName"}}):
            self.assertEqual(profiles.initial_profile_name(browser), "DiskName")
        with mock.patch.object(profiles, "catalog", lambda _p: {}):
            self.assertEqual(profiles.initial_profile_name(browser), "Your Zan")
            browser.desktop.rename_profile_names.return_value = []
            self.assertIsNone(profiles.initial_profile_name(browser))
            browser.desktop.rename_profile_names.return_value = ["Your Zan", "Other"]
            self.assertIsNone(profiles.initial_profile_name(browser))

    def test_case_delete_wait_disk_false_checks_ui_without_polling_local_state(self):
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        catalog_calls = []
        with mock.patch.object(profiles, "catalog", lambda _p: catalog_calls.append(1) or {}), \
                mock.patch.object(profiles.time, "sleep"):
            profiles.case_delete(browser, wait_disk=False)
        self.assertEqual(catalog_calls, [])
        browser.click.assert_any_call(
            "Delete Profile " + profiles.RENAMED,
            invoke=True,
            witness=None,
            control_type="Button",
        )
        browser.click.assert_any_call(
            "Confirm Delete Profile " + profiles.RENAMED,
            invoke=True,
            witness=("case_delete", "settings-delete"),
            control_type="Button",
        )
        browser.check.assert_called_once_with("delete")

    def test_session_recovery_first_checkpoint_does_not_wait_for_preferences_timer(self):
        self.assertIsNone(session_recovery.first_session_checkpoint({}, {}))
        self.assertIsNone(session_recovery.first_session_checkpoint({}, {"Session_1": 8}))
        self.assertEqual(
            session_recovery.first_session_checkpoint({}, {"Session_1": 1864}),
            {"encrypted": {"Session_1": 1864}},
        )
        self.assertEqual(
            session_recovery.first_session_checkpoint({"Session_1": [True, False]}, {}),
            {"encrypted": {}},
        )
        # Final flush still strictly requires exit_type == Crashed and full save-delay/quiet windows.
        ready, reason, _ = session_recovery.session_flush_status(
            "Normal",
            {"Session_1": [True, True]},
            {"Session_1": 3328},
            {"Session_1": 1864},
            True,
            now=10.0,
            nav_ready_at=0.0,
            last_growth_at=5.0,
        )
        self.assertFalse(ready)
        self.assertIn("exit_type Crashed", reason)

    def test_session_recovery_mark_onboarding_seen_preserves_local_state(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile = Path(tmp)
            # Fresh profile with no Local State yet.
            session_recovery.mark_onboarding_seen(profile)
            data = json.loads((profile / "Local State").read_text(encoding="utf8"))
            self.assertEqual(data, {"zan": {"onboarding_seen": True}})

            # Existing Local State with os_crypt / profile / other zan keys preserved.
            (profile / "Local State").write_text(
                json.dumps({
                    "os_crypt": {"encrypted_key": "RFBBUEk="},
                    "profile": {"info_cache": {"Default": {"name": "Your Zan"}}},
                    "zan": {"other_flag": 42},
                }),
                encoding="utf8",
            )
            session_recovery.mark_onboarding_seen(profile)
            merged = json.loads((profile / "Local State").read_text(encoding="utf8"))
            self.assertEqual(merged["os_crypt"], {"encrypted_key": "RFBBUEk="})
            self.assertEqual(merged["profile"]["info_cache"]["Default"]["name"], "Your Zan")
            self.assertEqual(merged["zan"], {"other_flag": 42, "onboarding_seen": True})

            # native_restart writes zan.onboarding_seen before launching without extra flags.
            (profile / "Local State").unlink()
            seen_before_launch = []

            class FakeLaunch:
                def __init__(self, *args):
                    self.args = args

                def __enter__(self):
                    raw = json.loads((profile / "Local State").read_text(encoding="utf8"))
                    seen_before_launch.append((self.args, raw))
                    raise RuntimeError("stop-after-launch-check")

                def __exit__(self, *_):
                    return False

            server = mock.MagicMock()
            server.lock = mock.MagicMock()
            server.hits = {}
            with mock.patch.object(session_recovery, "native_launch", FakeLaunch):
                with self.assertRaisesRegex(RuntimeError, "stop-after-launch-check"):
                    session_recovery.native_restart("zan.exe", profile, None, server, lambda *a: None)
            self.assertEqual(len(seen_before_launch), 1)
            launch_args, local_state = seen_before_launch[0]
            self.assertEqual(launch_args, ("zan.exe", profile, None))
            self.assertTrue(local_state["zan"]["onboarding_seen"])

            # Windows PermissionError held-once retries and preserves existing keys.
            existing = {
                "os_crypt": {"encrypted_key": "RFBBUEk="},
                "profile": {"info_cache": {"Default": {"name": "Your Zan"}}},
            }
            local_state_path = profile / "Local State"
            local_state_path.write_text(json.dumps(existing), encoding="utf8")
            real_read_text = Path.read_text
            calls = []

            def held_once(self_path, *a, **kw):
                if self_path == local_state_path and not calls:
                    calls.append(1)
                    err = PermissionError(13, "sharing violation")
                    err.winerror = 32
                    raise err
                return real_read_text(self_path, *a, **kw)

            sleeps = []
            with mock.patch.object(session_recovery.sys, "platform", "win32"), \
                    mock.patch.object(Path, "read_text", held_once):
                session_recovery.mark_onboarding_seen(profile, retries=3, sleep=sleeps.append)
            self.assertEqual(len(calls), 1)
            self.assertEqual(len(sleeps), 1)
            preserved = json.loads(local_state_path.read_text(encoding="utf8"))
            self.assertEqual(preserved["os_crypt"], existing["os_crypt"])
            self.assertEqual(preserved["profile"], existing["profile"])
            self.assertTrue(preserved["zan"]["onboarding_seen"])

            # Persistent PermissionError raises instead of wiping Local State with {}.
            local_state_path.write_text(json.dumps(existing), encoding="utf8")

            def always_held(self_path, *a, **kw):
                if self_path == local_state_path:
                    err = PermissionError(13, "sharing violation")
                    err.winerror = 32
                    raise err
                return real_read_text(self_path, *a, **kw)

            with mock.patch.object(session_recovery.sys, "platform", "win32"), \
                    mock.patch.object(Path, "read_text", always_held):
                with self.assertRaises(PermissionError):
                    session_recovery.mark_onboarding_seen(profile, retries=2, sleep=lambda _: None)
            self.assertEqual(json.loads(local_state_path.read_text(encoding="utf8")), existing)


class RecoveryOverlapAndMacAxTest(unittest.TestCase):
    def _fake_recovery_env(self, events, *, ready_on_poll=1, wait_for_gate=None):
        import threading
        import time
        from contextlib import contextmanager

        poll_count = [0]
        exit_args = []

        class FakeProc:
            pid = 4242
            returncode = -9

            def poll(self):
                return None

            def kill(self):
                events.append("kill")

            def wait(self, timeout=None):
                events.append("wait")
                return -9

        class FakeLaunchCtx:
            def __enter__(self):
                events.append("launch_enter")
                return FakeProc(), mock.MagicMock()

            def __exit__(self, exc_type, exc, tb):
                events.append(("launch_exit", exc_type.__name__ if exc_type else None))
                exit_args.append((exc_type, exc, tb))
                return False

        @contextmanager
        def fake_scratch(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                events.append("scratch_enter")
                try:
                    yield Path(d)
                finally:
                    events.append("scratch_exit")

        def fake_start(exe, profile, lib, server, until):
            ctx = FakeLaunchCtx()
            proc, _desktop = ctx.__enter__()
            events.append("phase1_done")
            return ctx, proc, ["http://127.0.0.1:1/first", "http://127.0.0.1:1/second"], {"encrypted": {"Session_1": 100}}, time.monotonic()

        def fake_flush_status(*a, **k):
            poll_count[0] += 1
            if wait_for_gate is not None:
                wait_for_gate.wait(timeout=2)
            if poll_count[0] >= ready_on_poll:
                events.append("flush_ready")
                return True, "ok", {"Session_1": 200}
            return False, "waiting", {"Session_1": 0}

        return fake_start, fake_scratch, fake_flush_status, exit_args, poll_count

    def test_recovery_session_overlaps_flush_and_cleans_up(self):
        import io
        import threading
        events = []
        gate = threading.Event()
        killed = threading.Event()
        fake_start, fake_scratch, fake_flush_status, exit_args, _ = self._fake_recovery_env(
            events, ready_on_poll=1, wait_for_gate=gate
        )
        orig_start = fake_start

        def tracking_start(exe, profile, lib, server, until):
            ctx, proc, urls, first, nav_ready_at = orig_start(exe, profile, lib, server, until)
            orig_kill = proc.kill

            def kill_and_signal():
                orig_kill()
                killed.set()

            proc.kill = kill_and_signal
            return ctx, proc, urls, first, nav_ready_at

        fake_psutil = mock.MagicMock()
        fake_psutil.Process.return_value.children.return_value = []
        fake_psutil.wait_procs.return_value = ([], [])
        buf = io.StringIO()
        with mock.patch.object(session_recovery, "_start_save_session", tracking_start), \
                mock.patch.object(session_recovery, "scratch", fake_scratch), \
                mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Crashed", {}, {"Session_1": 300})), \
                mock.patch.object(session_recovery, "session_flush_status", fake_flush_status), \
                mock.patch.object(session_recovery, "roles", lambda pid: {"--type=gpu-process": {1}, "--type=renderer": {2}}), \
                mock.patch.object(session_recovery, "no_dumps", lambda p: events.append("no_dumps")), \
                mock.patch.object(session_recovery, "psutil", fake_psutil), \
                mock.patch.object(session_recovery, "native_restart", lambda *a: events.append("native_restart")), \
                mock.patch.object(sys, "stdout", buf):
            with session_recovery.recovery_session("zan", None, lambda label, fn, *a: fn()) as finish:
                events.append("caller_launch1")
                gate.set()
                self.assertTrue(killed.wait(timeout=5), "poller must kill unclean browser right after flush")
                events.append("caller_after_early_kill")
                finish()
        out = buf.getvalue()
        self.assertIn("[timing] unclean killed_at_ms=", out)
        self.assertIn("post_flush_kill_ms=", out)
        self.assertEqual(events.count("kill"), 1)
        self.assertEqual(exit_args[0][0], None)
        self.assertLess(events.index("phase1_done"), events.index("caller_launch1"))
        self.assertLess(events.index("flush_ready"), events.index("kill"))
        self.assertLess(events.index("kill"), events.index("caller_after_early_kill"))
        self.assertLess(events.index("caller_after_early_kill"), events.index(("launch_exit", None)))
        self.assertLess(events.index(("launch_exit", None)), events.index("native_restart"))
        self.assertEqual(events[-1], "scratch_exit")

    def test_poller_respects_stop_event_before_early_kill(self):
        import threading
        import time
        events = []
        stop_event = threading.Event()
        state = {"done": False, "killed": False, "error": None, "last_status": ("not evaluated", {}), "flush_ms": None}
        proc = mock.MagicMock()
        proc.pid = 4242
        proc.poll.return_value = None
        proc.kill.side_effect = lambda: events.append("kill")
        server = mock.MagicMock()
        server.lock = threading.Lock()
        server.hits = {"/first": 1, "/second": 1}

        def stop_during_flush(*a, **k):
            stop_event.set()
            return True, "ok", {"Session_1": 200}

        with mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Crashed", {}, {"Session_1": 300})), \
                mock.patch.object(session_recovery, "session_flush_status", stop_during_flush), \
                mock.patch.object(session_recovery, "roles", lambda pid: {"--type=gpu-process": {1}, "--type=renderer": {2}}), \
                mock.patch.object(session_recovery, "no_dumps", lambda p: events.append("no_dumps")):
            session_recovery._poll_session_flush(
                proc, Path("/tmp/unused"), ["http://127.0.0.1:1/first", "http://127.0.0.1:1/second"],
                {"encrypted": {"Session_1": 100}}, server, time.monotonic(), stop_event, state,
                kill_lock=threading.Lock(), kill_early=True,
            )
        self.assertEqual(events, [])
        self.assertFalse(state["killed"])
        self.assertFalse(state["done"])
        self.assertIsNone(state["error"])

    def test_save_session_early_kill_runs_once(self):
        events = []
        fake_start, fake_scratch, fake_flush_status, exit_args, _ = self._fake_recovery_env(
            events, ready_on_poll=1
        )
        fake_psutil = mock.MagicMock()
        fake_psutil.Process.return_value.children.return_value = []
        fake_psutil.wait_procs.return_value = ([], [])
        with mock.patch.object(session_recovery, "_start_save_session", fake_start), \
                mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Crashed", {}, {"Session_1": 300})), \
                mock.patch.object(session_recovery, "session_flush_status", fake_flush_status), \
                mock.patch.object(session_recovery, "roles", lambda pid: {"--type=gpu-process": {1}, "--type=renderer": {2}}), \
                mock.patch.object(session_recovery, "no_dumps", lambda p: events.append("no_dumps")), \
                mock.patch.object(session_recovery, "psutil", fake_psutil):
            session_recovery.save_session("zan", Path("/tmp/unused"), None, mock.MagicMock(lock=mock.MagicMock(), hits={"/first": 1, "/second": 1}), lambda *a: None)
        self.assertEqual(events.count("kill"), 1)
        self.assertEqual(exit_args[0][0], None)

    def test_finish_save_session_fallback_kills_when_not_killed_early(self):
        import threading
        events = []
        proc = mock.MagicMock()
        proc.pid = 4242
        proc.kill.side_effect = lambda: events.append("kill")
        proc.wait.return_value = -9
        poller = threading.Thread(target=lambda: None)
        poller.start()
        state = {"done": True, "killed": False, "error": None, "last_status": ("ok", {"Session_1": 200})}
        fake_psutil = mock.MagicMock()
        fake_psutil.Process.return_value.children.return_value = []
        fake_psutil.wait_procs.return_value = ([], [])
        with mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Crashed", {}, {"Session_1": 300})), \
                mock.patch.object(session_recovery, "no_dumps", lambda p: events.append("no_dumps")), \
                mock.patch.object(session_recovery, "psutil", fake_psutil):
            session_recovery._finish_save_session(
                proc, Path("/tmp/unused"), [], {"encrypted": {}}, state, poller, lambda label, fn, *a: fn()
            )
        self.assertEqual(events.count("kill"), 1)
        self.assertTrue(state["killed"])

    def test_recovery_session_caller_exception_stops_poller_and_closes_launch(self):
        events = []
        fake_start, fake_scratch, fake_flush_status, exit_args, _ = self._fake_recovery_env(
            events, ready_on_poll=999
        )
        with mock.patch.object(session_recovery, "_start_save_session", fake_start), \
                mock.patch.object(session_recovery, "scratch", fake_scratch), \
                mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Normal", {}, {"Session_1": 100})), \
                mock.patch.object(session_recovery, "session_flush_status", fake_flush_status), \
                mock.patch.object(session_recovery, "native_restart", lambda *a: events.append("native_restart")):
            with self.assertRaisesRegex(RuntimeError, "boom"):
                with session_recovery.recovery_session("zan", None, lambda label, fn, *a: fn()):
                    raise RuntimeError("boom")
        self.assertIs(exit_args[0][0], RuntimeError)
        self.assertNotIn("native_restart", events)
        self.assertEqual(events[-1], "scratch_exit")

    def test_recovery_session_exit_without_finish_cleans_up(self):
        events = []
        fake_start, fake_scratch, fake_flush_status, exit_args, _ = self._fake_recovery_env(
            events, ready_on_poll=999
        )
        with mock.patch.object(session_recovery, "_start_save_session", fake_start), \
                mock.patch.object(session_recovery, "scratch", fake_scratch), \
                mock.patch.object(session_recovery, "fixture_state", lambda *a: ("Normal", {}, {"Session_1": 100})), \
                mock.patch.object(session_recovery, "session_flush_status", fake_flush_status):
            with session_recovery.recovery_session("zan", None, lambda label, fn, *a: fn()):
                pass
        self.assertIs(exit_args[0][0], RuntimeError)
        self.assertEqual(events[-1], "scratch_exit")

    def test_verify_recovery_calls_recovery_session_and_finish(self):
        called = []
        from contextlib import contextmanager

        @contextmanager
        def fake_session(exe, lib, until):
            called.append(("enter", exe, lib))
            yield lambda: called.append("finish")

        with mock.patch.object(session_recovery, "recovery_session", fake_session):
            session_recovery.verify_recovery("zan", "lib", lambda *a: None)
        self.assertEqual(called, [("enter", "zan", "lib"), "finish"])

    def test_mac_open_site_controls_hovers_and_clicks_enabled_button(self):
        import types

        class FakeNode:
            def __init__(self, name, attrs_map):
                self.name = name
                self.attrs = attrs_map

            def __repr__(self):
                return f"FakeNode({self.name})"

        posted = []
        clicked = []

        def fake_copy_multi(node, names, _flags, _out):
            return (0, [node.attrs.get(name) for name in names])

        fake_ax = types.SimpleNamespace(
            AXUIElementCopyAttributeValue=lambda node, attr_name, _out: (
                (0, node.attrs[attr_name]) if attr_name in node.attrs else (-25212, None)
            ),
            AXUIElementCopyMultipleAttributeValues=fake_copy_multi,
            AXUIElementGetPid=lambda node, _out: (0, node.attrs.get("_pid", 123)),
            AXUIElementPerformAction=lambda node, action: (clicked.append((node.name, action)), 0)[1],
        )
        fake_q = types.SimpleNamespace(
            CGEventCreateMouseEvent=lambda _src, kind, point, btn: (kind, point, btn),
            CGEventPost=lambda _tap, evt: posted.append(evt),
            kCGHIDEventTap=0,
            kCGEventMouseMoved=5,
            kCGMouseButtonLeft=0,
        )
        with mock.patch.dict(sys.modules, {"ApplicationServices": fake_ax, "Quartz": fake_q}):
            sys.modules.pop("mac", None)
            import mac

            win = FakeNode("win", {"AXRole": "AXWindow", "_pid": 123})
            sidebar = FakeNode("sidebar", {"AXRole": "AXGroup", "_pid": 123})
            addr = FakeNode("addr", {"AXRole": "AXButton", "_pid": 123})
            site_btn = FakeNode("site_btn", {"AXRole": "AXButton", "AXEnabled": True, "_pid": 123})

            # Case 1: Site Controls not yet visible -> tick 1 moves to content, tick 2 moves to x+w/4,
            # tick 3 moves to x+w/3 (alternating displacement), tick 4 clicks Site Controls once enabled.
            posted.clear()
            clicked.clear()
            desktop = mac.DesktopInput.__new__(mac.DesktopInput)
            desktop.pid = 123
            desktop.app = FakeNode("app", {"AXFocusedWindow": win, "AXMainWindow": win, "AXFrontmost": True})
            desktop.focus = lambda: True
            bounds_map = {"win": (0, 0, 1000, 640), "sidebar": (0, 0, 240, 640), "addr": (12, 40, 210, 32)}
            desktop.bounds = lambda n: bounds_map[n.name]

            def fake_find_hover(label, *, roots=None, role=None):
                if label == "Sidebar" and roots == [win] and role == "AXGroup":
                    return [sidebar]
                if label == "Address Bar" and roots == [sidebar] and role == "AXButton":
                    return [addr]
                if label == "Site Controls" and roots == [sidebar] and role == "AXButton":
                    return [site_btn] if len(posted) >= 3 else []
                return []

            desktop.find = fake_find_hover

            def run_until(_label, fn, _proc):
                for _ in range(6):
                    res = fn()
                    if res is not None:
                        return res
                raise RuntimeError("timed out")

            desktop.open_site_controls(run_until, None)
            self.assertEqual(len(posted), 3)
            # Tick 1: content area (x > sidebar right edge 240).
            self.assertGreater(posted[0][1][0], 240)
            # Tick 2 & 3: inside Address Bar, alternating x + w/4 and x + w/3.
            self.assertAlmostEqual(posted[1][1][0], 12 + 210 / 4)
            self.assertAlmostEqual(posted[2][1][0], 12 + 210 / 3)
            self.assertNotEqual(posted[1][1][0], posted[2][1][0])
            self.assertEqual(clicked, [("site_btn", "AXPress")])

            # Case 2: Site Controls already visible & enabled -> clicks directly without sending mouse moves.
            posted.clear()
            clicked.clear()

            def fake_find_ready(label, *, roots=None, role=None):
                if label == "Sidebar" and roots == [win] and role == "AXGroup":
                    return [sidebar]
                if label == "Site Controls" and roots == [sidebar] and role == "AXButton":
                    return [site_btn]
                return []

            desktop.find = fake_find_ready
            desktop.open_site_controls(run_until, None)
            self.assertEqual(posted, [])
            self.assertEqual(clicked, [("site_btn", "AXPress")])

            # Case 3: Ambiguous Site Controls raises immediately.
            desktop.find = lambda label, *, roots=None, role=None: (
                [sidebar] if label == "Sidebar" else [site_btn, site_btn] if label == "Site Controls" else []
            )
            desktop.nodes = lambda _roots: []
            with self.assertRaisesRegex(RuntimeError, "Ambiguous"):
                desktop.open_site_controls(run_until, None)

    def test_space_is_pressed_only_once_the_page_has_painted(self):
        import address_search

        page = {"polls": 0, "y": 0}

        def cdp(_method, *, session, expression, **_params):
            if "first-contentful-paint" in expression:
                page["polls"] += 1
                if page["polls"] == 1:
                    raise KeyError("result")  # (asked as the document changed)
                return {"result": {"value": page["polls"] > 3}}
            return {"result": {"value": True if "hasFocus" in expression else page["y"]}}

        def press(*_args, **_kwargs):
            page["y"] = 100 if page["polls"] > 3 else 0  # A key before the paint is dropped.

        def until(description, observe, _proc):
            if not any(observe() for _ in range(6)):
                raise RuntimeError(description)

        browser = SimpleNamespace(cdp=cdp, proc=None)
        with mock.patch.object(address_search, "_press_shortcut", press):
            address_search._assert_focus_and_space_scroll(browser, until, "s", "test")
        self.assertEqual((page["polls"], page["y"]), (4, 100))

    def test_sidebar_scroll_requirement_reads_real_require_remote_property(self):
        import address_search

        class FakeRemoteDesktop:
            def __init__(self, require_remote):
                self._require_remote = require_remote

            @property
            def require_remote(self):
                return self._require_remote

        class MissingAttrDesktop:
            pass

        with mock.patch.object(address_search.sys, "platform", "win32"):
            self.assertTrue(address_search._requires_sidebar_space_scroll(FakeRemoteDesktop(True)))
            self.assertFalse(address_search._requires_sidebar_space_scroll(FakeRemoteDesktop(False)))
            with self.assertRaises(AttributeError):
                address_search._requires_sidebar_space_scroll(MissingAttrDesktop())
        with mock.patch.object(address_search.sys, "platform", "darwin"):
            self.assertTrue(address_search._requires_sidebar_space_scroll(MissingAttrDesktop()))

        win_src = (Path(__file__).resolve().parent / "real_browser" / "windows.py").read_text(encoding="utf-8")
        self.assertIn("def require_remote(self):\n        return self._require_remote", win_src)


class DebrittleAndReportAllTest(unittest.TestCase):
    """Offline tests for non-fail-fast run_ci_suites, debrittled guards, control-type scoping, and settings_local."""

    def test_run_ci_suites_runs_all_phases_and_aggregates_failures(self):
        import io
        from contextlib import redirect_stdout

        ran = []

        def fake_profiles(b, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
            ran.append(("profiles", profiles.TRACE.enabled, include_e2e, smoke))
            if not profiles.TRACE.enabled:
                raise RuntimeError("profiles boom")
            profiles.timed_case("trace.fake", lambda: None)

        def fake_sidebar(b, lib):
            ran.append(("sidebar", profiles.TRACE.enabled))

        def fake_layout(b, lib):
            ran.append(("layout", profiles.TRACE.enabled))
            raise ValueError("layout boom")

        buf = io.StringIO()
        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fake_profiles), \
                mock.patch.object(profiles, "check_sidebar_actions", fake_sidebar), \
                mock.patch.object(profiles, "layout_cases", fake_layout), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(buf):
            profiles.TRACE.enabled = False
            with self.assertRaises(RuntimeError) as ctx:
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"))
            self.assertFalse(profiles.TRACE.enabled)

        self.assertEqual(ran, [
            ("profiles", False, True, False),
            ("sidebar", False),
            ("layout", False),
            ("profiles", True, False, False),
        ])
        msg = str(ctx.exception)
        self.assertIn("Run profiles: profiles boom", msg)
        self.assertIn("Run layout: layout boom", msg)
        out = buf.getvalue()
        self.assertIn("::error::[phase=Run profiles] profiles boom", out)
        self.assertIn("::error::[phase=Run layout] layout boom", out)
        self.assertIn("[timing] suites_total ", out)

    def test_multiselect_mac_guard_allows_same_window_overlay_and_rejects_foreign_unfocused_disabled(self):
        import multiselect
        import types

        win = object()
        other_win = object()
        btn = object()
        overlay_hit = object()

        state = {"hit_err": 0, "hit": overlay_hit, "hit_pid": 42, "focused": win, "enabled": True}

        driver = multiselect.Mac.__new__(multiselect.Mac)
        driver.d = types.SimpleNamespace(pid=42, bounds=lambda _w: (0, 0, 800, 600))
        driver.ax = types.SimpleNamespace(
            AXUIElementCreateSystemWide=lambda: "sys",
            AXUIElementCopyElementAtPosition=lambda _sys, _x, _y, _out: (state["hit_err"], state["hit"]),
            AXUIElementGetPid=lambda _el, _out: (0, state["hit_pid"]),
        )
        driver.attr = lambda node, name: state["enabled"] if (node is btn and name == "AXEnabled") else None
        driver.focus = lambda: state["focused"]

        # Same-process overlay hit (different AX element, no AXParent walk) passes.
        driver.guard(win, btn, (100, 100))

        # Foreign-process hit fails.
        state["hit_pid"] = 999
        with self.assertRaisesRegex(AssertionError, "Foreign AX hit"):
            driver.guard(win, btn, (100, 100))
        state["hit_pid"] = 42

        # Fail-closed: AX hit-test error or empty hit fails.
        state["hit_err"] = -25204
        with self.assertRaisesRegex(AssertionError, "Foreign AX hit"):
            driver.guard(win, btn, (100, 100))
        state["hit_err"] = 0
        state["hit"] = None
        with self.assertRaisesRegex(AssertionError, "Foreign AX hit"):
            driver.guard(win, btn, (100, 100))
        state["hit"] = overlay_hit

        # Point outside window bounds fails.
        with self.assertRaisesRegex(AssertionError, "outside window bounds"):
            driver.guard(win, btn, (900, 100))

        # Unfocused window fails.
        state["focused"] = other_win
        with self.assertRaisesRegex(AssertionError, "focus or enabled"):
            driver.guard(win, btn, (100, 100))
        state["focused"] = win

        # Disabled button fails when check_node=True, but check_node=False skips node access while still enforcing window/focus.
        state["enabled"] = False
        with self.assertRaisesRegex(AssertionError, "focus or enabled"):
            driver.guard(win, btn, (100, 100))

        def boom_attr(_node, _name):
            raise RuntimeError("stale AX node")

        driver.attr = boom_attr
        driver.guard(win, btn, (100, 100), check_node=False)
        state["hit_pid"] = 999
        with self.assertRaisesRegex(AssertionError, "Foreign AX hit"):
            driver.guard(win, btn, (100, 100), check_node=False)
        state["hit_pid"] = 42
        state["focused"] = other_win
        with self.assertRaisesRegex(AssertionError, "focus or enabled"):
            driver.guard(win, btn, (100, 100), check_node=False)

    def test_multiselect_windows_guard_allows_same_window_overlay_and_rejects_foreign_unfocused_disabled(self):
        import multiselect
        import types

        win = 100
        child_hwnd = 101
        foreign_hwnd = 200
        state = {"hwnd": child_hwnd, "pids": {win: 42, child_hwnd: 42, foreign_hwnd: 999}, "focused": win, "enabled": True}

        btn = types.SimpleNamespace(is_enabled=lambda: state["enabled"])
        driver = multiselect.Windows.__new__(multiselect.Windows)
        # desktop.from_point is intentionally omitted/unused (no UIA hit-test ancestor walk).
        driver.d = types.SimpleNamespace(pid=42)
        driver.gui = types.SimpleNamespace(
            WindowFromPoint=lambda _pt: state["hwnd"],
            IsChild=lambda parent, h: parent == win and h == child_hwnd,
        )
        driver.pid = lambda h: state["pids"][h]
        driver.focus = lambda: state["focused"]

        # Own-process child HWND (e.g. transparent ShadowFrameView) passes without UIA from_point.
        driver.guard(win, btn, (50, 50))

        # Foreign HWND fails.
        state["hwnd"] = foreign_hwnd
        with self.assertRaisesRegex(AssertionError, "Foreign HWND"):
            driver.guard(win, btn, (50, 50))
        state["hwnd"] = child_hwnd

        # Unfocused window fails.
        state["focused"] = foreign_hwnd
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, btn, (50, 50))
        state["focused"] = win

        # Disabled button fails when check_node=True, but check_node=False skips stale UIA node access while still enforcing window/focus.
        state["enabled"] = False
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, btn, (50, 50))

        stale_btn = types.SimpleNamespace(is_enabled=lambda: (_ for _ in ()).throw(RuntimeError("UIA_E_ELEMENTNOTAVAILABLE")))
        driver.guard(win, stale_btn, (50, 50), check_node=False)
        state["hwnd"] = foreign_hwnd
        with self.assertRaisesRegex(AssertionError, "Foreign HWND"):
            driver.guard(win, stale_btn, (50, 50), check_node=False)
        state["hwnd"] = child_hwnd
        state["focused"] = foreign_hwnd
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, stale_btn, (50, 50), check_node=False)

    def test_multiselect_windows_guard_re_resolves_stale_ax_virtual_view(self):
        import multiselect
        import types

        win = 100
        child_hwnd = 101
        rect = types.SimpleNamespace(left=10, top=10, right=120, bottom=40)

        def make_node(name, *, enabled=True, visible=True, node_rect=rect):
            return types.SimpleNamespace(
                element_info=types.SimpleNamespace(name=name, control_type="Button"),
                is_enabled=lambda: enabled,
                is_visible=lambda: visible,
                rectangle=lambda: node_rect,
            )

        # Transient UIA error: KeyError(None) is recognized by win_uia.is_transient_uia_error on all platforms.
        def raise_transient():
            raise KeyError(None)

        stale_btn = types.SimpleNamespace(is_enabled=raise_transient)
        state = {"matches": [make_node("Zan selection B", enabled=True)]}
        root = types.SimpleNamespace(
            descendants=lambda title=None: state["matches"] if title == "Zan selection B" else []
        )

        driver = multiselect.Windows.__new__(multiselect.Windows)
        driver.d = types.SimpleNamespace(pid=42, foreground_roots=lambda _w: [root])
        driver.gui = types.SimpleNamespace(
            WindowFromPoint=lambda _pt: child_hwnd,
            IsChild=lambda parent, h: parent == win and h == child_hwnd,
        )
        driver.pid = lambda _h: 42
        driver.focus = lambda: win
        driver.remember(stale_btn, "Zan selection B", "Button")

        # Stale handle re-resolves to the live enabled Button at the same point.
        driver.guard(win, stale_btn, (50, 25))

        # Re-resolved disabled Button fails.
        state["matches"] = [make_node("Zan selection B", enabled=False)]
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, stale_btn, (50, 25))

        # Re-resolved ambiguous (2 matching Buttons at point) fails.
        state["matches"] = [make_node("Zan selection B", enabled=True), make_node("Zan selection B", enabled=True)]
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, stale_btn, (50, 25))

        # Re-resolved missing fails.
        state["matches"] = []
        with self.assertRaisesRegex(AssertionError, "UIA focus or button changed"):
            driver.guard(win, stale_btn, (50, 25))

        # Non-transient errors are never swallowed.
        bad_btn = types.SimpleNamespace(is_enabled=lambda: (_ for _ in ()).throw(ValueError("unexpected")))
        with self.assertRaises(ValueError):
            driver.guard(win, bad_btn, (50, 25))

    def test_multiselect_click_checks_node_only_before_move(self):
        import multiselect

        calls = []

        class FakeDriver:
            def clean(self):
                calls.append(("clean",))

            def guard(self, window, node, point, *, check_node=True):
                calls.append(("guard", check_node))

            def move(self, point):
                calls.append(("move",))

            def key(self, name, down):
                calls.append(("key", name, down))

            def button(self, point, right, down, modifier):
                calls.append(("button", right, down, modifier))

        multiselect.click(FakeDriver(), "win", "node", (10, 20), modifier="primary")
        guard_calls = [c for c in calls if c[0] == "guard"]
        self.assertEqual(guard_calls, [
            ("guard", True),
            ("guard", False),
            ("guard", False),
            ("guard", False),
        ])

    def test_settings_local_exercise_does_not_read_native_actions_trace(self):
        import settings_local
        import types

        # Profile directory has NO native-actions.tsv at all.
        with tempfile.TemporaryDirectory(prefix="zan-settings-local-") as tmp:
            profile = Path(tmp)
            state = {"card": settings_local.GENERAL, "focused": True, "value": ""}
            actions = []

            class FakeDesktop:
                def settings_panel(self, roles):
                    items = [
                        (settings_local.FILTER, "filter-node"),
                        ("Shortcuts", "btn-shortcuts"),
                        ("About", "btn-about"),
                        ("General", "btn-general"),
                    ]
                    if state["value"]:
                        items.extend([
                            (settings_local.BROWSING, "grp-browsing"),
                            ("Open History", "btn-history"),
                            ("Clear", "btn-clear"),
                        ])
                    else:
                        items.append((state["card"], "grp-" + state["card"]))
                        if state["card"] == settings_local.GENERAL:
                            items.append(("Sidebar & Toolbar", "grp-sidebar"))
                    return ("win-1", items, state["focused"], state["value"])

                def pointer_click(self, node):
                    actions.append(("click", node))
                    if node == "btn-shortcuts":
                        state["card"] = settings_local.SHORTCUTS
                    elif node == "btn-about":
                        state["card"] = settings_local.ABOUT
                    elif node == "btn-general":
                        state["card"] = settings_local.GENERAL
                    elif node == "filter-node":
                        state["focused"] = True
                    elif node == "btn-clear":
                        state["value"] = ""

                def tab(self):
                    actions.append(("tab",))
                    state["focused"] = False

                def text(self, value):
                    actions.append(("text", value))
                    state["value"] = value

            browser = types.SimpleNamespace(desktop=FakeDesktop(), profile=profile, proc=None)
            unchanged_calls = []
            ret = settings_local.exercise(
                browser,
                lambda _desc, fn, _proc: fn(),
                lambda: unchanged_calls.append(1),
            )
            self.assertIsNone(ret)
            self.assertFalse((profile / "native-actions.tsv").exists())
            self.assertIn(("text", "Chromium"), actions)
            self.assertIn(("click", "btn-clear"), actions)
            self.assertGreater(len(unchanged_calls), 0)

    def test_control_type_scoping_ignores_same_name_tooltip(self):
        import layout
        import tabs
        import types

        # Fake desktop with both a ToolTip and a Button/Edit sharing the exact same label.
        class TooltipDesktop:
            def __init__(self, plat):
                self.plat = plat
                self.elements = [
                    ("Filter Settings", "Edit", "AXTextField", "edit-node"),
                    ("Filter Settings", "ToolTip", "AXHelpTag", "tip-edit"),
                    ("Mute Tab", "Button", "AXButton", "btn-mute"),
                    ("Mute Tab", "ToolTip", "AXHelpTag", "tip-mute"),
                    ("Unmute Tab", "Button", "AXButton", "btn-unmute"),
                    ("Unmute Tab", "ToolTip", "AXHelpTag", "tip-unmute"),
                    ("Top Address Toolbar: Shown", "Button", "AXCheckBox", "btn-toolbar"),
                    ("Top Address Toolbar: Shown", "ToolTip", "AXHelpTag", "tip-toolbar"),
                ]
                self.filled = []
                self.entered = []

            def find(self, label, *, role=None, control_type=None):
                out = []
                for name, win_ct, mac_role, node in self.elements:
                    if name != label:
                        continue
                    if self.plat == "darwin":
                        if role is not None and mac_role != role:
                            continue
                    else:
                        if control_type is not None and win_ct != control_type:
                            continue
                    out.append(node)
                return out

            def fill(self, node, value):
                self.filled.append((node, value))

            def field_value(self, node):
                return "Spaces" if node == "edit-node" else "wrong"

            def enter(self, node):
                self.entered.append(node)

            def row_point(self, node):
                return (10, 20)

        for plat in ("darwin", "win32"):
            desktop = TooltipDesktop(plat)
            browser = profiles.Browser(
                proc=types.SimpleNamespace(poll=lambda: None),
                profile=Path("/tmp/unused"),
                ws=None,
                desktop=desktop,
                launch_title="Profile smoke",
            )
            with mock.patch.object(sys, "platform", plat), \
                    mock.patch.object(profiles.sys, "platform", plat), \
                    mock.patch.object(tabs.sys, "platform", plat), \
                    mock.patch.object(profiles.TRACE, "enabled", False):
                browser.fill("Filter Settings", "Spaces")
                self.assertEqual(desktop.filled, [("edit-node", "Spaces")])
                browser.submit("Filter Settings")
                self.assertEqual(desktop.entered, ["edit-node"])

                # tabs.menu_item & tabs.mute_state resolve only the Button, ignoring the ToolTip.
                item = tabs.menu_item(browser, lambda _d, fn, _p: (fn(), fn())[1], "Mute Tab")
                self.assertEqual(item, "btn-mute")
                # Remove Mute Tab button so only Unmute Tab + ToolTip remain.
                desktop.elements = [e for e in desktop.elements if e[3] != "btn-mute"]
                state, node = tabs.mute_state(desktop, "Tab")
                self.assertEqual((state, node), ("Unmute Tab", "btn-unmute"))

                # layout.switch_value resolves only the Switch (AXCheckBox on macOS, Button on Windows), ignoring ToolTip.
                if plat == "darwin":
                    self.assertEqual(tabs.find_control(desktop, "Top Address Toolbar: Shown", "Button"), [])
                    self.assertEqual(tabs.find_control(desktop, "Top Address Toolbar: Shown", "Switch"), ["btn-toolbar"])
                shown = layout.switch_value(browser, lambda _d, fn, _p: fn(), layout.TOOLBAR, "Shown", "Hidden")
                self.assertTrue(shown)


class CiTierSmokeAndTimingTest(unittest.TestCase):
    """Behavior contracts for --tier smoke|full, per-case timing, and zero-case fail-closed guard."""

    def test_run_ci_suites_smoke_runs_profiles_smoke_and_trace_only(self):
        import io
        from contextlib import redirect_stdout

        events = []

        def fake_profiles(b, lib, *, include_multiselect=False, include_e2e=False, smoke=False):
            events.append(("profiles", profiles.TRACE.enabled, include_multiselect, include_e2e, smoke, b, lib))
            profiles.timed_case("trace.case_create" if profiles.TRACE.enabled else "profiles.case_create", lambda: None)

        def fail_unexpected(*_a, **_k):
            raise AssertionError("smoke tier must not run sidebar or layout")

        for plat in ("darwin", "win32"):
            events.clear()
            buf = io.StringIO()
            with mock.patch.object(profiles.sys, "platform", plat), \
                    mock.patch.object(profiles, "check_profiles", fake_profiles), \
                    mock.patch.object(profiles, "check_sidebar_actions", fail_unexpected), \
                    mock.patch.object(profiles, "layout_cases", fail_unexpected), \
                    mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                    mock.patch.object(profiles.win_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                    mock.patch.object(profiles.TRACE, "configure",
                                      side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                    redirect_stdout(buf):
                profiles.TRACE.enabled = False
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")
                self.assertFalse(profiles.TRACE.enabled)
            self.assertEqual(events, [
                ("profiles", False, False, True, True, Path("/tmp/app"), Path("/tmp/ui")),
                ("profiles", True, False, False, False, Path("/tmp/app"), Path("/tmp/swapped")),
            ])
            out = buf.getvalue()
            self.assertIn("[timing] case=profiles.case_create ms=", out)
            self.assertIn("[timing] case=trace.case_create ms=", out)
            self.assertIn("[tier=smoke] phases=Run profiles,Run trace executed_cases=2 cases=profiles.case_create,trace.case_create", out)

    def test_run_ci_suites_fails_closed_on_zero_cases_or_smoke_failure(self):
        import io
        from contextlib import redirect_stdout

        def noop_profiles(*_a, **_k):
            pass

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", noop_profiles), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "executed 0 cases"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

        def fail_trace(*_a, **_k):
            if profiles.TRACE.enabled:
                raise RuntimeError("trace contract failed")
            profiles.timed_case("profiles.ok", lambda: None)

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fail_trace), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "Run trace: trace contract failed"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

        def fail_profiles(*_a, **_k):
            if not profiles.TRACE.enabled:
                raise RuntimeError("profiles smoke failed")
            profiles.timed_case("trace.ok", lambda: None)

        with mock.patch.object(profiles.sys, "platform", "darwin"), \
                mock.patch.object(profiles, "check_profiles", fail_profiles), \
                mock.patch.object(profiles.mac_candidate, "swap_libraries", lambda b, t: Path("/tmp/swapped")), \
                mock.patch.object(profiles.TRACE, "configure",
                                  side_effect=lambda on: setattr(profiles.TRACE, "enabled", bool(on))), \
                mock.patch.object(profiles.traceback, "print_exc"), \
                redirect_stdout(io.StringIO()):
            with self.assertRaisesRegex(RuntimeError, "Run profiles: profiles smoke failed"):
                profiles.run_ci_suites(Path("/tmp/app"), Path("/tmp/ui"), Path("/tmp/trace"), tier="smoke")

    def test_check_profiles_smoke_single_launch_skips_recovery_delete_and_multiselect(self):
        from contextlib import ExitStack, contextmanager

        events = []
        browser = mock.MagicMock()
        browser.proc.poll.return_value = None
        browser.desktop.find.return_value = []
        browser.desktop.rename_profile_names.return_value = ["Your Zan"]
        browser.settings.side_effect = lambda *a, **k: events.append("settings")
        browser.click.side_effect = lambda label, **k: events.append(f"click:{label}")
        browser.profile_id.side_effect = lambda name: (
            events.append(f"profile_id:{name}"),
            "Profile 1" if name == profiles.NAME else "Default",
        )[1]

        @contextmanager
        def ctx(*a, **k):
            events.append(("launch", k.get("dedicated_pgid"), k.get("verify_residuals")))
            yield browser

        @contextmanager
        def tmp_ctx(prefix):
            with tempfile.TemporaryDirectory(prefix=prefix) as d:
                yield Path(d)

        @contextmanager
        def provider_ctx():
            yield ("http://127.0.0.1:0", None)

        def fail_called(name):
            def _boom(*_a, **_k):
                raise AssertionError(f"{name} must not run in smoke mode")
            return _boom

        with ExitStack() as stack:
            for target, attr, repl in (
                (profiles.TRACE, "enabled", False),
                (profiles.e2e_checks, "verify_host_binary", lambda exe, lib: events.append(("host_check", exe, lib))),
                (profiles.e2e_checks, "verify_in_launch",
                 lambda _b, _u, tid, restore: (events.append(("e2e_inline", tid)), restore())),
                (profiles, "recovery_session", fail_called("recovery_session")),
                (profiles, "search_provider", provider_ctx),
                (profiles, "only_page", lambda _b: {"targetId": "t1"}),
                (profiles, "check_search", lambda *a: events.append("search")),
                (profiles, "check_windows", lambda *a: events.append("windows")),
                (profiles, "check_navigation", lambda *a, **k: events.append("nav")),
                (profiles, "restore_control_page", lambda *a, **k: events.append("restore")),
                (profiles, "scratch", tmp_ctx),
                (profiles, "launch", ctx),
                (profiles, "catalog", lambda _p: {}),
                (profiles, "case_create", lambda _b, persisted=True: (events.append(f"create:{persisted}"), None)[1]),
                (profiles, "check_tabs", lambda _b, _u: events.append("check_tabs")),
                (profiles, "switch_rename_editor", fail_called("switch_rename_editor")),
                (profiles, "case_rename", lambda _b, cid: events.append(f"rename:{cid}")),
                (profiles, "case_switch", lambda _b, _o, _m: events.append("switch")),
                (profiles, "names_on_disk", lambda _p: (events.append("names_on_disk"), {"Default": "Your Zan", "Profile 1": profiles.RENAMED})[1]),
                (profiles, "case_delete", fail_called("case_delete")),
                (profiles.subprocess, "run", fail_called("e2e_subprocess")),
            ):
                stack.enter_context(mock.patch.object(target, attr, repl))
            profiles.check_profiles(Path("/bin/true"), Path("/tmp/lib"), include_multiselect=False, include_e2e=True, smoke=True)

        launches = [e for e in events if isinstance(e, tuple) and e[0] == "launch"]
        self.assertEqual(launches, [("launch", True, True)])
        self.assertIn(("host_check", Path("/bin/true"), Path("/tmp/lib")), events)
        self.assertIn(("e2e_inline", "t1"), events)
        self.assertIn("search", events)
        self.assertIn("windows", events)
        self.assertIn("nav", events)
        self.assertIn("check_tabs", events)
        self.assertIn("rename:Profile 1", events)
        self.assertIn("switch", events)
        self.assertIn("names_on_disk", events)

    def test_cli_rejects_tier_smoke_outside_suite_ci(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            exe = root / "chrome"
            exe.write_bytes(b"exe")
            manifest = root / "engine-manifest.json"
            manifest.write_text(json.dumps({"engineVersion": "0.5.26", "chromiumVersion": "159.0.0.0"}), encoding="utf-8")
            for suite in ("profiles", "sidebar", "layout"):
                with self.subTest(suite=suite), \
                        mock.patch.object(profiles.TRACE, "enabled", False), \
                        mock.patch.object(sys, "argv", ["profiles.py", "--suite", suite, "--tier", "smoke", "--exe", str(exe), "--manifest", str(manifest)]):
                    with self.assertRaisesRegex(RuntimeError, "--tier smoke requires --suite ci"):
                        profiles.main()


if __name__ == "__main__":
    unittest.main()
