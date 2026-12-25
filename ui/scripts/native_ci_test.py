"""Offline checks for native CI, with synthetic modules and no downloaded icons."""
import ast
import io
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import unittest
from unittest import mock

SCRIPTS = Path(__file__).resolve().parent
if str(SCRIPTS) not in sys.path:
    sys.path.insert(0, str(SCRIPTS))

import check_contrast_workarounds
import pion_reach_cache
import run_win_ci
import run_win_tests
import updater_wire_parity_test
import win_subprocess
from cpp_host_harness import with_probes
from run_win_tests import execute_tasks, linker_flags, resolve_boost_workers, resolve_workers


class NativeCI(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    @mock.patch.object(sys, "platform", "win32")
    def test_linker(self):
        compiler = self.root / "clang++.exe"
        self.assertEqual(linker_flags(str(compiler)), [])
        (self.root / "lld-link.exe").touch()
        self.assertEqual(linker_flags(str(compiler)), ["-fuse-ld=lld"])
        self.assertEqual(linker_flags(str(self.root / "cl.exe")), [])
        with mock.patch.object(shutil, "which", return_value=None):
            self.assertEqual(linker_flags("clang++.exe"), [])
        with mock.patch.object(shutil, "which", return_value=str(compiler)):
            self.assertEqual(linker_flags("clang++"), ["-fuse-ld=lld"])
            self.assertEqual(linker_flags("clang++.exe"), ["-fuse-ld=lld"])

        spaced = self.root / "Program Files" / "LLVM"
        spaced.mkdir(parents=True)
        (spaced / "lld-link.exe").touch()
        self.assertEqual(linker_flags(str(spaced / "ClAnG++.EXE")), ["-fuse-ld=lld"])

    def test_with_probes(self):
        first = "namespace first { int Run() { return 1; } }"
        second = "namespace second { int Run() { return 2; } }"
        primary = "int main() { return 0; }"
        self.assertEqual(with_probes(primary, first=first, second=second), "\n".join([
            first, second, "int main() {",
            "  if (int rc = first::Run()) return rc;",
            "  if (int rc = second::Run()) return rc; return 0; }",
        ]))
        for invalid in ("", primary + primary):
            with self.assertRaises(AssertionError):
                with_probes(invalid, first=first)

    def test_win_tests_compile_through_cas_and_run_every_binary(self):
        seen: list[tuple[str, list[str], str]] = []

        def fake_cas_build(cmd, out, *, run, work=None):
            seen.append(("cas", list(cmd), out))
            return 0, "", "hit"

        def fake_run(cmd, **kwargs):
            seen.append(("run", list(cmd), ""))
            self.assertNotEqual(kwargs.get("stdout"), subprocess.PIPE)
            self.assertEqual(kwargs.get("stderr"), subprocess.STDOUT)
            kwargs["stdout"].write(b"ran\n")
            kwargs["stdout"].flush()
            return subprocess.CompletedProcess(cmd, 0)

        build = run_win_tests.CasBuild(["clang++", "x_test.cc", "-o", "ui/out/x_test.exe"], "ui/out/x_test.exe")
        self.assertEqual(build, ["clang++", "x_test.cc", "-o", "ui/out/x_test.exe"])
        with mock.patch.object(run_win_tests, "cas_build", side_effect=fake_cas_build), \
                mock.patch.object(run_win_tests.subprocess, "run", side_effect=fake_run):
            rc, out, _ = run_win_tests.run_cmds([build, ["ui/out/x_test.exe"]])
        self.assertEqual((rc, out), (0, "ran\n"))
        # The build may come from the cache; the binary itself always runs.
        self.assertEqual(seen, [("cas", list(build), "ui/out/x_test.exe"), ("run", ["ui/out/x_test.exe"], "")])

        def failing_cas_build(cmd, out, *, run, work=None):
            return 1, "error: x\n", "fail"

        seen.clear()
        with mock.patch.object(run_win_tests, "cas_build", side_effect=failing_cas_build), \
                mock.patch.object(run_win_tests.subprocess, "run", side_effect=fake_run):
            rc, out, _ = run_win_tests.run_cmds([build, ["ui/out/x_test.exe"]])
        self.assertEqual((rc, out, seen), (1, "error: x\n", []))

    def test_bad_inventory_never_falls_back_to_test(self):
        path = self.root / "inventory.tsv"
        for data, message in [(None, "Expected runtime inventory"), ("  ", "Empty runtime inventory"),
                              ("ZAN_ENTRY\tunknown\n", "Missing runtime actions")]:
            if data is not None:
                path.write_text(data)
            result = subprocess.run(
                [sys.executable, "-B", str(SCRIPTS / "real_browser/build_trace.py"), "--inventory", str(path)],
                cwd=self.root, env=dict(os.environ, PIONC="must-not-run-pionc"), capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(message.encode(), result.stderr)

    def test_module_selection(self):
        scripts = self.root / "ui/scripts"
        scripts.mkdir(parents=True)
        generator = scripts / "gen_icon_pack.py"
        shutil.copyfile(SCRIPTS / generator.name, generator)
        mapping = scripts / "icon_map.txt"
        mapping.write_text("a Alpha outlined\nb Beta filled\nc Alpha outlined\n")
        subprocess.run([sys.executable, "-I", str(generator), "--module-lists", str(self.root)], check=True)
        for style, component in [("outlined", "Alpha"), ("filled", "Beta")]:
            self.assertEqual((self.root / (style + ".list")).read_bytes(),
                             f"package/{component}/index.mjs\n".encode())

    @unittest.skipIf(os.name == "nt", "POSIX shell integration runs in native-ui-offline")
    def test_pinned_archive_and_legacy_cache(self):
        scripts = self.root / "ui/scripts"
        scripts.mkdir(parents=True)
        shutil.copyfile(SCRIPTS / "gen_icon_pack.py", scripts / "gen_icon_pack.py")
        script = (SCRIPTS / "deps-icons.sh").read_text()
        version = re.search(r"(?m)^VER=(.+)$", script)[1]
        src = self.root / "ui/deps/icon_pack_src"
        cache = src / (version + "-tgz")
        cache.mkdir(parents=True)
        body = b'maskId:"x",createElement("path",{d:"M0 0 L1 1",stroke:"black"})'
        for style in ("outlined", "filled"):
            path = cache / (style + ".tgz")
            with tarfile.open(path, "w:gz") as archive:
                for name in ("Alpha", "Beta"):
                    info = tarfile.TarInfo(f"package/{name}/index.mjs")
                    info.size = len(body)
                    archive.addfile(info, io.BytesIO(body))
            script = re.sub(style.upper() + "_SHA256=[0-9a-f]+",
                            style.upper() + "_SHA256=" + hashlib.sha256(path.read_bytes()).hexdigest(), script)
        (scripts / "deps-icons.sh").write_text(script)
        mapping = scripts / "icon_map.txt"

        def generate(name):
            mapping.write_text(f"first {name} outlined\nsecond Beta filled\n")
            return subprocess.run(["bash", str(scripts / "deps-icons.sh")], capture_output=True,
                                  env=dict(os.environ, ZAN_ICONS="central"))

        for name in ("Alpha", "Beta"):
            result = generate(name)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertFalse((src / version).exists())
        self.assertNotEqual(generate("Missing").returncode, 0)
        (cache / "filled.tgz").write_bytes(b"bad")
        self.assertIn(b"has SHA-256", generate("Beta").stderr)
        for style in ("outlined", "filled"):
            package = src / version / style / "package"
            (package / "Beta").mkdir(parents=True)
            (package / "package.json").write_text("{}")
            (package / "Beta/index.mjs").write_bytes(body)
        result = generate("Beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        for path in ("pion.toml", "src/pack.pion"):
            self.assertEqual((self.root / "ui/deps/icon_pack" / path).read_bytes(),
                             (self.root / "installer/deps/icon_pack" / path).read_bytes())

    @unittest.skipIf(os.name == "nt", "POSIX shell integration runs in native-ui-offline")
    def test_invar_icons_default_fetch_and_cache(self):
        scripts = self.root / "ui/scripts"
        scripts.mkdir(parents=True)
        shutil.copytree(SCRIPTS / "icon_pack_invar_icons", scripts / "icon_pack_invar_icons")
        origin = self.root / "invar-component-origin"
        src_dir = origin / "packages/invar_icons/src"
        src_dir.mkdir(parents=True)
        for name in ("data.pion", "draw.pion", "list.pion"):
            (src_dir / name).write_text(f"// stub {name}\n")
        subprocess.run(["git", "init", "-q"], cwd=origin, check=True)
        subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=origin, check=True)
        subprocess.run(["git", "config", "user.name", "Test"], cwd=origin, check=True)
        subprocess.run(["git", "add", "."], cwd=origin, check=True)
        subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=origin, check=True)
        rev = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=origin, text=True).strip()
        script = (SCRIPTS / "deps-icons.sh").read_text()
        script = re.sub(r"(?m)^INVAR_ICONS_REV=[0-9a-f]+$", f"INVAR_ICONS_REV={rev}", script)
        (scripts / "deps-icons.sh").write_text(script)

        env = dict(os.environ, INVAR_ICONS_REPO_URL=f"file://{origin}")
        env.pop("ZAN_ICONS", None)
        res = subprocess.run(["bash", str(scripts / "deps-icons.sh")], capture_output=True, text=True, env=env)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("(invar-icons)", res.stdout)
        for rel in ("pion.toml", "src/pack.pion", "src/data.pion", "src/draw.pion", "src/list.pion"):
            self.assertEqual((self.root / "ui/deps/icon_pack" / rel).read_bytes(),
                             (self.root / "installer/deps/icon_pack" / rel).read_bytes())
        # Second run reuses the cache offline without touching the origin repo.
        shutil.rmtree(origin)
        res2 = subprocess.run(["bash", str(scripts / "deps-icons.sh")], capture_output=True, text=True, env=env)
        self.assertEqual(res2.returncode, 0, res2.stderr)

    def test_win_test_workers_validation(self):
        self.assertEqual(resolve_workers({}), run_win_tests.WORKERS)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": ""}), run_win_tests.WORKERS)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": "3"}), 3)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": " 6 "}), 6)
        for bad in ("0", "-1", "abc", "1.5"):
            with self.assertRaises(ValueError):
                resolve_workers({"ZAN_WIN_TEST_WORKERS": bad})
        proc = subprocess.run(
            [sys.executable, str(SCRIPTS / "run_win_tests.py")],
            cwd=self.root,
            env=dict(os.environ, ZAN_WIN_TEST_WORKERS="0"),
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("Invalid ZAN_WIN_TEST_WORKERS", proc.stderr)

    def test_windows_discovery(self):
        cpp = self.root / "new_test.cc"
        cpp.write_text('#include "middle.h"\n', encoding="utf-8")
        (self.root / "middle.h").write_text('#include "inner.hpp"\n', encoding="utf-8")
        inner = self.root / "inner.hpp"
        inner.write_text('#include "middle.h"\n', encoding="utf-8")
        self.assertFalse(run_win_tests.needs_windows(str(cpp)))
        inner.write_text("#ifdef _WIN32\n#endif\n", encoding="utf-8")
        self.assertTrue(run_win_tests.needs_windows(str(cpp)))
        py = self.root / "new_test.py"
        for source in ('if sys.platform == "win32": pass', '#if BUILDFLAG(IS_WIN)', '#include "middle.h"'):
            py.write_text(source, encoding="utf-8")
            self.assertTrue(run_win_tests.needs_windows(str(py)), source)
        py.write_text('if sys.platform == "darwin": pass', encoding="utf-8")
        self.assertFalse(run_win_tests.needs_windows(str(py)))

    def test_windows_only_forwarding(self):
        for enabled in (False, True):
            args = ["--windows-only"] if enabled else []
            with mock.patch.object(sys, "argv", ["run_win_ci.py", *args]), \
                    mock.patch.object(run_win_ci, "run_win_ci") as launch, \
                    mock.patch.object(run_win_ci, "_run_step", return_value=(0, "")) as step:
                run_win_ci.main()
                run_win_ci.run_lane_b(launch.call_args.args[0], python_exe="python")
                self.assertEqual(step.call_args.args[0], ["python", "ui/scripts/run_win_tests.py", *args])

    def test_windows_reach_inventory(self):
        for reach_enabled in (True, False):
            for browser in (True, False):
                with self.subTest(reach_enabled=reach_enabled, browser=browser):
                    env = self._base_win_ci_env(browser_changed=browser)
                    if reach_enabled:
                        env["ZAN_REACH_DIR"] = str(self.root)
                    with mock.patch.object(run_win_ci, "_run_step", return_value=(0, "/mock/gpu/native\n")) as step:
                        rc, out, _ = run_win_ci.run_lane_a(env, cwd=str(self.root), python_exe="python")
                    self.assertEqual(rc, 0, out)
                    first, second, third = step.call_args_list[:3]
                    if reach_enabled:
                        self.assertEqual(first.args[0], ["python", "ui/scripts/pion_reach_cache.py", "mock-pionc", "shell_ui"])
                        self.assertEqual(second.args[0], ["python", "ui/scripts/pion_reach_cache.py", "mock-pionc", "zan_shell"])
                        self.assertEqual(first.kwargs["env"].get("ZAN_REACH_DIR"), str(self.root))
                        self.assertEqual(second.kwargs["env"].get("ZAN_REACH_DIR"), str(self.root))
                    else:
                        self.assertEqual(first.args[0], ["mock-pionc", "test", "ui/packages/shell_ui"])
                        self.assertEqual(second.args[0], ["mock-pionc", "test", "ui/packages/zan_shell"])
                    self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", first.kwargs["env"])
                    self.assertNotIn("PION_CAS_TRACE", first.kwargs["env"])
                    self.assertEqual(second.kwargs["env"].get("PION_CAS_TRACE"), "1")
                    self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", third.kwargs["env"])
                    self.assertNotIn("PION_CAS_TRACE", third.kwargs["env"])
                    if browser:
                        self.assertEqual(second.kwargs["env"]["ZAN_RUNTIME_INVENTORY_OUT"], env["INVENTORY"])
                    else:
                        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", second.kwargs["env"])

        # Pre-existing inventory fails closed before invoking zan_shell via pion_reach_cache.py.
        env = dict(self._base_win_ci_env(browser_changed=True), ZAN_REACH_DIR=str(self.root))
        inv_path = Path(env["INVENTORY"])
        inv_path.write_text("stale\n", encoding="utf-8")
        try:
            with mock.patch.object(run_win_ci, "_run_step", return_value=(0, "")) as step:
                rc, out, _ = run_win_ci.run_lane_a(env, cwd=str(self.root), python_exe="python")
            self.assertEqual(rc, 1)
            self.assertIn("runtime inventory path already exists", out)
            self.assertEqual([call.args[0] for call in step.call_args_list], [
                ["python", "ui/scripts/pion_reach_cache.py", "mock-pionc", "shell_ui"],
            ])
        finally:
            inv_path.unlink(missing_ok=True)

        # Windows-style backslash paths pass through run_lane_a verbatim.
        win_reach = r"D:\a\_temp\zan-reach"
        win_inv = r"D:\a\_temp\zan-inventory-1-1.tsv"
        env = dict(self._base_win_ci_env(browser_changed=True), ZAN_REACH_DIR=win_reach, INVENTORY=win_inv)
        with mock.patch.object(run_win_ci.os.path, "exists", return_value=False), \
                mock.patch.object(run_win_ci, "_run_step", return_value=(0, "/mock/gpu/native\n")) as step:
            rc, out, _ = run_win_ci.run_lane_a(env, cwd=str(self.root), python_exe="python")
        self.assertEqual(rc, 0, out)
        second = step.call_args_list[1]
        self.assertEqual(second.args[0], ["python", "ui/scripts/pion_reach_cache.py", "mock-pionc", "zan_shell"])
        self.assertEqual(second.kwargs["env"]["ZAN_REACH_DIR"], win_reach)
        self.assertEqual(second.kwargs["env"]["ZAN_RUNTIME_INVENTORY_OUT"], win_inv)

        # Non-zero exit from zan_shell reach wrapper stops Lane A before dll build.
        env = dict(self._base_win_ci_env(browser_changed=False), ZAN_REACH_DIR=str(self.root))
        with mock.patch.object(run_win_ci, "_run_step", side_effect=[(0, "shell ok\n"), (7, "zan fail\n")]) as step:
            rc, out, _ = run_win_ci.run_lane_a(env, cwd=str(self.root), python_exe="python")
        self.assertEqual(rc, 7)
        self.assertIn("zan fail", out)
        self.assertEqual(len(step.call_args_list), 2)

        # UTF-8 stream helper configures stdout/stderr with utf-8 + replace when reconfigure exists.
        mock_out = mock.Mock()
        mock_err = mock.Mock()
        with mock.patch.object(pion_reach_cache.sys, "stdout", mock_out), \
                mock.patch.object(pion_reach_cache.sys, "stderr", mock_err):
            pion_reach_cache._configure_utf8_streams()
        mock_out.reconfigure.assert_called_once_with(encoding="utf-8", errors="replace")
        mock_err.reconfigure.assert_called_once_with(encoding="utf-8", errors="replace")

    def test_reach_baselines_and_publication(self):
        package = "zan_shell"
        baseline = self.root / "zan_shell.json"
        inv = self.root / "inventory.tsv"
        entry = {"package": package, "stable_id": package, "env_fp": "a" * 64,
                 "tests": [{"name": "example", "fp": "b" * 64}]}
        snapshot = {"format": "reach-snap-v1", "hash_mode": "noline-v1", "verified": True, "packages": [entry]}
        good = json.dumps(snapshot)
        passed = {"ok": True, "packages": [package], "total": 1, "passed": 1, "failed": 0}
        selection = {"package": package, "selected": 0, "candidates": 1, "skipped": 1, "fallback_reason": None}
        skipped = dict(passed, total=0, passed=0, selection={"mode": "affected", "packages": [selection]})
        affected_selected = dict(passed, selection={"mode": "affected", "packages": [
            dict(selection, selected=1, skipped=0)]})
        affected_fallback = dict(passed, selection={"mode": "affected", "packages": [
            dict(selection, fallback_reason="env_changed", selected=1, skipped=0)]})

        def check(source, affected, *, inventory="", report=passed, rc=0, output=good, success=True,
                  preexist=None, main_inv=None, inv_report=passed, inv_rc=0, inv_out="ZAN_ENTRY\tok\n",
                  inv_raw=None, inv_symlink=False, expect_calls=1, expect_rerun=False, mark="0"):
            baseline.unlink(missing_ok=True)
            ran = self.root / (package + ".ran")
            ran.write_text("stale\n", encoding="utf-8")
            if os.path.lexists(inv):
                if os.path.isdir(inv) and not os.path.islink(inv):
                    inv.rmdir()
                else:
                    inv.unlink()
            if source is not None:
                baseline.write_text(source, encoding="utf-8")
            if preexist == "file":
                inv.write_text("stale\n", encoding="utf-8")
            elif preexist == "empty":
                inv.write_text("", encoding="utf-8")
            elif preexist == "dir":
                inv.mkdir()
            elif preexist == "symlink":
                inv.symlink_to(self.root / "missing-target")
            calls = []

            def compile_tests(cmd, **kwargs):
                calls.append(list(cmd))
                if len(calls) == 1:
                    self.assertEqual("--affected-from" in cmd, affected)
                    if affected:
                        self.assertEqual(cmd[cmd.index("--affected-from") + 1], str(baseline))
                    Path(cmd[cmd.index("--write-reach") + 1]).write_text(output, encoding="utf-8")
                    if main_inv is not None and inventory:
                        Path(inventory).write_text(main_inv, encoding="utf-8")
                    return subprocess.CompletedProcess(cmd, rc, json.dumps(report).encode())
                self.assertEqual(cmd, [
                    "pionc", "test", "--json", "--filter", pion_reach_cache.INVENTORY_TEST,
                    "ui/packages/" + package,
                ])
                self.assertNotIn("--write-reach", cmd)
                self.assertNotIn("--affected-from", cmd)
                self.assertEqual(os.environ.get(pion_reach_cache.INVENTORY_ENV), inventory)
                if inv_symlink:
                    target = self.root / "inv-real.tsv"
                    target.write_text("ZAN_ENTRY\tok\n", encoding="utf-8")
                    Path(inventory).symlink_to(target)
                elif inv_out is not None:
                    Path(inventory).write_text(inv_out, encoding="utf-8")
                payload = inv_raw if inv_raw is not None else json.dumps(inv_report).encode()
                return subprocess.CompletedProcess(cmd, inv_rc, payload)

            with mock.patch.dict(os.environ, {"ZAN_RUNTIME_INVENTORY_OUT": inventory,
                                              pion_reach_cache.MARK_RAN_ENV: mark}), \
                    mock.patch.object(subprocess, "run", side_effect=compile_tests), \
                    mock.patch("sys.stdout"), mock.patch("sys.stderr"):
                result = pion_reach_cache.run("pionc", package, self.root)
            self.assertEqual(result == 0, success)
            self.assertEqual(len(calls), expect_calls)
            self.assertEqual(len(calls) == 2, expect_rerun)
            self.assertEqual(baseline.read_text(encoding="utf-8") if baseline.exists() else None,
                             good if success else source)
            # The merge queue uploads the snapshot by this mark; no other run writes one or keeps a stale one.
            if success:
                self.assertEqual(ran.exists(), mark == "1" and report["total"] > 0)

        for invalid in (None, "{", "null", good.replace(package, "other"), good.replace("snap-v1", "snap-v2"),
                        json.dumps(dict(snapshot, verified=False)), json.dumps(dict(snapshot, packages=[]))):
            check(invalid, False)
        check(good, True, report=skipped)
        check(good, True, report=affected_fallback)
        for mark in ("", "0", "1"):
            check(None, False, mark=mark)
            check(good, True, report=affected_selected, mark=mark)
            check(good, True, report=skipped, mark=mark)
        check(None, False, rc=1, success=False)
        check(None, False, report=dict(passed, failed=1), success=False)
        check(None, False, report=dict(passed, ok=False), success=False)
        check(None, False, output="", success=False)
        check(None, False, output=good.replace(package, "other"), success=False)
        check(good, True, report=passed, success=False)

        inv_str = str(inv)
        # Positive: skipped main run triggers one exact --filter rerun without --write-reach.
        check(good, True, inventory=inv_str, report=skipped, expect_calls=2, expect_rerun=True)
        # Positive: main run already wrote inventory (affected selected, fallback, full suite) -> no rerun.
        check(good, True, inventory=inv_str, report=affected_selected, main_inv="ZAN_ENTRY\tok\n")
        check(good, True, inventory=inv_str, report=affected_fallback, main_inv="ZAN_ENTRY\tok\n")
        check(None, False, inventory=inv_str, main_inv="ZAN_ENTRY\tok\n")
        # Negative: pre-existing output path (non-empty, empty, directory, dangling symlink) fails closed before running.
        check(good, True, inventory=inv_str, preexist="file", success=False, expect_calls=0)
        check(good, True, inventory=inv_str, preexist="empty", success=False, expect_calls=0)
        check(good, True, inventory=inv_str, preexist="dir", success=False, expect_calls=0)
        if os.name != "nt":
            check(good, True, inventory=inv_str, preexist="symlink", success=False, expect_calls=0)
        # Negative: rerun report/output anomalies fail closed without updating baseline.
        check(good, True, inventory=inv_str, report=skipped, inv_rc=1, success=False, expect_calls=2, expect_rerun=True)
        for bad_report in (
            dict(passed, ok=False),
            dict(passed, packages=["other"]),
            dict(passed, total=0, passed=0),
            dict(passed, total=2, passed=2),
            dict(passed, passed=0),
            dict(passed, failed=1),
            dict(passed, total=True),
        ):
            check(good, True, inventory=inv_str, report=skipped, inv_report=bad_report,
                  success=False, expect_calls=2, expect_rerun=True)
        check(good, True, inventory=inv_str, report=skipped, inv_raw=b"{", success=False,
              expect_calls=2, expect_rerun=True)
        check(good, True, inventory=inv_str, report=skipped, inv_out=None, success=False,
              expect_calls=2, expect_rerun=True)
        check(good, True, inventory=inv_str, report=skipped, inv_out="", success=False,
              expect_calls=2, expect_rerun=True)
        if os.name != "nt":
            check(good, True, inventory=inv_str, report=skipped, inv_symlink=True, success=False,
                  expect_calls=2, expect_rerun=True)
        # Negative: main run leaving empty file, or missing file when all tests ran (full/fallback/affected_selected), fail closed.
        check(good, True, inventory=inv_str, report=skipped, main_inv="", success=False)
        check(None, False, inventory=inv_str, success=False)
        check(None, False, inventory=inv_str, main_inv="", success=False)
        check(good, True, inventory=inv_str, report=affected_fallback, success=False)
        check(good, True, inventory=inv_str, report=affected_selected, success=False)

    def test_reach_inventory_sidecar(self):
        package = "zan_shell"
        inv_name = pion_reach_cache.INVENTORY_TEST
        env_fp = "1" * 64
        inv_fp = "2" * 64
        other_fp = "3" * 64
        new_inv_fp = "4" * 64
        new_env_fp = "5" * 64
        other_fp_2 = "6" * 64
        inv_data = b"ZAN_ENTRY\tok\n"
        new_inv_data = b"ZAN_ENTRY\tupdated\n"
        baseline = self.root / f"{package}.json"
        tsv_sidecar = self.root / f"{package}.inventory.tsv"
        meta_sidecar = self.root / f"{package}.inventory.json"
        inv = self.root / "inventory.tsv"

        def make_snap(efp, tests):
            return json.dumps({
                "format": "reach-snap-v1",
                "hash_mode": "noline-v1",
                "verified": True,
                "packages": [{
                    "package": package,
                    "stable_id": package,
                    "env_fp": efp,
                    "tests": [{"name": name, "fp": fp} for name, fp in tests],
                }],
            })

        base_snap = make_snap(env_fp, [(inv_name, inv_fp), ("other", other_fp)])
        skipped = {
            "ok": True, "packages": [package], "total": 0, "passed": 0, "failed": 0,
            "selection": {"mode": "affected", "packages": [
                {"package": package, "selected": 0, "candidates": 2, "skipped": 2, "fallback_reason": None},
            ]},
        }
        one_selected = {
            "ok": True, "packages": [package], "total": 1, "passed": 1, "failed": 0,
            "selection": {"mode": "affected", "packages": [
                {"package": package, "selected": 1, "candidates": 2, "skipped": 1, "fallback_reason": None},
            ]},
        }
        full_passed = {"ok": True, "packages": [package], "total": 2, "passed": 2, "failed": 0}
        inv_passed = {"ok": True, "packages": [package], "total": 1, "passed": 1, "failed": 0}

        def reset_files():
            for p in (baseline, tsv_sidecar, meta_sidecar, inv):
                if os.path.lexists(p):
                    p.unlink()

        def run_case(*, base_text, fresh_text, report, inventory="", seed="", main_inv=None,
                     inv_rc=0, inv_out=new_inv_data, inv_report=inv_passed, expect_rc=0,
                     expect_calls=1, expect_tag="", expect_seed_env=False):
            calls = []

            def fake_run(cmd, **kwargs):
                calls.append((list(cmd), kwargs.get("env")))
                if len(calls) == 1:
                    Path(cmd[cmd.index("--write-reach") + 1]).write_text(fresh_text, encoding="utf-8")
                    if main_inv is not None and inventory:
                        Path(inventory).write_bytes(main_inv)
                    return subprocess.CompletedProcess(cmd, 0, json.dumps(report).encode())
                self.assertEqual(cmd, [
                    "pionc", "test", "--json", "--filter", inv_name, "ui/packages/" + package,
                ])
                env_used = kwargs.get("env")
                if expect_seed_env:
                    self.assertIsNotNone(env_used)
                    out_target = Path(env_used[pion_reach_cache.INVENTORY_ENV])
                    self.assertNotEqual(out_target, inv)
                else:
                    out_target = Path(inventory)
                if inv_out is not None:
                    out_target.write_bytes(inv_out)
                return subprocess.CompletedProcess(cmd, inv_rc, json.dumps(inv_report).encode())

            if base_text is not None:
                baseline.write_text(base_text, encoding="utf-8")
            env_patch = {
                pion_reach_cache.INVENTORY_ENV: inventory,
                pion_reach_cache.SEED_INVENTORY_ENV: seed,
            }
            out = io.StringIO()
            out.buffer = io.BytesIO()
            with mock.patch.dict(os.environ, env_patch), \
                    mock.patch.object(subprocess, "run", side_effect=fake_run), \
                    mock.patch("sys.stdout", out), mock.patch("sys.stderr"):
                rc = pion_reach_cache.run("pionc", package, self.root)
            self.assertEqual(rc, expect_rc)
            self.assertEqual(len(calls), expect_calls)
            if expect_tag:
                self.assertIn(expect_tag, out.getvalue())
            return out.getvalue()

        # 1. Sidecar hit (exact match & unrelated test fp changed) avoids --filter rerun.
        reset_files()
        pion_reach_cache.publish_inventory_sidecar(self.root, package, env_fp, inv_fp, inv_data)
        run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, inventory=str(inv),
                 expect_calls=1, expect_tag="inventory=cached")
        self.assertEqual(inv.read_bytes(), inv_data)
        self.assertEqual(baseline.read_text(encoding="utf-8"), base_snap)

        inv.unlink()
        unrelated_snap = make_snap(env_fp, [(inv_name, inv_fp), ("other", other_fp_2)])
        run_case(base_text=base_snap, fresh_text=unrelated_snap, report=one_selected, inventory=str(inv),
                 expect_calls=1, expect_tag="inventory=cached")
        self.assertEqual(inv.read_bytes(), inv_data)
        self.assertEqual(baseline.read_text(encoding="utf-8"), unrelated_snap)

        # 2. Fail-closed sidecar validation falls back to --filter rerun (read-only PR mode leaves sidecar untouched).
        bad_cases = (
            ("missing_tsv", lambda: tsv_sidecar.unlink(), base_snap, base_snap),
            ("missing_json", lambda: meta_sidecar.unlink(), base_snap, base_snap),
            ("bad_format", lambda: meta_sidecar.write_text(json.dumps({
                "format": "wrong-v0", "package": package, "env_fp": env_fp, "test_fp": inv_fp,
                "inventory_sha256": hashlib.sha256(inv_data).hexdigest(),
            }), encoding="utf-8"), base_snap, base_snap),
            ("wrong_pkg", lambda: meta_sidecar.write_text(json.dumps({
                "format": pion_reach_cache.INVENTORY_SIDECAR_FORMAT, "package": "shell_ui",
                "env_fp": env_fp, "test_fp": inv_fp,
                "inventory_sha256": hashlib.sha256(inv_data).hexdigest(),
            }), encoding="utf-8"), base_snap, base_snap),
            ("env_drift_sidecar", lambda: None, base_snap, make_snap(new_env_fp, [(inv_name, inv_fp), ("other", other_fp)])),
            ("test_fp_drift_sidecar", lambda: None, base_snap, make_snap(env_fp, [(inv_name, new_inv_fp), ("other", other_fp)])),
            ("bad_sha256", lambda: tsv_sidecar.write_bytes(b"corrupt\n"), base_snap, base_snap),
            ("empty_tsv", lambda: tsv_sidecar.write_bytes(b""), base_snap, base_snap),
            ("base_env_mismatch", lambda: pion_reach_cache.publish_inventory_sidecar(
                self.root, package, new_env_fp, inv_fp, inv_data
            ), base_snap, make_snap(new_env_fp, [(inv_name, inv_fp), ("other", other_fp)])),
            ("base_test_fp_mismatch", lambda: pion_reach_cache.publish_inventory_sidecar(
                self.root, package, env_fp, new_inv_fp, inv_data
            ), base_snap, make_snap(env_fp, [(inv_name, new_inv_fp), ("other", other_fp)])),
            ("deleted_inv_test", lambda: None, make_snap(env_fp, [("other", other_fp)]), make_snap(env_fp, [("other", other_fp)])),
        )
        for label, mutate, b_snap, f_snap in bad_cases:
            with self.subTest(fallback=label):
                reset_files()
                pion_reach_cache.publish_inventory_sidecar(self.root, package, env_fp, inv_fp, inv_data)
                mutate()
                meta_before = meta_sidecar.read_bytes() if meta_sidecar.exists() else None
                run_case(base_text=b_snap, fresh_text=f_snap,
                         report=dict(skipped, total=0, passed=0, selection={"mode": "affected", "packages": [{
                             "package": package, "selected": 0, "candidates": len(json.loads(f_snap)["packages"][0]["tests"]),
                             "skipped": len(json.loads(f_snap)["packages"][0]["tests"]), "fallback_reason": None,
                         }]}),
                         inventory=str(inv), seed="0", expect_calls=2, expect_tag="inventory=rerun")
                self.assertEqual(inv.read_bytes(), new_inv_data)
                self.assertEqual(meta_sidecar.read_bytes() if meta_sidecar.exists() else None, meta_before)

        if os.name != "nt":
            reset_files()
            real_target = self.root / "real-sidecar.tsv"
            real_target.write_bytes(inv_data)
            pion_reach_cache.publish_inventory_sidecar(self.root, package, env_fp, inv_fp, inv_data)
            tsv_sidecar.unlink()
            tsv_sidecar.symlink_to(real_target)
            try:
                run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, inventory=str(inv),
                         seed="0", expect_calls=2, expect_tag="inventory=rerun")
                self.assertEqual(inv.read_bytes(), new_inv_data)
            finally:
                real_target.unlink(missing_ok=True)

        # 3. ZAN_REACH_SEED_INVENTORY=1 with inv_path unset (push: main / schedule when browser=false).
        # 3a. Missing sidecar -> seeds via 2nd call with temp inventory output.
        reset_files()
        run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, seed="1",
                 expect_calls=2, expect_tag="inventory=seeded", expect_seed_env=True)
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, inv_fp), new_inv_data)

        # 3b. Matching sidecar already present -> 0ms kept (1 call only).
        run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, seed="1",
                 expect_calls=1, expect_tag="inventory=kept")
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, inv_fp), new_inv_data)

        # 3c. Inventory test fingerprint drifted -> re-seeds sidecar on main push immediately.
        drifted_snap = make_snap(env_fp, [(inv_name, new_inv_fp), ("other", other_fp)])
        run_case(base_text=base_snap, fresh_text=drifted_snap, report=one_selected, seed="1",
                 inv_out=inv_data, expect_calls=2, expect_tag="inventory=seeded", expect_seed_env=True)
        self.assertIsNone(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, inv_fp))
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, new_inv_fp), inv_data)

        # 3d. Seed failure leaves prior baseline and sidecar untouched.
        stale_snap = make_snap(env_fp, [(inv_name, other_fp_2), ("other", other_fp)])
        run_case(base_text=drifted_snap, fresh_text=stale_snap, report=one_selected, seed="1",
                 inv_rc=1, expect_rc=1, expect_calls=2, expect_seed_env=True)
        self.assertEqual(baseline.read_text(encoding="utf-8"), drifted_snap)
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, new_inv_fp), inv_data)

        # 3e. Inventory test deleted -> clears stale sidecar without writing dirty metadata.
        no_inv_snap = make_snap(env_fp, [("other", other_fp)])
        run_case(base_text=drifted_snap, fresh_text=no_inv_snap,
                 report=dict(skipped, selection={"mode": "affected", "packages": [
                     {"package": package, "selected": 0, "candidates": 1, "skipped": 1, "fallback_reason": None},
                 ]}),
                 seed="1", expect_calls=1, expect_tag="inventory=missing")
        self.assertFalse(tsv_sidecar.exists())
        self.assertFalse(meta_sidecar.exists())
        self.assertEqual(baseline.read_text(encoding="utf-8"), no_inv_snap)

        # 4. ZAN_REACH_SEED_INVENTORY=1 with inv_path set publishes sidecar on main write and rerun,
        #    and clears stale sidecar when inventory test disappears.
        reset_files()
        run_case(base_text=None, fresh_text=base_snap, report=full_passed, inventory=str(inv), seed="1",
                 main_inv=inv_data, expect_calls=1)
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, inv_fp), inv_data)

        reset_files()
        run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, inventory=str(inv), seed="1",
                 inv_out=new_inv_data, expect_calls=2, expect_tag="inventory=rerun")
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, package, env_fp, inv_fp), new_inv_data)

        reset_files()
        pion_reach_cache.publish_inventory_sidecar(self.root, package, env_fp, inv_fp, inv_data)
        run_case(base_text=None, fresh_text=no_inv_snap,
                 report={"ok": True, "packages": [package], "total": 1, "passed": 1, "failed": 0},
                 inventory=str(inv), seed="1", main_inv=inv_data, expect_calls=1)
        self.assertFalse(tsv_sidecar.exists())
        self.assertFalse(meta_sidecar.exists())

        # 5. ZAN_REACH_SEED_INVENTORY=0 with inv_path unset never creates a sidecar.
        reset_files()
        run_case(base_text=base_snap, fresh_text=base_snap, report=skipped, seed="0", expect_calls=1)
        self.assertFalse(tsv_sidecar.exists())
        self.assertFalse(meta_sidecar.exists())

        # 6. Helper validation guards.
        with self.assertRaises(ValueError):
            pion_reach_cache.publish_inventory_sidecar(self.root, package, env_fp, inv_fp, b"")
        with self.assertRaises(ValueError):
            pion_reach_cache.publish_inventory_sidecar(self.root, package, "bad", inv_fp, inv_data)

    def _base_win_ci_env(self, *, browser_changed: bool = True):
        inv = self.root / "inventory.tsv"
        cdb = self.root / "cdb.exe"
        cdb.write_text("mock cdb", encoding="utf-8")
        return {
            "PIONC": "mock-pionc",
            "CC": "mock-clang",
            "ZAN_WIN_DUMPBIN": "mock-dumpbin",
            "ZAN_WIN_CDB_PATH": str(cdb),
            "ZAN_BROWSER_CHANGED": "true" if browser_changed else "false",
            "INVENTORY": str(inv),
            "ZAN_RUNTIME_INVENTORY_OUT": "stale-leaked-env",
            "INVAR_NO_DCOMP": "stale",
            "INVAR_ALLOW_OPAQUE_CLEAR": "stale",
        }

    def test_run_win_ci_parallel_lane_a_order(self):
        env = self._base_win_ci_env(browser_changed=True)
        barrier = threading.Barrier(2, timeout=5.0)
        overlap = threading.Barrier(2, timeout=5.0)
        gpu_threads = []
        lane_a_steps: list[tuple[list[str], dict[str, str]]] = []
        lane_b_steps: list[tuple[list[str], dict[str, str]]] = []
        prebuild_steps: list[tuple[list[str], dict[str, str]]] = []
        lock = threading.Lock()
        smoke_exec = str(self.root / "ui" / "out" / "win_embed_smoke.exe")

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if cmd_list[:4] == ["mock-pionc", "build", "--locked", "updater/pion/updater"]:
                # Runs only after all Lane A Pion steps (shell_ui, zan_shell, dll, build_trace, remote_dll, gpu_native_fetch) finished:
                # strictly one pionc writes PION_CACHE_DIR at a time.
                with lock:
                    self.assertGreaterEqual(len(lane_a_steps), 6)
                    prebuild_steps.append((cmd_list, dict(env)))
                return 0, "updater built\n"
            if len(cmd_list) >= 2 and cmd_list[1] == "ui/scripts/run_win_tests.py":
                barrier.wait()
                with lock:
                    lane_b_steps.append((cmd_list, dict(env)))
                return 0, "WIN_OFFLINE_TESTS_OK\n"
            if cmd_list[:3] == ["mock-pionc", "test", "ui/packages/shell_ui"]:
                barrier.wait()
            if cmd_list[:4] == ["mock-pionc", "build", "--no-main", "--emit-cdylib"]:
                dll = self.root / cmd_list[4]
                dll.parent.mkdir(parents=True, exist_ok=True)
                dll.write_bytes(b"MZ" + b"\x00" * 100)
            with lock:
                lane_a_steps.append((cmd_list, dict(env)))
            if "--expect-clear-fail" in cmd_list or "--prod-out" in cmd_list:
                overlap.wait()
            if (("--prod-out" in cmd_list and "ui/scripts/build-win-gpu.py" in cmd_list) or
                "ui/deps/invar/packages/host/wire/iv_wire.c" in cmd_list or
                "ui/deps/invar/packages/host_remote/native/remote_ops.c" in cmd_list or
                "ui/scripts/remote_win_gpu_test.cpp" in cmd_list or
                os.path.join("ui", "out", "remote_win_gpu_test.o") in cmd_list):
                gpu_threads.append(threading.current_thread())
            if cmd_list[0].endswith("remote_win_gpu_test.exe"):
                self.assertEqual(len(gpu_threads), 5)
                self.assertFalse(gpu_threads[0].is_alive())
            if "--resolve-gpu-native-dir" in cmd_list:
                return 0, "/mock/gpu/native\n"
            if cmd_list[0] == "mock-dumpbin":
                return 0, "  1000 entry point\n  2 subsystem\n  2022 characteristics\n  ignored line\n"
            return 0, f"ok {' '.join(cmd_list)}\n"

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)

        # zan-updater was built once after the Pion steps, and Lane B runs that binary instead of building it.
        self.assertEqual(len(prebuild_steps), 1)
        updater_bin = prebuild_steps[0][0][5]
        self.assertEqual(prebuild_steps[0][0][4], "-o")
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", prebuild_steps[0][1])
        self.assertEqual(lane_b_steps[0][1].get("ZAN_PREBUILT_UPDATER_BIN"), updater_bin)
        ready_file = lane_b_steps[0][1].get("ZAN_PREBUILT_UPDATER_READY_FILE")
        self.assertEqual(ready_file, os.path.join(os.path.dirname(updater_bin), "updater_ready"))
        self.assertFalse(any("ZAN_PREBUILT_UPDATER_READY_FILE" in e for _, e in lane_a_steps))
        self.assertFalse(any("ZAN_PREBUILT_UPDATER_BIN" in e for _, e in lane_a_steps))

        # Lane B received ZAN_WIN_TEST_WORKERS=2 and cleaned Lane A env vars.
        self.assertEqual(len(lane_b_steps), 1)
        self.assertEqual(lane_b_steps[0][1].get("ZAN_WIN_TEST_WORKERS"), "2")
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", lane_b_steps[0][1])
        self.assertNotIn("INVAR_NO_DCOMP", lane_b_steps[0][1])
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", lane_b_steps[0][1])

        # Only steps 8..15 may interleave. Check each stream in actual invocation order.
        self.assertEqual(len(lane_a_steps), 17)
        self.assertEqual(len(set(gpu_threads)), 1)
        parallel = lane_a_steps[8:16]
        smoke = [step for step in parallel if step[0][0] == smoke_exec]
        gpu = [step for step in parallel if step[0][0] != smoke_exec]
        self.assertEqual((len(smoke), len(gpu)), (3, 5))
        lane_a_steps[8:16] = smoke + gpu
        cmds = [c for c, _ in lane_a_steps]
        envs = [e for _, e in lane_a_steps]
        remote_test_exec = str(self.root / "ui" / "out" / "remote_win_gpu_test.exe")
        self.assertEqual(len(cmds), 17)
        self.assertEqual(cmds[0], ["mock-pionc", "test", "ui/packages/shell_ui"])
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", envs[0])
        self.assertEqual(cmds[1], ["mock-pionc", "test", "ui/packages/zan_shell"])
        self.assertEqual(envs[1].get("ZAN_RUNTIME_INVENTORY_OUT"), env["INVENTORY"])
        self.assertEqual(cmds[2][:4], ["mock-pionc", "build", "--no-main", "--emit-cdylib"])
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", envs[2])
        self.assertEqual(cmds[3], ["mock-py", "-B", "ui/scripts/build-win-remote.py", "--out", os.path.join("ui", "out", "zan_remote.dll")])
        self.assertEqual(cmds[4], ["mock-py", "-B", "ui/scripts/real_browser/build_trace.py", "--inventory", env["INVENTORY"]])
        self.assertEqual(cmds[5], ["mock-py", "-B", "ui/scripts/build-win-gpu.py", "--resolve-gpu-native-dir"])
        self.assertEqual(cmds[6][0], "mock-clang")
        self.assertIn("-Wl,/STACK:16777216", cmds[6])
        self.assertEqual(cmds[7][0], "mock-dumpbin")
        self.assertEqual(cmds[8], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll"), "--expect-clear-fail"])
        self.assertEqual(envs[8].get("INVAR_NO_DCOMP"), "1")
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", envs[8])
        self.assertEqual(cmds[9], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll"), "--sidebar-corners", os.path.join("ui", "out", "corners")])
        self.assertNotIn("INVAR_NO_DCOMP", envs[9])
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", envs[9])
        self.assertEqual(cmds[10], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll")])
        self.assertNotIn("INVAR_NO_DCOMP", envs[10])
        self.assertEqual(envs[10].get("INVAR_ALLOW_OPAQUE_CLEAR"), "1")
        self.assertEqual(cmds[11], [
            "mock-py", "-B", "ui/scripts/build-win-gpu.py",
            "--gpu-native-dir", "/mock/gpu/native",
            "--prod-out", os.path.join("ui", "out", "zan_invar_gpu.dll"),
            "--test-out", os.path.join("ui", "out", "zan_invar_gpu_test.dll"),
        ])
        iv_wire_obj_rel = os.path.join("ui", "out", "remote_win_gpu_iv_wire.o")
        self.assertEqual(cmds[12], [
            "mock-clang", "-O2", "-c", "-Iui/deps/invar/packages/host/wire",
            "ui/deps/invar/packages/host/wire/iv_wire.c", "-o", iv_wire_obj_rel,
        ])
        remote_ops_obj_rel = os.path.join("ui", "out", "remote_win_gpu_remote_ops.o")
        self.assertEqual(cmds[13], [
            "mock-clang", "-O2", "-c",
            "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote",
            "-Iui/deps/invar/packages/host_remote/native",
            "ui/deps/invar/packages/host_remote/native/remote_ops.c",
            "-o", remote_ops_obj_rel,
        ])
        remote_test_obj_rel = os.path.join("ui", "out", "remote_win_gpu_test.o")
        remote_test_obj_abs = os.path.join(str(self.root), remote_test_obj_rel)
        self.assertEqual(cmds[14], [
            "mock-clang", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
            "-Iengine/overlay/gpu/ipc/service/zan", "-Iengine/overlay/chrome/browser/ui/zan",
            "-Iui/native", "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote", "-Iui/deps/invar/packages/host_remote/native",
            "-c", "ui/scripts/remote_win_gpu_test.cpp",
            "-o", remote_test_obj_abs,
        ])
        import cpp_host_harness
        self.assertTrue(cpp_host_harness._Build(cmds[14], remote_test_obj_abs, str(self.root)).eligible())
        self.assertEqual(cmds[15], [
            "mock-clang", remote_test_obj_rel, iv_wire_obj_rel, remote_ops_obj_rel,
            "-ld3d11", "-ldxgi", "-lole32",
            "-o", os.path.join("ui", "out", "remote_win_gpu_test.exe"),
        ])
        self.assertEqual(envs[11:17], [envs[9]] * 6)
        self.assertEqual(cmds[16], [
            remote_test_exec,
            os.path.join("ui", "out", "zan_remote.dll"),
            os.path.join("ui", "out", "zan_invar_gpu.dll"),
            os.path.join("ui", "out", "zan_invar_gpu_test.dll"),
        ])

        out = buf.getvalue()
        self.assertIn("entry point", out)
        self.assertNotIn("ignored line", out)
        self.assertIn("WIN_CI_LANES:", out)
        # Timing output is deterministic regardless of thread scheduling.
        self.assertRegex(out, r"LANE_A_STEPS: shell_ui [0-9.]+s, zan_shell [0-9.]+s, dll [0-9.]+s, remote_dll [0-9.]+s, "
                              r"build_trace [0-9.]+s, gpu_native_fetch [0-9.]+s, win_embed_smoke\.c [0-9.]+s, dumpbin [0-9.]+s, smoke_r1 [0-9.]+s, "
                              r"smoke_r2 [0-9.]+s, smoke_r3 [0-9.]+s, gpu_dlls [0-9.]+s, "
                              r"iv_wire\.c [0-9.]+s, remote_ops\.c [0-9.]+s, remote_win_gpu_test\.cpp [0-9.]+s, remote_win_gpu_test\.link [0-9.]+s, "
                              r"smoke [0-9.]+s, gpu_build [0-9.]+s, parallel_wall [0-9.]+s, remote_win_gpu_test [0-9.]+s\n")

    def test_parallel_tail_failures_drain_both_sides_before_return(self):
        base = self._base_win_ci_env(browser_changed=False)
        parent = threading.current_thread()
        for smoke_rc, gpu_rc in ((23, 0), (0, 37), (23, 37), (None, 0), (0, None), (None, None)):
            with self.subTest(smoke=smoke_rc, gpu=gpu_rc):
                barrier = threading.Barrier(2, timeout=5.0)
                smoke, gpu, warp = [], [], []

                def fake_run(cmd, *, env, cwd):
                    if cmd[0].endswith("win_embed_smoke.exe"):
                        smoke.append(threading.current_thread())
                        steps, code, name = smoke, smoke_rc, "smoke"
                    elif (("--prod-out" in cmd and "ui/scripts/build-win-gpu.py" in cmd) or
                          "ui/deps/invar/packages/host/wire/iv_wire.c" in cmd or
                          "ui/deps/invar/packages/host_remote/native/remote_ops.c" in cmd or
                          "ui/scripts/remote_win_gpu_test.cpp" in cmd or
                          os.path.join("ui", "out", "remote_win_gpu_test.o") in cmd):
                        gpu.append(threading.current_thread())
                        steps, code, name = gpu, gpu_rc, "gpu"
                    else:
                        if "--resolve-gpu-native-dir" in cmd:
                            return 0, "/mock/gpu/native\n"
                        if cmd[0].endswith("remote_win_gpu_test.exe"):
                            warp.append(cmd)
                        return 0, ""
                    if len(steps) == 1:
                        barrier.wait()
                    if len(steps) == 2:
                        if code is None:
                            raise OSError(name + " launch failed")
                        return code, name + " second\n"
                    return 0, name + str(len(steps)) + "\n"

                with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run):
                    rc, out, _ = run_win_ci.run_lane_a(base, cwd=str(self.root))
                self.assertEqual(warp, [])
                self.assertEqual(smoke, [parent] * (3 if smoke_rc == 0 else 2))
                self.assertEqual(len(gpu), 5 if gpu_rc == 0 else 2)
                self.assertNotIn(parent, gpu)
                self.assertFalse(any(thread.is_alive() for thread in gpu))
                for name, code in (("smoke", smoke_rc), ("gpu", gpu_rc)):
                    self.assertIn(name + "1\n", out)
                    self.assertIn(name + (" launch failed" if code is None else " second\n"), out)
                    if code == 0:
                        self.assertIn(name + "3\n", out)
                        if name == "gpu":
                            self.assertIn("gpu4\n", out)
                            self.assertIn("gpu5\n", out)
                expected_smoke = 1 if smoke_rc is None else smoke_rc
                expected_gpu = 1 if gpu_rc is None else gpu_rc
                self.assertEqual(rc, expected_smoke or expected_gpu)
                self.assertIn(f"smoke rc={expected_smoke}, gpu_build rc={expected_gpu}", out)
                self.assertIn("parallel_wall", out)

    def test_parallel_tail_keeps_output_on_cdb_or_warp_launch_error(self):
        base = self._base_win_ci_env()
        for cdb in (True, False):
            with self.subTest(cdb=cdb):
                def fake_run(cmd, *, env, cwd):
                    if cmd[0] == base["ZAN_WIN_CDB_PATH"]:
                        raise OSError("cdb unavailable")
                    if cmd[0].endswith("remote_win_gpu_test.exe"):
                        raise OSError("WARP unavailable")
                    if cdb and cmd[0].endswith("win_embed_smoke.exe") and len(cmd) == 2:
                        return 42, "smoke crash\n"
                    return 0, f"ok {cmd[-1]}\n"

                with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run):
                    rc, out, _ = run_win_ci.run_lane_a(base, cwd=str(self.root))
                self.assertEqual(rc, 42 if cdb else 1)
                self.assertIn("ok --expect-clear-fail", out)
                self.assertIn("zan_invar_gpu_test.dll", out)
                self.assertIn("cdb unavailable" if cdb else "WARP unavailable", out)
                if cdb:
                    self.assertIn("smoke crash", out)
                    self.assertNotIn("WARP unavailable", out)

    def test_gpu_test_cas_failure_preserves_smoke_and_blocks_warp(self):
        env = dict(self._base_win_ci_env(), ZAN_CPP_CAS_DIR=str(self.root / "cas"), CXX="mock-cxx")

        def fake_cas(cmd, out, *, work, run):
            if cmd[0] == "mock-cxx":
                return 54, "compile failed\n", "fail"
            return 0, "", "hit"

        with mock.patch.dict(os.environ, ZAN_CPP_CAS_DIR=env["ZAN_CPP_CAS_DIR"]), \
                mock.patch.object(run_win_ci, "cas_build", side_effect=fake_cas) as cas, \
                mock.patch.object(run_win_ci, "_run_step", return_value=(0, "ok\n")) as step:
            rc, out, _ = run_win_ci.run_lane_a(env, cwd=str(self.root))
        self.assertEqual(rc, 54)
        self.assertEqual(cas.call_count, 2)
        self.assertIn("remote_win_gpu_test.cpp cas=fail", out)
        self.assertIn("compile failed", out)
        self.assertIn("smoke_r3", out)
        self.assertFalse(any(c.args[0][0].endswith("remote_win_gpu_test.exe") for c in step.call_args_list))

    def test_run_win_ci_browser_false_skips_inventory_and_trace(self):
        env = self._base_win_ci_env(browser_changed=False)
        seen: list[tuple[list[str], dict[str, str]]] = []

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            seen.append((list(cmd), dict(env)))
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd else ""

        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", io.StringIO()):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)
        for cmd, step_env in seen:
            self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", step_env)
            self.assertNotIn("ui/scripts/real_browser/build_trace.py", cmd)

    def test_run_win_ci_existing_inventory_fails_lane_a(self):
        env = self._base_win_ci_env(browser_changed=True)
        Path(env["INVENTORY"]).write_text("stale", encoding="utf-8")

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            return 0, ""

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertNotEqual(rc, 0)
        self.assertIn("already exists", buf.getvalue())

    def test_run_win_ci_updater_prebuild_failure_propagates_and_unblocks_lane_b(self):
        env = self._base_win_ci_env(browser_changed=False)
        seen: list[list[str]] = []
        ready: dict[str, str] = {}
        lock = threading.Lock()

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            with lock:
                seen.append(cmd_list)
            if len(cmd_list) >= 2 and cmd_list[1] == "ui/scripts/run_win_tests.py":
                path = env["ZAN_PREBUILT_UPDATER_READY_FILE"]
                for _ in range(500):
                    if os.path.exists(path):
                        break
                    threading.Event().wait(0.01)
                ready["status"] = Path(path).read_text(encoding="utf-8")
                return 1, "WIN_OFFLINE_TESTS_FAILED: updater_wire_parity_test.py\n"
            if cmd_list[:4] == ["mock-pionc", "build", "--locked", "updater/pion/updater"]:
                return 0xC0000005, "pionc crashed\n"
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd_list else ""

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 1)
        # The failed build is published to Lane B (which still runs and is reaped) and fails the run.
        self.assertEqual(ready["status"], "fail\n")
        self.assertIn(["mock-pionc", "build", "--locked", "updater/pion/updater"], [c[:4] for c in seen])
        self.assertIn(["mock-py", "ui/scripts/run_win_tests.py"], seen)
        self.assertIn("pionc crashed", buf.getvalue())
        self.assertIn("WIN_CI_LANES: prebuild updater", buf.getvalue())

    def test_run_win_ci_prebuild_overlaps_win_embed_smoke_after_pion_steps(self):
        env = self._base_win_ci_env(browser_changed=False)
        lane_b_started = threading.Event()
        pion_steps_done = threading.Event()
        smoke_started = threading.Event()
        prebuild_started = threading.Event()
        prebuild_done = threading.Event()
        observed: dict[str, object] = {}

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if "--resolve-gpu-native-dir" in cmd_list:
                pion_steps_done.set()
                return 0, "/mock/gpu/native\n"
            if cmd_list[0] == "mock-clang":
                smoke_started.set()
                # Win32 embed smoke overlaps concurrently with prebuild_updater.
                observed["prebuild_during_smoke"] = prebuild_started.wait(timeout=5.0)
                return 0, ""
            if cmd_list[:4] == ["mock-pionc", "build", "--locked", "updater/pion/updater"]:
                observed["after_lane_a_pion"] = pion_steps_done.is_set()
                observed["lane_b_during_prebuild"] = lane_b_started.wait(timeout=5.0)
                prebuild_started.set()
                observed["smoke_during_prebuild"] = smoke_started.wait(timeout=5.0)
                prebuild_done.set()
                return 0, "updater built\n"
            if len(cmd_list) >= 2 and cmd_list[1] == "ui/scripts/run_win_tests.py":
                observed["ready_at_lane_b_start"] = os.path.exists(env["ZAN_PREBUILT_UPDATER_READY_FILE"])
                lane_b_started.set()
                prebuild_done.wait(timeout=5.0)
                path = env["ZAN_PREBUILT_UPDATER_READY_FILE"]
                for _ in range(500):
                    if os.path.exists(path):
                        break
                    threading.Event().wait(0.01)
                observed["ready"] = Path(path).read_text(encoding="utf-8")
                return 0, "WIN_OFFLINE_TESTS_OK\n"
            return 0, ""

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)
        self.assertTrue(observed["after_lane_a_pion"])
        self.assertTrue(observed["lane_b_during_prebuild"])
        self.assertTrue(observed["prebuild_during_smoke"])
        self.assertTrue(observed["smoke_during_prebuild"])
        self.assertFalse(observed["ready_at_lane_b_start"])
        self.assertEqual(observed["ready"], "ok\n")
        self.assertRegex(buf.getvalue(), r"WIN_CI_LANES: prebuild updater [0-9.]+s \(rc=0\), Lane A ")

    def test_run_win_ci_without_pionc_passes_no_updater_ready_file(self):
        env = self._base_win_ci_env(browser_changed=False)
        env.pop("PIONC")
        lane_b_env: dict[str, str] = {}

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            if len(cmd) >= 2 and cmd[1] == "ui/scripts/run_win_tests.py":
                lane_b_env.update(env)
            return 0, ""

        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch.object(run_win_ci, "run_lane_a", return_value=(0, "", 0.0)), \
                mock.patch("sys.stdout", io.StringIO()):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)
        self.assertNotIn("ZAN_PREBUILT_UPDATER_BIN", lane_b_env)
        self.assertNotIn("ZAN_PREBUILT_UPDATER_READY_FILE", lane_b_env)

    def _run_deferred_pool(self, tasks, ready_file: Path, *, workers: int = 3):
        started: list[str] = []
        lock = threading.Lock()
        first_batch = threading.Event()
        release = threading.Event()

        def fake_runner(cmds):
            with lock:
                started.append(cmds[0][0])
                if len(started) >= min(workers, len(tasks) - 1):
                    first_batch.set()
            release.wait(timeout=5.0)
            return 0, f"ok {cmds[0][0]}\n", 0.01

        box: dict[str, object] = {}

        def run_pool():
            box["out"] = execute_tasks(
                tasks, workers=workers, updater_ready_file=str(ready_file), poll_interval=0.02, runner=fake_runner,
            )

        t = threading.Thread(target=run_pool)
        t.start()
        return t, started, lock, first_batch, release, box

    def _observe_ready_polls(self):
        real_read = run_win_tests._read_ready_file
        none_count = 0
        polled_none = threading.Event()
        polled_ready = threading.Event()

        def spy(path: str):
            nonlocal none_count
            res = real_read(path)
            if res is None:
                none_count += 1
                if none_count >= 2:
                    polled_none.set()
            else:
                polled_ready.set()
            return res

        return spy, polled_none, polled_ready

    def test_read_ready_file_treats_empty_file_as_pending(self):
        ready_file = self.root / "updater_ready"
        self.assertIsNone(run_win_tests._read_ready_file(str(ready_file)))
        ready_file.write_text("", encoding="utf-8")
        self.assertIsNone(run_win_tests._read_ready_file(str(ready_file)))
        ready_file.write_text(" \n\t ", encoding="utf-8")
        self.assertIsNone(run_win_tests._read_ready_file(str(ready_file)))
        run_win_ci._write_ready_file(str(ready_file), True)
        self.assertEqual(run_win_tests._read_ready_file(str(ready_file)), "ok")
        run_win_ci._write_ready_file(str(ready_file), False)
        self.assertEqual(run_win_tests._read_ready_file(str(ready_file)), "fail")

        # An empty ready_file stays deferred instead of being misclassified as prebuild_updater failed.
        ready_file.write_text("", encoding="utf-8")
        tasks = [("updater_wire_parity_test.py", "updater_wire_parity_test.py", [["upd"]])]
        spy, polled_none, polled_ready = self._observe_ready_polls()
        started: list[str] = []
        box: dict[str, object] = {}

        def fake_runner(cmds):
            started.append(cmds[0][0])
            return 0, "ok\n", 0.01

        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t = threading.Thread(
                target=lambda: box.__setitem__(
                    "out",
                    execute_tasks(
                        tasks, workers=1, updater_ready_file=str(ready_file), poll_interval=0.02, runner=fake_runner,
                    ),
                )
            )
            t.start()
            try:
                self.assertTrue(polled_none.wait(timeout=5.0))
                self.assertTrue(t.is_alive())
                self.assertEqual(started, [])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
                    run_win_ci._write_ready_file(str(ready_file), False)
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        self.assertEqual(started, ["upd"])
        self.assertEqual(box["out"][0]["updater_wire_parity_test.py"][0], 0)

    def test_win_tests_defer_updater_parity_until_ready_ok(self):
        ready_file = self.root / "updater_ready"
        names = ["updater_wire_parity_test.py", "a_test.py", "b_test.py", "c_test.py", "d_test.py"]
        tasks = [(n, n, [[n]]) for n in names]
        spy, polled_none, polled_ready = self._observe_ready_polls()
        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t, started, lock, first_batch, release, box = self._run_deferred_pool(tasks, ready_file)
            try:
                self.assertTrue(first_batch.wait(timeout=5.0))
                self.assertTrue(polled_none.wait(timeout=5.0))
                with lock:
                    # The other harnesses fill every slot at once; the updater one waits for the prebuild.
                    self.assertCountEqual(started, ["a_test.py", "b_test.py", "c_test.py"])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
                    run_win_ci._write_ready_file(str(ready_file), False)
                release.set()
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        completed, _ = box["out"]
        self.assertEqual(set(completed), set(names))
        self.assertEqual(completed["updater_wire_parity_test.py"][0], 0)

        # Once ready, it jumps ahead of everything still queued (one slot, so the start order is the queue order).
        ready_file.unlink()
        spy, polled_none, polled_ready = self._observe_ready_polls()
        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t, started, lock, first_batch, release, box = self._run_deferred_pool(tasks, ready_file, workers=1)
            try:
                self.assertTrue(first_batch.wait(timeout=5.0))
                self.assertTrue(polled_none.wait(timeout=5.0))
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
                    run_win_ci._write_ready_file(str(ready_file), False)
                release.set()
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        self.assertEqual(started, ["a_test.py", "updater_wire_parity_test.py", "b_test.py", "c_test.py", "d_test.py"])

    def test_win_tests_updater_parity_fails_closed_when_prebuild_failed(self):
        ready_file = self.root / "updater_ready"
        names = ["updater_wire_parity_test.py", "a_test.py", "b_test.py"]
        tasks = [(n, n, [[n]]) for n in names]
        spy, _, polled_ready = self._observe_ready_polls()
        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t, started, lock, first_batch, release, box = self._run_deferred_pool(tasks, ready_file)
            try:
                self.assertTrue(first_batch.wait(timeout=5.0))
                run_win_ci._write_ready_file(str(ready_file), False)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
                    run_win_ci._write_ready_file(str(ready_file), False)
                release.set()
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive(), "must not hang once the prebuild failed")
        self.assertNotIn("updater_wire_parity_test.py", started)
        completed, _ = box["out"]
        self.assertEqual(completed["updater_wire_parity_test.py"], (1, "skipped: prebuild_updater failed\n", 0.0))
        self.assertEqual(completed["a_test.py"][0], 0)

    def test_win_tests_waits_for_ready_file_with_nothing_else_in_flight(self):
        ready_file = self.root / "updater_ready"
        tasks = [("updater_wire_parity_test.py", "ui/scripts/updater_wire_parity_test.py", [["upd"]])]
        started: list[str] = []
        box: dict[str, object] = {}

        def fake_runner(cmds):
            started.append(cmds[0][0])
            return 0, "ok\n", 0.01

        def run_pool():
            box["out"] = execute_tasks(
                tasks, workers=3, updater_ready_file=str(ready_file), poll_interval=0.02, runner=fake_runner,
            )

        spy, polled_none, polled_ready = self._observe_ready_polls()
        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t = threading.Thread(target=run_pool)
            t.start()
            try:
                self.assertTrue(polled_none.wait(timeout=5.0))
                self.assertTrue(t.is_alive(), "must keep waiting for the ready file, never return with the task unrun")
                self.assertEqual(started, [])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
                    run_win_ci._write_ready_file(str(ready_file), False)
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        self.assertEqual(started, ["upd"])
        self.assertEqual(box["out"][0]["updater_wire_parity_test.py"][0], 0)

    def test_win_tests_without_ready_file_run_updater_parity_first(self):
        names = ["updater_wire_parity_test.py", "a_test.py"]
        started: list[str] = []
        completed, _ = execute_tasks(
            [(n, n, [[n]]) for n in names], workers=1, runner=lambda cmds: (started.append(cmds[0][0]), (0, "", 0.0))[1],
        )
        self.assertEqual(started, names)
        self.assertEqual(set(completed), set(names))

    def test_updater_parity_prebuilt_binary(self):
        prebuilt = updater_wire_parity_test.prebuilt_updater_bin
        build_cmd = updater_wire_parity_test.updater_build_command
        out = self.root / "zan-updater"
        for unset in ({}, {"ZAN_PREBUILT_UPDATER_BIN": ""}):
            self.assertIsNone(prebuilt(unset))
        self.assertEqual(build_cmd("pionc", None, out)[:3], ["pionc", "build", "--locked"])
        self.assertEqual(build_cmd("pionc", None, out)[-2:], ["-o", str(out)])
        self.assertIsNone(build_cmd(None, None, out))

        binary = self.root / "prebuilt-updater"
        binary.write_bytes(b"MZ")
        self.assertEqual(prebuilt({"ZAN_PREBUILT_UPDATER_BIN": str(binary)}), binary)
        self.assertIsNone(build_cmd("pionc", binary, out))
        # A named binary that is missing (or a directory) fails the test, never skips the CLI check.
        for bad in (self.root / "missing", self.root):
            with self.assertRaises(FileNotFoundError):
                prebuilt({"ZAN_PREBUILT_UPDATER_BIN": str(bad)})

    def test_run_win_ci_propagates_lane_b_failure(self):
        env = self._base_win_ci_env(browser_changed=False)

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            if len(cmd) >= 2 and cmd[1] == "ui/scripts/run_win_tests.py":
                return 7, "lane b boom\n"
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd else ""

        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", io.StringIO()):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 7)

    def test_run_win_ci_smoke_r3_failure_runs_cdb_fallback(self):
        env = self._base_win_ci_env(browser_changed=False)
        smoke_exec = str(self.root / "ui" / "out" / "win_embed_smoke.exe")
        cdb_calls: list[list[str]] = []

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if cmd_list == [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll")]:
                return 42, "smoke crash\n"
            if cmd_list[0] == env["ZAN_WIN_CDB_PATH"]:
                cdb_calls.append(cmd_list)
                return 0, "CDB_STACK_TRACE\n"
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd_list else ""

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 42)
        self.assertEqual(len(cdb_calls), 1)
        self.assertEqual(
            cdb_calls[0],
            [env["ZAN_WIN_CDB_PATH"], "-g", "-c", "r; .exr -1; kp; q", smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll")],
        )
        out = buf.getvalue()
        self.assertIn("win_embed_smoke failed with RC=42", out)
        self.assertIn("CDB_STACK_TRACE", out)

    def test_run_win_ci_reconfigures_cp1252_stdout_for_utf8_output(self):
        env = self._base_win_ci_env(browser_changed=False)
        lane_b_env: dict[str, str] = {}
        sample = "minus=\u2212 cmd=\u2318 shift=\u21e7 cjk=\u4f60\u597dWin\n"

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if len(cmd_list) >= 2 and cmd_list[1] == "ui/scripts/run_win_tests.py":
                lane_b_env.update(env)
                return 0, f"lane-b {sample}"
            return 0, f"lane-a {sample}"

        raw_buf = io.BytesIO()
        cp1252_out = io.TextIOWrapper(raw_buf, encoding="cp1252", errors="strict")
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", cp1252_out):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
            cp1252_out.flush()
            written = raw_buf.getvalue().decode("utf-8").replace("\r\n", "\n")
        self.assertEqual(rc, 0)
        self.assertEqual(lane_b_env.get("PYTHONUTF8"), "1")
        self.assertIn(f"lane-a {sample}", written)
        self.assertIn(f"lane-b {sample}", written)

    def test_run_win_ci_normalizes_ntstatus_and_negative_exit_codes(self):
        self.assertEqual(run_win_ci._normalize_exit_code(0), 0)
        self.assertEqual(run_win_ci._normalize_exit_code(42), 42)
        self.assertEqual(run_win_ci._normalize_exit_code(255), 255)
        self.assertEqual(run_win_ci._normalize_exit_code(0xC0000005), 1)
        self.assertEqual(run_win_ci._normalize_exit_code(-1073741819), 1)

        for raw_rc in (0xC0000005, -1073741819):
            env = self._base_win_ci_env(browser_changed=False)

            def fake_run(cmd, *, env: dict[str, str], cwd=None, code=raw_rc):
                if len(cmd) >= 2 and cmd[1] == "ui/scripts/run_win_tests.py":
                    return code, "crash\n"
                return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd else ""

            buf = io.StringIO()
            with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                    mock.patch("sys.stdout", buf):
                rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
            self.assertEqual(rc, 1)
            self.assertIn(f"(rc={raw_rc})", buf.getvalue())

    def test_win_test_boost_workers_and_dynamic_expansion(self):
        self.assertEqual(resolve_boost_workers({}, 3), 3)
        self.assertEqual(resolve_boost_workers({"ZAN_WIN_TEST_BOOST_WORKERS": "4"}, 3), 4)
        self.assertEqual(resolve_boost_workers({"ZAN_WIN_TEST_BOOST_WORKERS": "2"}, 3), 3)
        for bad in ("0", "-2", "nope"):
            with self.assertRaises(ValueError):
                resolve_boost_workers({"ZAN_WIN_TEST_BOOST_WORKERS": bad}, 3)

        boost_file = self.root / "lane_a_done"
        lock = threading.Lock()
        active = 0
        max_active = 0
        reached_three = threading.Event()
        reached_four = threading.Event()
        release = threading.Event()

        def fake_runner(cmds):
            nonlocal active, max_active
            with lock:
                active += 1
                if active > max_active:
                    max_active = active
                if active == 3:
                    reached_three.set()
                if active == 4:
                    reached_four.set()
            release.wait(timeout=5.0)
            with lock:
                active -= 1
            return 0, f"ok {cmds[0][0]}\n", 0.01

        tasks = [(f"t{i}", f"t{i}.py", [[f"t{i}"]]) for i in range(6)]
        result_box: dict[str, object] = {}

        def run_pool():
            result_box["out"] = execute_tasks(
                tasks,
                workers=3,
                boost_workers=4,
                boost_file=str(boost_file),
                poll_interval=0.02,
                runner=fake_runner,
            )

        t = threading.Thread(target=run_pool)
        t.start()
        self.assertTrue(reached_three.wait(timeout=5.0), "expected 3 initial concurrent workers")
        self.assertFalse(reached_four.wait(timeout=0.08), "must stay capped at 3 before boost_file exists")
        boost_file.write_bytes(b"")
        self.assertTrue(reached_four.wait(timeout=5.0), "expected dynamic expansion to 4 workers once boost_file appears")
        release.set()
        t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        completed, boosted = result_box["out"]
        self.assertTrue(boosted)
        self.assertEqual(max_active, 4)
        self.assertEqual(set(completed), {f"t{i}" for i in range(6)})

    def test_run_win_ci_creates_boost_sentinel_when_lane_a_finishes(self):
        env = self._base_win_ci_env(browser_changed=False)
        lane_a_done = threading.Event()
        lane_b_checked = threading.Event()
        observed: dict[str, object] = {}

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if len(cmd_list) >= 2 and cmd_list[1] == "ui/scripts/run_win_tests.py":
                boost_path = env.get("ZAN_WIN_TEST_BOOST_FILE", "")
                observed["boost_workers"] = env.get("ZAN_WIN_TEST_BOOST_WORKERS")
                observed["exists_before"] = os.path.exists(boost_path) if boost_path else None
                lane_b_checked.set()
                lane_a_done.wait(timeout=5.0)
                # Poll briefly for Lane A's finally block to touch the sentinel.
                for _ in range(50):
                    if boost_path and os.path.exists(boost_path):
                        break
                    threading.Event().wait(0.01)
                observed["exists_after"] = os.path.exists(boost_path) if boost_path else None
                return 0, "WIN_OFFLINE_TESTS_OK\n"
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd_list else ""

        orig_lane_a = run_win_ci.run_lane_a

        def wrapped_lane_a(*args, **kwargs):
            try:
                lane_b_checked.wait(timeout=5.0)
                return orig_lane_a(*args, **kwargs)
            finally:
                lane_a_done.set()

        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch.object(run_win_ci, "run_lane_a", side_effect=wrapped_lane_a), \
                mock.patch("sys.stdout", io.StringIO()):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)
        self.assertEqual(observed["boost_workers"], "4")
        self.assertFalse(observed["exists_before"])
        self.assertTrue(observed["exists_after"])

    @staticmethod
    def _parse_ci_job_steps(workflow_text: str, job_name: str) -> list[dict[str, str]]:
        lines = workflow_text.splitlines()
        in_jobs = False
        in_job = False
        in_steps = False
        steps: list[dict[str, str]] = []
        current: dict[str, str] | None = None
        block_key: str | None = None
        block_indent = 0

        for line in lines:
            if not in_jobs:
                if line.rstrip() == "jobs:":
                    in_jobs = True
                continue
            if line and not line.startswith(" "):
                break
            if not in_job:
                if re.match(rf"^  {re.escape(job_name)}:\s*$", line):
                    in_job = True
                continue
            if re.match(r"^  [A-Za-z0-9_-]+:\s*$", line):
                break
            if not in_steps:
                if re.match(r"^    steps:\s*$", line):
                    in_steps = True
                continue
            if re.match(r"^    [A-Za-z0-9_-]+:", line):
                break

            if block_key is not None:
                if not line.strip():
                    current[block_key] += "\n"
                    continue
                indent = len(line) - len(line.lstrip(" "))
                if indent >= block_indent:
                    current[block_key] += line[block_indent:] + "\n"
                    continue
                block_key = None

            if re.match(r"^      -\s+", line):
                current = {}
                steps.append(current)
                rest = line[8:]
                m = re.match(r"^([A-Za-z0-9_-]+):\s*(.*)$", rest)
                if m:
                    current[m.group(1)] = m.group(2).strip()
                continue
            if current is None or not line.strip() or line.lstrip().startswith("#"):
                continue
            m = re.match(r"^        ([A-Za-z0-9_-]+):\s*(.*)$", line)
            if m:
                key, val = m.group(1), m.group(2).strip()
                if val in ("|", ">", "|-", ">-", ""):
                    current[key] = ""
                    block_key = key
                    block_indent = 10
                else:
                    current[key] = val
        return steps

    @classmethod
    def _check_pion_cas_pack_guards(cls, workflow_text: str, repo_root: Path | None = None) -> list[str]:
        errors: list[str] = []
        root = repo_root if repo_root is not None else SCRIPTS.parent.parent
        specs = {
            "win-installer-smoke": {
                "shell": "cmd",
                "binary": "pionc_win_s3.exe",
                "browser_gated": False,
                "required_locks": ("installer/ui/pion.lock", "updater/pion/pion.toml"),
            },
            "native-ui": {
                "shell": "bash",
                "binary": ".pion/out/pionc2",
                "browser_gated": True,
                "required_locks": (
                    "ui/packages/shell_ui/pion.lock",
                    "ui/packages/zan_shell/pion.lock",
                    "updater/pion/pion.lock",
                ),
                "required_runtime_locks": ("ui/deps/invar/pion.lock",),
            },
            "native-ui-win": {
                "shell": "cmd",
                "binary": "pionc_win_s3.exe",
                "browser_gated": True,
                "required_locks": (
                    "ui/packages/shell_ui/pion.lock",
                    "ui/packages/zan_shell/pion.lock",
                    "updater/pion/updater/pion.lock",
                ),
            },
        }
        for job_name, spec in specs.items():
            steps = cls._parse_ci_job_steps(workflow_text, job_name)
            by_id = {s.get("id", ""): (idx, s) for idx, s in enumerate(steps) if s.get("id")}
            if "pion-cas" not in by_id or "pion-cas-pack" not in by_id or "pion-cas-save" not in by_id:
                errors.append(f"{job_name}: missing pion-cas / pion-cas-pack / pion-cas-save step")
                continue
            restore_idx, _ = by_id["pion-cas"]
            pack_idx, pack = by_id["pion-cas-pack"]
            save_idx, save = by_id["pion-cas-save"]

            if not (restore_idx < pack_idx < save_idx):
                errors.append(f"{job_name}: expected pion-cas < pion-cas-pack < pion-cas-save")

            since_before_restore = any(
                "PION_CAS_SINCE=$(date +%s)" in s.get("run", "")
                for s in steps[:restore_idx]
            )
            if not since_before_restore:
                errors.append(f"{job_name}: PION_CAS_SINCE must be recorded before Restore Pion CAS")

            pack_if = pack.get("if", "")
            if "github.ref == 'refs/heads/main'" not in pack_if or "steps.pion-cas.outputs.cache-hit != 'true'" not in pack_if:
                errors.append(f"{job_name}: pion-cas-pack must run only on main && !cache-hit")
            if pack.get("continue-on-error") != "true":
                errors.append(f"{job_name}: pion-cas-pack must set continue-on-error: true")
            if pack.get("shell") != spec["shell"]:
                errors.append(f"{job_name}: pion-cas-pack expected shell={spec['shell']}, got {pack.get('shell')!r}")

            run_body = pack.get("run", "")
            if spec["binary"] not in run_body or "cache pack-ci" not in run_body:
                errors.append(f"{job_name}: pion-cas-pack must invoke {spec['binary']} cache pack-ci")
            if "--drop-ssa" not in run_body:
                errors.append(f"{job_name}: pion-cas-pack must pass --drop-ssa")
            if "--drop-testbin" not in run_body:
                errors.append(f"{job_name}: pion-cas-pack must pass --drop-testbin")
            if "--json" not in run_body:
                errors.append(f"{job_name}: pion-cas-pack must pass --json")

            if spec["browser_gated"]:
                env_body = pack.get("env", "")
                if "ZAN_BROWSER_CHANGED: ${{ needs.changes.outputs.browser }}" not in env_body:
                    errors.append(f"{job_name}: pion-cas-pack must bind ZAN_BROWSER_CHANGED from needs.changes.outputs.browser")
                if "ZAN_BROWSER_CHANGED" not in run_body or "--used-since" not in run_body:
                    errors.append(f"{job_name}: pion-cas-pack must gate --used-since on ZAN_BROWSER_CHANGED")
                if spec["shell"] == "cmd" and ") else (" not in run_body:
                    errors.append(f"{job_name}: cmd pion-cas-pack must keep a browser=false branch without --used-since")
            else:
                if "--used-since" not in run_body or "PION_CAS_SINCE" not in run_body:
                    errors.append(f"{job_name}: pion-cas-pack must pass --used-since with PION_CAS_SINCE")

            pack_lines = [line for line in run_body.splitlines() if "cache pack-ci" in line]
            if not pack_lines:
                errors.append(f"{job_name}: pion-cas-pack has no cache pack-ci command line")
            for line in pack_lines:
                if "--drop-ssa" not in line:
                    errors.append(f"{job_name}: pion-cas-pack must pass --drop-ssa")
                if "--drop-testbin" not in line:
                    errors.append(f"{job_name}: pion-cas-pack must pass --drop-testbin")
                m_locks = re.search(r"--locks\s+([^\s'\"()]+)", line)
                if not m_locks:
                    errors.append(f"{job_name}: pion-cas-pack must pass --locks")
                else:
                    locks = set(m_locks.group(1).split(","))
                    for req in spec["required_locks"] + spec.get("required_runtime_locks", ()):
                        if req not in locks:
                            errors.append(f"{job_name}: pion-cas-pack --locks missing {req}")
            for req in spec["required_locks"]:
                if not (root / req).is_file():
                    errors.append(f"{job_name}: required lockfile {req} is missing from repo")

            save_if = save.get("if", "")
            if "steps.pion-cas-pack.outcome == 'success'" not in save_if:
                errors.append(f"{job_name}: pion-cas-save must require steps.pion-cas-pack.outcome == 'success'")
        return errors

    def test_ci_workflow_pion_cas_pack_guards_and_negative_controls(self):
        repo_root = SCRIPTS.parent.parent
        ci_yml = (repo_root / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        self.assertEqual(self._check_pion_cas_pack_guards(ci_yml, repo_root), [])

        # build-mac-remote.sh synthesizes a temporary zan_shell package; it must copy pion.lock so pack-ci stays offline.
        remote_script = (SCRIPTS / "build-mac-remote.sh").read_text(encoding="utf-8")
        self.assertIn('cp ui/packages/zan_shell/pion.lock "$pkg/pion.lock"', remote_script)

        # Negative controls: each single regression must be caught.
        mutated_drop_testbin = ci_yml.replace(
            "--drop-ssa --drop-testbin --locks installer/ui/pion.lock",
            "--drop-ssa --locks installer/ui/pion.lock",
            1,
        )
        self.assertTrue(any("--drop-testbin" in e for e in self._check_pion_cas_pack_guards(mutated_drop_testbin, repo_root)))

        mutated_win_else_drop_testbin = ci_yml.replace(
            "--drop-ssa --drop-testbin --locks ui/packages/shell_ui/pion.lock,ui/packages/zan_shell/pion.lock,updater/pion/updater/pion.lock --json",
            "--drop-ssa --locks ui/packages/shell_ui/pion.lock,ui/packages/zan_shell/pion.lock,updater/pion/updater/pion.lock --json",
            1,
        )
        self.assertTrue(any("--drop-testbin" in e for e in self._check_pion_cas_pack_guards(mutated_win_else_drop_testbin, repo_root)))

        mutated_pr_pack = ci_yml.replace(
            "      - name: Pack macOS Pion CAS (main only)\n"
            "        id: pion-cas-pack\n"
            "        if: github.ref == 'refs/heads/main' && steps.pion-cas.outputs.cache-hit != 'true'",
            "      - name: Pack macOS Pion CAS (main only)\n"
            "        id: pion-cas-pack\n"
            "        if: steps.pion-cas.outputs.cache-hit != 'true'",
            1,
        )
        self.assertTrue(any("main && !cache-hit" in e for e in self._check_pion_cas_pack_guards(mutated_pr_pack, repo_root)))

        mutated_unconditional_since = ci_yml.replace(
            "          if [ \"$ZAN_BROWSER_CHANGED\" = \"true\" ]; then\n"
            "            pack_args+=(--used-since \"$PION_CAS_SINCE\")\n"
            "          fi",
            "          pack_args+=(--used-since \"$PION_CAS_SINCE\")",
            1,
        )
        self.assertTrue(any("ZAN_BROWSER_CHANGED" in e for e in self._check_pion_cas_pack_guards(mutated_unconditional_since, repo_root)))

        mutated_missing_installer_lock = ci_yml.replace(
            "--locks installer/ui/pion.lock,updater/pion/pion.toml",
            "--locks updater/pion/pion.toml",
            1,
        )
        self.assertTrue(any("installer/ui/pion.lock" in e for e in self._check_pion_cas_pack_guards(mutated_missing_installer_lock, repo_root)))

        missing_invar = ci_yml.replace(",ui/deps/invar/pion.lock", "")
        self.assertIn("native-ui: pion-cas-pack --locks missing ui/deps/invar/pion.lock",
                      self._check_pion_cas_pack_guards(missing_invar, repo_root))

        mutated_missing_macos_lock = ci_yml.replace(
            "--locks ui/packages/shell_ui/pion.lock,ui/packages/zan_shell/pion.lock,updater/pion/pion.lock",
            "--locks ui/packages/zan_shell/pion.lock,updater/pion/pion.lock",
            1,
        )
        self.assertTrue(any("native-ui: pion-cas-pack --locks missing ui/packages/shell_ui/pion.lock" in e for e in self._check_pion_cas_pack_guards(mutated_missing_macos_lock, repo_root)))

        mutated_missing_win_else_lock = ci_yml.replace(
            "--locks ui/packages/shell_ui/pion.lock,ui/packages/zan_shell/pion.lock,updater/pion/updater/pion.lock --json",
            "--locks ui/packages/shell_ui/pion.lock,updater/pion/updater/pion.lock --json",
            1,
        )
        self.assertTrue(any("native-ui-win: pion-cas-pack --locks missing ui/packages/zan_shell/pion.lock" in e for e in self._check_pion_cas_pack_guards(mutated_missing_win_else_lock, repo_root)))

        # Missing lockfile on disk must also be caught.
        self.assertTrue(any("missing from repo" in e for e in self._check_pion_cas_pack_guards(ci_yml, self.root)))

        mutated_save_if = ci_yml.replace(
            "      - name: Save Windows Pion CAS (main only)\n"
            "        id: pion-cas-save\n"
            "        if: github.ref == 'refs/heads/main' && steps.pion-cas.outputs.cache-hit != 'true' && steps.pion-cas-pack.outcome == 'success'",
            "      - name: Save Windows Pion CAS (main only)\n"
            "        id: pion-cas-save\n"
            "        if: github.ref == 'refs/heads/main' && steps.pion-cas.outputs.cache-hit != 'true'",
            1,
        )
        self.assertNotEqual(mutated_save_if, ci_yml)
        self.assertTrue(any("pion-cas-pack.outcome == 'success'" in e for e in self._check_pion_cas_pack_guards(mutated_save_if, repo_root)))

    def test_contrast_workaround_gate_positive_and_negative(self):
        pkg_dir = self.root / "ui" / "packages" / "demo" / "src"
        pkg_dir.mkdir(parents=True)

        # Positive cases: unconditional collection, length == 0, and annotated INFRA-WORKAROUND(invar):
        clean_file = pkg_dir / "clean_test.pion"
        clean_file.write_text(
            'test "collects all faults" {\n'
            '  for f in t.contrast_faults() {\n'
            '    out.push(tag + ": " + f)\n'
            '  }\n'
            '  debug_assert(t.contrast_faults().length() == 0, "clean")\n'
            '}\n'
            'test "annotated workaround passes" {\n'
            '  // INFRA-WORKAROUND(invar): Tester counts color emoji as monochrome ink; exit when Tester distinguishes color glyphs\n'
            '  let faults : Array[String] = []\n'
            '  for f in t.contrast_faults() {\n'
            '    if !f.starts_with("words") { faults.push(f) }\n'
            '  }\n'
            '  debug_assert(faults.length() == 0, "ok")\n'
            '}\n',
            encoding="utf-8",
        )
        self.assertEqual(check_contrast_workarounds.find_violations(self.root), [])

        # Negative cases: unannotated direct loop filter, diff-against-before filter, and bound-variable filter.
        bad_file = pkg_dir / "bypass_test.pion"
        bad_file.write_text(
            'test "unannotated contains bypass" {\n'
            '  for fault in t.contrast_faults() {\n'
            '    debug_assert(!fault.contains("Release"), "bypass: " + fault)\n'
            '  }\n'
            '}\n'
            'test "unannotated before-diff bypass" {\n'
            '  let before = t.contrast_faults()\n'
            '  let added : Array[String] = []\n'
            '  for f in t.contrast_faults() { if !before.contains(f) { added.push(f) } }\n'
            '}\n'
            'test "unannotated bound filter" {\n'
            '  let cf = t.contrast_faults()\n'
            '  for f in cf {\n'
            '    if !f.contains("skip") { panic(f) }\n'
            '  }\n'
            '}\n',
            encoding="utf-8",
        )
        violations = check_contrast_workarounds.find_violations(self.root)
        self.assertEqual(len(violations), 3, violations)
        self.assertIn("bypass_test.pion:2:", violations[0])
        self.assertIn("bypass_test.pion:9:", violations[1])
        self.assertIn("bypass_test.pion:13:", violations[2])

        # The real repo must currently have 0 unregistered contrast_faults() filters.
        self.assertEqual(check_contrast_workarounds.find_violations(SCRIPTS.parents[1]), [])

    @staticmethod
    def _extract_job_block(workflow_text: str, job_id: str) -> str:
        marker = f"\n  {job_id}:\n"
        idx = workflow_text.find(marker)
        if idx < 0:
            return ""
        rest = workflow_text[idx + 1:]
        lines = rest.splitlines(keepends=True)
        out = [lines[0]]
        for line in lines[1:]:
            if line.startswith("  ") and not line.startswith("    ") and not line.lstrip().startswith("#") and ":" in line:
                break
            out.append(line)
        return "".join(out)

    def test_release_native_ui_gates(self):
        workflow = (SCRIPTS.parents[1] / ".github/workflows/release.yml").read_text(encoding="utf-8")
        offline = self._extract_job_block(workflow, "native-ui-offline")
        self.assertIn("needs: [resolve-version]", offline)
        self.assertIn("needs.resolve-version.outputs.reuse_run_id == ''", offline)
        self.assertIn("runs-on: ubuntu-latest", offline)
        self.assertIn("run: bash ui/scripts/verify-native-ui.sh --offline-only", offline)
        self.assertIn("ZAN_CPP_CAS_DIR:", offline)
        self.assertIn("uses: actions/cache/restore@", offline)
        self.assertNotRegex(offline, r"uses: actions/cache(?:/save)?@")
        for name in ("macos-arm64", "windows-x64"):
            self.assertIn("\n    needs: [resolve-version]\n", self._extract_job_block(workflow, name))
        mac = self._extract_job_block(workflow, "macos-arm64")
        self.assertIn('PION_SRC="$PWD/ui/deps/pion" python3 ui/scripts/updater_wire_parity_test.py', mac)
        self.assertIn("bash ui/scripts/verify-native-ui.sh --macos-only", mac)
        publish = self._extract_job_block(workflow, "publish-release")
        self.assertRegex(publish, r"needs: \[[^\]]*\bnative-ui-offline\b")
        self.assertIn("needs.resolve-version.outputs.reuse_run_id != ''", publish)
        self.assertIn("needs.native-ui-offline.result == 'success'", publish)
        self.assertIn('"Native UI Offline Tests (C++20 Sanitizers & Python)"', publish)

    def test_ci_native_ui_offline_budget_skip_and_clang_rt_bg(self):
        workflow = (SCRIPTS.parents[1] / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        offline = self._extract_job_block(workflow, "native-ui-offline")
        self.assertIn("uses: actions/setup-node@v4", offline)
        self.assertIn("run: bash ui/scripts/verify-native-ui.sh --offline-only", offline)
        self.assertIn(
            "ZAN_SKIP_PR_BUDGET: ${{ (github.event_name == 'pull_request' || github.event_name == 'merge_group' || "
            "(github.event_name == 'push' && github.ref == 'refs/heads/main')) && '1' || '' }}",
            offline,
        )
        self.assertIn("id: clang-rt-bg", offline)
        self.assertIn("if: always() && steps.clang-rt-bg.outcome == 'success'", offline)
        self.assertLess(offline.index("id: clang-rt-bg"), offline.index("uses: actions/cache/restore@v4"))
        self.assertLess(
            offline.index("Join background clang sanitizer runtime check"),
            offline.index("run: bash ui/scripts/verify-native-ui.sh --offline-only"),
        )
        verify = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        self.assertIn('skip_pr_budget = os.environ.get("ZAN_SKIP_PR_BUDGET") == "1" and not pr_budget_base', verify)
        self.assertIn("; slowest: {slowest}", verify)

    def test_windows_pion_toolchain_cache_includes_std(self):
        action = SCRIPTS.parents[1] / ".github/actions/setup-win-pion/action.yml"
        steps = action.read_text(encoding="utf-8").split("    - name: ")
        # A cache hit skips both the prebuilt download and source checkout.
        # Use-PionToolchain needs std even when the compiler and runtime exist.
        for operation in ("restore", "save"):
            with self.subTest(operation=operation):
                matches = [step for step in steps if f"uses: actions/cache/{operation}@v4" in step]
                self.assertEqual(len(matches), 1)
                self.assertIn("""        path: |
          .pion/out/pionc_win_s3.exe
          .pion/out/qbe.exe
          .pion/runtime
          .pion/std
        key: zan-pion-windows-x64-v3-${{ inputs.pion_rev }}
""", matches[0])

    def test_win_pion_env_falls_back_to_ui_deps_pion(self):
        script = (SCRIPTS.parents[1] / "scripts/release/win-pion-env.ps1").read_text(encoding="utf-8")
        self.assertIn('$src = @(".pion", ".pion-rt", "ui\\deps\\pion")', script)
        self.assertIn('if (-not $src) { throw "No Pion std in .pion, .pion-rt, or ui\\deps\\pion" }', script)
        self.assertIn('$cpath = @(".pion", ".pion-rt")', script)
        self.assertIn('if (-not $cpath) { throw "No Pion runtime in .pion or .pion-rt" }', script)
        self.assertIn('$env:CPATH = $cpath', script)

    def test_windows_updater_direct_toolchain_and_fallback(self):
        root = SCRIPTS.parents[1]
        script = (root / "scripts/release/win-pion-env.ps1").read_text(encoding="utf-8")
        for tool in ("cl.exe", "link.exe", "lib.exe", "rc.exe", "signtool.exe"):
            self.assertLess(script.index(tool), script.index('$env:VSCMD_VER = "direct-$msvcVer"'))
        self.assertIn('Sort-Object { [version]$_.Name } -Descending', script)
        self.assertIn('if (-not $Direct -or -not (Use-DirectMsvc $vs))', script)
        self.assertIn(r'cmd.exe /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat', script)
        ci = (root / ".github/workflows/ci.yml").read_text(encoding="utf-8")
        updater = self._extract_job_block(ci, "updater-win")
        self.assertIn('Use-PionToolchain (Resolve-Path ".").Path -Direct', updater)
        parity_step = '& python -X utf8 .github/scripts/test-updater-win.py --run-parity'
        cleanup = 'Remove-Item Env:PSModulePath -ErrorAction SilentlyContinue'
        self.assertLess(updater.index('check --locked --json updater/pion'), updater.index(cleanup))
        self.assertLess(updater.index(cleanup), updater.index(parity_step))

        parity = (root / "updater/pion/parity_test.py").read_text(encoding="utf-8")
        self.assertIn('if k.upper() != "PSMODULEPATH"', parity)
        calls = [node for node in ast.walk(ast.parse(parity))
                 if isinstance(node, ast.Call) and node.args and isinstance(node.args[0], ast.List)
                 and node.args[0].elts and isinstance(node.args[0].elts[0], ast.Constant)
                 and node.args[0].elts[0].value == "powershell"]
        self.assertGreaterEqual(len(calls), 4)
        for call in calls:
            with self.subTest(line=call.lineno):
                kwargs = {kw.arg: ast.unparse(kw.value) for kw in call.keywords}
                self.assertEqual(kwargs.get("env"), "win_powershell_env()")
        sfx = self._extract_job_block(ci, "updater-win-sfx")
        self.assertIn("test-win-machine-installer.ps1", sfx)
        self.assertNotIn("actions/setup-node", sfx)
        self.assertNotIn("MpPreference", sfx)

    def test_machine_installer_fixed_application_and_cleanup(self):
        script = (SCRIPTS.parents[1] / "scripts/release/test-win-machine-installer.ps1").read_text(encoding="utf-8")
        self.assertIn('Use-PionToolchain $repoRoot -Direct', script)
        self.assertIn('layout=machine-application-v1', script)
        self.assertIn('T15a: migrate ADR-010 -> fixed Application', script)
        self.assertLess(script.rindex('foreach ($bp in $buildProcs)'), script.index('Remove-StdUser $stdUser'))

    def test_macos_spotlight_and_windows_defender_guards(self):
        repo_root = SCRIPTS.parents[1]
        workflows = repo_root / ".github" / "workflows"

        # Every macOS job across ci.yml, browser-desktops.yml, and release.yml must disable Spotlight.
        macos_jobs = (
            ("ci.yml", "native-ui"),
            ("browser-desktops.yml", "desktop"),
            ("release.yml", "macos-arm64"),
        )
        for wf_name, job_id in macos_jobs:
            block = self._extract_job_block((workflows / wf_name).read_text(encoding="utf-8"), job_id)
            self.assertTrue(block, f"missing job {job_id} in {wf_name}")
            self.assertIn("(sudo mdutil -a -i off >/dev/null 2>&1 || true) </dev/null >/dev/null 2>&1 &\n", block, f"{wf_name}:{job_id}")
            self.assertIn('touch "$RUNNER_TEMP/.metadata_never_index" 2>/dev/null || true', block, f"{wf_name}:{job_id}")
            co_marker = "Checkout repository" if (wf_name, job_id) == ("browser-desktops.yml", "desktop") else "actions/checkout@v4"
            self.assertLess(block.index("mdutil -a -i off"), block.index(co_marker), f"{wf_name}:{job_id}")

        # Build/unit-test Windows CI jobs disable Defender RTP with a bounded wait; real installer jobs keep runner default.
        win_jobs = (
            ("ci.yml", "updater-win"),
            ("ci.yml", "native-ui-win"),
            ("browser-desktops.yml", "desktop"),
        )
        for wf_name, job_id in win_jobs:
            block = self._extract_job_block((workflows / wf_name).read_text(encoding="utf-8"), job_id)
            self.assertTrue(block, f"missing job {job_id} in {wf_name}")
            self.assertIn("Set-MpPreference -DisableRealtimeMonitoring $true", block, f"{wf_name}:{job_id}")
            self.assertIn("Add-MpPreference -ExclusionPath $paths", block, f"{wf_name}:{job_id}")
            self.assertIn("WaitOne(12000)", block, f"{wf_name}:{job_id}")
            co_marker = "Checkout repository" if (wf_name, job_id) == ("browser-desktops.yml", "desktop") else "actions/checkout@v4"
            self.assertLess(block.index("DisableRealtimeMonitoring"), block.index(co_marker), f"{wf_name}:{job_id}")

        desktop_block = self._extract_job_block((workflows / "browser-desktops.yml").read_text(encoding="utf-8"), "desktop")
        self.assertNotIn("actions/checkout@v4", desktop_block)
        for guard in (
            "GIT_CONFIG_COUNT=1",
            'GIT_CONFIG_KEY_0="http.https://github.com/.extraheader"',
            "GIT_TERMINAL_PROMPT=0",
            "unset GH_TOKEN",
            "unset auth",
            "git -C \"$ws\" checkout --force FETCH_HEAD",
        ):
            self.assertIn(guard, desktop_block)
        self.assertIn("if: runner.os == 'Windows' && inputs.version == ''", desktop_block)
        first_step = desktop_block.split("steps:\n", 1)[1].split("\n      - ", 1)[0]
        self.assertIn("JOB_START_EPOCH=", first_step)
        self.assertNotIn("if:", first_step)

        ci_text = (workflows / "ci.yml").read_text(encoding="utf-8")
        for installer_job in ("updater-win-sfx", "win-installer-smoke"):
            block = self._extract_job_block(ci_text, installer_job)
            self.assertTrue(block, f"missing job {installer_job} in ci.yml")
            self.assertNotIn("DisableRealtimeMonitoring", block, f"ci.yml:{installer_job} must keep runner default Defender")

    def test_machine_installer_reuses_versioned_binaries(self):
        script = (SCRIPTS.parents[1] / "scripts/release/test-win-machine-installer.ps1").read_text(encoding="utf-8")
        self.assertIn('Join-Path $work "zan-setup-machine-$ver$suffix.exe"', script)
        self.assertIn('$pkg = if ($suffix -eq "-e2e") { "setup/machine_e2e" } else { "setup/machine" }', script)
        self.assertIn('$pkg, $ver, (Get-MachineStub $ver $suffix)', script)
        self.assertIn('"--stub", (Get-MachineStub $ver $suffix)', script)
        self.assertEqual(re.findall(r'Start-MachineStub ([^)}\n]+?) *(?=[)}\n])', script),
                         ['"0.4.6"', '"0.4.7"', '"0.4.8"', '$_ "-e2e"'])
        self.assertIn('$versions = @("0.4.6", "0.4.7", "0.4.8")', script)
        self.assertLess(script.index('Wait-Builds @($versions | ForEach-Object { Start-MachineStub $_ "-e2e" })'),
                        script.index('Wait-Builds @($versions | ForEach-Object { Start-Setup $_'))
        self.assertLess(script.index('Wait-Builds @($toolBuild, $updaterBuild, $stub46, $stub47)'),
                        script.index('$b46 = Start-Setup'))
        child_functions = next(line for line in script.splitlines() if '@("Assert-Eq", "Start-Build", "Wait-Builds"' in line)
        for helper in ("Get-MachineStub", "Start-MachineStub"):
            self.assertIn(f'"{helper}"', child_functions)
        self.assertIn('Copy-Item $launcherBin (Join-Path $work "ZanLauncher-e2e-0.4.6.exe")', script)
        self.assertEqual(re.findall(r'Start-E2eLauncher "([^"]+)"', script), ["0.4.7", "0.4.8"])
        self.assertLess(script.index('Wait-Builds @($e2ePipeline)'), script.index('$machineStub = Get-MachineStub "0.4.8"'))
        self.assertEqual(re.findall(r'\$machineStub = (.+)', script), ['Get-MachineStub "0.4.8"'])
        signed = script.split('function Build-SignedSfxSetup', 1)[1].split('\n  }', 1)[0]
        self.assertTrue(signed.startswith('([string]$ver, [string]$Stub = $machineStub) {'))
        self.assertIn('Copy-Item $Stub $uninst', signed)
        self.assertIn('setup-pack --stub $Stub --src', signed)
        self.assertNotIn('-e2e', signed)
        signed_calls = re.findall(r'Build-SignedSfxSetup "([^"]+)"([^\r\n]*)', script)
        self.assertEqual(
            signed_calls,
            [
                ("0.4.7", ""),
                ("0.4.8", ""),
                ("0.5.15", ' -Stub (Get-MachineStub "0.4.8" "-e2e")'),
            ],
        )

    def test_windows_update_window_joins_builds_before_packing(self):
        root = SCRIPTS.parents[1]
        job = self._extract_job_block((root / ".github/workflows/ci.yml").read_text(encoding="utf-8"),
                                      "win-installer-smoke")
        builds = job.split("Invoke-ParallelSteps (@(", 1)[1].split(") + $pbBuildTasks) 4", 1)[0]
        self.assertIn('"pion-release-tool"', builds)
        self.assertIn('"-File", "scripts/release/test-win-update-window.ps1"', builds)
        self.assertNotIn('"pack-sfx-034"', builds)
        self.assertIn('if ($rc -ne 0) { $failed +=', job)
        self.assertIn('if ($failed.Count -gt 0) { throw', job)
        pipe = (root / "scripts/release/test-win-update-window.ps1").read_text(encoding="utf-8")
        for outcome, deadline in (("DONE", 5000), ("ERROR", 15000)):
            self.assertRegex(pipe, rf'Last = "{outcome}`t[^"]+"; Within = {deadline} }}')
        self.assertIn('$p.StandardInput.Close()', pipe)
        self.assertIn('if (-not $p.WaitForExit($case.Within)) { $p.Kill(); throw', pipe)
        self.assertIn('if ($p.ExitCode -ne 0) { throw', pipe)

    def test_macos_update_window_smoke_overlaps_and_drains_before_leak_gate(self):
        repo_root = SCRIPTS.parents[1]
        ci_text = (repo_root / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        native_ui = self._extract_job_block(ci_text, "native-ui")
        self.assertIn('ZAN_UPDATE_WINDOW_SMOKE_BIN: ${{ runner.temp }}/zan-setup-ui', native_ui)
        self.assertNotIn('bash installer/ui/tests/update_window_bundle_smoke.sh', native_ui)

        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        self.assertIn('ZAN_UPDATE_WINDOW_SMOKE_BIN', verify_text)
        self.assertIn('update_window_bundle_smoke.sh', verify_text)
        self.assertLess(verify_text.index('wait "$UPDATE_WINDOW_PID"'), verify_text.index('run_leak_gate_parallel'))

    def test_macos_updater_tests_overlap_in_verify_and_drain_before_leak_gate(self):
        repo_root = SCRIPTS.parents[1]
        ci_text = (repo_root / ".github" / "workflows" / "ci.yml").read_text(encoding="utf-8")
        native_ui = self._extract_job_block(ci_text, "native-ui")
        self.assertIn("ZAN_RUN_UPDATER_TESTS: ${{ needs.changes.outputs.updater_mac == 'true' && '1' || '0' }}", native_ui)
        self.assertNotIn("name: Test Pion updater on macOS", native_ui)

        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        self.assertIn('ZAN_RUN_UPDATER_TESTS', verify_text)
        self.assertIn('test --locked --json updater/pion', verify_text)
        self.assertLess(verify_text.index('wait "$PION_TEST_PID"'), verify_text.index('run_leak_gate_parallel'))

    def test_macos_deferred_present_test_runs_after_background_waits_and_before_leak_gate(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        defer_match = re.search(
            r'ZAN_REMOTE_DEFER_PRESENT="([^"]+)"\s+bash\s+"\$ROOT/ui/scripts/remote_test\.sh"',
            verify_text,
        )
        self.assertIsNotNone(defer_match, "verify-native-ui.sh must defer little_zan_present_test via ZAN_REMOTE_DEFER_PRESENT")
        deferred_bin = defer_match.group(1)
        run_match = re.search(rf'(?m)^\s*"{re.escape(deferred_bin)}"\s*$', verify_text)
        self.assertIsNotNone(run_match, f"verify-native-ui.sh must invoke deferred binary {deferred_bin}")
        defer_pos = defer_match.start()
        run_pos = run_match.start()
        self.assertLess(defer_pos, run_pos)
        for wait_marker in (
            'wait "${SELF_CHECKS[$n]}"',
            'wait "$SMOKE_PID"',
            'wait "$PION_TEST_PID"',
            'wait "$ARC_IMPORT_PID"',
            'wait "$UPDATE_WINDOW_PID"',
        ):
            self.assertLess(verify_text.index(wait_marker), run_pos, f"{wait_marker} must drain before {deferred_bin}")
        leak_pos = verify_text.index("run_leak_gate_parallel")
        self.assertLess(run_pos, leak_pos)
        self.assertNotIn("wait ", verify_text[run_pos:leak_pos], f"no background wait may remain after {deferred_bin}")

    def test_macos_gpu_cache_keys_match(self):
        workflows = SCRIPTS.parent.parent / ".github/workflows"
        ci, release = [(workflows / name).read_text(encoding="utf-8") for name in ("ci.yml", "release.yml")]

        def keys_match(left, right):
            pattern = r"(?m)^ +key: (zan-macos-ui-pion-cas-v2-.*)$"
            keys = re.findall(pattern, left)
            return (len(keys) == 1 and keys == re.findall(pattern, right)
                    and re.search(r"hashFiles\([^)]*'ui/scripts/build-mac-gpu\.sh'", keys[0]) is not None)

        self.assertTrue(keys_match(ci, release))
        old_ci, old_release = [s.replace("'ui/scripts/build-mac-gpu.sh'", "'other'") for s in (ci, release)]
        self.assertFalse(keys_match(old_ci, release))
        self.assertFalse(keys_match(ci, old_release))
        self.assertFalse(keys_match(old_ci, old_release))

    def test_macos_gpu_checkout_precedes_parallel_builds(self):
        script = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        resolve = 'PIONC="$PIONC" python3 -B "$ROOT/ui/scripts/build-win-gpu.py" --resolve-gpu-native-dir >/dev/null'

        def serial_checkout(text):
            checkout = text.find(f'{resolve}\n  )\n')
            return 0 <= checkout < min(text.find(marker) for marker in (
                'bash "$ROOT/ui/scripts/build-mac-gpu.sh"', "GPU_PID=$!", 'bash "$ROOT/ui/scripts/build-mac-remote.sh"',
            ))

        self.assertTrue(serial_checkout(script))
        self.assertFalse(serial_checkout(script.replace(resolve, ":")))
        self.assertFalse(serial_checkout(script.replace(resolve, ":") + f"{resolve}\n  )\n"))
        self.assertFalse(serial_checkout(script.replace(f"{resolve}\n  )", f"{resolve}\n  ) &")))

    def test_macos_deferred_gpu_probe_runs_after_background_waits_and_before_leak_gate(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        defer_match = re.search(
            r'ZAN_MAC_GPU_DEFER_PROBE="([^"]+)"\s+bash\s+"\$ROOT/ui/scripts/mac_gpu_test\.sh"',
            verify_text,
        )
        self.assertIsNotNone(defer_match, "verify-native-ui.sh must defer mac_gpu_probe via ZAN_MAC_GPU_DEFER_PROBE")
        deferred_bin = defer_match.group(1)
        run_match = re.search(rf'(?m)^\s*"{re.escape(deferred_bin)}"\s+"\$GPU"', verify_text)
        self.assertIsNotNone(run_match, f"verify-native-ui.sh must invoke deferred binary {deferred_bin}")
        defer_pos = defer_match.start()
        run_pos = run_match.start()
        self.assertLess(defer_pos, run_pos)
        for wait_marker in (
            'wait "${SELF_CHECKS[$n]}"',
            'wait "$SMOKE_PID"',
            'wait "$PION_TEST_PID"',
            'wait "$ARC_IMPORT_PID"',
            'wait "$UPDATE_WINDOW_PID"',
        ):
            self.assertLess(verify_text.index(wait_marker), run_pos, f"{wait_marker} must drain before {deferred_bin}")
        leak_pos = verify_text.index("run_leak_gate_parallel")
        self.assertLess(run_pos, leak_pos)
        self.assertNotIn("wait ", verify_text[run_pos:leak_pos], f"no background wait may remain after {deferred_bin}")

        probe_block = verify_text[run_pos:leak_pos]
        self.assertIn("77", probe_block)
        self.assertIn("GITHUB_ACTIONS", probe_block)

        gpu_test_text = (SCRIPTS / "mac_gpu_test.sh").read_text(encoding="utf-8")
        self.assertIn("ZAN_MAC_GPU_DEFER_PROBE", gpu_test_text)

    def test_cas_compile_cli_hits_invalidates_and_bypasses_links(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if not cc:
            self.skipTest("no C compiler available")
        harness = SCRIPTS / "cpp_host_harness.py"
        root = self.root.resolve()
        cas = root / "cas"
        stats = root / "stats"
        src_dir = root / "cwd" / "src"
        work_dir = root / "ext_gpu"
        cwd_dir = root / "cwd"
        out_dir = root / "out"
        for d in (src_dir, work_dir, cwd_dir, out_dir):
            d.mkdir(parents=True, exist_ok=True)
        local_h = src_dir / "local.h"
        work_h = work_dir / "work_hdr.h"
        src_c = src_dir / "unit.c"
        obj = out_dir / "unit.o"
        local_h.write_text("#define LOCAL_VAL 1\n", encoding="utf-8")
        work_h.write_text("#define WORK_VAL 10\n", encoding="utf-8")
        src_c.write_text(
            '#include "local.h"\n#include "work_hdr.h"\n'
            "int val(void) { return LOCAL_VAL + WORK_VAL + FLAG_VAL; }\n",
            encoding="utf-8",
        )
        env = dict(os.environ, ZAN_CPP_CAS_DIR=str(cas), ZAN_CPP_CAS_STATS=str(stats))

        def compile_obj(
            flag_val: int,
            *,
            cwd: Path = cwd_dir,
            out_path: Path = obj,
            cli_out: Path | None = None,
            extra_env: dict[str, str] | None = None,
        ):
            run_env = dict(env, **(extra_env or {}))
            return win_subprocess.run_capture(
                [
                    sys.executable, "-B", str(harness), "--cas-compile",
                    "--work", str(work_dir), "-o", str(cli_out or out_path), "--",
                    cc, "-O2", f"-DFLAG_VAL={flag_val}", f"-I{src_dir}", f"-I{work_dir}",
                    "-c", str(src_c), "-o", str(out_path),
                ],
                cwd=cwd, env=run_env, prefix="zan_cas_cli_test_",
            )

        import cpp_host_harness
        def counts():
            return cpp_host_harness.cas_stats(stats)

        self.assertEqual(compile_obj(100).returncode, 0)
        self.assertEqual(counts(), {"hit": 0, "miss": 1, "bypass": 0, "fail": 0})
        first_bytes = obj.read_bytes()

        obj.unlink()
        self.assertEqual(compile_obj(100).returncode, 0)
        self.assertEqual(counts(), {"hit": 1, "miss": 1, "bypass": 0, "fail": 0})
        self.assertEqual(obj.read_bytes(), first_bytes)

        # Modifying a local header, a --work header, a compiler flag, or the source must miss (never serve stale .o).
        local_h.write_text("#define LOCAL_VAL 2\n", encoding="utf-8")
        self.assertEqual(compile_obj(100).returncode, 0)
        self.assertEqual(counts()["miss"], 2)

        work_h.write_text("#define WORK_VAL 20\n", encoding="utf-8")
        self.assertEqual(compile_obj(100).returncode, 0)
        self.assertEqual(counts()["miss"], 3)

        self.assertEqual(compile_obj(200).returncode, 0)
        self.assertEqual(counts()["miss"], 4)

        src_c.write_text(
            '#include "local.h"\n#include "work_hdr.h"\n'
            "int val(void) { return LOCAL_VAL + WORK_VAL + FLAG_VAL + 3; }\n",
            encoding="utf-8",
        )
        self.assertEqual(compile_obj(200).returncode, 0)
        self.assertEqual(counts()["miss"], 5)

        # Link the final cached object into a runner binary and verify updated header/flag/source values took effect.
        main_c = src_dir / "main.c"
        exe = out_dir / "check_val"
        main_c.write_text("int val(void); int main(void) { return val() == 225 ? 0 : 1; }\n", encoding="utf-8")
        self.assertEqual(subprocess.run([cc, str(main_c), str(obj), "-o", str(exe)]).returncode, 0)
        self.assertEqual(subprocess.run([str(exe)]).returncode, 0)

        # Mismatched --out vs -o and non-object invocations (missing -c) must fail closed.
        self.assertNotEqual(compile_obj(200, cli_out=out_dir / "other.o").returncode, 0)
        self.assertNotEqual(
            win_subprocess.run_capture(
                [sys.executable, "-B", str(harness), "--cas-compile", "-o", str(exe), "--", cc, str(src_c), "-o", str(exe)],
                cwd=cwd_dir, env=env, prefix="zan_cas_cli_test_",
            ).returncode,
            0,
        )

        # Objective-C/Objective-C++ include search env vars must bypass CAS rather than reusing a cached .o.
        for idx, objc_var in enumerate(("OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH"), start=1):
            obj.unlink()
            self.assertEqual(compile_obj(200, extra_env={objc_var: str(src_dir)}).returncode, 0, objc_var)
            self.assertEqual(counts(), {"hit": 1, "miss": 5, "bypass": idx, "fail": 0}, objc_var)
            self.assertTrue(obj.is_file(), objc_var)

        # Link flags and binary inputs must always bypass the cache so dynamic/object deps are never masked.
        with mock.patch.dict(os.environ, {"ZAN_CPP_CAS_DIR": str(cas), "ZAN_CPP_CAS_STATS": str(stats)}):
            for extra in (["-framework", "Foundation"], ["-Wl,-dead_strip"], [str(obj)]):
                rc, _, kind = cpp_host_harness.cas_build(
                    [cc, str(src_c), *extra, "-o", str(exe)], exe, work=work_dir, run=lambda _cmd: (0, ""),
                )
                self.assertEqual((rc, kind), (0, "bypass"), extra)

    def test_macos_gpu_wait_decoupled_from_remote_test_and_cas_compile_only_objects(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        remote_text = (SCRIPTS / "remote_test.sh").read_text(encoding="utf-8")
        build_gpu_text = (SCRIPTS / "build-mac-gpu.sh").read_text(encoding="utf-8")
        mac_gpu_text = (SCRIPTS / "mac_gpu_test.sh").read_text(encoding="utf-8")
        smoke_text = (SCRIPTS / "appkit_smoke.m").read_text(encoding="utf-8")

        remote_call = verify_text.index('ZAN_REMOTE_DEFER_GPU_DIR="$SELF_DIR/remote-gpu"')
        gpu_wait = verify_text.index('wait "$GPU_PID"')
        replay = verify_text.index('"$SELF_DIR/remote-gpu/host" "$ROOT/ui/out/libzan_remote.dylib" "$SELF_DIR/remote-gpu/gpu" "$GPU"')
        self.assertLess(remote_call, gpu_wait)
        self.assertLess(gpu_wait, replay)
        for marker in (
            'wait "${SELF_CHECKS[$n]}"',
            'wait "$SMOKE_PID"',
            r'(?m)^\s*"\$SELF_DIR/little_zan_present_test"\s*$',
            r'(?m)^\s*"\$SELF_DIR/mac_gpu_probe"\s+"\$GPU"',
            "run_leak_gate_parallel",
        ):
            pos = re.search(marker, verify_text).start() if marker.startswith("(?m)") else verify_text.index(marker)
            self.assertLess(replay, pos, f"deferred remote GPU replay must finish before {marker}")

        # remote_test.sh preserves standalone behavior when ZAN_REMOTE_DEFER_GPU_DIR is unset and handles skipped/staged when set.
        self.assertIn('ZAN_REMOTE_DEFER_GPU_DIR/skipped', remote_text)
        self.assertIn('cp "$tmp/host" "$ZAN_REMOTE_DEFER_GPU_DIR/host"', remote_text)
        self.assertIn('cp "$tmp/gpu" "$ZAN_REMOTE_DEFER_GPU_DIR/gpu"', remote_text)
        self.assertIn('"$tmp/host" "$lib" "$tmp/gpu" "$PWD/ui/out/libzan_invar_gpu.dylib"', remote_text)

        # Every --cas-compile invocation compiles an object (-c) and never caches links (-framework/-dynamiclib/-Wl,).
        for name, text in (
            ("build-mac-gpu.sh", build_gpu_text),
            ("mac_gpu_test.sh", mac_gpu_text),
            ("remote_test.sh", remote_text),
            ("verify-native-ui.sh", verify_text),
        ):
            invocations = re.findall(r'--cas-compile[^\n]*\\\n(?:[^\n]*\\\n)*[^\n]*', text)
            self.assertTrue(invocations, f"{name} must use --cas-compile")
            for inv in invocations:
                self.assertIn(" -c ", inv, f"{name}: {inv}")
                for forbidden in ("-framework", "-dynamiclib", "-Wl,"):
                    self.assertNotIn(forbidden, inv, f"{name} must keep links uncached: {inv}")

        # Gate 10f and 10g fail loudly instead of silently timing out in pump_until (both initial-query pre-wait and autocomplete).
        for gate, pre_wait, rc_text in (
            ("Gate 10f", 'isEqualToString:@"https://old.example"', "return 29;"),
            ("Gate 10g", 'length] == 0', "return 30;"),
        ):
            pre_pos = smoke_text.index(f"FAIL: {gate} — expected")
            pre_block = smoke_text[max(0, pre_pos - 260):pre_pos + 260]
            self.assertIn("!pump_until(", pre_block)
            self.assertIn(pre_wait, pre_block)
            self.assertIn(rc_text, pre_block)

            ac_pos = smoke_text.index(f"FAIL: {gate} — expected inline autocomplete")
            ac_block = smoke_text[max(0, ac_pos - 350):ac_pos + 320]
            self.assertIn("!pump_until(", ac_block)
            self.assertIn('isEqualToString:@"Docs1.example/"', ac_block)
            self.assertIn("NSMakeRange(4, 10)", ac_block)
            self.assertIn(rc_text, ac_block)

    def test_verify_native_ui_drains_gpu_pid_and_prints_log_when_remote_test_fails(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        start = verify_text.index("REMOTE_TEST_RC=0")
        end = verify_text.index('if [ ! -f "$SELF_DIR/remote-gpu/skipped" ]; then', start)
        block = verify_text[start:end]
        self.assertIn('|| REMOTE_TEST_RC=$?', block)
        self.assertIn('wait "$GPU_PID" || GPU_RC=$?', block)
        self.assertIn('cat "$SELF_DIR/mac-gpu.out"', block)
        self.assertLess(block.index('|| REMOTE_TEST_RC=$?'), block.index('wait "$GPU_PID" || GPU_RC=$?'))
        self.assertLess(block.index('cat "$SELF_DIR/mac-gpu.out"'), block.index('exit "$REMOTE_TEST_RC"'))
        self.assertLess(block.index('cat "$SELF_DIR/mac-gpu.out"'), block.index('exit "$GPU_RC"'))

        if os.name == "nt":
            # POSIX shell execution runs in native-ui-offline; on Windows "bash" resolves to the WSL stub.
            return

        fake_root = self.root / "fake_root"
        (fake_root / "ui" / "scripts").mkdir(parents=True, exist_ok=True)
        (fake_root / "ui" / "scripts" / "remote_test.sh").write_text(
            '#!/usr/bin/env bash\nexit "${FAKE_REMOTE_RC:-0}"\n',
            encoding="utf-8",
        )
        for remote_rc, gpu_rc, want_rc in ((0, 0, 0), (7, 0, 7), (0, 9, 9), (7, 9, 7)):
            self_dir = self.root / f"self_{remote_rc}_{gpu_rc}"
            self_dir.mkdir(parents=True, exist_ok=True)
            harness_sh = (
                "set -euo pipefail\n"
                f'ROOT="{fake_root}"\n'
                f'SELF_DIR="{self_dir}"\n'
                f'FAKE_REMOTE_RC={remote_rc}\n'
                "export FAKE_REMOTE_RC\n"
                f'(printf "GPU_LOG_MARKER_{remote_rc}_{gpu_rc}\\n" >"$SELF_DIR/mac-gpu.out"; exit {gpu_rc}) &\n'
                "GPU_PID=$!\n"
                f"{block}\n"
            )
            proc = subprocess.run(["bash", "-c", harness_sh], capture_output=True, text=True)
            self.assertEqual(proc.returncode, want_rc, (remote_rc, gpu_rc, proc.stdout, proc.stderr))
            self.assertIn(f"GPU_LOG_MARKER_{remote_rc}_{gpu_rc}", proc.stdout, (remote_rc, gpu_rc))

    def test_macos_leak_self_check_pairs_overlap_remote_test_bounded(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        launch_start = verify_text.index("  SELF_CHECKS=()\n")
        remote_marker = '  ZAN_REMOTE_DEFER_GPU_DIR="$SELF_DIR/remote-gpu"'
        launch_end = verify_text.index(remote_marker, launch_start)
        launch_block = verify_text[launch_start:launch_end]
        drain_start = verify_text.index('  if [ "$LEAK_SELF_CHECK" = "1" ]; then\n    T_SC_MS=', launch_end)
        drain_end = verify_text.index("\n  fi\n", drain_start) + len("\n  fi\n")
        drain_block = verify_text[drain_start:drain_end]

        self.assertNotIn('wait "${SELF_CHECKS[', launch_block, "no self-check barrier may precede remote_test.sh")
        self.assertIn('wait "${SELF_CHECKS[$n]}"', drain_block)
        self.assertIn("LEAK_GATE_SELF_CHECK_OK: 14/14 failed as they must", drain_block)
        self.assertIn("LEAK_GATE_SELF_CHECK_SKIPPED:", drain_block)

        if os.name == "nt":
            # POSIX shell execution runs in native-ui-offline; on Windows "bash" resolves to the WSL stub.
            return

        stub_leak_py = self.root / "stub_leak.py"
        stub_leak_py.write_text(
            "import fcntl, os, sys, time\n"
            "from pathlib import Path\n"
            "def fail(code, msg):\n"
            '    print(f"FAIL: Leak gate: {msg}", flush=True)\n'
            "    raise SystemExit(code)\n"
            'env = os.environ\n'
            'if env.get("ZAN_LEAK_STRETCH") == "oops": fail(2, "ZAN_LEAK_STRETCH=oops is not")\n'
            'if env.get("ZAN_LEAK_STRETCH") == "0": fail(2, "ZAN_LEAK_STRETCH=0 is not")\n'
            'if env.get("ZAN_LEAK_LIMIT_KB") == "0": fail(2, "ZAN_LEAK_LIMIT_KB=0 is not")\n'
            'if env.get("ZAN_LEAK_LONG") == "yes": fail(2, "ZAN_LEAK_LONG=yes is not")\n'
            'if env.get("ZAN_LEAK_SURFACE") == "bogus": fail(2, "ZAN_LEAK_SURFACE=bogus is not")\n'
            'if env.get("ZAN_LEAK_SURFACE") == "toast" and env.get("ZAN_LEAK_SELFTEST_SURFACE") == "overlay":\n'
            '    fail(2, "ZAN_LEAK_SELFTEST_SURFACE=overlay is not measured with ZAN_LEAK_SURFACE=toast")\n'
            'if env.get("ZAN_LEAK_BOTH") == "yes": fail(2, "ZAN_LEAK_BOTH=yes is not")\n'
            'if env.get("ZAN_LEAK_BOTH") == "1" and env.get("ZAN_LEAK_LONG") == "1":\n'
            '    fail(2, "ZAN_LEAK_BOTH=1 cannot be combined with")\n'
            'if env.get("ZAN_LEAK_BOTH") == "1" and env.get("ZAN_LEAK_STRETCH") == "10":\n'
            '    fail(2, "ZAN_LEAK_BOTH=1 cannot be combined with")\n'
            'if env.get("ZAN_LEAK_BOTH") == "1" and env.get("ZAN_LEAK_LIMIT_KB") == "5":\n'
            '    fail(2, "ZAN_LEAK_BOTH=1 cannot be combined with")\n'
            'if env.get("ZAN_LEAK_SELFTEST_BLIND") == "7": cid = "6"\n'
            'elif env.get("ZAN_LEAK_SELFTEST_SURFACE") == "sidebar": cid = "7"\n'
            'elif env.get("ZAN_LEAK_SELFTEST_SURFACE") == "overlay": cid = "8"\n'
            'elif env.get("ZAN_LEAK_SELFTEST_SURFACE") == "toast": cid = "9"\n'
            'else: fail(99, "unexpected stub invocation")\n'
            'trace = Path(env["STUB_TRACE_DIR"])\n'
            'lock_path = trace / "lock"\n'
            'active_path = trace / "active"\n'
            'max_path = trace / "max_active"\n'
            "def update_active(delta):\n"
            '    with open(lock_path, "a+", encoding="utf-8") as lf:\n'
            "        fcntl.flock(lf.fileno(), fcntl.LOCK_EX)\n"
            '        cur = int(active_path.read_text(encoding="utf-8").strip()) if active_path.exists() else 0\n'
            '        cur += delta\n'
            '        active_path.write_text(f"{cur}\\n", encoding="utf-8")\n'
            "        if delta > 0:\n"
            '            mx = int(max_path.read_text(encoding="utf-8").strip()) if max_path.exists() else 0\n'
            "            if cur > mx:\n"
            '                max_path.write_text(f"{cur}\\n", encoding="utf-8")\n'
            "update_active(1)\n"
            "try:\n"
            '    (trace / f"{cid}.started").touch()\n'
            '    if cid in ("8", "9") and (not (trace / "6.done").exists() or not (trace / "7.done").exists()):\n'
            '        with open(trace / "order_errors", "a", encoding="utf-8") as ef:\n'
            '            ef.write("pair2_before_pair1_done\\n")\n'
            '    if cid == "6":\n'
            "        deadline = time.monotonic() + 5.0\n"
            '        while not (trace / "remote.seen").exists():\n'
            "            if time.monotonic() >= deadline:\n"
            '                with open(trace / "order_errors", "a", encoding="utf-8") as ef:\n'
            '                    ef.write("remote_timeout\\n")\n'
            "                raise SystemExit(98)\n"
            "            time.sleep(0.01)\n"
            '        fail(5, "overlay: the process\'s memory could not be read after stretch 2 of measurement 1")\n'
            '    if cid == "7":\n'
            "        time.sleep(0.05)\n"
            '        fail(80, "sidebar keeps at least 4096 KB")\n'
            '    if cid == "8":\n'
            "        time.sleep(0.05)\n"
            '        if env.get("STUB_FAIL_OVERLAY") == "1":\n'
            '            fail(80, "wrong overlay message")\n'
            '        fail(80, "overlay keeps at least 4096 KB")\n'
            "    time.sleep(0.05)\n"
            '    fail(80, "toast keeps at least 4096 KB")\n'
            "finally:\n"
            "    update_active(-1)\n"
            '    (trace / f"{cid}.done").touch()\n',
            encoding="utf-8",
        )
        stub_leak = self.root / "stub_leak.sh"
        stub_leak.write_text(
            f"#!/usr/bin/env bash\nexec {shlex.quote(sys.executable)} {shlex.quote(str(stub_leak_py))} \"$@\"\n",
            encoding="utf-8",
        )
        stub_leak.chmod(0o755)

        for fail_overlay, want_rc in ((0, 0), (1, 1)):
            trace = self.root / f"sc_trace_{fail_overlay}"
            self_dir = self.root / f"sc_self_{fail_overlay}"
            trace.mkdir(parents=True, exist_ok=True)
            self_dir.mkdir(parents=True, exist_ok=True)
            remote_sh = (
                f'deadline=$((SECONDS + 5))\n'
                f'while [ ! -f "{trace}/6.started" ]; do\n'
                f'  if [ "$SECONDS" -ge "$deadline" ]; then echo "check6_not_started" >>"{trace}/order_errors"; exit 1; fi\n'
                f"  sleep 0.01\n"
                f"done\n"
                f'if [ -f "{trace}/6.done" ]; then echo "check6_finished_before_remote" >>"{trace}/order_errors"; fi\n'
                f'touch "{trace}/remote.seen"\n'
            )
            harness_sh = (
                "set -euo pipefail\n"
                "t_ms() { echo 0; }\n"
                'LEAK_SELF_CHECK=1\n'
                'LEAK_SELF_CHECK_REASON=""\n'
                f'SELF_DIR="{self_dir}"\n'
                f'LEAK_BIN="{stub_leak}"\n'
                'DYLIB="dummy.dylib"\n'
                f'STUB_TRACE_DIR="{trace}"\n'
                f"STUB_FAIL_OVERLAY={fail_overlay}\n"
                "export STUB_TRACE_DIR STUB_FAIL_OVERLAY\n"
                f"{launch_block}\n"
                f"{remote_sh}\n"
                f"{drain_block}\n"
            )
            proc = subprocess.run(["bash", "-c", harness_sh], capture_output=True, text=True)
            self.assertEqual(proc.returncode, want_rc, (fail_overlay, proc.stdout, proc.stderr))
            self.assertFalse((trace / "order_errors").exists(), (trace / "order_errors").read_text(encoding="utf-8") if (trace / "order_errors").exists() else "")
            self.assertLessEqual(int((trace / "max_active").read_text(encoding="utf-8").strip()), 2)
            self.assertTrue((trace / "remote.seen").exists())
            if fail_overlay == 0:
                self.assertIn("LEAK_GATE_SELF_CHECK_OK: 14/14 failed as they must", proc.stdout)
            else:
                self.assertIn("overlay keeps at least", proc.stderr)
                self.assertIn("wrong overlay message", proc.stderr)

    def test_macos_leak_gate_tiering_and_self_check_policy(self):
        verify_text = (SCRIPTS / "verify-native-ui.sh").read_text(encoding="utf-8")
        self.assertIn(
            "LEAK_SELF_CHECK_PATHS='^(ui/scripts/(appkit_leak_gate\\.m|appkit_leak_judge\\.h|verify-native-ui\\.sh))$'",
            verify_text,
        )
        # appkit_leak_gate.m must remain unconditionally compiled before policy gating on --macos-only.
        self.assertLess(verify_text.index("ui/scripts/appkit_leak_gate.m"), verify_text.index("resolve_leak_gate_policy"))

        if os.name == "nt":
            # POSIX shell execution runs in native-ui-offline; on Windows "bash" resolves to the WSL stub.
            return

        paths_start = verify_text.index("LEAK_LONG_PATHS=")
        paths_end = verify_text.index("\n# Internal classifier input only.", paths_start) + 1
        paths_block = verify_text[paths_start:paths_end]

        due_start = verify_text.index("diff_matches_paths()")
        due_end = verify_text.index('\nif [ "${1:-}" = "--leak-long-not-due" ]; then', due_start) + 1
        due_block = verify_text[due_start:due_end]

        policy_start = verify_text.index("  resolve_leak_gate_policy() {\n")
        policy_end = verify_text.index("\n  resolve_leak_gate_policy\n", policy_start) + len("\n  resolve_leak_gate_policy\n")
        policy_block = verify_text[policy_start:policy_end]

        launch_start = verify_text.index("  SELF_CHECKS=()\n")
        launch_end = verify_text.index('  ZAN_REMOTE_DEFER_GPU_DIR="$SELF_DIR/remote-gpu"', launch_start)
        launch_block = verify_text[launch_start:launch_end]

        drain_start = verify_text.index('  if [ "$LEAK_SELF_CHECK" = "1" ]; then\n    T_SC_MS=', launch_end)
        drain_end = verify_text.index("\n  fi\n", drain_start) + len("\n  fi\n")
        drain_block = verify_text[drain_start:drain_end]

        dispatch_start = verify_text.index('  if [ "$LEAK_GATE" = "1" ]; then\n')
        dispatch_end = verify_text.index("\n  fi\n", dispatch_start) + len("\n  fi\n")
        dispatch_block = verify_text[dispatch_start:dispatch_end]

        sentinel_bin = self.root / "sentinel_leak_bin.sh"
        sentinel_log = self.root / "sentinel_leak_bin.log"
        sentinel_bin.write_text(
            f"#!/usr/bin/env bash\necho invoked >> {shlex.quote(str(sentinel_log))}\nexit 99\n",
            encoding="utf-8",
        )
        sentinel_bin.chmod(0o755)

        def run_policy(repo_dir: Path, env_overrides: dict[str, str], *, run_self_check_blocks: bool = False):
            sentinel_log.unlink(missing_ok=True)
            self_dir = self.root / f"policy_self_{time.monotonic_ns()}"
            self_dir.mkdir(parents=True, exist_ok=True)
            extra_blocks = f"{launch_block}\n{drain_block}\n" if run_self_check_blocks else ""
            harness_sh = (
                "set -euo pipefail\n"
                "t_ms() { echo 0; }\n"
                f'ROOT="{repo_dir}"\n'
                f'SELF_DIR="{self_dir}"\n'
                f'LEAK_BIN="{sentinel_bin}"\n'
                'DYLIB="dummy.dylib"\n'
                'run_leak_gate_parallel() { echo "CALLED_LEAK_GATE_PARALLEL:$1"; }\n'
                f"{paths_block}\n"
                f"{due_block}\n"
                f"{policy_block}\n"
                'echo "RESOLVED:LONG=$LEAK_LONG:SELF=$LEAK_SELF_CHECK:GATE=$LEAK_GATE"\n'
                f"{extra_blocks}"
                f"{dispatch_block}\n"
            )
            env = {k: v for k, v in os.environ.items()
                   if k not in ("ZAN_LEAK_LONG", "ZAN_LEAK_SELF_CHECK", "ZAN_LEAK_GATE", "GITHUB_EVENT_NAME")}
            env["GIT_CEILING_DIRECTORIES"] = str(self.root)
            env.update(env_overrides)
            return subprocess.run(["bash", "-c", harness_sh], capture_output=True, text=True, env=env)

        # 1. Shallow clone / no origin/main merge-base (CI pull_request / merge_group / push / schedule / workflow_dispatch).
        no_git_dir = self.root / "no_git"
        no_git_dir.mkdir()

        # Routine UI change on merge_group / pull_request / push (ZAN_LEAK_LONG=0): skips 14 self-checks and leak gate.
        for event_name in ("merge_group", "pull_request", "push"):
            with self.subTest(event=event_name):
                res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": event_name, "ZAN_LEAK_LONG": "0"},
                                 run_self_check_blocks=True)
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertIn("RESOLVED:LONG=0:SELF=0:GATE=0", res.stdout)
                self.assertIn("LEAK_GATE_SELF_CHECK_SKIPPED:", res.stdout)
                self.assertIn("[timing] leak_gate: skipped (LEAK_LONG=0; set ZAN_LEAK_GATE=1 to force)", res.stdout)
                self.assertNotIn("CALLED_LEAK_GATE_PARALLEL:", res.stdout)
                self.assertFalse(sentinel_log.exists(), "skipped self-checks must not spawn LEAK_BIN")

        # Memory-sensitive change (ZAN_LEAK_LONG=1): runs self-checks and full short+long leak gate.
        res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "1"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=1:SELF=1:GATE=1", res.stdout)
        self.assertIn("CALLED_LEAK_GATE_PARALLEL:both", res.stdout)

        # Explicit ZAN_LEAK_GATE=1 with ZAN_LEAK_LONG=0 on merge_group runs short-only leak gate.
        res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "0", "ZAN_LEAK_GATE": "1"},
                         run_self_check_blocks=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=0:SELF=0:GATE=1", res.stdout)
        self.assertIn("LEAK_GATE_SELF_CHECK_SKIPPED:", res.stdout)
        self.assertIn("CALLED_LEAK_GATE_PARALLEL:0", res.stdout)
        self.assertFalse(sentinel_log.exists())

        # Scheduled patrol (schedule) with ZAN_LEAK_LONG=0 still runs short-only leak gate as safety net.
        res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": "schedule", "ZAN_LEAK_LONG": "0"},
                         run_self_check_blocks=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=0:SELF=0:GATE=1", res.stdout)
        self.assertIn("LEAK_GATE_SELF_CHECK_SKIPPED:", res.stdout)
        self.assertIn("CALLED_LEAK_GATE_PARALLEL:0", res.stdout)
        self.assertFalse(sentinel_log.exists())

        # Explicit ZAN_LEAK_SELF_CHECK=0 / 1 and ZAN_LEAK_GATE=0 overrides.
        res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "1",
                                      "ZAN_LEAK_SELF_CHECK": "0", "ZAN_LEAK_GATE": "0"},
                         run_self_check_blocks=True)
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=1:SELF=0:GATE=0", res.stdout)
        self.assertIn("LEAK_GATE_SELF_CHECK_SKIPPED: ZAN_LEAK_SELF_CHECK=0", res.stdout)
        self.assertIn("[timing] leak_gate: skipped (ZAN_LEAK_GATE=0)", res.stdout)
        self.assertFalse(sentinel_log.exists())

        res = run_policy(no_git_dir, {"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "0", "ZAN_LEAK_SELF_CHECK": "1"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=0:SELF=1:GATE=0", res.stdout)

        # workflow_dispatch without origin/main merge-base runs self-checks and short leak gate even if ZAN_LEAK_LONG=0.
        res = run_policy(no_git_dir, {"ZAN_LEAK_LONG": "0", "GITHUB_EVENT_NAME": "workflow_dispatch"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=0:SELF=1:GATE=1", res.stdout)
        self.assertIn("CALLED_LEAK_GATE_PARALLEL:0", res.stdout)

        # Invalid ZAN_LEAK_SELF_CHECK / ZAN_LEAK_GATE values fail closed with exit 1.
        for var_name in ("ZAN_LEAK_SELF_CHECK", "ZAN_LEAK_GATE"):
            for bad in ("yes", "2"):
                res = run_policy(no_git_dir, {"ZAN_LEAK_LONG": "0", var_name: bad})
                self.assertEqual(res.returncode, 1, (var_name, bad, res.stdout, res.stderr))
                self.assertIn(f"ERROR: {var_name}={bad} is not 0 or 1", res.stderr)

        # 2. Local repo with origin/main merge-base: self-checks trigger on workflow_dispatch or LEAK_SELF_CHECK_PATHS;
        #    local runs (empty GITHUB_EVENT_NAME) default LEAK_GATE=1 (short form on routine UI changes).
        repo = self.root / "local_repo"
        repo.mkdir()
        git_env = dict(os.environ, GIT_AUTHOR_NAME="Test", GIT_AUTHOR_EMAIL="test@example.com",
                       GIT_COMMITTER_NAME="Test", GIT_COMMITTER_EMAIL="test@example.com")
        subprocess.run(["git", "init", "-q", "-b", "main"], cwd=repo, check=True, env=git_env)
        (repo / "README.md").write_text("init\n", encoding="utf-8")
        subprocess.run(["git", "add", "README.md"], cwd=repo, check=True, env=git_env)
        subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=repo, check=True, env=git_env)
        subprocess.run(["git", "update-ref", "refs/remotes/origin/main", "HEAD"], cwd=repo, check=True, env=git_env)

        # release.yml dry-run (workflow_dispatch on main where origin/main == HEAD, ZAN_LEAK_LONG unset):
        # still runs self-checks and short leak gate.
        res = run_policy(repo, {"GITHUB_EVENT_NAME": "workflow_dispatch"})
        self.assertEqual(res.returncode, 0, res.stderr)
        self.assertIn("RESOLVED:LONG=0:SELF=1:GATE=1", res.stdout)
        self.assertIn("CALLED_LEAK_GATE_PARALLEL:0", res.stdout)

        for rel_path, expected_resolved, expected_gate in (
            ("ui/packages/zan_shell/src/sidebar.pion", "RESOLVED:LONG=0:SELF=0:GATE=1", "CALLED_LEAK_GATE_PARALLEL:0"),
            ("ui/packages/zan_shell/src/entry.pion", "RESOLVED:LONG=1:SELF=0:GATE=1", "CALLED_LEAK_GATE_PARALLEL:both"),
            ("ui/scripts/appkit_leak_judge.h", "RESOLVED:LONG=1:SELF=1:GATE=1", "CALLED_LEAK_GATE_PARALLEL:both"),
        ):
            with self.subTest(changed=rel_path):
                subprocess.run(["git", "reset", "--hard", "-q", "origin/main"], cwd=repo, check=True, env=git_env)
                subprocess.run(["git", "clean", "-fdq"], cwd=repo, check=True, env=git_env)
                target = repo / rel_path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text("// change\n", encoding="utf-8")
                subprocess.run(["git", "add", rel_path], cwd=repo, check=True, env=git_env)
                subprocess.run(["git", "commit", "-q", "-m", f"touch {rel_path}"], cwd=repo, check=True, env=git_env)
                res = run_policy(repo, {})
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertIn(expected_resolved, res.stdout)
                self.assertIn(expected_gate, res.stdout)
                if rel_path.endswith("sidebar.pion"):
                    res_skip = run_policy(repo, {"ZAN_LEAK_GATE": "0"}, run_self_check_blocks=True)
                    self.assertEqual(res_skip.returncode, 0, res_skip.stderr)
                    self.assertIn("RESOLVED:LONG=0:SELF=0:GATE=0", res_skip.stdout)
                    self.assertIn("[timing] leak_gate: skipped (ZAN_LEAK_GATE=0)", res_skip.stdout)
                    self.assertNotIn("CALLED_LEAK_GATE_PARALLEL:", res_skip.stdout)

    def test_run_win_tests_excludes_linux_covered_budget_suite_only_on_windows_only(self):
        old_cwd = os.getcwd()
        try:
            os.chdir(SCRIPTS.parent.parent)
            cc_all, py_all = run_win_tests.discover_tests(windows_only=False)
            cc_win, py_win = run_win_tests.discover_tests(windows_only=True)
            all_names = {os.path.basename(p) for p in py_all}
            win_names = {os.path.basename(p) for p in py_win}
            self.assertTrue(cc_all)
            self.assertTrue(cc_win)
            self.assertIn("check_pr_budget_test.py", all_names)
            self.assertNotIn("check_pr_budget_test.py", win_names)
            self.assertIn(run_win_tests.UPDATER_TEST, win_names)
            self.assertTrue(run_win_tests.needs_windows("ui/scripts/check_pr_budget_test.py"))
        finally:
            os.chdir(old_cwd)

    def test_appkit_leak_gate_uses_shared_judge_header(self):
        gate_text = (SCRIPTS / "appkit_leak_gate.m").read_text(encoding="utf-8")
        self.assertIn('#include "appkit_leak_judge.h"', gate_text)
        self.assertIn("zan_leak_should_confirm_long(", gate_text)
        self.assertIn("zan_leak_judge_surface(", gate_text)
        self.assertTrue((SCRIPTS / "appkit_leak_judge.h").is_file())
        self.assertTrue((SCRIPTS / "appkit_leak_judge_test.cc").is_file())

    @staticmethod
    def _is_pid_alive(pid: int) -> bool:
        if os.name == "nt":
            import ctypes
            SYNCHRONIZE = 0x00100000
            WAIT_TIMEOUT = 0x00000102
            handle = ctypes.windll.kernel32.OpenProcess(SYNCHRONIZE, False, pid)
            if not handle:
                return False
            try:
                return ctypes.windll.kernel32.WaitForSingleObject(handle, 0) == WAIT_TIMEOUT
            finally:
                ctypes.windll.kernel32.CloseHandle(handle)
        if sys.platform.startswith("linux"):
            try:
                stat_text = Path(f"/proc/{pid}/stat").read_text(encoding="utf-8", errors="replace")
            except OSError:
                return False
            rparen = stat_text.rfind(") ")
            if rparen >= 0 and rparen + 2 < len(stat_text) and stat_text[rparen + 2] in ("Z", "X", "x"):
                return False
        try:
            os.kill(pid, 0)
            return True
        except ProcessLookupError:
            return False
        except PermissionError:
            return True

    @classmethod
    def _wait_pid_exit(cls, pid: int, timeout: float = 3.0) -> bool:
        if os.name == "nt":
            import ctypes
            SYNCHRONIZE = 0x00100000
            WAIT_OBJECT_0 = 0x00000000
            handle = ctypes.windll.kernel32.OpenProcess(SYNCHRONIZE, False, pid)
            if not handle:
                return True
            try:
                return ctypes.windll.kernel32.WaitForSingleObject(handle, int(timeout * 1000)) == WAIT_OBJECT_0
            finally:
                ctypes.windll.kernel32.CloseHandle(handle)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if not cls._is_pid_alive(pid):
                return True
            time.sleep(0.02)
        return not cls._is_pid_alive(pid)

    @staticmethod
    def _wait_file(path: Path, timeout: float = 3.0) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if path.is_file():
                return True
            time.sleep(0.01)
        return path.is_file()

    def _write_orphan_grandchild_script(self, name: str = "orphan_grandchild.py") -> Path:
        script = self.root / name
        script.write_text(
            "import pathlib, sys, time\n"
            "ready, stop, exited = map(pathlib.Path, sys.argv[1:4])\n"
            "ready.write_text('ready\\n', encoding='utf-8')\n"
            "end = time.monotonic() + 10.0\n"
            "while time.monotonic() < end and not stop.exists():\n"
            "    time.sleep(0.01)\n"
            "exited.write_text('exited\\n', encoding='utf-8')\n",
            encoding="utf-8",
        )
        return script

    def test_win_ci_capture_does_not_block_on_orphan_grandchild(self):
        gc_script = self._write_orphan_grandchild_script()
        child_script = self.root / "spawn_orphan_child.py"
        child_script.write_text(
            "import pathlib, subprocess, sys, time\n"
            "gc_script, pid_file, ready_file, stop_file, exited_file = sys.argv[1:6]\n"
            "proc = subprocess.Popen([sys.executable, gc_script, ready_file, stop_file, exited_file], close_fds=False)\n"
            "pathlib.Path(pid_file).write_text(str(proc.pid), encoding='utf-8')\n"
            "end = time.monotonic() + 5.0\n"
            "while time.monotonic() < end and not pathlib.Path(ready_file).is_file():\n"
            "    time.sleep(0.01)\n"
            "print('child-stdout-ok', flush=True)\n"
            "print('child-stderr-ok', file=sys.stderr, flush=True)\n",
            encoding="utf-8",
        )

        cases = (
            ("run_win_ci._run_step", lambda cmd: run_win_ci._run_step(cmd, env=os.environ, cwd=str(self.root))),
            ("run_win_tests._capture", lambda cmd: run_win_tests._capture(cmd)),
        )
        for idx, (label, runner) in enumerate(cases):
            with self.subTest(label=label):
                pid_file = self.root / f"grandchild_{idx}.pid"
                ready_file = self.root / f"ready_{idx}.flag"
                stop_file = self.root / f"stop_{idx}.flag"
                exited_file = self.root / f"exited_{idx}.flag"
                cmd = [
                    sys.executable, str(child_script), str(gc_script),
                    str(pid_file), str(ready_file), str(stop_file), str(exited_file),
                ]
                pid: int | None = None
                try:
                    rc, out = runner(cmd)
                    # Double-flag handshake: proves grandchild was running and still blocked on stop_file
                    # when capture returned (immune to Linux zombie kill(pid, 0) false positives).
                    self.assertTrue(ready_file.is_file(), f"{label}: grandchild never became ready")
                    self.assertFalse(stop_file.exists())
                    self.assertFalse(exited_file.exists(), f"{label} waited until grandchild exited")
                    pid = int(pid_file.read_text(encoding="utf-8").strip())
                finally:
                    stop_file.write_text("stop\n", encoding="utf-8")
                    if ready_file.is_file():
                        self.assertTrue(self._wait_file(exited_file), f"{label} grandchild did not observe stop")
                    if pid is None and pid_file.is_file():
                        try:
                            pid = int(pid_file.read_text(encoding="utf-8").strip())
                        except ValueError:
                            pid = None
                    if pid is not None:
                        self.assertTrue(self._wait_pid_exit(pid), f"{label} test grandchild {pid} did not exit")
                self.assertEqual(rc, 0, out)
                self.assertIn("child-stdout-ok", out)
                self.assertIn("child-stderr-ok", out)

        # Normal run (no lingering grandchild) must clean up its temporary output directory.
        created_dirs: list[str] = []
        orig_mkdtemp = tempfile.mkdtemp

        def tracking_mkdtemp(*args, **kwargs):
            path = orig_mkdtemp(*args, **kwargs)
            created_dirs.append(path)
            return path

        with mock.patch.object(tempfile, "mkdtemp", side_effect=tracking_mkdtemp):
            rc1, out1 = run_win_ci._run_step([sys.executable, "-c", "print('clean1')"], env=os.environ)
            rc2, out2 = run_win_tests._capture([sys.executable, "-c", "print('clean2')"])
        self.assertEqual((rc1, out1.strip()), (0, "clean1"))
        self.assertEqual((rc2, out2.strip()), (0, "clean2"))
        self.assertEqual(len(created_dirs), 2)
        for d in created_dirs:
            self.assertFalse(os.path.exists(d), f"temp dir leaked: {d}")

        # _clean_env injects official telemetry opt-out defaults, preserves caller overrides,
        # and respects explicit unset_vars (unset_vars runs after defaults).
        defaulted = run_win_ci._clean_env({"PATH": "x"})
        self.assertEqual(defaulted["VSCMD_SKIP_SENDTELEMETRY"], "1")
        self.assertEqual(defaulted["DOTNET_CLI_TELEMETRY_OPTOUT"], "1")
        self.assertEqual(defaulted["VCPKG_DISABLE_METRICS"], "1")
        preserved = run_win_ci._clean_env({"VSCMD_SKIP_SENDTELEMETRY": "0"})
        self.assertEqual(preserved["VSCMD_SKIP_SENDTELEMETRY"], "0")
        unset = run_win_ci._clean_env(
            {"VSCMD_SKIP_SENDTELEMETRY": "1"},
            unset_vars=("VSCMD_SKIP_SENDTELEMETRY", "DOTNET_CLI_TELEMETRY_OPTOUT"),
        )
        self.assertNotIn("VSCMD_SKIP_SENDTELEMETRY", unset)
        self.assertNotIn("DOTNET_CLI_TELEMETRY_OPTOUT", unset)
        self.assertEqual(unset["VCPKG_DISABLE_METRICS"], "1")

    def test_run_capture_shared_offset_does_not_overwrite_child_output(self):
        import win_subprocess

        grandchild_script = self.root / "late_writer_grandchild.py"
        grandchild_script.write_text(
            "import pathlib, sys, time\n"
            "go, done = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])\n"
            "end = time.monotonic() + 10.0\n"
            "while time.monotonic() < end and not go.exists():\n"
            "    time.sleep(0.01)\n"
            "sys.stdout.write('late!\\n')\n"
            "sys.stdout.flush()\n"
            "done.write_text('wrote\\n', encoding='utf-8')\n",
            encoding="utf-8",
        )
        child_script = self.root / "late_writer_child.py"
        child_script.write_text(
            "import pathlib, subprocess, sys\n"
            "gc_script, pid_file, go_file, done_file = sys.argv[1:5]\n"
            "proc = subprocess.Popen([sys.executable, gc_script, go_file, done_file], close_fds=False)\n"
            "pathlib.Path(pid_file).write_text(str(proc.pid), encoding='utf-8')\n"
            "sys.stdout.write('FIRST:child finished\\n')\n"
            "sys.stdout.flush()\n",
            encoding="utf-8",
        )
        pid_file = self.root / "late.pid"
        go_file = self.root / "late.go"
        done_file = self.root / "late.done"
        orig_read = win_subprocess._read_bounded_bytes

        def trigger_late_write_then_read(path: str, end_size: int) -> bytes:
            go_file.write_text("go\n", encoding="utf-8")
            self.assertTrue(self._wait_file(done_file), "grandchild did not write late output in time")
            return orig_read(path, end_size)

        pid: int | None = None
        try:
            with mock.patch.object(win_subprocess, "_read_bounded_bytes", side_effect=trigger_late_write_then_read):
                proc = win_subprocess.run_capture(
                    [sys.executable, str(child_script), str(grandchild_script), str(pid_file), str(go_file), str(done_file)],
                )
            pid = int(pid_file.read_text(encoding="utf-8").strip())
        finally:
            go_file.write_text("go\n", encoding="utf-8")
            if pid is None and pid_file.is_file():
                try:
                    pid = int(pid_file.read_text(encoding="utf-8").strip())
                except ValueError:
                    pid = None
            if pid is not None:
                self.assertTrue(self._wait_pid_exit(pid))

        self.assertEqual(proc.returncode, 0)
        self.assertTrue(proc.stdout.startswith("FIRST:child finished"), repr(proc.stdout))
        self.assertEqual(proc.stdout, "FIRST:child finished\n")

    def test_build_win_gpu_verify_exports_does_not_block_on_orphan_grandchild(self):
        import importlib.util

        spec = importlib.util.spec_from_file_location("build_win_gpu_r3", SCRIPTS / "build-win-gpu.py")
        assert spec and spec.loader
        build_win_gpu = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(build_win_gpu)

        gc_script = self._write_orphan_grandchild_script("dumpbin_gc.py")
        pid_file = self.root / "dumpbin_gc.pid"
        ready_file = self.root / "dumpbin_gc.ready"
        stop_file = self.root / "dumpbin_gc.stop"
        exited_file = self.root / "dumpbin_gc.exited"
        helper_py = self.root / "fake_dumpbin.py"
        helper_py.write_text(
            "import pathlib, subprocess, sys, time\n"
            f"gc_script = {str(gc_script)!r}\n"
            f"pid_file = {str(pid_file)!r}\n"
            f"ready_file = {str(ready_file)!r}\n"
            f"stop_file = {str(stop_file)!r}\n"
            f"exited_file = {str(exited_file)!r}\n"
            "proc = subprocess.Popen([sys.executable, gc_script, ready_file, stop_file, exited_file], close_fds=False)\n"
            "pathlib.Path(pid_file).write_text(str(proc.pid), encoding='utf-8')\n"
            "end = time.monotonic() + 5.0\n"
            "while time.monotonic() < end and not pathlib.Path(ready_file).is_file():\n"
            "    time.sleep(0.01)\n"
            "print('  ordinal hint RVA      name')\n"
            "print('        1    0 000010A0 zan_gpu_device_lost')\n"
            "print('        2    1 00001080 zan_gpu_v1')\n"
            "print('        3    2 00001090 zan_gpu_v2')\n"
            "print('  Summary', flush=True)\n",
            encoding="utf-8",
        )
        if os.name == "nt":
            fake_dumpbin = self.root / "fake_dumpbin.cmd"
            fake_dumpbin.write_text(f'@echo off\r\n"{sys.executable}" "{helper_py}" %*\r\n', encoding="utf-8")
        else:
            fake_dumpbin = self.root / "fake_dumpbin.sh"
            fake_dumpbin.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{helper_py}" "$@"\n', encoding="utf-8")
            os.chmod(fake_dumpbin, 0o755)

        dll = self.root / "zan_invar_gpu.dll"
        dll.write_bytes(b"MZ")
        pid: int | None = None
        try:
            exports = build_win_gpu.verify_exports(dll, dumpbin=str(fake_dumpbin), test_faults=False)
            self.assertTrue(ready_file.is_file())
            self.assertFalse(stop_file.exists())
            self.assertFalse(exited_file.exists(), "verify_exports waited for dumpbin grandchild to exit")
            pid = int(pid_file.read_text(encoding="utf-8").strip())
        finally:
            stop_file.write_text("stop\n", encoding="utf-8")
            if ready_file.is_file():
                self.assertTrue(self._wait_file(exited_file))
            if pid is None and pid_file.is_file():
                try:
                    pid = int(pid_file.read_text(encoding="utf-8").strip())
                except ValueError:
                    pid = None
            if pid is not None:
                self.assertTrue(self._wait_pid_exit(pid))

        self.assertEqual(exports, {"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost"})

    def test_pion_reach_cache_does_not_block_on_orphan_grandchild(self):
        gc_script = self._write_orphan_grandchild_script("pionc_gc.py")
        reach_dir = self.root / "reach"
        reach_dir.mkdir()
        inv_file = self.root / "inv.tsv"
        pid1, ready1, stop1, exited1 = (
            self.root / "p1.pid", self.root / "p1.ready", self.root / "p1.stop", self.root / "p1.exited",
        )
        pid2, ready2, stop2, exited2 = (
            self.root / "p2.pid", self.root / "p2.ready", self.root / "p2.stop", self.root / "p2.exited",
        )
        snapshot = {
            "format": "reach-snap-v1",
            "hash_mode": "noline-v1",
            "verified": True,
            "packages": [{
                "package": "zan_shell",
                "stable_id": "zan_shell",
                "env_fp": "a" * 64,
                "tests": [{"name": "example", "fp": "b" * 64}],
            }],
        }
        (reach_dir / "zan_shell.json").write_text(json.dumps(snapshot), encoding="utf-8")
        helper_py = self.root / "fake_pionc.py"
        helper_py.write_text(
            "import json, os, pathlib, subprocess, sys, time\n"
            f"gc_script = {str(gc_script)!r}\n"
            f"snap = {json.dumps(snapshot)!r}\n"
            "args = sys.argv[1:]\n"
            "if '--filter' in args:\n"
            f"    pf, rf, sf, ef = {str(pid2)!r}, {str(ready2)!r}, {str(stop2)!r}, {str(exited2)!r}\n"
            "    report = {'ok': True, 'packages': ['zan_shell'], 'total': 1, 'passed': 1, 'failed': 0}\n"
            "    pathlib.Path(os.environ['ZAN_RUNTIME_INVENTORY_OUT']).write_text('ZAN_ENTRY\\tok\\n', encoding='utf-8')\n"
            "else:\n"
            f"    pf, rf, sf, ef = {str(pid1)!r}, {str(ready1)!r}, {str(stop1)!r}, {str(exited1)!r}\n"
            "    pathlib.Path(args[args.index('--write-reach') + 1]).write_text(snap, encoding='utf-8')\n"
            "    report = {\n"
            "        'ok': True, 'packages': ['zan_shell'], 'total': 0, 'passed': 0, 'failed': 0,\n"
            "        'selection': {'mode': 'affected', 'packages': [\n"
            "            {'package': 'zan_shell', 'selected': 0, 'candidates': 1, 'skipped': 1, 'fallback_reason': None},\n"
            "        ]},\n"
            "    }\n"
            "proc = subprocess.Popen([sys.executable, gc_script, rf, sf, ef], close_fds=False)\n"
            "pathlib.Path(pf).write_text(str(proc.pid), encoding='utf-8')\n"
            "end = time.monotonic() + 5.0\n"
            "while time.monotonic() < end and not pathlib.Path(rf).is_file():\n"
            "    time.sleep(0.01)\n"
            "print('diagnostic stderr noise that must not corrupt json', file=sys.stderr, flush=True)\n"
            "print(json.dumps(report), flush=True)\n",
            encoding="utf-8",
        )
        if os.name == "nt":
            fake_pionc = self.root / "fake_pionc.cmd"
            fake_pionc.write_text(f'@echo off\r\n"{sys.executable}" "{helper_py}" %*\r\n', encoding="utf-8")
        else:
            fake_pionc = self.root / "fake_pionc.sh"
            fake_pionc.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{helper_py}" "$@"\n', encoding="utf-8")
            os.chmod(fake_pionc, 0o755)

        try:
            with mock.patch.dict(os.environ, {pion_reach_cache.INVENTORY_ENV: str(inv_file)}), \
                    mock.patch("sys.stdout", io.StringIO()):
                rc = pion_reach_cache.run(str(fake_pionc), "zan_shell", reach_dir)
            self.assertEqual(rc, 0)
            for label, rf, sf, ef in (("main", ready1, stop1, exited1), ("inventory_rerun", ready2, stop2, exited2)):
                self.assertTrue(rf.is_file(), f"{label} grandchild never became ready")
                self.assertFalse(sf.exists())
                self.assertFalse(ef.exists(), f"{label} blocked waiting for grandchild")
        finally:
            for pf, rf, sf, ef in ((pid1, ready1, stop1, exited1), (pid2, ready2, stop2, exited2)):
                sf.write_text("stop\n", encoding="utf-8")
                if rf.is_file():
                    self.assertTrue(self._wait_file(ef))
                if pf.is_file():
                    try:
                        self.assertTrue(self._wait_pid_exit(int(pf.read_text(encoding="utf-8").strip())))
                    except ValueError:
                        pass

    def test_run_capture_pending_cleanup_dirs_retries_at_exit(self):
        import win_subprocess

        created: list[str] = []
        orig_mkdtemp = tempfile.mkdtemp

        def track_mkdtemp(*args, **kwargs):
            d = orig_mkdtemp(*args, **kwargs)
            created.append(d)
            return d

        def failing_rmtree(path, *args, **kwargs):
            # Simulate Windows PermissionError leaving tmp_dir on disk while grandchild holds handle.
            return None

        with mock.patch.object(win_subprocess.tempfile, "mkdtemp", side_effect=track_mkdtemp), \
                mock.patch.object(win_subprocess.shutil, "rmtree", side_effect=failing_rmtree):
            proc = win_subprocess.run_capture([sys.executable, "-c", "print('pending')"])
        self.assertEqual((proc.returncode, proc.stdout.strip()), (0, "pending"))
        self.assertEqual(len(created), 1)
        stuck_dir = created[0]
        try:
            self.assertTrue(os.path.isdir(stuck_dir))
            self.assertIn(stuck_dir, win_subprocess._PENDING_CLEANUP_DIRS)
            win_subprocess._cleanup_pending_dirs()
            self.assertFalse(os.path.exists(stuck_dir))
            self.assertNotIn(stuck_dir, win_subprocess._PENDING_CLEANUP_DIRS)
        finally:
            shutil.rmtree(stuck_dir, ignore_errors=True)
            with win_subprocess._PENDING_CLEANUP_LOCK:
                win_subprocess._PENDING_CLEANUP_DIRS.discard(stuck_dir)

    @staticmethod
    def _find_pipe_or_capture_violations(source: str, label: str, *, node_root: ast.AST | None = None) -> list[str]:
        tree = node_root if node_root is not None else ast.parse(source, filename=label)
        violations: list[str] = []
        for node in ast.walk(tree):
            if not isinstance(node, ast.Call):
                continue
            func = node.func
            is_safe_compile_and_run = (
                (isinstance(func, ast.Name) and func.id == "compile_and_run")
                or (isinstance(func, ast.Attribute) and func.attr == "compile_and_run")
            )
            for kw in node.keywords:
                if kw.arg == "capture_output" and not is_safe_compile_and_run:
                    if not (isinstance(kw.value, ast.Constant) and kw.value.value is False):
                        violations.append(f"{label}:{node.lineno}: call(..., capture_output=...)")
                if kw.arg in ("stdout", "stderr"):
                    val = kw.value
                    is_pipe = (
                        (isinstance(val, ast.Attribute) and val.attr == "PIPE"
                         and isinstance(val.value, ast.Name) and val.value.id == "subprocess")
                        or (isinstance(val, ast.Name) and val.id == "PIPE")
                    )
                    if is_pipe:
                        violations.append(f"{label}:{node.lineno}: call(..., {kw.arg}=PIPE)")
        return violations

    def test_win_ci_scripts_forbid_subprocess_pipe_and_capture_output(self):
        # Self-test the AST gate: catches wrapper `run(..., stdout=subprocess.PIPE)` and
        # `subprocess.run(..., capture_output=True)` while allowing delegated `compile_and_run`.
        self.assertEqual(
            len(self._find_pipe_or_capture_violations("run(cmd, stdout=subprocess.PIPE)\n", "synth")),
            1,
        )
        self.assertEqual(
            len(self._find_pipe_or_capture_violations("run(cmd, stderr=PIPE)\n", "synth")),
            1,
        )
        self.assertEqual(
            len(self._find_pipe_or_capture_violations("subprocess.run(cmd, capture_output=True)\n", "synth")),
            1,
        )
        self.assertEqual(
            self._find_pipe_or_capture_violations(
                "compile_and_run(src, 'x', capture_output=True)\n"
                "harness.compile_and_run(src, 'x', capture_output=True)\n",
                "synth",
            ),
            [],
        )

        boundary_files = (
            "win_subprocess.py",
            "run_win_ci.py",
            "run_win_tests.py",
            "build-win-gpu.py",
            "build-win-remote.py",
            "pion_reach_cache.py",
            "cpp_host_harness.py",
            "real_browser/build_trace.py",
            "win_ime_discard_test.py",
            "win_prewarm_wiring_test.py",
            "zan_invar_bridge_lease_test.py",
            "peek_created_window_info_test.py",
            "cpp_host_harness_test.py",
        )
        violations: list[str] = []
        for rel in boundary_files:
            path = SCRIPTS / rel
            self.assertTrue(path.is_file(), f"missing boundary file: {rel}")
            violations.extend(self._find_pipe_or_capture_violations(path.read_text(encoding="utf-8"), rel))

        # Also guard the --cas-compile test method inside native_ci_test.py itself.
        self_tree = ast.parse(Path(__file__).read_text(encoding="utf-8"), filename="native_ci_test.py")
        cas_methods = [
            n for n in ast.walk(self_tree)
            if isinstance(n, ast.FunctionDef) and "cas_compile" in n.name
        ]
        self.assertTrue(cas_methods, "expected cas_compile test method(s) in native_ci_test.py")
        for fn in cas_methods:
            violations.extend(
                self._find_pipe_or_capture_violations("", f"native_ci_test.py:{fn.name}", node_root=fn)
            )

        self.assertEqual(violations, [], "Forbidden PIPE/capture_output in Windows CI scripts:\n" + "\n".join(violations))


if __name__ == "__main__":
    unittest.main()
