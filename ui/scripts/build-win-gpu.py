#!/usr/bin/env python3
"""Build Windows D3D11 remote GPU replay DLL (`zan_invar_gpu.dll`) from Invar `iv_d3d11.cpp`."""

from __future__ import annotations

import argparse, hashlib, os, re, shutil, subprocess, sys, tempfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
CAS_SCHEMA = "zan-win-gpu-cas-2"
DEFAULT_PROD_OUT = "ui/out/zan_invar_gpu.dll"
DEFAULT_TEST_OUT = "ui/out/zan_invar_gpu_test.dll"
PROD_EXPORTS = frozenset({"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost"})
TEST_EXPORTS = frozenset({"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost", "zan_gpu_test_fault"})
_EXPORT_HEADER_RE = re.compile(r"^\s*ordinal\s+hint\s+RVA\s+name\b", re.IGNORECASE)
_EXPORT_ROW_RE = re.compile(r"^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+([^\s(=]+)")


def parse_dumpbin_exports(text: str) -> set[str]:
    exports: set[str] = set()
    in_table = False
    for line in text.splitlines():
        if not in_table:
            if _EXPORT_HEADER_RE.match(line):
                in_table = True
            continue
        stripped = line.strip()
        if not stripped:
            continue
        if stripped.lower() == "summary":
            break
        m = _EXPORT_ROW_RE.match(line)
        if not m:
            raise RuntimeError(f"Unparseable dumpbin /exports row: {line!r}")
        exports.add(m.group(1))
    return exports


def expected_exports(*, test_faults: bool) -> frozenset[str]:
    return TEST_EXPORTS if test_faults else PROD_EXPORTS


