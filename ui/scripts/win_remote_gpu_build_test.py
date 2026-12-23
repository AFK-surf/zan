"""Offline unit tests for build-win-gpu.py and build-win-remote.py (anti-fake-green gates)."""

from __future__ import annotations

import importlib.util
from pathlib import Path
import subprocess
import tempfile
import tomllib
import unittest

SCRIPTS = Path(__file__).resolve().parent


def _load_module(name: str, filename: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / filename)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


build_win_gpu = _load_module("build_win_gpu", "build-win-gpu.py")
build_win_remote = _load_module("build_win_remote", "build-win-remote.py")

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

    def _populate_gpu_tree(self):
        files = {
            "ui/native/zan_gpu_win.cpp": "// gpu win\n",
            "ui/native/zan_gpu_win_api.h": "// gpu win api\n",
            "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h": "// gpu api\n",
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

    def test_gpu_cache_key_changes_with_source_flags_and_default_out(self):
        self._populate_gpu_tree()
        self.assertEqual(build_win_gpu.default_out_path(test_faults=False), "ui/out/zan_invar_gpu.dll")
        self.assertEqual(build_win_gpu.default_out_path(test_faults=True), "ui/out/zan_invar_gpu_test.dll")
        k_prod = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc1", test_faults=False, linker_flags=[])
        k_test = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc1", test_faults=True, linker_flags=[])
        k_lld = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc1", test_faults=False, linker_flags=["-fuse-ld=lld"])
        k_tc2 = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc2", test_faults=False, linker_flags=[])
        k_cc2 = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc1", test_faults=False, cc="other-cc", linker_flags=[])
        self.assertEqual(len({k_prod, k_test, k_lld, k_tc2, k_cc2}), 5)
        (self.root / "ui/deps/invar/packages/host/native/win_d3d_core.h").write_text("// changed\n", encoding="utf-8")
        k_prod_2 = build_win_gpu.compute_cache_key(self.root, toolchain_id="tc1", test_faults=False, linker_flags=[])
        self.assertNotEqual(k_prod, k_prod_2)

    def test_gpu_build_uses_cas_hit_and_verifies_exports(self):
        self._populate_gpu_tree()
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

        env = {"CC": "mock-cc", "CXX": "mock-cxx", "ZAN_WIN_DUMPBIN": "mock-dumpbin",
               "ZAN_CPP_CAS_DIR": str(cas), "WIN_TC_ID": "clang-test"}
        build_win_gpu.build_win_gpu(self.root, out, test_faults=False, env=env, run=fake_run)
        self.assertEqual(len(seen), 3)  # iv_wire.c, zan_invar_gpu.dll, dumpbin /exports
        seen.clear()
        out.unlink()
        build_win_gpu.build_win_gpu(self.root, out, test_faults=False, env=env, run=fake_run)
        # Cache hit skips compilation but still runs dumpbin /exports.
        self.assertEqual(seen, [["mock-dumpbin", "/exports", str(out)]])
        self.assertEqual(out.read_bytes(), b"MZ-built")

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
