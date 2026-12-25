"""Offline unit tests for build-win-gpu.py and build-win-remote.py (anti-fake-green gates)."""

from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import tomllib
import unittest

SCRIPTS = Path(__file__).resolve().parent
SAMPLE_GPU_REV = "aad4f2dae12edb14f828edc074199b114450c67d"


def _load_module(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


build_win_gpu = _load_module("build_win_gpu", "build-win-gpu.py")
build_win_remote = _load_module("build_win_remote", "build-win-remote.py")
build_trace = _load_module("build_trace", "real_browser/build_trace.py")
WIN_DETERMINISTIC_COFF_FLAG = "-mno-incremental-linker-compatible"

SAMPLE_GPU_EXPORTS_PROD = """\
Dump of file ui\\out\\zan_invar_gpu.dll

File Type: DLL

  Section contains the following exports for zan_invar_gpu.dll

    ordinal hint RVA      name

          1    0 000010A0 zan_gpu_device_lost
          2    1 00001080 zan_gpu_v1
          3    2 00001090 zan_gpu_v2

  Summary
"""

SAMPLE_GPU_EXPORTS_TEST = """\
  ordinal hint RVA      name
        1    0 000010A0 zan_gpu_device_lost
        2    1 000010C0 zan_gpu_test_fault
        3    2 00001080 zan_gpu_v1
        4    3 00001090 zan_gpu_v2
  Summary
"""

SAMPLE_REMOTE_EXPORTS = """\
  ordinal hint RVA      name
        1    0 00001200 zan_remote_v1
  Summary
"""

SAMPLE_REMOTE_IMPORTS_CLEAN = """\
Dump of file ui\\out\\zan_remote.dll

  Section contains the following imports:

    KERNEL32.dll
              180050000 Import Address Table
    USER32.dll
    dwrite.dll
    d2d1.dll
    ole32.dll

  Summary
"""


class WinRemoteGpuBuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def _populate_gpu_tree(self) -> Path:
        files = {
            "ui/native/zan_gpu_win.cpp": "// gpu win\n",
            "ui/native/zan_gpu_win_api.h": "// gpu win api\n",
            "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h": "// gpu api\n",
            "ui/deps/invar/pion.lock": (
                "version = 1\n\n[[package]]\nname = \"gpu\"\n"
                "git = \"https://github.com/AFK-surf/pion-native.git\"\n"
                f"rev = \"{SAMPLE_GPU_REV}\"\n"
                "subdir = \"packages/gpu\"\n"
            ),
            "ui/deps/invar/packages/host/wire/iv_wire.c": "// wire c\n",
            "ui/deps/invar/packages/host/wire/iv_wire.h": "// wire h\n",
            "ui/deps/invar/packages/host/remote/iv_gpu.h": "// iv gpu h\n",
            "ui/deps/invar/packages/host/remote/iv_d3d11.cpp": "// iv d3d11\n",
            "ui/deps/invar/packages/host/native/win_d3d_core.h": "// core\n",
        }
        for rel, content in files.items():
            p = self.root / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")
        return self._populate_gpu_native_dir(
            self.root / "pion_cache" / "git" / "checkouts" / SAMPLE_GPU_REV / "packages" / "gpu" / "native"
        )

    def _populate_gpu_native_dir(self, gpu_dir: Path) -> Path:
        gpu_dir.mkdir(parents=True, exist_ok=True)
        for name in build_win_gpu.GPU_NATIVE_FILES:
            (gpu_dir / name).write_text(f"// {name}\n", encoding="utf-8")
        return gpu_dir

    def test_gpu_exports_parser_and_anti_fake_green_gate(self):
        self.assertEqual(
            build_win_gpu.parse_dumpbin_exports(SAMPLE_GPU_EXPORTS_PROD),
            {"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost"},
        )
        self.assertEqual(
            build_win_gpu.parse_dumpbin_exports(SAMPLE_GPU_EXPORTS_TEST),
            {"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost", "zan_gpu_test_fault"},
        )
        self.assertEqual(build_win_gpu.parse_dumpbin_exports("no table here\n"), set())

        dll = self.root / "zan_invar_gpu.dll"
        dll.write_bytes(b"MZ")

        def ok_prod(cmd, **_):
            return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_GPU_EXPORTS_PROD)

        def ok_test(cmd, **_):
            return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_GPU_EXPORTS_TEST)

        self.assertEqual(
            build_win_gpu.verify_exports(dll, dumpbin="dumpbin", test_faults=False, run=ok_prod),
            {"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost"},
        )
        # Production build MUST reject test-fault export symbol.
        with self.assertRaisesRegex(RuntimeError, "Unexpected exports"):
            build_win_gpu.verify_exports(dll, dumpbin="dumpbin", test_faults=False, run=ok_test)
        # Test build MUST require zan_gpu_test_fault.
        with self.assertRaisesRegex(RuntimeError, "Unexpected exports"):
            build_win_gpu.verify_exports(dll, dumpbin="dumpbin", test_faults=True, run=ok_prod)
        # Forwarded / unparseable export rows MUST fail rather than being skipped.
        fwd = SAMPLE_GPU_EXPORTS_PROD.replace("Summary", "        3    2          zan_fwd (forwarded to FOO.bar)\n  Summary")
        with self.assertRaisesRegex(RuntimeError, "Unparseable dumpbin /exports row"):
            build_win_gpu.parse_dumpbin_exports(fwd)

    def _fake_fetch_payload(self, gpu_pkg_dir: Path, *, ok: bool = True, source: str = "git", extra_gpu: bool = False,
                            rev: str | None = None) -> str:
        gpu_entry: dict[str, str] = {"name": "gpu", "canon_id": "gpu", "dir": str(gpu_pkg_dir), "source": source}
        if rev is not None:
            gpu_entry["rev"] = rev
        pkgs = [
            {"name": "host_gpu3d", "canon_id": "host_gpu3d", "dir": str(self.root / "ui/deps/invar/packages/host_gpu3d"), "source": "path"},
            gpu_entry,
        ]
        if extra_gpu:
            pkgs.append({"name": "gpu", "canon_id": "gpu2", "dir": str(gpu_pkg_dir), "source": source})
        return json.dumps({"ok": ok, "packages": pkgs})

    def test_resolve_gpu_native_uses_pionc_fetch_json_and_override(self):
        gpu_dir = self._populate_gpu_tree()
        gpu_pkg_dir = gpu_dir.parent
        shell_root = self.root / "ui" / "packages" / "zan_shell"
        shell_root.mkdir(parents=True, exist_ok=True)
        (shell_root / "pion.lock").write_text(
            "version = 1\n\n[[package]]\nname = \"gpu\"\n"
            "git = \"https://github.com/AFK-surf/pion-native.git\"\n"
            f"rev = \"{SAMPLE_GPU_REV}\"\n"
            "subdir = \"packages/gpu\"\n",
            encoding="utf-8",
        )

        # 1. Explicit --gpu-native-dir or ZAN_GPU_NATIVE_DIR skips pionc completely.
        got_arg = build_win_gpu.resolve_gpu_native_dir(
            self.root,
            env={},
            base_cwd=self.root,
            gpu_native_dir=gpu_dir,
            run=lambda *a, **k: self.fail("should not invoke pionc when gpu_native_dir is passed"),
        )
        self.assertEqual(got_arg, gpu_dir)
        got_env = build_win_gpu.resolve_gpu_native_dir(
            self.root,
            env={"ZAN_GPU_NATIVE_DIR": str(gpu_dir.relative_to(self.root))},
            base_cwd=self.root,
            run=lambda *a, **k: self.fail("should not invoke pionc when ZAN_GPU_NATIVE_DIR is set"),
        )
        self.assertEqual(got_env, gpu_dir.resolve())

        # 2. Default resolves via `pionc fetch --locked --json` from ui/packages/zan_shell (respects --offline / PION_OFFLINE).
        caller_cwd = self.root / "caller"
        caller_cwd.mkdir(parents=True, exist_ok=True)
        seen_calls: list[tuple[list[str], str]] = []

        def fake_fetch(cmd, *, cwd, env, **_):
            seen_calls.append((list(cmd), cwd))
            return subprocess.CompletedProcess(cmd, 0, stdout=self._fake_fetch_payload(gpu_pkg_dir))

        got = build_win_gpu.resolve_gpu_native_dir(
            self.root,
            env={"PIONC": "mock-pionc"},
            base_cwd=caller_cwd,
            run=fake_fetch,
        )
        self.assertEqual(got, gpu_dir)
        self.assertEqual(seen_calls[-1][0], ["mock-pionc", "fetch", "--locked", "--json"])
        self.assertEqual(Path(seen_calls[-1][1]), shell_root)

        got_off = build_win_gpu.resolve_gpu_native_dir(
            self.root,
            env={"PIONC": "mock-pionc", "PION_OFFLINE": "1"},
            base_cwd=caller_cwd,
            run=fake_fetch,
        )
        self.assertEqual(got_off, gpu_dir)
        self.assertEqual(
            seen_calls[-1][0],
            ["mock-pionc", "fetch", "--locked", "--json", "--offline"],
        )

        # 2b. Real default run_capture keeps stderr separate so stderr warnings do not corrupt JSON.
        noisy_py = self.root / "noisy_pionc.py"
        noisy_py.write_text(
            "import sys\n"
            "print('warning: diagnostic stderr line', file=sys.stderr, flush=True)\n"
            f"print({self._fake_fetch_payload(gpu_pkg_dir)!r}, flush=True)\n",
            encoding="utf-8",
        )
        if os.name == "nt":
            noisy_pionc = self.root / "noisy_pionc.cmd"
            noisy_pionc.write_text(f'@echo off\r\n"{sys.executable}" "{noisy_py}" %*\r\n', encoding="utf-8")
        else:
            noisy_pionc = self.root / "noisy_pionc.sh"
            noisy_pionc.write_text(f'#!/bin/sh\nexec "{sys.executable}" "{noisy_py}" "$@"\n', encoding="utf-8")
            os.chmod(noisy_pionc, 0o755)
        got_noisy = build_win_gpu.resolve_gpu_native_dir(
            self.root,
            env={"PIONC": str(noisy_pionc)},
            base_cwd=caller_cwd,
        )
        self.assertEqual(got_noisy, gpu_dir)

        # 2c. Rejects gpu rev drift against ui/deps/invar/pion.lock (via JSON rev, checkout path, or zan_shell/pion.lock).
        drifted_rev = "1111111111111111111111111111111111111111"
        with self.assertRaisesRegex(RuntimeError, "gpu revision drift"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(
                    cmd, 0, stdout=self._fake_fetch_payload(gpu_pkg_dir, rev=drifted_rev)
                ),
            )
        drifted_dir = self._populate_gpu_native_dir(
            self.root / "pion_cache" / "git" / "checkouts" / drifted_rev / "packages" / "gpu" / "native"
        )
        with self.assertRaisesRegex(RuntimeError, "gpu revision drift"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(
                    cmd, 0, stdout=self._fake_fetch_payload(drifted_dir.parent)
                ),
            )
        drifted_sparse = self._populate_gpu_native_dir(
            self.root / "pion_cache" / "git" / "sparse" / drifted_rev / "packages" / "gpu" / "native"
        )
        with self.assertRaisesRegex(RuntimeError, "gpu revision drift"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(
                    cmd, 0, stdout=self._fake_fetch_payload(drifted_sparse.parent)
                ),
            )
        (shell_root / "pion.lock").write_text(
            "version = 1\n\n[[package]]\nname = \"gpu\"\n"
            f"rev = \"{drifted_rev}\"\n",
            encoding="utf-8",
        )
        with self.assertRaisesRegex(RuntimeError, "gpu revision drift"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=fake_fetch,
            )
        (shell_root / "pion.lock").write_text(
            "version = 1\n\n[[package]]\nname = \"gpu\"\n"
            f"rev = \"{SAMPLE_GPU_REV}\"\n",
            encoding="utf-8",
        )

        # 3. Rejects non-git gpu package, duplicate git gpu packages, error payloads, or missing files.
        with self.assertRaisesRegex(RuntimeError, "unique git-sourced 'gpu' package"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(cmd, 0, stdout=self._fake_fetch_payload(gpu_pkg_dir, source="path")),
            )
        with self.assertRaisesRegex(RuntimeError, "unique git-sourced 'gpu' package"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(cmd, 0, stdout=self._fake_fetch_payload(gpu_pkg_dir, extra_gpu=True)),
            )
        with self.assertRaisesRegex(RuntimeError, "returned error payload"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root,
                run=lambda cmd, **_: subprocess.CompletedProcess(cmd, 0, stdout=self._fake_fetch_payload(gpu_pkg_dir, ok=False)),
            )
        (gpu_dir / "pion_gpu_d3d11.c").unlink()
        with self.assertRaisesRegex(RuntimeError, "Missing pion-native gpu files"):
            build_win_gpu.resolve_gpu_native_dir(
                self.root, env={}, base_cwd=self.root, gpu_native_dir=gpu_dir,
            )

    def test_gpu_cache_key_changes_with_source_flags_and_gpu_native(self):
        gpu_dir = self._populate_gpu_tree()
        self.assertEqual(build_win_gpu.default_out_path(test_faults=False), "ui/out/zan_invar_gpu.dll")
        self.assertEqual(build_win_gpu.default_out_path(test_faults=True), "ui/out/zan_invar_gpu_test.dll")
        k_prod = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=False, linker_flags=[]
        )
        k_test = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=True, linker_flags=[]
        )
        k_lld = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=False, linker_flags=["-fuse-ld=lld"]
        )
        k_tc2 = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc2", test_faults=False, linker_flags=[]
        )
        k_cc2 = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=False, cc="other-cc", linker_flags=[]
        )
        self.assertEqual(len({k_prod, k_test, k_lld, k_tc2, k_cc2}), 5)
        (self.root / "ui/deps/invar/packages/host/native/win_d3d_core.h").write_text("// changed\n", encoding="utf-8")
        k_prod_2 = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=False, linker_flags=[]
        )
        self.assertNotEqual(k_prod, k_prod_2)
        (gpu_dir / "pion_gpu_d3d11.c").write_text("// changed d3d11\n", encoding="utf-8")
        k_prod_3 = build_win_gpu.compute_cache_key(
            self.root, gpu_native_dir=gpu_dir, toolchain_id="tc1", test_faults=False, linker_flags=[]
        )
        self.assertNotEqual(k_prod_2, k_prod_3)

    def test_gpu_build_uses_cas_hit_and_verifies_exports(self):
        gpu_dir = self._populate_gpu_tree()
        cas = self.root / "cas"
        out = self.root / "ui/out/zan_invar_gpu.dll"
        seen: list[list[str]] = []

        def fake_run(cmd, **_):
            seen.append(list(cmd))
            if cmd[0] == "mock-dumpbin":
                return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_GPU_EXPORTS_PROD)
            if "-o" in cmd:
                target = Path(cmd[cmd.index("-o") + 1])
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(b"MZ-built")
            return subprocess.CompletedProcess(cmd, 0, stdout="")

        env = {
            "CC": "mock-cc", "CXX": "mock-cxx", "ZAN_WIN_DUMPBIN": "mock-dumpbin",
            "ZAN_CPP_CAS_DIR": str(cas), "WIN_TC_ID": "clang-test",
            "ZAN_GPU_NATIVE_DIR": str(gpu_dir),
        }
        build_win_gpu.build_win_gpu(self.root, out, test_faults=False, env=env, base_cwd=self.root, run=fake_run)
        # iv_wire.c, pion_gpu.c, pion_gpu_d3d11.c, zan_invar_gpu.dll, dumpbin /exports
        self.assertEqual(len(seen), 5)
        self.assertIn("-DPION_GPU_HOST_ONLY", seen[1])
        self.assertIn("-DPION_GPU_HOST_ONLY", seen[2])
        seen.clear()
        out.unlink()
        build_win_gpu.build_win_gpu(self.root, out, test_faults=False, env=env, base_cwd=self.root, run=fake_run)
        # Cache hit skips compilation but still runs dumpbin /exports.
        self.assertEqual(seen, [["mock-dumpbin", "/exports", str(out)]])
        self.assertEqual(out.read_bytes(), b"MZ-built")

    def test_gpu_build_pair_shares_c_objects_and_handles_partial_hit(self):
        gpu_dir = self._populate_gpu_tree()
        cas = self.root / "cas"
        prod_out = self.root / "ui/out/zan_invar_gpu.dll"
        test_out = self.root / "ui/out/zan_invar_gpu_test.dll"
        seen: list[list[str]] = []

        def fake_run(cmd, **_):
            seen.append(list(cmd))
            if cmd[0] == "mock-dumpbin":
                target = Path(cmd[2])
                exports = SAMPLE_GPU_EXPORTS_TEST if target.name.endswith("_test.dll") else SAMPLE_GPU_EXPORTS_PROD
                return subprocess.CompletedProcess(cmd, 0, stdout=exports)
            if "-o" in cmd:
                target = Path(cmd[cmd.index("-o") + 1])
                target.parent.mkdir(parents=True, exist_ok=True)
                tag = b"MZ-test" if "-DIV_D3D11_TEST" in cmd else b"MZ-prod"
                target.write_bytes(tag)
            return subprocess.CompletedProcess(cmd, 0, stdout="")

        env = {
            "CC": "mock-cc", "CXX": "mock-cxx", "ZAN_WIN_DUMPBIN": "mock-dumpbin",
            "ZAN_CPP_CAS_DIR": str(cas), "WIN_TC_ID": "clang-test",
            "ZAN_GPU_NATIVE_DIR": str(gpu_dir),
        }
        # 1. Both miss: 3 shared C compiles (once each!) + 2 C++ DLL builds + 2 dumpbin checks = 7 calls.
        build_win_gpu.build_win_gpu_pair(self.root, prod_out, test_out, env=env, base_cwd=self.root, run=fake_run)
        c_cmds = [c for c in seen if "-c" in c]
        cxx_cmds = [c for c in seen if "-shared" in c]
        dump_cmds = [c for c in seen if c[0] == "mock-dumpbin"]
        self.assertEqual(len(c_cmds), 3)
        self.assertEqual(len(cxx_cmds), 2)
        self.assertEqual(len(dump_cmds), 2)
        self.assertEqual(sum(1 for c in cxx_cmds if "-DIV_D3D11_TEST" in c), 1)
        self.assertTrue(all("-DIV_D3D11_TEST" not in c for c in c_cmds))
        self.assertEqual(prod_out.read_bytes(), b"MZ-prod")
        self.assertEqual(test_out.read_bytes(), b"MZ-test")

        # 2. Both hit: 0 compiles, still runs dumpbin /exports on both.
        seen.clear()
        prod_out.unlink()
        test_out.unlink()
        build_win_gpu.build_win_gpu_pair(self.root, prod_out, test_out, env=env, base_cwd=self.root, run=fake_run)
        self.assertEqual(len(seen), 2)
        self.assertTrue(all(c[0] == "mock-dumpbin" for c in seen))
        self.assertEqual(prod_out.read_bytes(), b"MZ-prod")
        self.assertEqual(test_out.read_bytes(), b"MZ-test")

        # 3. Partial hit (remove only test CAS entry): 3 C compiles + 1 test C++ build + 2 dumpbin checks.
        for f in (cas / "win_gpu").glob("zan_invar_gpu_test_*.dll"):
            f.unlink()
        seen.clear()
        prod_out.unlink()
        test_out.unlink()
        build_win_gpu.build_win_gpu_pair(self.root, prod_out, test_out, env=env, base_cwd=self.root, run=fake_run)
        self.assertEqual(len([c for c in seen if "-c" in c]), 3)
        cxx_partial = [c for c in seen if "-shared" in c]
        self.assertEqual(len(cxx_partial), 1)
        self.assertIn("-DIV_D3D11_TEST", cxx_partial[0])
        self.assertEqual(len([c for c in seen if c[0] == "mock-dumpbin"]), 2)

        # 4. CLI rejects invalid flag combinations.
        for bad_args in (
            ["--prod-out", "a.dll"],
            ["--prod-out", "a.dll", "--test-out", "b.dll", "--out", "c.dll"],
            ["--prod-out", "a.dll", "--test-out", "b.dll", "--test-faults"],
            ["--resolve-gpu-native-dir", "--prod-out", "a.dll"],
        ):
            with self.assertRaises(SystemExit) as ctx:
                build_win_gpu.main(bad_args)
            self.assertEqual(ctx.exception.code, 2)

    def test_remote_staging_and_toml_rewrite(self):
        shell = self.root / "ui/packages/zan_shell"
        (shell / "src").mkdir(parents=True)
        (shell / "src/entry.pion").write_text("// entry\n", encoding="utf-8")
        (shell / "src/local_host.pion").write_text("// local\n", encoding="utf-8")
        (shell / "src/sidebar_test.pion").write_text("// test\n", encoding="utf-8")
        (shell / "src/onboarding_cat.metal").write_text("// metal\n", encoding="utf-8")
        (shell / "src/onboarding_cat.hlsl").write_text("// hlsl\n", encoding="utf-8")
        (shell / "pion.lock").write_text("# lock\n", encoding="utf-8")
        (shell / "pion.toml").write_text(
            '[package]\nname = "zan_shell"\n\n[link]\nc_sources = ["src/zan_invar_bridge.c"]\n\n'
            '[dependencies]\nhost = { path = "../../deps/invar/packages/host" }\nhost_gpu3d = { path = "../../deps/invar/packages/host_gpu3d" }\nui = { path = "../../deps/invar/packages/ui" }\n\n'
            '[dev-dependencies]\ntest_state = { path = "../test_state" }\n',
            encoding="utf-8",
        )
        (self.root / "ui/native").mkdir(parents=True)
        (self.root / "ui/native/remote_host.pion").write_text("// remote\n", encoding="utf-8")

        pkg = self.root / "ui/packages/.remote_win.test"
        build_win_remote.stage_remote_package(self.root, pkg)
        staged = sorted(p.name for p in (pkg / "src").iterdir())
        self.assertEqual(staged, ["entry.pion", "onboarding_cat.hlsl", "onboarding_cat.metal", "remote_host.pion"])
        toml = (pkg / "pion.toml").read_text(encoding="utf-8")
        parsed = tomllib.loads(toml)
        self.assertEqual(parsed["package"]["name"], "zan_shell")
        self.assertIn("host_remote", parsed["dependencies"])
        self.assertEqual(parsed["dependencies"]["host_remote"]["path"], "../../deps/invar/packages/host_remote")
        self.assertNotIn("host", parsed["dependencies"])
        self.assertNotIn("host_gpu3d", parsed["dependencies"])
        self.assertIn("ui", parsed["dependencies"])
        self.assertNotIn("dev-dependencies", parsed)
        self.assertEqual(parsed["link"]["windows"]["c_sources"], ["../../native/zan_remote_win.cpp"])

    def test_real_zan_shell_pion_toml_dependencies_parity(self):
        real_toml_path = SCRIPTS.parent / "packages" / "zan_shell" / "pion.toml"
        raw = real_toml_path.read_text(encoding="utf-8")
        orig = tomllib.loads(raw)
        rewritten = tomllib.loads(build_win_remote.render_remote_pion_toml(raw))
        expected_deps = dict(orig["dependencies"])
        self.assertIn("host", expected_deps)
        del expected_deps["host"]
        expected_deps.pop("host_gpu3d", None)
        expected_deps["host_remote"] = {"path": "../../deps/invar/packages/host_remote"}
        self.assertEqual(rewritten["dependencies"], expected_deps)
        self.assertEqual(rewritten["package"], orig["package"])
        self.assertNotIn("dev-dependencies", rewritten)
        self.assertEqual(rewritten["link"]["windows"]["c_sources"], ["../../native/zan_remote_win.cpp"])
        self.assertNotIn("-DZAN_TEST_ACTION_TRACE", rewritten["link"]["windows"]["cc_flags"])

        rewritten_trace = tomllib.loads(build_win_remote.render_remote_pion_toml(raw, trace=True))
        self.assertIn("-DZAN_TEST_ACTION_TRACE", rewritten_trace["link"]["windows"]["cc_flags"])
        self.assertIn(WIN_DETERMINISTIC_COFF_FLAG, rewritten["link"]["windows"]["cc_flags"])
        self.assertIn(WIN_DETERMINISTIC_COFF_FLAG, rewritten_trace["link"]["windows"]["cc_flags"])

    def test_windows_deterministic_coff_flags_in_manifests(self):
        for pkg_name in ("zan_shell", "frame_log"):
            manifest_path = SCRIPTS.parent / "packages" / pkg_name / "pion.toml"
            parsed = tomllib.loads(manifest_path.read_text(encoding="utf-8"))
            link = parsed.get("link", {})
            win_flags = link.get("windows", {}).get("cc_flags", [])
            self.assertIn(
                WIN_DETERMINISTIC_COFF_FLAG,
                win_flags,
                f"{pkg_name}/pion.toml [link.windows].cc_flags must suppress COFF TimeDateStamp",
            )
            self.assertNotIn(WIN_DETERMINISTIC_COFF_FLAG, link.get("cc_flags", []))
            for non_win in ("macos", "linux"):
                self.assertNotIn(
                    WIN_DETERMINISTIC_COFF_FLAG,
                    link.get(non_win, {}).get("cc_flags", []),
                    f"{pkg_name}/pion.toml [link.{non_win}].cc_flags must not carry Windows-only flag",
                )

    def test_build_trace_injects_only_base_link_cc_flags(self):
        real_toml_path = SCRIPTS.parent / "packages" / "zan_shell" / "pion.toml"
        raw = real_toml_path.read_text(encoding="utf-8")
        orig = tomllib.loads(raw)
        injected_text = build_trace.inject_trace_cc_flag(raw)
        injected = tomllib.loads(injected_text)

        self.assertEqual(
            injected["link"]["cc_flags"],
            ["-DZAN_TEST_ACTION_TRACE", *orig["link"]["cc_flags"]],
        )
        self.assertEqual(
            injected["link"]["windows"]["cc_flags"],
            orig["link"]["windows"]["cc_flags"],
        )
        self.assertNotIn("-DZAN_TEST_ACTION_TRACE", injected["link"]["windows"]["cc_flags"])

        # Reject missing [link], missing cc_flags inside [link], or duplicate cc_flags inside [link].
        for bad_toml in (
            '[package]\nname = "x"\n\n[link.windows]\ncc_flags = ["-O2"]\n',
            '[package]\nname = "x"\n\n[link]\nc_sources = ["a.c"]\n\n[link.windows]\ncc_flags = ["-O2"]\n',
            '[package]\nname = "x"\n\n[link]\ncc_flags = ["-O2"]\ncc_flags = ["-O3"]\n',
        ):
            with self.assertRaises(ValueError):
                build_trace.inject_trace_cc_flag(bad_toml)

    def test_remote_verify_rejects_extra_exports_and_gpu_imports(self):
        dll = self.root / "zan_remote.dll"
        dll.write_bytes(b"MZ")

        def run_ok(cmd, **_):
            if "/exports" in cmd:
                return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_EXPORTS)
            return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_IMPORTS_CLEAN)

        build_win_remote.verify_remote_dll(dll, dumpbin="dumpbin", run=run_ok)

        def run_leaked_export(cmd, **_):
            if "/exports" in cmd:
                return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_EXPORTS.replace(
                    "zan_remote_v1", "zan_remote_v1\n        2    1 00001240 zan_invar_init"))
            return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_IMPORTS_CLEAN)

        with self.assertRaisesRegex(RuntimeError, "Unexpected exports"):
            build_win_remote.verify_remote_dll(dll, dumpbin="dumpbin", run=run_leaked_export)

        for forbidden in ("D3D11.dll", "zan_invar_gpu.dll", "zan_invar_gpu_test.dll"):
            def run_gpu_import(cmd, *, bad=forbidden, **_):
                if "/exports" in cmd:
                    return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_EXPORTS)
                return subprocess.CompletedProcess(
                    cmd, 0, stdout=SAMPLE_REMOTE_IMPORTS_CLEAN.replace("USER32.dll", f"USER32.dll\n    {bad}"))

            with self.assertRaisesRegex(RuntimeError, forbidden.lower()):
                build_win_remote.verify_remote_dll(dll, dumpbin="dumpbin", run=run_gpu_import)

        def run_forwarded_export(cmd, **_):
            if "/exports" in cmd:
                fwd = SAMPLE_REMOTE_EXPORTS.replace(
                    "Summary", "        2    1          zan_fwd (forwarded to FOO.bar)\n  Summary")
                return subprocess.CompletedProcess(cmd, 0, stdout=fwd)
            return subprocess.CompletedProcess(cmd, 0, stdout=SAMPLE_REMOTE_IMPORTS_CLEAN)

        with self.assertRaisesRegex(RuntimeError, "Unparseable dumpbin /exports row"):
            build_win_remote.verify_remote_dll(dll, dumpbin="dumpbin", run=run_forwarded_export)


if __name__ == "__main__":
    unittest.main()