def verify_exports(dll_path: Path, *, dumpbin: str, test_faults: bool, run=subprocess.run) -> set[str]:
    proc = run([dumpbin, "/exports", str(dll_path)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
               text=True, encoding="utf-8", errors="replace")
    if proc.returncode != 0:
        raise RuntimeError(f"{dumpbin} /exports failed (rc={proc.returncode}):\n{proc.stdout}")
    actual = parse_dumpbin_exports(proc.stdout or "")
    expected = expected_exports(test_faults=test_faults)
    if actual != expected:
        raise RuntimeError(f"Unexpected exports in {dll_path}: got {sorted(actual)}, expected {sorted(expected)}")
    return actual


def collect_hash_inputs(root: Path) -> list[Path]:
    invar_host = root / "ui" / "deps" / "invar" / "packages" / "host"
    inputs = [
        root / "ui" / "native" / "zan_gpu_win.cpp",
        root / "ui" / "native" / "zan_gpu_win_api.h",
        root / "engine" / "overlay" / "gpu" / "ipc" / "service" / "zan" / "zan_gpu_api.h",
        invar_host / "wire" / "iv_wire.c",
        invar_host / "wire" / "iv_wire.h",
        invar_host / "remote" / "iv_gpu.h",
        invar_host / "remote" / "iv_d3d11.cpp",
    ]
    native_dir = invar_host / "native"
    if native_dir.is_dir():
        inputs.extend(sorted(native_dir.glob("*.h")))
    return inputs


def default_out_path(*, test_faults: bool) -> str:
    return DEFAULT_TEST_OUT if test_faults else DEFAULT_PROD_OUT


def _normalized_commands(root: Path, *, cc: str, cxx: str, test_faults: bool,
                         extra_linker_flags: list[str]) -> tuple[list[str], list[str]]:
    c_cmd, cxx_cmd = build_commands(root, Path("<obj>"), Path("<out>"), cc=cc, cxx=cxx, test_faults=test_faults)
    if extra_linker_flags:
        cxx_cmd = [cxx_cmd[0], *extra_linker_flags, *cxx_cmd[1:]]
    root_str = str(root)
    norm = lambda cmd: [arg.replace(root_str, "<root>").replace("\\", "/") for arg in cmd]
    return norm(c_cmd), norm(cxx_cmd)


def compute_cache_key(root: Path, *, toolchain_id: str, test_faults: bool,
                      cc: str = "clang.exe", cxx: str = "clang++.exe",
                      linker_flags: list[str] | None = None) -> str:
    h = hashlib.sha256()
    c_norm, cxx_norm = _normalized_commands(
        root, cc=cc, cxx=cxx, test_faults=test_faults,
        extra_linker_flags=_linker_flags(cxx) if linker_flags is None else linker_flags,
    )
    for token in (CAS_SCHEMA, toolchain_id, "test" if test_faults else "prod",
                  "\x1f".join(c_norm), "\x1f".join(cxx_norm)):
        h.update(token.encode("utf-8") + b"\0")
    h.update(b"<build-win-gpu.py>\0" + Path(__file__).read_bytes() + b"\0")
    for path in collect_hash_inputs(root):
        h.update(path.relative_to(root).as_posix().encode("utf-8") + b"\0" + path.read_bytes() + b"\0")
    return h.hexdigest()


def build_commands(root: Path, obj_dir: Path, out_path: Path, *, cc: str, cxx: str,
                   test_faults: bool) -> tuple[list[str], list[str]]:
    invar_host = root / "ui" / "deps" / "invar" / "packages" / "host"
    wire_obj = obj_dir / "iv_wire.obj"
    c_cmd = [cc, "-std=c11", "-O2", "-Wall", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
             f"-I{invar_host / 'wire'}", "-c", str(invar_host / "wire" / "iv_wire.c"), "-o", str(wire_obj)]
    cxx_cmd = [cxx, "-std=c++20", "-O2", "-shared", "-Wl,/Brepro", "-D_CRT_SECURE_NO_WARNINGS"]
    if test_faults:
        cxx_cmd.append("-DIV_D3D11_TEST")
    cxx_cmd.extend([
        f"-I{root / 'engine' / 'overlay' / 'gpu' / 'ipc' / 'service' / 'zan'}",
        f"-I{root / 'ui' / 'native'}", f"-I{invar_host / 'remote'}",
        f"-I{invar_host / 'native'}", f"-I{invar_host / 'wire'}",
        str(root / "ui" / "native" / "zan_gpu_win.cpp"),
        str(invar_host / "remote" / "iv_d3d11.cpp"), str(wire_obj),
        "-ld3d11", "-ld3dcompiler", "-o", str(out_path),
    ])
    return c_cmd, cxx_cmd


def _linker_flags(cxx: str) -> list[str]:
    directory, name = os.path.split(cxx)
    if not directory and name.lower() in ("clang++", "clang++.exe"):
        directory, name = os.path.split(shutil.which(cxx) or cxx)
    if directory and name.lower() == "clang++.exe" and os.path.isfile(os.path.join(directory, "lld-link.exe")):
        return ["-fuse-ld=lld"]
    return []


def build_win_gpu(root: Path, out_path: Path, *, test_faults: bool = False,
                  env: dict[str, str] | None = None, run=subprocess.run) -> Path:
    env_map = dict(os.environ if env is None else env)
    cc = env_map.get("CC") or "clang.exe"
    cxx = env_map.get("CXX") or "clang++.exe"
    dumpbin = env_map.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    out_abs = out_path if out_path.is_absolute() else (root / out_path)
    out_abs.parent.mkdir(parents=True, exist_ok=True)

    cas_dir_str = env_map.get("ZAN_CPP_CAS_DIR", "").strip()
    lld = _linker_flags(cxx)
    cache_file: Path | None = None
    if cas_dir_str:
        tc_id = env_map.get("WIN_TC_ID") or f"{cc}:{cxx}"
        key = compute_cache_key(root, toolchain_id=tc_id, test_faults=test_faults,
                                cc=cc, cxx=cxx, linker_flags=lld)
        cache_file = Path(cas_dir_str) / "win_gpu" / f"zan_invar_gpu_{'test' if test_faults else 'prod'}_{key}.dll"
        if cache_file.is_file():
            shutil.copy2(cache_file, out_abs)
            verify_exports(out_abs, dumpbin=dumpbin, test_faults=test_faults, run=run)
            print(f"{out_path} ({out_abs.stat().st_size} bytes, cas=hit)", flush=True)
            return out_abs

    with tempfile.TemporaryDirectory(prefix="zan_win_gpu_") as tmp:
        c_cmd, cxx_cmd = build_commands(root, Path(tmp), out_abs, cc=cc, cxx=cxx, test_faults=test_faults)
        if lld:
            cxx_cmd = [cxx_cmd[0], *lld, *cxx_cmd[1:]]
        for label, cmd in (("iv_wire.c", c_cmd), ("zan_invar_gpu.dll", cxx_cmd)):
            proc = run(cmd, cwd=str(root), env=env_map, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, encoding="utf-8", errors="replace")
            if proc.stdout:
                sys.stdout.write(proc.stdout)
            if proc.returncode != 0:
                raise RuntimeError(f"{label} build failed (rc={proc.returncode})")

    verify_exports(out_abs, dumpbin=dumpbin, test_faults=test_faults, run=run)
    if cache_file is not None:
        cache_file.parent.mkdir(parents=True, exist_ok=True)
        tmp_cache = cache_file.with_suffix(f".{os.getpid()}.tmp")
        shutil.copy2(out_abs, tmp_cache)
        os.replace(tmp_cache, cache_file)
    print(f"{out_path} ({out_abs.stat().st_size} bytes, cas=miss)", flush=True)
    return out_abs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default=None, help="Output DLL path (defaults by --test-faults)")
    parser.add_argument("--test-faults", action="store_true",
                        help="Enable IV_D3D11_TEST and export zan_gpu_test_fault (test builds only)")
    args = parser.parse_args(argv)
    out = args.out or default_out_path(test_faults=args.test_faults)
    build_win_gpu(REPO_ROOT, Path(out), test_faults=args.test_faults)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
