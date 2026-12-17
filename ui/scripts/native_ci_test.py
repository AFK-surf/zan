"""Offline checks for native CI, with synthetic modules and no downloaded icons."""
import io
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import unittest
from unittest import mock

SCRIPTS = Path(__file__).resolve().parent
if str(SCRIPTS) not in sys.path:
    sys.path.insert(0, str(SCRIPTS))

import run_win_ci
import run_win_tests
import updater_wire_parity_test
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

    def test_run_win_ci_parallel_and_serial_lane_a_order(self):
        env = self._base_win_ci_env(browser_changed=True)
        barrier = threading.Barrier(2, timeout=5.0)
        lane_a_steps: list[tuple[list[str], dict[str, str]]] = []
        lane_b_steps: list[tuple[list[str], dict[str, str]]] = []
        prebuild_steps: list[tuple[list[str], dict[str, str]]] = []
        lock = threading.Lock()
        smoke_exec = str(self.root / "ui" / "out" / "win_embed_smoke.exe")

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            cmd_list = list(cmd)
            if cmd_list[:4] == ["mock-pionc", "build", "--locked", "updater/pion/updater"]:
                # Runs alone: neither lane has started yet.
                self.assertEqual((lane_a_steps, lane_b_steps), ([], []))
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
            if cmd_list[0] == "mock-dumpbin":
                return 0, "  1000 entry point\n  2 subsystem\n  2022 characteristics\n  ignored line\n"
            return 0, f"ok {' '.join(cmd_list)}\n"

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 0)

        # zan-updater was built once, before both lanes, and Lane B runs that binary instead of building it.
        self.assertEqual(len(prebuild_steps), 1)
        updater_bin = prebuild_steps[0][0][5]
        self.assertEqual(prebuild_steps[0][0][4], "-o")
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", prebuild_steps[0][1])
        self.assertEqual(lane_b_steps[0][1].get("ZAN_PREBUILT_UPDATER_BIN"), updater_bin)
        self.assertFalse(any("ZAN_PREBUILT_UPDATER_BIN" in e for _, e in lane_a_steps))

        # Lane B received ZAN_WIN_TEST_WORKERS=3 and cleaned Lane A env vars.
        self.assertEqual(len(lane_b_steps), 1)
        self.assertEqual(lane_b_steps[0][1].get("ZAN_WIN_TEST_WORKERS"), "3")
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", lane_b_steps[0][1])
        self.assertNotIn("INVAR_NO_DCOMP", lane_b_steps[0][1])
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", lane_b_steps[0][1])

        # Lane A executed all 9 steps in strict serial order with exact env isolation.
        cmds = [c for c, _ in lane_a_steps]
        envs = [e for _, e in lane_a_steps]
        self.assertEqual(len(cmds), 9)
        self.assertEqual(cmds[0], ["mock-pionc", "test", "ui/packages/shell_ui"])
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", envs[0])
        self.assertEqual(cmds[1], ["mock-pionc", "test", "ui/packages/zan_shell"])
        self.assertEqual(envs[1].get("ZAN_RUNTIME_INVENTORY_OUT"), env["INVENTORY"])
        self.assertEqual(cmds[2][:4], ["mock-pionc", "build", "--no-main", "--emit-cdylib"])
        self.assertNotIn("ZAN_RUNTIME_INVENTORY_OUT", envs[2])
        self.assertEqual(cmds[3], ["mock-py", "-B", "ui/scripts/real_browser/build_trace.py", "--inventory", env["INVENTORY"]])
        self.assertEqual(cmds[4][0], "mock-clang")
        self.assertIn("-Wl,/STACK:16777216", cmds[4])
        self.assertEqual(cmds[5][0], "mock-dumpbin")
        self.assertEqual(cmds[6], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll"), "--expect-clear-fail"])
        self.assertEqual(envs[6].get("INVAR_NO_DCOMP"), "1")
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", envs[6])
        self.assertEqual(cmds[7], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll"), "--sidebar-corners", os.path.join("ui", "out", "corners")])
        self.assertNotIn("INVAR_NO_DCOMP", envs[7])
        self.assertNotIn("INVAR_ALLOW_OPAQUE_CLEAR", envs[7])
        self.assertEqual(cmds[8], [smoke_exec, os.path.join("ui", "out", "zan_invar_shell.dll")])
        self.assertNotIn("INVAR_NO_DCOMP", envs[8])
        self.assertEqual(envs[8].get("INVAR_ALLOW_OPAQUE_CLEAR"), "1")

        out = buf.getvalue()
        self.assertIn("entry point", out)
        self.assertNotIn("ignored line", out)
        self.assertIn("WIN_CI_LANES:", out)

    def test_run_win_ci_browser_false_skips_inventory_and_trace(self):
        env = self._base_win_ci_env(browser_changed=False)
        seen: list[tuple[list[str], dict[str, str]]] = []

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            seen.append((list(cmd), dict(env)))
            return 0, ""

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

    def test_run_win_ci_updater_prebuild_failure_starts_no_lane(self):
        env = self._base_win_ci_env(browser_changed=False)
        seen: list[list[str]] = []

        def fake_run(cmd, *, env: dict[str, str], cwd=None):
            seen.append(list(cmd))
            return 0xC0000005, "pionc crashed\n"

        buf = io.StringIO()
        with mock.patch.object(run_win_ci, "_run_step", side_effect=fake_run), \
                mock.patch("sys.stdout", buf):
            rc = run_win_ci.run_win_ci(env, cwd=str(self.root), python_exe="mock-py")
        self.assertEqual(rc, 1)
        self.assertEqual(len(seen), 1)
        self.assertEqual(seen[0][:4], ["mock-pionc", "build", "--locked", "updater/pion/updater"])
        self.assertIn("pionc crashed", buf.getvalue())
        self.assertIn("lanes not started", buf.getvalue())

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
            return 0, ""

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
            return 0, ""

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
                return 0, ""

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
            return 0, ""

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


if __name__ == "__main__":
    unittest.main()
