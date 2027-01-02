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

    def test_reach_cache_fail_closed(self):
        pkg = "zan_shell"
        inv_name = pion_reach_cache.INVENTORY_TEST
        env_fp, inv_fp, new_fp = "1" * 64, "2" * 64, "3" * 64
        baseline = self.root / f"{pkg}.json"
        ran = self.root / f"{pkg}.ran"
        tsv_sc = self.root / f"{pkg}.inventory.tsv"
        meta_sc = self.root / f"{pkg}.inventory.json"
        inv = self.root / "inventory.tsv"
        inv_bytes = b"ZAN_ENTRY\tok\n"

        def snap(efp=env_fp, ifp=inv_fp, p=pkg, verified=True, fmt="reach-snap-v2", pfp=env_fp):
            return json.dumps({
                "format": fmt, "hash_mode": "noline-v1", "verified": verified,
                "packages": [{"package": p, "stable_id": p, "env_fp": efp, "pure_inits_fp": pfp,
                              "tests": [{"name": inv_name, "fp": ifp}]}],
            })

        good = snap()
        passed = {"ok": True, "packages": [pkg], "total": 1, "passed": 1, "failed": 0}
        sel = {"package": pkg, "selected": 0, "candidates": 1, "skipped": 1, "fallback_reason": None}
        skipped = dict(passed, total=0, passed=0, selection={"mode": "affected", "packages": [sel]})
        selected = dict(passed, selection={"mode": "affected", "packages": [dict(sel, selected=1, skipped=0)]})

        def run_case(label, *, base=None, out=good, report=passed, rc=0, mark="0", seed="0",
                     inventory="", preexist=None, main_inv=None, inv_rc=0, inv_report=passed,
                     inv_raw=None, inv_out=inv_bytes, inv_symlink=False, expect_ok=True,
                     expect_calls=1, expect_affected=None):
            for p in (baseline, ran, inv):
                if os.path.lexists(p):
                    p.rmdir() if os.path.isdir(p) and not os.path.islink(p) else p.unlink()
            ran.write_text("stale\n", encoding="utf-8")
            if base is not None:
                baseline.write_text(base, encoding="utf-8")
            if preexist == "file":
                inv.write_text("stale\n", encoding="utf-8")
            elif preexist == "empty":
                inv.write_text("", encoding="utf-8")
            elif preexist == "dir":
                inv.mkdir()
            elif preexist == "symlink":
                inv.symlink_to(self.root / "dangling")
            calls = []

            def fake_run(cmd, **kwargs):
                calls.append(list(cmd))
                if len(calls) == 1:
                    if expect_affected is not None:
                        self.assertEqual("--affected-from" in cmd, expect_affected, label)
                    Path(cmd[cmd.index("--write-reach") + 1]).write_text(out, encoding="utf-8")
                    if main_inv is not None and inventory:
                        Path(inventory).write_bytes(main_inv)
                    return subprocess.CompletedProcess(cmd, rc, json.dumps(report).encode())
                self.assertEqual(cmd, ["pionc", "test", "--json", "--filter", inv_name, f"ui/packages/{pkg}"], label)
                target_path = Path((kwargs.get("env") or os.environ)[pion_reach_cache.INVENTORY_ENV])
                if inv_symlink:
                    real = self.root / "inv-real.tsv"
                    real.write_bytes(inv_bytes)
                    target_path.symlink_to(real)
                elif inv_out is not None:
                    target_path.write_bytes(inv_out)
                payload = inv_raw if inv_raw is not None else json.dumps(inv_report).encode()
                return subprocess.CompletedProcess(cmd, inv_rc, payload)

            env_patch = {
                pion_reach_cache.INVENTORY_ENV: inventory,
                pion_reach_cache.MARK_RAN_ENV: mark,
                pion_reach_cache.SEED_INVENTORY_ENV: seed,
            }
            with mock.patch.dict(os.environ, env_patch), \
                    mock.patch.object(subprocess, "run", side_effect=fake_run), \
                    mock.patch("sys.stdout"), mock.patch("sys.stderr"):
                res = pion_reach_cache.run("pionc", pkg, self.root)
            self.assertEqual(res == 0, expect_ok, label)
            self.assertEqual(len(calls), expect_calls, label)
            self.assertEqual(baseline.read_text(encoding="utf-8") if baseline.exists() else None,
                             out if expect_ok else base, label)
            if expect_ok:
                self.assertEqual(ran.exists(), mark == "1" and report["total"] > 0, label)

        # 1. Invalid/unverified baselines never pass --affected-from; zero-exec never leaves .ran.
        for lbl, bad_base in (("missing", None), ("corrupt", "{"), ("unverified", snap(verified=False)),
                              ("v1", snap(fmt="reach-snap-v1")), ("bad_pfp", snap(pfp="")), ("other_pkg", snap(p="other"))):
            run_case(f"bad_base:{lbl}", base=bad_base, expect_affected=False)
        for mark in ("", "0", "1"):
            run_case(f"zero_exec:{mark}", base=good, report=skipped, mark=mark, expect_affected=True)
            run_case(f"ran_mark:{mark}", base=good, report=selected, mark=mark, expect_affected=True)

        for lbl, kw in (
            ("nonzero_rc", dict(rc=1)), ("failed_test", dict(report=dict(passed, failed=1))),
            ("ok_false", dict(report=dict(passed, ok=False))), ("empty_reach", dict(out="")),
            ("v1_reach", dict(out=snap(fmt="reach-snap-v1"))), ("bad_pfp_reach", dict(out=snap(pfp=""))),
            ("wrong_pkg_reach", dict(out=snap(p="other"))), ("affected_missing_selection", dict(report=passed)),
        ):
            run_case(f"fail_report:{lbl}", base=good, expect_ok=False, **kw)

        # 3. Pre-existing, missing, or malformed inventory / rerun failures fail closed without clobbering baseline.
        inv_s = str(inv)
        preexist_kinds = ("file", "empty", "dir", "symlink") if os.name != "nt" else ("file", "empty", "dir")
        for kind in preexist_kinds:
            run_case(f"preexist:{kind}", base=good, inventory=inv_s, preexist=kind, expect_ok=False, expect_calls=0)
        for lbl, kw in (
            ("full_missing_inv", dict(base=None, report=passed, main_inv=None)),
            ("full_empty_inv", dict(base=None, report=passed, main_inv=b"")),
            ("selected_missing_inv", dict(base=good, report=selected, main_inv=None)),
            ("rerun_rc1", dict(base=good, report=skipped, inv_rc=1, expect_calls=2)),
            ("rerun_bad_json", dict(base=good, report=skipped, inv_raw=b"{", expect_calls=2)),
            ("rerun_zero_total", dict(base=good, report=skipped, inv_report=dict(passed, total=0, passed=0), expect_calls=2)),
            ("rerun_failed", dict(base=good, report=skipped, inv_report=dict(passed, failed=1), expect_calls=2)),
            ("rerun_missing_inv", dict(base=good, report=skipped, inv_out=None, expect_calls=2)),
            ("rerun_empty_inv", dict(base=good, report=skipped, inv_out=b"", expect_calls=2)),
        ):
            run_case(f"inv:{lbl}", inventory=inv_s, expect_ok=False, **kw)
        if os.name != "nt":
            run_case("inv:rerun_symlink", base=good, report=skipped, inventory=inv_s,
                     inv_symlink=True, expect_ok=False, expect_calls=2)

        # 4. Corrupt/drifted sidecar falls back to --filter rerun; seed failure preserves prior baseline & sidecar.
        for lbl, mutate, fresh in (
            ("corrupt_sha", lambda: tsv_sc.write_bytes(b"tampered\n"), good),
            ("missing_meta", lambda: meta_sc.unlink(), good),
            ("fp_drift", lambda: None, snap(ifp=new_fp)),
        ):
            for p in (tsv_sc, meta_sc):
                p.unlink(missing_ok=True)
            pion_reach_cache.publish_inventory_sidecar(self.root, pkg, env_fp, inv_fp, inv_bytes)
            mutate()
            meta_before = meta_sc.read_bytes() if meta_sc.exists() else None
            run_case(f"sidecar_fallback:{lbl}", base=good, out=fresh, report=skipped,
                     inventory=inv_s, seed="0", expect_ok=True, expect_calls=2)
            self.assertEqual(inv.read_bytes(), inv_bytes, lbl)
            self.assertEqual(meta_sc.read_bytes() if meta_sc.exists() else None, meta_before, lbl)

        pion_reach_cache.publish_inventory_sidecar(self.root, pkg, env_fp, inv_fp, inv_bytes)
        run_case("seed_fail_preserves_old", base=good, out=snap(ifp=new_fp), report=selected,
                 seed="1", inv_rc=1, expect_ok=False, expect_calls=2)
        self.assertEqual(pion_reach_cache.read_inventory_sidecar(self.root, pkg, env_fp, inv_fp), inv_bytes)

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

    def test_win_test_workers_validation(self):
        self.assertEqual(resolve_workers({}), run_win_tests.WORKERS)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": ""}), run_win_tests.WORKERS)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": "3"}), 3)
        self.assertEqual(resolve_workers({"ZAN_WIN_TEST_WORKERS": " 6 "}), 6)
        for bad in ("0", "-1", "abc", "1.5"):
            with self.assertRaises(ValueError):
                resolve_workers({"ZAN_WIN_TEST_WORKERS": bad})
        proc = subprocess.run([sys.executable, str(SCRIPTS / "run_win_tests.py")], cwd=self.root,
                              env=dict(os.environ, ZAN_WIN_TEST_WORKERS="0"), capture_output=True, text=True)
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


    def test_gpu_build_failure_blocks_warp(self):
        base = self._base_win_ci_env(browser_changed=False)
        for gpu_rc in (37, None):
            with self.subTest(gpu=gpu_rc):
                gpu, warp = [], []

                def fake_run(cmd, *, env, cwd):
                    if (("--prod-out" in cmd and "ui/scripts/build-win-gpu.py" in cmd) or
                          "ui/deps/invar/packages/host/wire/iv_wire.c" in cmd or
                          "ui/deps/invar/packages/host_remote/native/remote_ops.c" in cmd or
                          "ui/scripts/remote_win_gpu_test.cpp" in cmd or
                          os.path.join("ui", "out", "remote_win_gpu_test.o") in cmd):
                        gpu.append(cmd)
                        if len(gpu) == 2:
                            if gpu_rc is None:
                                raise OSError("gpu launch failed")
                            return gpu_rc, "gpu second\n"
                        return 0, f"gpu{len(gpu)}\n"
                    if "--resolve-gpu-native-dir" in cmd:
                        return 0, "/mock/gpu/native\n"
                    if cmd[0].endswith("remote_win_gpu_test.exe"):
                        warp.append(cmd)
                    return 0, ""

                with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run):
                    rc, out, _ = run_win_ci.run_lane_a(base, cwd=str(self.root))
                self.assertEqual(warp, [])
                self.assertEqual(len(gpu), 2)
                expected_gpu = 1 if gpu_rc is None else gpu_rc
                self.assertEqual(rc, expected_gpu)
                self.assertIn(f"gpu_build rc={expected_gpu}", out)

    def test_warp_launch_error_keeps_output(self):
        base = self._base_win_ci_env()

        def fake_run(cmd, *, env, cwd):
            if cmd[0].endswith("remote_win_gpu_test.exe"):
                raise OSError("WARP unavailable")
            return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd else f"ok {cmd[-1]}\n"

        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run):
            rc, out, _ = run_win_ci.run_lane_a(base, cwd=str(self.root))
        self.assertEqual(rc, 1)
        self.assertIn("zan_invar_gpu_test.dll", out)
        self.assertIn("WARP unavailable", out)

    def test_gpu_test_cas_failure_blocks_warp(self):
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
        self.assertEqual(cas.call_count, 1)
        self.assertIn("remote_win_gpu_test.cpp cas=fail", out)
        self.assertIn("compile failed", out)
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

    def _close_ready_file(self, ready_file: Path) -> None:
        if not ready_file.exists() or not ready_file.read_text(encoding="utf-8").strip():
            run_win_ci._write_ready_file(str(ready_file), False)

    def test_read_ready_file_treats_empty_file_as_pending(self):
        ready_file = self.root / "updater_ready"
        self.assertIsNone(run_win_tests._read_ready_file(str(ready_file)))
        for blank in ("", " \n\t "):
            ready_file.write_text(blank, encoding="utf-8")
            self.assertIsNone(run_win_tests._read_ready_file(str(ready_file)))
        for ok, want in ((True, "ok"), (False, "fail")):
            run_win_ci._write_ready_file(str(ready_file), ok)
            self.assertEqual(run_win_tests._read_ready_file(str(ready_file)), want)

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
            t = threading.Thread(target=lambda: box.__setitem__(
                "out", execute_tasks(tasks, workers=1, updater_ready_file=str(ready_file), poll_interval=0.02, runner=fake_runner)))
            t.start()
            try:
                self.assertTrue(polled_none.wait(timeout=5.0))
                self.assertTrue(t.is_alive())
                self.assertEqual(started, [])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                self._close_ready_file(ready_file)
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
                    self.assertCountEqual(started, ["a_test.py", "b_test.py", "c_test.py"])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                self._close_ready_file(ready_file)
                release.set()
                t.join(timeout=5.0)
        self.assertFalse(t.is_alive())
        completed, _ = box["out"]
        self.assertEqual(set(completed), set(names))
        self.assertEqual(completed["updater_wire_parity_test.py"][0], 0)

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
                self._close_ready_file(ready_file)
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
                self._close_ready_file(ready_file)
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
        spy, polled_none, polled_ready = self._observe_ready_polls()
        with mock.patch.object(run_win_tests, "_read_ready_file", side_effect=spy):
            t = threading.Thread(target=lambda: box.__setitem__(
                "out", execute_tasks(tasks, workers=3, updater_ready_file=str(ready_file), poll_interval=0.02,
                                     runner=lambda cmds: (started.append(cmds[0][0]), (0, "ok\n", 0.01))[1])))
            t.start()
            try:
                self.assertTrue(polled_none.wait(timeout=5.0))
                self.assertTrue(t.is_alive(), "must keep waiting for the ready file, never return with the task unrun")
                self.assertEqual(started, [])
                run_win_ci._write_ready_file(str(ready_file), True)
                self.assertTrue(polled_ready.wait(timeout=5.0))
            finally:
                self._close_ready_file(ready_file)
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
        self.assertEqual(lane_b_env.get("PYTHONUNBUFFERED"), "1")
        self.assertIn(f"lane-a {sample}", written)
        self.assertIn(f"lane-b {sample}", written)

    def test_run_win_ci_normalizes_ntstatus_and_negative_exit_codes(self):
        for raw, want in ((0, 0), (42, 42), (255, 255), (0xC0000005, 1), (-1073741819, 1)):
            self.assertEqual(run_win_ci._normalize_exit_code(raw), want)

        for raw_rc in (0xC0000005, -1073741819):
            env = self._base_win_ci_env(browser_changed=False)
            def fake_run(cmd, *, env: dict[str, str], cwd=None, code=raw_rc):
                if len(cmd) >= 2 and cmd[1] == "ui/scripts/run_win_tests.py":
                    return code, "crash\n"
                return 0, "/mock/gpu/native\n" if "--resolve-gpu-native-dir" in cmd else ""
            buf = io.StringIO()
            with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), mock.patch("sys.stdout", buf):
                rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
            self.assertEqual(rc, 1)
            self.assertIn(f"(rc={raw_rc})", buf.getvalue())


    def test_contrast_workaround_gate_positive_and_negative(self):
        pkg_dir = self.root / "ui" / "packages" / "demo" / "src"
        pkg_dir.mkdir(parents=True)

        # Positive cases: unconditional collection, length == 0, and annotated INFRA-WORKAROUND(invar):
        (pkg_dir / "clean_test.pion").write_text(
            'test "collects all faults" {\n  for f in t.contrast_faults() { out.push(tag + ": " + f) }\n'
            '  debug_assert(t.contrast_faults().length() == 0, "clean")\n}\n'
            'test "annotated workaround passes" {\n'
            '  // INFRA-WORKAROUND(invar): Tester counts color emoji as monochrome ink; exit when Tester distinguishes color glyphs\n'
            '  let faults : Array[String] = []\n  for f in t.contrast_faults() { if !f.starts_with("words") { faults.push(f) } }\n'
            '  debug_assert(faults.length() == 0, "ok")\n}\n', encoding="utf-8")
        self.assertEqual(check_contrast_workarounds.find_violations(self.root), [])

        # Negative cases: unannotated direct loop filter, diff-against-before filter, and bound-variable filter.
        (pkg_dir / "bypass_test.pion").write_text(
            'test "unannotated contains bypass" {\n  for fault in t.contrast_faults() {\n    debug_assert(!fault.contains("Release"), "bypass: " + fault)\n  }\n}\n'
            'test "unannotated before-diff bypass" {\n  let before = t.contrast_faults()\n  let added : Array[String] = []\n'
            '  for f in t.contrast_faults() { if !before.contains(f) { added.push(f) } }\n}\n'
            'test "unannotated bound filter" {\n  let cf = t.contrast_faults()\n  for f in cf {\n    if !f.contains("skip") { panic(f) }\n  }\n}\n', encoding="utf-8")
        violations = check_contrast_workarounds.find_violations(self.root)
        self.assertEqual(len(violations), 3, violations)
        self.assertIn("bypass_test.pion:2:", violations[0])
        self.assertIn("bypass_test.pion:9:", violations[1])
        self.assertIn("bypass_test.pion:13:", violations[2])

        # The real repo must currently have 0 unregistered contrast_faults() filters.
        self.assertEqual(check_contrast_workarounds.find_violations(SCRIPTS.parents[1]), [])


    def test_cas_compile_cli_hits_invalidates_and_bypasses_links(self):
        cc = shutil.which("clang") or shutil.which("cc")
        if not cc:
            self.skipTest("no C compiler available")
        harness = SCRIPTS / "cpp_host_harness.py"
        root = self.root.resolve()
        cas, stats, src_dir, work_dir, cwd_dir, out_dir = (
            root / "cas", root / "stats", root / "cwd" / "src", root / "ext_gpu", root / "cwd", root / "out")
        for d in (src_dir, work_dir, cwd_dir, out_dir):
            d.mkdir(parents=True, exist_ok=True)
        local_h, work_h, src_c, obj = src_dir / "local.h", work_dir / "work_hdr.h", src_dir / "unit.c", out_dir / "unit.o"
        local_h.write_text("#define LOCAL_VAL 1\n", encoding="utf-8")
        work_h.write_text("#define WORK_VAL 10\n", encoding="utf-8")
        src_c.write_text('#include "local.h"\n#include "work_hdr.h"\nint val(void) { return LOCAL_VAL + WORK_VAL + FLAG_VAL; }\n', encoding="utf-8")
        env = dict(os.environ, ZAN_CPP_CAS_DIR=str(cas), ZAN_CPP_CAS_STATS=str(stats))

        def compile_obj(flag_val: int, *, cwd: Path = cwd_dir, out_path: Path = obj,
                        cli_out: Path | None = None, extra_env: dict[str, str] | None = None):
            run_env = dict(env, **(extra_env or {}))
            return win_subprocess.run_capture(
                [sys.executable, "-B", str(harness), "--cas-compile", "--work", str(work_dir),
                 "-o", str(cli_out or out_path), "--", cc, "-O2", f"-DFLAG_VAL={flag_val}",
                 f"-I{src_dir}", f"-I{work_dir}", "-c", str(src_c), "-o", str(out_path)],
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
        self.assertEqual((compile_obj(100).returncode, counts()["miss"]), (0, 2))
        work_h.write_text("#define WORK_VAL 20\n", encoding="utf-8")
        self.assertEqual((compile_obj(100).returncode, counts()["miss"]), (0, 3))
        self.assertEqual((compile_obj(200).returncode, counts()["miss"]), (0, 4))
        src_c.write_text('#include "local.h"\n#include "work_hdr.h"\nint val(void) { return LOCAL_VAL + WORK_VAL + FLAG_VAL + 3; }\n', encoding="utf-8")
        self.assertEqual((compile_obj(200).returncode, counts()["miss"]), (0, 5))

        # Link the final cached object into a runner binary and verify updated header/flag/source values took effect.
        main_c, exe = src_dir / "main.c", out_dir / "check_val"
        main_c.write_text("int val(void); int main(void) { return val() == 225 ? 0 : 1; }\n", encoding="utf-8")
        self.assertEqual(subprocess.run([cc, str(main_c), str(obj), "-o", str(exe)]).returncode, 0)
        self.assertEqual(subprocess.run([str(exe)]).returncode, 0)

        # Mismatched --out vs -o and non-object invocations (missing -c) must fail closed.
        self.assertNotEqual(compile_obj(200, cli_out=out_dir / "other.o").returncode, 0)
        self.assertNotEqual(win_subprocess.run_capture(
            [sys.executable, "-B", str(harness), "--cas-compile", "-o", str(exe), "--", cc, str(src_c), "-o", str(exe)],
            cwd=cwd_dir, env=env, prefix="zan_cas_cli_test_").returncode, 0)

        # Objective-C/Objective-C++ include search env vars must bypass CAS rather than reusing a cached .o.
        for idx, objc_var in enumerate(("OBJC_INCLUDE_PATH", "OBJCPLUS_INCLUDE_PATH"), start=1):
            obj.unlink()
            self.assertEqual(compile_obj(200, extra_env={objc_var: str(src_dir)}).returncode, 0, objc_var)
            self.assertEqual(counts(), {"hit": 1, "miss": 5, "bypass": idx, "fail": 0}, objc_var)
            self.assertTrue(obj.is_file(), objc_var)

        # Link flags and binary inputs must always bypass the cache so dynamic/object deps are never masked.
        for extra in (["-framework", "Foundation"], ["-Wl,-dead_strip"], [str(obj)]):
            with mock.patch.dict(os.environ, {"ZAN_CPP_CAS_DIR": str(cas), "ZAN_CPP_CAS_STATS": str(stats)}):
                rc, _, kind = cpp_host_harness.cas_build(
                    [cc, str(src_c), *extra, "-o", str(exe)], exe, work=work_dir, run=lambda _cmd: (0, ""))
                self.assertEqual((rc, kind), (0, "bypass"), extra)


    def test_macos_leak_gate_tiering_and_self_check_policy(self):
        if os.name == "nt":
            # POSIX shell execution runs in native-ui-offline; on Windows "bash" resolves to the WSL stub.
            return

        verify_script = SCRIPTS / "verify-native-ui.sh"

        def run_policy(repo_dir: Path | None, env_overrides: dict[str, str]):
            cmd = ["bash", str(verify_script), "--print-leak-policy"] + ([str(repo_dir)] if repo_dir is not None else [])
            env = {k: v for k, v in os.environ.items()
                   if k not in ("ZAN_LEAK_LONG", "ZAN_LEAK_SELF_CHECK", "ZAN_LEAK_GATE", "GITHUB_EVENT_NAME")}
            env.update(GIT_CEILING_DIRECTORIES=str(self.root), **env_overrides)
            return subprocess.run(cmd, capture_output=True, text=True, env=env)

        # 0. Real repo default invocation without an explicit root argument succeeds and prints all 3 flags.
        res_real = run_policy(None, {"ZAN_LEAK_LONG": "0", "GITHUB_EVENT_NAME": "pull_request"})
        self.assertEqual(res_real.returncode, 0, res_real.stderr)
        self.assertRegex(res_real.stdout.strip(), r"^LEAK_SELF_CHECK=[01] LEAK_GATE=[01] LEAK_LONG=[01]$")

        # 1. Shallow clone / no origin/main merge-base (CI pull_request / merge_group / push / schedule / workflow_dispatch).
        no_git_dir = self.root / "no_git"
        no_git_dir.mkdir()
        for env_in, want in (
            ({"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "0"}, "LEAK_SELF_CHECK=0 LEAK_GATE=0 LEAK_LONG=0"),
            ({"GITHUB_EVENT_NAME": "pull_request", "ZAN_LEAK_LONG": "0"}, "LEAK_SELF_CHECK=0 LEAK_GATE=0 LEAK_LONG=0"),
            ({"GITHUB_EVENT_NAME": "push", "ZAN_LEAK_LONG": "0"}, "LEAK_SELF_CHECK=0 LEAK_GATE=0 LEAK_LONG=0"),
            ({"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "1"}, "LEAK_SELF_CHECK=1 LEAK_GATE=1 LEAK_LONG=1"),
            ({}, "LEAK_SELF_CHECK=1 LEAK_GATE=1 LEAK_LONG=1"),
            ({"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "0", "ZAN_LEAK_GATE": "1"}, "LEAK_SELF_CHECK=0 LEAK_GATE=1 LEAK_LONG=0"),
            ({"GITHUB_EVENT_NAME": "schedule", "ZAN_LEAK_LONG": "0"}, "LEAK_SELF_CHECK=0 LEAK_GATE=1 LEAK_LONG=0"),
            ({"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "1", "ZAN_LEAK_SELF_CHECK": "0", "ZAN_LEAK_GATE": "0"}, "LEAK_SELF_CHECK=0 LEAK_GATE=0 LEAK_LONG=1"),
            ({"GITHUB_EVENT_NAME": "merge_group", "ZAN_LEAK_LONG": "0", "ZAN_LEAK_SELF_CHECK": "1"}, "LEAK_SELF_CHECK=1 LEAK_GATE=0 LEAK_LONG=0"),
            ({"ZAN_LEAK_LONG": "0", "GITHUB_EVENT_NAME": "workflow_dispatch"}, "LEAK_SELF_CHECK=1 LEAK_GATE=1 LEAK_LONG=0"),
        ):
            with self.subTest(env=env_in):
                res = run_policy(no_git_dir, env_in)
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout.strip(), want)

        # Invalid ZAN_LEAK_LONG / ZAN_LEAK_SELF_CHECK / ZAN_LEAK_GATE values fail closed with exit 1.
        for var_name in ("ZAN_LEAK_LONG", "ZAN_LEAK_SELF_CHECK", "ZAN_LEAK_GATE"):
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
        self.assertEqual(res.stdout.strip(), "LEAK_SELF_CHECK=1 LEAK_GATE=1 LEAK_LONG=0")

        for rel_path, expected_line in (
            ("ui/packages/zan_shell/src/sidebar.pion", "LEAK_SELF_CHECK=0 LEAK_GATE=1 LEAK_LONG=0"),
            ("ui/packages/zan_shell/src/entry.pion", "LEAK_SELF_CHECK=0 LEAK_GATE=1 LEAK_LONG=1"),
            ("ui/scripts/appkit_leak_judge.h", "LEAK_SELF_CHECK=1 LEAK_GATE=1 LEAK_LONG=1"),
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
                self.assertEqual((res.returncode, res.stdout.strip()), (0, expected_line), res.stderr)
                if rel_path.endswith("sidebar.pion"):
                    for ov in ({"GITHUB_EVENT_NAME": "pull_request"}, {"ZAN_LEAK_GATE": "0"}):
                        r = run_policy(repo, ov)
                        self.assertEqual((r.returncode, r.stdout.strip()), (0, "LEAK_SELF_CHECK=0 LEAK_GATE=0 LEAK_LONG=0"), r.stderr)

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

    def _write_py_wrapper(self, stem: str, helper_py: Path) -> Path:
        if os.name == "nt":
            w = self.root / f"{stem}.cmd"
            w.write_text(f'@echo off\r\n"{sys.executable}" "{helper_py}" %*\r\n', encoding="utf-8")
            return w
        w = self.root / f"{stem}.sh"
        w.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{helper_py}" "$@"\n', encoding="utf-8")
        os.chmod(w, 0o755)
        return w

    def _reap_orphan_gc(self, pid_f: Path, ready_f: Path, stop_f: Path, exited_f: Path, label: str = "") -> None:
        stop_f.write_text("stop\n", encoding="utf-8")
        if ready_f.is_file(): self.assertTrue(self._wait_file(exited_f), f"{label} grandchild did not observe stop")
        if pid_f.is_file():
            try: pid = int(pid_f.read_text(encoding="utf-8").strip())
            except ValueError: pid = None
            if pid is not None: self.assertTrue(self._wait_pid_exit(pid), f"{label} test grandchild {pid} did not exit")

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
                pid_file, ready_file = self.root / f"grandchild_{idx}.pid", self.root / f"ready_{idx}.flag"
                stop_file, exited_file = self.root / f"stop_{idx}.flag", self.root / f"exited_{idx}.flag"
                cmd = [sys.executable, str(child_script), str(gc_script), str(pid_file), str(ready_file), str(stop_file), str(exited_file)]
                try:
                    rc, out = runner(cmd)
                    self.assertTrue(ready_file.is_file(), f"{label}: grandchild never became ready")
                    self.assertFalse(stop_file.exists()); self.assertFalse(exited_file.exists(), f"{label} waited until grandchild exited")
                finally: self._reap_orphan_gc(pid_file, ready_file, stop_file, exited_file, label)
                self.assertEqual(rc, 0, out); self.assertIn("child-stdout-ok", out); self.assertIn("child-stderr-ok", out)

        created_dirs, orig_mkdtemp = [], tempfile.mkdtemp
        def tracking_mkdtemp(*a, **kw):
            p = orig_mkdtemp(*a, **kw); created_dirs.append(p); return p
        with mock.patch.object(tempfile, "mkdtemp", side_effect=tracking_mkdtemp):
            rc1, out1 = run_win_ci._run_step([sys.executable, "-c", "print('clean1')"], env=os.environ)
            rc2, out2 = run_win_tests._capture([sys.executable, "-c", "print('clean2')"])
        self.assertEqual((rc1, out1.strip(), rc2, out2.strip(), len(created_dirs)), (0, "clean1", 0, "clean2", 2))
        for d in created_dirs: self.assertFalse(os.path.exists(d), f"temp dir leaked: {d}")

        defaulted = run_win_ci._clean_env({"PATH": "x"})
        for k in ("VSCMD_SKIP_SENDTELEMETRY", "DOTNET_CLI_TELEMETRY_OPTOUT", "VCPKG_DISABLE_METRICS"):
            self.assertEqual(defaulted[k], "1")
        self.assertEqual(run_win_ci._clean_env({"VSCMD_SKIP_SENDTELEMETRY": "0"})["VSCMD_SKIP_SENDTELEMETRY"], "0")
        unset = run_win_ci._clean_env({"VSCMD_SKIP_SENDTELEMETRY": "1"}, unset_vars=("VSCMD_SKIP_SENDTELEMETRY", "DOTNET_CLI_TELEMETRY_OPTOUT"))
        self.assertNotIn("VSCMD_SKIP_SENDTELEMETRY", unset); self.assertNotIn("DOTNET_CLI_TELEMETRY_OPTOUT", unset)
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
                proc = win_subprocess.run_capture([sys.executable, str(child_script), str(grandchild_script), str(pid_file), str(go_file), str(done_file)])
            pid = int(pid_file.read_text(encoding="utf-8").strip())
        finally:
            go_file.write_text("go\n", encoding="utf-8")
            if pid is None and pid_file.is_file():
                try: pid = int(pid_file.read_text(encoding="utf-8").strip())
                except ValueError: pid = None
            if pid is not None: self.assertTrue(self._wait_pid_exit(pid))
        self.assertEqual((proc.returncode, proc.stdout), (0, "FIRST:child finished\n"))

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
        fake_dumpbin = self._write_py_wrapper("fake_dumpbin", helper_py)
        dll = self.root / "zan_invar_gpu.dll"
        dll.write_bytes(b"MZ")
        try:
            exports = build_win_gpu.verify_exports(dll, dumpbin=str(fake_dumpbin), test_faults=False)
            self.assertTrue(ready_file.is_file())
            self.assertFalse(stop_file.exists())
            self.assertFalse(exited_file.exists(), "verify_exports waited for dumpbin grandchild to exit")
        finally:
            self._reap_orphan_gc(pid_file, ready_file, stop_file, exited_file, "dumpbin")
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
            "format": "reach-snap-v2",
            "hash_mode": "noline-v1",
            "verified": True,
            "packages": [{
                "package": "zan_shell",
                "stable_id": "zan_shell",
                "env_fp": "a" * 64,
                "pure_inits_fp": "c" * 64,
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
        fake_pionc = self._write_py_wrapper("fake_pionc", helper_py)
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
                self._reap_orphan_gc(pf, rf, sf, ef, "pionc")

    def test_run_capture_pending_cleanup_dirs_retries_at_exit(self):
        import win_subprocess

        created, orig_mkdtemp = [], tempfile.mkdtemp
        def track_mkdtemp(*a, **kw):
            d = orig_mkdtemp(*a, **kw); created.append(d); return d
        with mock.patch.object(win_subprocess.tempfile, "mkdtemp", side_effect=track_mkdtemp), \
                mock.patch.object(win_subprocess.shutil, "rmtree", return_value=None):
            proc = win_subprocess.run_capture([sys.executable, "-c", "print('pending')"])
        self.assertEqual((proc.returncode, proc.stdout.strip(), len(created)), (0, "pending", 1))
        stuck_dir = created[0]
        try:
            self.assertTrue(os.path.isdir(stuck_dir)); self.assertIn(stuck_dir, win_subprocess._PENDING_CLEANUP_DIRS)
            win_subprocess._cleanup_pending_dirs()
            self.assertFalse(os.path.exists(stuck_dir)); self.assertNotIn(stuck_dir, win_subprocess._PENDING_CLEANUP_DIRS)
        finally:
            shutil.rmtree(stuck_dir, ignore_errors=True)
            with win_subprocess._PENDING_CLEANUP_LOCK: win_subprocess._PENDING_CLEANUP_DIRS.discard(stuck_dir)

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
        for snippet in ("run(cmd, stdout=subprocess.PIPE)\n", "run(cmd, stderr=PIPE)\n",
                        "subprocess.run(cmd, capture_output=True)\n"):
            self.assertEqual(len(self._find_pipe_or_capture_violations(snippet, "synth")), 1)
        self.assertEqual(
            self._find_pipe_or_capture_violations(
                "compile_and_run(src, 'x', capture_output=True)\nharness.compile_and_run(src, 'x', capture_output=True)\n",
                "synth"), [])

        boundary_files = (
            "win_subprocess.py", "run_win_ci.py", "run_win_tests.py", "build-win-gpu.py",
            "build-win-remote.py", "pion_reach_cache.py", "cpp_host_harness.py",
            "real_browser/build_trace.py", "win_ime_discard_test.py",
            "zan_invar_bridge_lease_test.py", "cpp_host_harness_test.py",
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

    def _gated_monotonic(self, ready_paths: tuple[Path, ...], steps: tuple[float, ...]):
        real, base, st = time.monotonic, time.monotonic(), [0, 0.0]
        def fake() -> float:
            if st[0] == 0:
                if not all(p.is_file() for p in ready_paths): return base
                st[0], st[1] = 1, real(); return base + steps[0]
            if st[0] < len(steps):
                v = base + steps[st[0]]; st[0] += 1; st[1] = real(); return v
            return base + steps[-1] + (real() - st[1])
        return fake

    def _cleanup_pid(self, pid_file: Path, pid: int | None = None) -> None:
        if pid is None and pid_file.is_file():
            try: pid = int(pid_file.read_text(encoding="utf-8").strip())
            except ValueError: pid = None
        if pid is not None and pid > 0 and self._is_pid_alive(pid):
            if os.name == "nt":
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)
            else: os.kill(pid, 9)

    def _assert_gc_killed(self, pid_f: Path, ready_f: Path, surv_f: Path, label: str) -> int:
        self.assertTrue(ready_f.is_file(), f"{label} never became ready")
        pid = int(pid_f.read_text(encoding="utf-8").strip()); self.assertGreater(pid, 0)
        self.assertTrue(self._wait_pid_exit(pid, timeout=5.0), f"{label} pid={pid} survived")
        self.assertFalse(surv_f.exists(), f"{label} wrote survived marker"); return pid

    def _write_sigterm_ign_gc(self, name: str) -> Path:
        p = self.root / name
        p.write_text("import os, pathlib, signal, sys, time\nif os.name != 'nt': signal.signal(signal.SIGTERM, signal.SIG_IGN)\npathlib.Path(sys.argv[1]).write_text('ready', encoding='utf-8')\ntime.sleep(20.0); pathlib.Path(sys.argv[2]).write_text('survived', encoding='utf-8')\n", encoding="utf-8")
        return p

    def test_run_win_ci_timeout_kills_sigterm_ignoring_grandchild_and_reports_taskkill_rc(self):
        gc_pid_file, gc_ready, gc_survived = self.root / "gc.pid", self.root / "gc.ready", self.root / "gc.survived"
        child_ready, finished = self.root / "child.ready", self.root / "child.done"
        gc_script, hang_script = self._write_sigterm_ign_gc("hang_gc.py"), self.root / "hang_lane_b.py"
        hang_script.write_text(
            "import pathlib, subprocess, sys, time\n"
            f"p = subprocess.Popen([sys.executable, {str(gc_script)!r}, {str(gc_ready)!r}, {str(gc_survived)!r}])\n"
            f"pathlib.Path({str(gc_pid_file)!r}).write_text(str(p.pid), encoding='utf-8'); end = time.monotonic() + 5.0\n"
            f"while time.monotonic() < end and not pathlib.Path({str(gc_ready)!r}).is_file(): time.sleep(0.01)\n"
            "print('partial-before-hang', flush=True); print('stderr-before-hang', file=sys.stderr, flush=True)\n"
            f"pathlib.Path({str(child_ready)!r}).write_text('ready', encoding='utf-8')\n"
            f"time.sleep(20.0); pathlib.Path({str(finished)!r}).write_text('done', encoding='utf-8')\n", encoding="utf-8")
        env = dict(os.environ, ZAN_WIN_TESTS_SCRIPT=str(hang_script), ZAN_WIN_CI_LANE_B_TIMEOUT_SECS="1.0", ZAN_WIN_CI_HEARTBEAT_SECS="0.2")
        buf, gc_pid = io.StringIO(), None
        try:
            with mock.patch("sys.stdout", buf), \
                    mock.patch.object(run_win_ci.time, "monotonic", side_effect=self._gated_monotonic((gc_ready, child_ready), (0.3, 2.0))):
                rc, out, _ = run_win_ci.run_lane_b(env, cwd=str(self.root), python_exe=sys.executable)
            self.assertTrue(child_ready.is_file()); self.assertEqual(rc, run_win_ci.TIMEOUT_EXIT_CODE); self.assertFalse(finished.exists())
            gc_pid = self._assert_gc_killed(gc_pid_file, gc_ready, gc_survived, "SIGTERM-ignoring grandchild")
            for tok in ("TIMEOUT", "lane_b:", "partial-before-hang", "stderr-before-hang"): self.assertIn(tok, out)
            for tok in ("[win-ci] START lane_b:", "[win-ci] still running lane_b:", "[win-ci] TIMEOUT lane_b:"): self.assertIn(tok, buf.getvalue())
        finally: self._cleanup_pid(gc_pid_file, gc_pid)

        dummy_proc, warn_buf = mock.Mock(pid=43210), io.StringIO(); dummy_proc.poll.return_value, dummy_proc.wait.return_value = None, 1
        with mock.patch.object(run_win_ci.os, "name", "nt"), mock.patch("sys.stdout", warn_buf), \
                mock.patch.object(run_win_ci.subprocess, "run", return_value=subprocess.CompletedProcess([], 128)):
            ok, detail = run_win_ci._kill_process_tree(dummy_proc)
        self.assertFalse(ok); self.assertIn("taskkill exited rc=128", detail); self.assertIn("WARNING: taskkill", warn_buf.getvalue())
        stuck_proc, warn_buf2 = mock.Mock(pid=43211), io.StringIO(); stuck_proc.poll.return_value, stuck_proc.wait.side_effect = None, subprocess.TimeoutExpired(["p"], 5)
        with mock.patch.object(run_win_ci.os, "name", "nt"), mock.patch("sys.stdout", warn_buf2), \
                mock.patch.object(run_win_ci.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)):
            ok2, detail2 = run_win_ci._kill_process_tree(stuck_proc)
        self.assertFalse(ok2); self.assertIn("unconfirmed", detail2)

    def test_run_win_ci_interrupt_cancels_lane_b_child_flushes_lane_a_and_tracks_prebuild_state(self):
        env = self._base_win_ci_env(browser_changed=False); env.pop("PIONC", None)
        b_ready, b_pid_file, b_survived = self.root / "b.ready", self.root / "b.pid", self.root / "b.survived"
        hang_b = self.root / "hang_b_ki.py"
        hang_b.write_text("import os, pathlib, time\n"
                          f"pathlib.Path({str(b_pid_file)!r}).write_text(str(os.getpid()), encoding='utf-8')\n"
                          f"pathlib.Path({str(b_ready)!r}).write_text('ready', encoding='utf-8')\n"
                          f"time.sleep(10.0); pathlib.Path({str(b_survived)!r}).write_text('survived', encoding='utf-8')\n", encoding="utf-8")
        ki_env = dict(env, ZAN_WIN_TESTS_SCRIPT=str(hang_b), ZAN_WIN_CI_LANE_B_TIMEOUT_SECS="30", ZAN_WIN_CI_HEARTBEAT_SECS="0")
        orig_ac = run_win_ci.concurrent.futures.as_completed
        def interrupt_after_a(futs): it = orig_ac(futs); yield next(it); raise KeyboardInterrupt("simulated-cancel")
        def fake_lane_a(*a, **kw):
            self.assertTrue(self._wait_file(b_ready, timeout=5.0), "Lane B child never became ready"); return 0, "lane-a-flushed-ki\n", 0.05
        buf, b_pid = io.StringIO(), None
        try:
            with mock.patch.object(run_win_ci, "run_lane_a", side_effect=fake_lane_a), mock.patch("sys.stdout", buf), \
                    mock.patch.object(run_win_ci.concurrent.futures, "as_completed", side_effect=interrupt_after_a):
                with self.assertRaises(KeyboardInterrupt): run_win_ci.run_win_ci(ki_env, cwd=str(self.root), python_exe=sys.executable)
            b_pid = self._assert_gc_killed(b_pid_file, b_ready, b_survived, "Lane B KI child")
            for tok in ("=== Lane A:", "lane-a-flushed-ki", "prebuild updater not_started"): self.assertIn(tok, buf.getvalue())
        finally: self._cleanup_pid(b_pid_file, b_pid)

        err_env, err_buf = self._base_win_ci_env(browser_changed=False), io.StringIO()
        def lane_a_pb(*a, on_pion_done=None, **kw):
            if on_pion_done: on_pion_done()
            return 0, "lane-a-ok\n", 0.05
        with mock.patch.object(run_win_ci, "run_lane_a", side_effect=lane_a_pb), mock.patch("sys.stdout", err_buf), \
                mock.patch.object(run_win_ci, "prebuild_updater", side_effect=RuntimeError("prebuild-boom")), \
                mock.patch.object(run_win_ci, "run_lane_b", return_value=(0, "lane-b-ok\n", 0.05)):
            with self.assertRaises(RuntimeError): run_win_ci.run_win_ci(err_env, cwd=str(self.root), python_exe=sys.executable)
        err_out = err_buf.getvalue()
        self.assertIn("Prebuild zan-updater (error,", err_out); self.assertIn("prebuild-boom", err_out); self.assertNotIn("prebuild updater 0.0s (rc=0)", err_out)

    def test_cpp_host_harness_compiler_version_timeout(self):
        import cpp_host_harness, threading
        gc_script, helper = self._write_sigterm_ign_gc("cc_gc.py"), self.root / "hang_cc.py"
        helper.write_text("import pathlib, subprocess, sys, time\n"
                          f"p = subprocess.Popen([sys.executable, {str(gc_script)!r}, sys.argv[2], sys.argv[3]])\n"
                          "pathlib.Path(sys.argv[1]).write_text(str(p.pid), encoding='utf-8'); time.sleep(20.0)\n", encoding="utf-8")
        def make_cc(tag: str) -> tuple[Path, Path, Path, Path]:
            pid_f, ready_f, surv_f = self.root / f"{tag}.pid", self.root / f"{tag}.ready", self.root / f"{tag}.surv"
            cc = self.root / (f"{tag}.cmd" if os.name == "nt" else f"{tag}.sh")
            cc.write_text(f'@echo off\r\n"{sys.executable}" "{helper}" "{pid_f}" "{ready_f}" "{surv_f}"\r\n' if os.name == "nt"
                          else f'#!/bin/sh\nexec "{sys.executable}" "{helper}" "{pid_f}" "{ready_f}" "{surv_f}"\n', encoding="utf-8")
            if os.name != "nt": os.chmod(cc, 0o755)
            return cc, pid_f, ready_f, surv_f
        cc1, pid1_f, ready1_f, surv1_f = make_cc("hang_cc_to"); cc2, pid2_f, ready2_f, surv2_f = make_cc("hang_cc_cancel")
        cc3, pid3_f, ready3_f, surv3_f = make_cc("hang_cc_nested"); cc4, pid4_f, ready4_f, surv4_f = make_cc("hang_cc_owned")
        cc5, pid5_f, ready5_f, surv5_f = make_cc("hang_cc_inner_to")
        nested_b, nested_b_inner = self.root / "lane_b_nested_probe.py", self.root / "lane_b_inner_to.py"
        nested_b.write_text(f"import sys; sys.path.insert(0, {str(SCRIPTS)!r}); import cpp_host_harness; cpp_host_harness._compiler_version({str(cc3)!r}, '')\n", encoding="utf-8")
        nested_b_inner.write_text(
            f"import pathlib, subprocess, sys, time; sys.path.insert(0, {str(SCRIPTS)!r}); import cpp_host_harness\n"
            f"real, base, t0, rf = time.monotonic, time.monotonic(), [None], pathlib.Path({str(ready5_f)!r})\n"
            "def gated():\n    if t0[0] is None:\n        if not rf.is_file(): return base\n        t0[0] = real()\n    return base + 2.0 + (real() - t0[0])\n"
            f"cpp_host_harness.time.monotonic = gated\ntry: cpp_host_harness._compiler_version({str(cc5)!r}, '')\nexcept subprocess.TimeoutExpired: pass\n", encoding="utf-8")
        cpp_host_harness._compiler_version.cache_clear()
        try:
            standalone_env = {**{k: v for k, v in os.environ.items() if k != "ZAN_CI_PROCESS_TREE_OWNED"}, "ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS": "1.0"}
            with mock.patch.dict(os.environ, standalone_env, clear=True), mock.patch.object(cpp_host_harness.time, "monotonic", side_effect=self._gated_monotonic((ready1_f,), (2.0,))):
                with self.assertRaises(subprocess.TimeoutExpired): cpp_host_harness._compiler_version(str(cc1), "")
            self._assert_gc_killed(pid1_f, ready1_f, surv1_f, "timeout probe grandchild")
            ev = threading.Event(); t = threading.Thread(target=lambda: ev.set() if self._wait_file(ready2_f, timeout=5.0) else None, daemon=True); t.start()
            with mock.patch.dict(os.environ, {"ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS": "30"}):
                with self.assertRaises(cpp_host_harness.ProbeCancelledError): cpp_host_harness._compiler_version(str(cc2), "", cancel_event=ev)
            t.join(timeout=2.0); self._assert_gc_killed(pid2_f, ready2_f, surv2_f, "cancelled probe grandchild")
            n_env = dict(os.environ, ZAN_WIN_TESTS_SCRIPT=str(nested_b), ZAN_WIN_CI_LANE_B_TIMEOUT_SECS="0.2", ZAN_WIN_CI_HEARTBEAT_SECS="0", ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS="30")
            with mock.patch("sys.stdout", io.StringIO()), mock.patch.object(run_win_ci.time, "monotonic", side_effect=self._gated_monotonic((ready3_f,), (1.0,))):
                rc3, _, _ = run_win_ci.run_lane_b(n_env, cwd=str(self.root), python_exe=sys.executable)
            self.assertEqual(rc3, run_win_ci.TIMEOUT_EXIT_CODE); self._assert_gc_killed(pid3_f, ready3_f, surv3_f, "nested Lane B probe grandchild")
            in_env = dict(os.environ, ZAN_WIN_TESTS_SCRIPT=str(nested_b_inner), ZAN_WIN_CI_LANE_B_TIMEOUT_SECS="30", ZAN_WIN_CI_HEARTBEAT_SECS="0", ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS="1.0")
            with mock.patch("sys.stdout", io.StringIO()): rc5, _, _ = run_win_ci.run_lane_b(in_env, cwd=str(self.root), python_exe=sys.executable)
            self.assertEqual(rc5, 0); self._assert_gc_killed(pid5_f, ready5_f, surv5_f, "inner-timeout Lane B grandchild")
            if os.name != "nt":
                with mock.patch.dict(os.environ, {"ZAN_CI_PROCESS_TREE_OWNED": "1", "ZAN_CPP_COMPILER_VERSION_TIMEOUT_SECS": "1.0"}), \
                        mock.patch.object(cpp_host_harness.time, "monotonic", side_effect=self._gated_monotonic((ready4_f,), (2.0,))), \
                        mock.patch.object(cpp_host_harness.os, "killpg", side_effect=AssertionError("must not killpg")):
                    with self.assertRaises(subprocess.TimeoutExpired): cpp_host_harness._compiler_version(str(cc4), "")
                with mock.patch.object(run_win_ci.os, "waitid", None), mock.patch.object(run_win_ci.os, "killpg", side_effect=AssertionError("must not killpg after wait")), \
                        run_win_ci._step_context("no_waitid", timeout=5.0, heartbeat_secs=0.0, emit_progress=False, own_process_group=True):
                    rc_nw, out_nw = run_win_ci._run_step([sys.executable, "-c", "import os; print(os.environ.get('ZAN_CI_PROCESS_TREE_OWNED', ''))"], env=standalone_env, cwd=str(self.root))
                self.assertEqual((rc_nw, out_nw.strip()), (0, ""))
        finally:
            cpp_host_harness._compiler_version.cache_clear()
            for pf in (pid1_f, pid2_f, pid3_f, pid4_f, pid5_f): self._cleanup_pid(pf)

    def test_run_win_tests_subtest_timeout_and_live_progress_heartbeat(self):
        import cpp_host_harness
        self.assertEqual(run_win_tests.resolve_subtest_timeout({}), run_win_tests.DEFAULT_SUBTEST_TIMEOUT_SECS)
        self.assertEqual((run_win_tests.resolve_subtest_timeout({"ZAN_WIN_SUBTEST_TIMEOUT_SECS": "12.5"}), run_win_tests.resolve_heartbeat_secs({"ZAN_WIN_TEST_HEARTBEAT_SECS": "0"})), (12.5, 0.0))
        for bad in ("0", "-1", "nan", "inf", "1e300", "abc"):
            with self.assertRaises(ValueError): run_win_tests.resolve_subtest_timeout({"ZAN_WIN_SUBTEST_TIMEOUT_SECS": bad})
        for bad in ("-1", "inf", "1e300"):
            with self.assertRaises(ValueError): run_win_tests.resolve_heartbeat_secs({"ZAN_WIN_TEST_HEARTBEAT_SECS": bad})
        with self.assertRaises(ValueError): win_subprocess.run_capture(["echo"], timeout=1.0, runner=subprocess.run)
        dummy_proc = mock.Mock(pid=43212); dummy_proc.poll.return_value, dummy_proc.wait.return_value = None, 1
        with mock.patch.object(win_subprocess.os, "name", "nt"), mock.patch.object(win_subprocess.subprocess, "run", return_value=subprocess.CompletedProcess([], 128)):
            clean_nt, detail_nt = win_subprocess.kill_process_tree(dummy_proc)
        self.assertFalse(clean_nt); self.assertIn("taskkill exited rc=128", detail_nt)
        fake_k32, warn_io = mock.Mock(), io.StringIO(); fake_k32.SetInformationJobObject.return_value = 0
        try:
            with mock.patch.object(win_subprocess, "_win_kernel32", return_value=fake_k32), mock.patch("sys.stderr", warn_io): win_subprocess._win_close_job(999, disarm=True)
            fake_k32.CloseHandle.assert_not_called(); self.assertIn("WARNING: SetInformationJobObject(disarm)", warn_io.getvalue()); self.assertIn(999, win_subprocess._DEFERRED_JOB_HANDLES)
        finally:
            with win_subprocess._PENDING_CLEANUP_LOCK:
                if 999 in win_subprocess._DEFERRED_JOB_HANDLES: win_subprocess._DEFERRED_JOB_HANDLES.remove(999)
        with cpp_host_harness.deadline_context(time.monotonic() - 1.0):
            with self.assertRaises(subprocess.TimeoutExpired) as te: cpp_host_harness._run_compiler_version("mock-cc")
        self.assertIn("mock-cc --version", te.exception.stderr)
        gc_pid_f, gc_ready, gc_surv = self.root / "st_gc.pid", self.root / "st_gc.ready", self.root / "st_gc.surv"
        child_ready, child_done = self.root / "st_c.ready", self.root / "st_c.done"
        gc_script, hang_sub = self._write_sigterm_ign_gc("st_gc.py"), self.root / "hang_subtest.py"
        hang_sub.write_text(
            f"import pathlib, subprocess, sys, time\np = subprocess.Popen([sys.executable, {str(gc_script)!r}, {str(gc_ready)!r}, {str(gc_surv)!r}])\n"
            f"pathlib.Path({str(gc_pid_f)!r}).write_text(str(p.pid), encoding='utf-8'); end = time.monotonic() + 5.0\n"
            f"while time.monotonic() < end and not pathlib.Path({str(gc_ready)!r}).is_file(): time.sleep(0.01)\n"
            f"print('subtest-partial-out', flush=True); pathlib.Path({str(child_ready)!r}).write_text('ok', encoding='utf-8')\n"
            f"time.sleep(20.0); pathlib.Path({str(child_done)!r}).write_text('done', encoding='utf-8')\n", encoding="utf-8")
        gc_pid = None
        try:
            with mock.patch.dict(os.environ, {"ZAN_WIN_SUBTEST_TIMEOUT_SECS": "1.0"}), \
                    mock.patch.object(win_subprocess.time, "monotonic", side_effect=self._gated_monotonic((gc_ready, child_ready), (2.0,))):
                rc, out = run_win_tests._capture([sys.executable, str(hang_sub)])
            self.assertEqual(rc, run_win_tests.TIMEOUT_EXIT_CODE); self.assertFalse(child_done.exists())
            gc_pid = self._assert_gc_killed(gc_pid_f, gc_ready, gc_surv, "subtest grandchild")
            for tok in ("subtest-partial-out", "TIMEOUT:", "exceeded 1.0s"): self.assertIn(tok, out)
        finally: self._cleanup_pid(gc_pid_f, gc_pid)

        # Cold-cache PCH build uses shared run_cmds budget and aborts immediately on timeout without a second compile.
        pch_src, pch_out, pch_seen = self.root / "pch_t.cc", self.root / "pch_t.exe", []
        pch_src.write_text("#include <string>\n#include <vector>\nint main(){return 0;}\n", encoding="utf-8")
        def fake_cap(cmd, *, timeout=None):
            pch_seen.append((list(cmd), timeout)); return (124, "pch-partial\nTIMEOUT: pch\n") if "c++-header" in cmd else (0, "")
        pch_env = {**{k: v for k, v in os.environ.items() if k != cpp_host_harness.CAS_DIR_ENV}, cpp_host_harness.PCH_DIR_ENV: str(self.root / "pch")}
        with mock.patch.dict(os.environ, pch_env, clear=True), mock.patch.object(cpp_host_harness, "_compiler_identity", return_value="fake-clang"), \
                mock.patch.object(run_win_tests, "_capture", side_effect=fake_cap):
            rc_p, out_p, _ = run_win_tests.run_cmds([run_win_tests.CasBuild(["clang++", "-std=c++20", str(pch_src), "-o", str(pch_out)], str(pch_out))], timeout=2.0)
        self.assertEqual((rc_p, len(pch_seen)), (124, 1)); self.assertIn("c++-header", pch_seen[0][0]); self.assertIsNotNone(pch_seen[0][1]); self.assertLessEqual(pch_seen[0][1], 2.0); self.assertIn("pch-partial", out_p)
        cpp_host_harness._compiler_version.cache_clear()
        with mock.patch.dict(os.environ, pch_env, clear=True), \
                mock.patch.object(cpp_host_harness, "_run_compiler_version", side_effect=subprocess.TimeoutExpired(["fake-cc", "--version"], 1.0, output="probe-partial\n")), \
                cpp_host_harness.deadline_context(time.monotonic() + 5.0):
            rc_t, out_t, _ = cpp_host_harness.cas_build(["fake-cc", "-std=c++20", str(pch_src), "-o", str(pch_out)], pch_out, run=lambda _c: (_ for _ in ()).throw(AssertionError("must not compile")))
        self.assertEqual(rc_t, 124); self.assertIn("probe-partial", out_t); self.assertIn("fake-cc --version", out_t)
        cpp_host_harness._compiler_version.cache_clear()

        release = threading.Event()
        class WatchBuf(io.StringIO):
            def write(self, s):
                if "still running" in s and "stuck_test.py" in s: release.set()
                return super().write(s)
        watch_buf, tasks = WatchBuf(), [("fail_test.py", "fail_test.py", [["fail_test.py"]]), ("stuck_test.py", "stuck_test.py", [["stuck_test.py"]])]
        def runner(cmds):
            if cmds[0][0] == "stuck_test.py": release.wait(timeout=5.0); return 0, "ok\n", 0.1
            return 124, "partial-before-timeout\nTIMEOUT: fail_test\n", 0.1
        with mock.patch("sys.stderr", watch_buf):
            try: execute_tasks(tasks, workers=2, heartbeat_secs=0.05, runner=runner)
            finally: release.set()
        for tok in ("[win-tests] done fail_test.py (rc=124, 0.1s)", "[win-tests] tail fail_test.py (rc=124):", "partial-before-timeout", "[win-tests] still running", "stuck_test.py"): self.assertIn(tok, watch_buf.getvalue())


if __name__ == "__main__":
    unittest.main()
