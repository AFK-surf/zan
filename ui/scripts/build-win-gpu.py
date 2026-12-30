#!/usr/bin/env python3
"""Build Windows D3D11 remote GPU replay DLL (`zan_invar_gpu.dll`) from Invar `iv_d3d11.cpp`."""

from __future__ import annotations

import argparse, concurrent.futures, hashlib, json, os, re, shutil, sys, tempfile
from collections.abc import Mapping
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
from win_subprocess import run_capture

REPO_ROOT = SCRIPT_DIR.parent.parent
CAS_SCHEMA = "zan-win-gpu-cas-3"
DEFAULT_PROD_OUT = "ui/out/zan_invar_gpu.dll"
DEFAULT_TEST_OUT = "ui/out/zan_invar_gpu_test.dll"
PROD_EXPORTS = frozenset({"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost"})
TEST_EXPORTS = frozenset({"zan_gpu_v1", "zan_gpu_v2", "zan_gpu_device_lost", "zan_gpu_test_fault"})
GPU_NATIVE_FILES = (
    "pion_gpu.c",
    "pion_gpu_d3d11.c",
    "pion_gpu.h",
    "pion_gpu_host.h",
    "pion_gpu_backend.h",
)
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


def verify_exports(dll_path: Path, *, dumpbin: str, test_faults: bool, run=run_capture) -> set[str]:
    proc = run([dumpbin, "/exports", str(dll_path)])
    if proc.returncode != 0:
        raise RuntimeError(f"{dumpbin} /exports failed (rc={proc.returncode}):\n{proc.stdout}")
    actual = parse_dumpbin_exports(proc.stdout or "")
    expected = expected_exports(test_faults=test_faults)
    if actual != expected:
        raise RuntimeError(f"Unexpected exports in {dll_path}: got {sorted(actual)}, expected {sorted(expected)}")
    return actual


def _has_gpu_native_files(candidate: Path) -> bool:
    return all((candidate / name).is_file() for name in GPU_NATIVE_FILES)


def _validate_gpu_native_dir(candidate: Path, *, origin: str) -> Path:
    if not _has_gpu_native_files(candidate):
        missing = [n for n in GPU_NATIVE_FILES if not (candidate / n).is_file()]
        raise RuntimeError(f"Missing pion-native gpu files {missing} in {candidate} ({origin})")
    return candidate


_HEX40_RE = re.compile(r"^[0-9a-f]{40}$")
_LOCK_KV_RE = re.compile(r'^\s*(name|rev)\s*=\s*"([^"]+)"\s*$')


def _read_locked_gpu_rev(lock_path: Path) -> str | None:
    if not lock_path.is_file():
        return None
    revs: set[str] = set()
    cur_name: str | None = None
    cur_rev: str | None = None

    def flush() -> None:
        if cur_name == "gpu" and cur_rev:
            revs.add(cur_rev)

    for line in lock_path.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if stripped == "[[package]]":
            flush()
            cur_name = None
            cur_rev = None
            continue
        m = _LOCK_KV_RE.match(line)
        if m:
            if m.group(1) == "name":
                cur_name = m.group(2)
            else:
                cur_rev = m.group(2)
    flush()
    if len(revs) > 1:
        raise RuntimeError(f"Conflicting 'gpu' revisions in {lock_path}: {sorted(revs)}")
    return next(iter(revs), None)


def _extract_checkout_rev(pkg_dir: Path) -> str | None:
    parts = pkg_dir.parts
    for i, part in enumerate(parts[:-1]):
        if part in ("checkouts", "sparse") and _HEX40_RE.match(parts[i + 1]):
            return parts[i + 1]
    return None


def resolve_gpu_native_dir(root: Path, *, env: Mapping[str, str],
                           base_cwd: Path | None = None,
                           gpu_native_dir: Path | str | None = None,
                           offline: bool = False,
                           run=run_capture) -> Path:
    cwd_anchor = Path.cwd() if base_cwd is None else base_cwd
    override = gpu_native_dir if gpu_native_dir is not None else env.get("ZAN_GPU_NATIVE_DIR", "").strip()
    if override:
        p = Path(override)
        if not p.is_absolute():
            p = (cwd_anchor / p).resolve()
        return _validate_gpu_native_dir(p, origin="ZAN_GPU_NATIVE_DIR/--gpu-native-dir")

    shell_root = root / "ui" / "packages" / "zan_shell"
    child_env = dict(env)
    if not child_env.get("PION_SRC") and (root / "ui" / "deps" / "pion" / "std" / "os" / "pion.toml").is_file():
        child_env["PION_SRC"] = str(root / "ui" / "deps" / "pion")
    pionc = child_env.get("PIONC") or "pionc"
    if any(sep in pionc for sep in ("/", "\\")) and not Path(pionc).is_absolute():
        pionc = str((cwd_anchor / pionc).resolve())

    use_offline = offline or child_env.get("PION_OFFLINE", "").strip().lower() in ("1", "true", "yes")
    cmd = [pionc, "fetch", "--locked", "--json"]
    if use_offline:
        cmd.append("--offline")
    proc = run(cmd, cwd=str(shell_root), env=child_env, merge_stderr=False, prefix="zan_gpu_fetch_")
    if proc.returncode != 0:
        detail = "\n".join(part for part in (proc.stdout, proc.stderr) if part)
        raise RuntimeError(f"{' '.join(cmd)} failed (rc={proc.returncode}):\n{detail}")
    try:
        payload = json.loads((proc.stdout or "").strip())
    except json.JSONDecodeError as exc:
        raise RuntimeError(f"Invalid JSON from {' '.join(cmd)}: {exc}\n{proc.stdout}") from exc
    if not isinstance(payload, dict) or not payload.get("ok"):
        raise RuntimeError(f"pionc fetch returned error payload: {payload!r}")

    matches = [
        pkg for pkg in payload.get("packages", [])
        if isinstance(pkg, dict) and pkg.get("name") == "gpu" and pkg.get("source") == "git" and pkg.get("dir")
    ]
    if len(matches) != 1:
        raise RuntimeError(
            f"Expected unique git-sourced 'gpu' package in pionc fetch output, found {len(matches)}: {matches!r}"
        )
    pkg_dir = Path(str(matches[0]["dir"]))
    if not pkg_dir.is_absolute():
        pkg_dir = (shell_root / pkg_dir).resolve()

    invar_gpu_rev = _read_locked_gpu_rev(root / "ui" / "deps" / "invar" / "pion.lock")
    if invar_gpu_rev is not None:
        shell_gpu_rev = _read_locked_gpu_rev(shell_root / "pion.lock")
        if shell_gpu_rev is not None and shell_gpu_rev != invar_gpu_rev:
            raise RuntimeError(
                f"gpu revision drift: ui/packages/zan_shell/pion.lock pins {shell_gpu_rev}, "
                f"but ui/deps/invar/pion.lock pins {invar_gpu_rev}"
            )
        json_rev = str(matches[0].get("rev") or "").strip()
        if json_rev and json_rev != invar_gpu_rev:
            raise RuntimeError(
                f"gpu revision drift: pionc fetch resolved rev {json_rev}, "
                f"but ui/deps/invar/pion.lock pins {invar_gpu_rev}"
            )
        checkout_rev = _extract_checkout_rev(pkg_dir)
        if checkout_rev is not None and checkout_rev != invar_gpu_rev:
            raise RuntimeError(
                f"gpu revision drift: pionc fetch resolved checkout {checkout_rev}, "
                f"but ui/deps/invar/pion.lock pins {invar_gpu_rev}"
            )
    return _validate_gpu_native_dir(pkg_dir / "native", origin="pionc fetch --locked --json")


def collect_hash_inputs(root: Path, *, gpu_native_dir: Path) -> list[tuple[str, Path]]:
    invar_host = root / "ui" / "deps" / "invar" / "packages" / "host"
    repo_files = [
        root / "ui" / "native" / "zan_gpu_win.cpp",
        root / "ui" / "native" / "zan_gpu_win_api.h",
        root / "engine" / "overlay" / "gpu" / "ipc" / "service" / "zan" / "zan_gpu_api.h",
        invar_host / "wire" / "iv_wire.c",
        invar_host / "wire" / "iv_wire.h",
        invar_host / "remote" / "iv_gpu.h",
        invar_host / "remote" / "iv_d3d11.cpp",
    ]
    budget_hdr = root / "ui" / "native" / "zan_win_gpu_budget.h"
    if budget_hdr.is_file():
        repo_files.append(budget_hdr)
    native_dir = invar_host / "native"
    if native_dir.is_dir():
        repo_files.extend(sorted(native_dir.glob("*.h")))
    inputs = [(p.relative_to(root).as_posix(), p) for p in repo_files]
    for name in GPU_NATIVE_FILES:
        inputs.append((f"<gpu_native>/{name}", gpu_native_dir / name))
    return inputs


def default_out_path(*, test_faults: bool) -> str:
    return DEFAULT_TEST_OUT if test_faults else DEFAULT_PROD_OUT


def _normalized_commands(root: Path, *, gpu_native_dir: Path, cc: str, cxx: str, test_faults: bool,
                         extra_linker_flags: list[str]) -> list[list[str]]:
    steps = build_commands(root, Path("<obj>"), Path("<out>"),
                           gpu_native_dir=gpu_native_dir, cc=cc, cxx=cxx, test_faults=test_faults)
    root_str = str(root)
    gpu_str = str(gpu_native_dir)
    out: list[list[str]] = []
    for label, cmd in steps:
        if label == "zan_invar_gpu.dll" and extra_linker_flags:
            cmd = [cmd[0], *extra_linker_flags, *cmd[1:]]
        out.append([
            arg.replace(gpu_str, "<gpu_native>").replace(root_str, "<root>").replace("\\", "/")
            for arg in cmd
        ])
    return out


def compute_cache_key(root: Path, *, gpu_native_dir: Path, toolchain_id: str, test_faults: bool,
                      cc: str = "clang.exe", cxx: str = "clang++.exe",
                      linker_flags: list[str] | None = None) -> str:
    h = hashlib.sha256()
    norm_cmds = _normalized_commands(
        root, gpu_native_dir=gpu_native_dir, cc=cc, cxx=cxx, test_faults=test_faults,
        extra_linker_flags=_linker_flags(cxx) if linker_flags is None else linker_flags,
    )
    tokens = [CAS_SCHEMA, toolchain_id, "test" if test_faults else "prod"]
    tokens.extend("\x1f".join(cmd) for cmd in norm_cmds)
    for token in tokens:
        h.update(token.encode("utf-8") + b"\0")
    h.update(b"<build-win-gpu.py>\0" + Path(__file__).read_bytes() + b"\0")
    for label, path in collect_hash_inputs(root, gpu_native_dir=gpu_native_dir):
        h.update(label.encode("utf-8") + b"\0" + path.read_bytes() + b"\0")
    return h.hexdigest()


def _shared_c_commands(root: Path, obj_dir: Path, *, gpu_native_dir: Path,
                       cc: str) -> list[tuple[str, list[str]]]:
    """C translation units compiled identically for prod and test GPU DLLs (no -DIV_D3D11_TEST)."""
    invar_host = root / "ui" / "deps" / "invar" / "packages" / "host"
    wire_obj = obj_dir / "iv_wire.obj"
    pion_gpu_obj = obj_dir / "pion_gpu.obj"
    pion_gpu_d3d11_obj = obj_dir / "pion_gpu_d3d11.obj"
    wire_cmd = [
        cc, "-std=c11", "-O2", "-Wall", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
        f"-I{invar_host / 'wire'}", "-c", str(invar_host / "wire" / "iv_wire.c"), "-o", str(wire_obj),
    ]
    gpu_c_base = [cc, "-std=c11", "-O2", "-D_CRT_SECURE_NO_WARNINGS", "-DPION_GPU_HOST_ONLY", f"-I{gpu_native_dir}"]
    pion_gpu_cmd = [*gpu_c_base, "-c", str(gpu_native_dir / "pion_gpu.c"), "-o", str(pion_gpu_obj)]
    pion_gpu_d3d11_cmd = [*gpu_c_base, "-c", str(gpu_native_dir / "pion_gpu_d3d11.c"), "-o", str(pion_gpu_d3d11_obj)]
    return [
        ("iv_wire.c", wire_cmd),
        ("pion_gpu.c", pion_gpu_cmd),
        ("pion_gpu_d3d11.c", pion_gpu_d3d11_cmd),
    ]


def _variant_cxx_command(root: Path, obj_dir: Path, out_path: Path, *, gpu_native_dir: Path,
                         cxx: str, test_faults: bool,
                         extra_linker_flags: list[str] | tuple[str, ...] = ()) -> list[str]:
    invar_host = root / "ui" / "deps" / "invar" / "packages" / "host"
    wire_obj = obj_dir / "iv_wire.obj"
    pion_gpu_obj = obj_dir / "pion_gpu.obj"
    pion_gpu_d3d11_obj = obj_dir / "pion_gpu_d3d11.obj"
    cxx_cmd = [cxx, *extra_linker_flags, "-std=c++20", "-O2", "-shared", "-Wl,/Brepro", "-D_CRT_SECURE_NO_WARNINGS"]
    if test_faults:
        cxx_cmd.append("-DIV_D3D11_TEST")
    cxx_cmd.extend([
        f"-I{root / 'engine' / 'overlay' / 'gpu' / 'ipc' / 'service' / 'zan'}",
        f"-I{root / 'ui' / 'native'}", f"-I{invar_host / 'remote'}",
        f"-I{invar_host / 'native'}", f"-I{invar_host / 'wire'}", f"-I{gpu_native_dir}",
        str(root / "ui" / "native" / "zan_gpu_win.cpp"),
        str(invar_host / "remote" / "iv_d3d11.cpp"),
        str(wire_obj), str(pion_gpu_obj), str(pion_gpu_d3d11_obj),
        "-ld3d11", "-ld3dcompiler", "-o", str(out_path),
    ])
    return cxx_cmd


def build_commands(root: Path, obj_dir: Path, out_path: Path, *, gpu_native_dir: Path,
                   cc: str, cxx: str, test_faults: bool) -> list[tuple[str, list[str]]]:
    return [
        *_shared_c_commands(root, obj_dir, gpu_native_dir=gpu_native_dir, cc=cc),
        ("zan_invar_gpu.dll", _variant_cxx_command(
            root, obj_dir, out_path, gpu_native_dir=gpu_native_dir, cxx=cxx, test_faults=test_faults,
        )),
    ]


def _linker_flags(cxx: str) -> list[str]:
    directory, name = os.path.split(cxx)
    if not directory and name.lower() in ("clang++", "clang++.exe"):
        directory, name = os.path.split(shutil.which(cxx) or cxx)
    if directory and name.lower() == "clang++.exe" and os.path.isfile(os.path.join(directory, "lld-link.exe")):
        return ["-fuse-ld=lld"]
    return []


def _build_variants(root: Path, targets: list[tuple[Path, bool]], *,
                    env: dict[str, str] | None = None, base_cwd: Path | None = None,
                    gpu_native_dir: Path | str | None = None, offline: bool = False,
                    run=run_capture) -> list[Path]:
    env_map = dict(os.environ if env is None else env)
    cc = env_map.get("CC") or "clang.exe"
    cxx = env_map.get("CXX") or "clang++.exe"
    dumpbin = env_map.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    resolved_gpu_dir = resolve_gpu_native_dir(
        root, env=env_map, base_cwd=base_cwd, gpu_native_dir=gpu_native_dir, offline=offline, run=run
    )

    cas_dir_str = env_map.get("ZAN_CPP_CAS_DIR", "").strip()
    lld = _linker_flags(cxx)
    tc_id = env_map.get("WIN_TC_ID") or f"{cc}:{cxx}"
    pending: list[tuple[Path, Path, bool, Path | None]] = []
    abs_outs: list[Path] = []
    for out_path, test_faults in targets:
        out_abs = out_path if out_path.is_absolute() else (root / out_path)
        out_abs.parent.mkdir(parents=True, exist_ok=True)
        abs_outs.append(out_abs)
        cache_file: Path | None = None
        if cas_dir_str:
            key = compute_cache_key(root, gpu_native_dir=resolved_gpu_dir, toolchain_id=tc_id,
                                    test_faults=test_faults, cc=cc, cxx=cxx, linker_flags=lld)
            cache_file = Path(cas_dir_str) / "win_gpu" / f"zan_invar_gpu_{'test' if test_faults else 'prod'}_{key}.dll"
            if cache_file.is_file():
                shutil.copy2(cache_file, out_abs)
                verify_exports(out_abs, dumpbin=dumpbin, test_faults=test_faults, run=run)
                print(f"{out_path} ({out_abs.stat().st_size} bytes, cas=hit)", flush=True)
                continue
        pending.append((out_path, out_abs, test_faults, cache_file))

    if pending:
        with tempfile.TemporaryDirectory(prefix="zan_win_gpu_") as tmp:
            obj_dir = Path(tmp)
            c_steps = _shared_c_commands(root, obj_dir, gpu_native_dir=resolved_gpu_dir, cc=cc)

            def _exec(label: str, cmd: list[str]) -> tuple[str, int, str]:
                proc = run(cmd, cwd=str(root), env=env_map)
                return label, proc.returncode, proc.stdout or ""

            if len(pending) == 1:
                for label, cmd in c_steps:
                    _, rc, out = _exec(label, cmd)
                    if out:
                        sys.stdout.write(out)
                    if rc != 0:
                        raise RuntimeError(f"{label} build failed (rc={rc})")
                out_path, out_abs, test_faults, cache_file = pending[0]
                label = "zan_invar_gpu.dll"
                cmd = _variant_cxx_command(
                    root, obj_dir, out_abs, gpu_native_dir=resolved_gpu_dir,
                    cxx=cxx, test_faults=test_faults, extra_linker_flags=lld,
                )
                _, rc, out = _exec(label, cmd)
                if out:
                    sys.stdout.write(out)
                if rc != 0:
                    raise RuntimeError(f"{label} build failed (rc={rc})")
            else:
                # Compile the 3 identical C objects once (2-way), then compile+link prod and test DLLs in parallel.
                with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
                    c_futs = [pool.submit(_exec, label, cmd) for label, cmd in c_steps]
                    c_results = [f.result() for f in c_futs]
                    for label, rc, out in c_results:
                        if out:
                            sys.stdout.write(out)
                    for label, rc, _ in c_results:
                        if rc != 0:
                            raise RuntimeError(f"{label} build failed (rc={rc})")

                    v_futs = [
                        pool.submit(
                            _exec,
                            "zan_invar_gpu_test.dll" if test_faults else "zan_invar_gpu.dll",
                            _variant_cxx_command(
                                root, obj_dir, out_abs, gpu_native_dir=resolved_gpu_dir,
                                cxx=cxx, test_faults=test_faults, extra_linker_flags=lld,
                            ),
                        )
                        for _, out_abs, test_faults, _ in pending
                    ]
                    v_results = [f.result() for f in v_futs]
                    for label, rc, out in v_results:
                        if out:
                            sys.stdout.write(out)
                    for label, rc, _ in v_results:
                        if rc != 0:
                            raise RuntimeError(f"{label} build failed (rc={rc})")

        for out_path, out_abs, test_faults, cache_file in pending:
            verify_exports(out_abs, dumpbin=dumpbin, test_faults=test_faults, run=run)
            if cache_file is not None:
                cache_file.parent.mkdir(parents=True, exist_ok=True)
                tmp_cache = cache_file.with_suffix(f".{os.getpid()}.tmp")
                shutil.copy2(out_abs, tmp_cache)
                os.replace(tmp_cache, cache_file)
            print(f"{out_path} ({out_abs.stat().st_size} bytes, cas=miss)", flush=True)

    return abs_outs


def build_win_gpu(root: Path, out_path: Path, *, test_faults: bool = False,
                  env: dict[str, str] | None = None, base_cwd: Path | None = None,
                  gpu_native_dir: Path | str | None = None, offline: bool = False,
                  run=run_capture) -> Path:
    return _build_variants(
        root, [(out_path, test_faults)],
        env=env, base_cwd=base_cwd, gpu_native_dir=gpu_native_dir, offline=offline, run=run,
    )[0]


def build_win_gpu_pair(root: Path, prod_out: Path, test_out: Path, *,
                       env: dict[str, str] | None = None, base_cwd: Path | None = None,
                       gpu_native_dir: Path | str | None = None, offline: bool = False,
                       run=run_capture) -> tuple[Path, Path]:
    prod_abs, test_abs = _build_variants(
        root, [(prod_out, False), (test_out, True)],
        env=env, base_cwd=base_cwd, gpu_native_dir=gpu_native_dir, offline=offline, run=run,
    )
    return prod_abs, test_abs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default=None, help="Output DLL path (defaults by --test-faults)")
    parser.add_argument("--prod-out", default=None, help="Build prod DLL alongside --test-out (shares C .obj files)")
    parser.add_argument("--test-out", default=None, help="Build test DLL alongside --prod-out (shares C .obj files)")
    parser.add_argument("--test-faults", action="store_true",
                        help="Enable IV_D3D11_TEST and export zan_gpu_test_fault (test builds only)")
    parser.add_argument("--gpu-native-dir", default=None,
                        help="Pre-resolved pion-native gpu/native directory (skips pionc fetch)")
    parser.add_argument("--offline", action="store_true",
                        help="Pass --offline to pionc fetch --locked --json")
    parser.add_argument("--resolve-gpu-native-dir", action="store_true",
                        help="Resolve pion-native gpu/native via pionc fetch --locked --json and print it")
    args = parser.parse_args(argv)
    if args.resolve_gpu_native_dir:
        if args.prod_out or args.test_out or args.out or args.test_faults:
            parser.error("--resolve-gpu-native-dir cannot be combined with output options")
        print(resolve_gpu_native_dir(REPO_ROOT, env=os.environ,
                                     gpu_native_dir=args.gpu_native_dir, offline=args.offline))
        return 0
    if args.prod_out or args.test_out:
        if not (args.prod_out and args.test_out):
            parser.error("--prod-out and --test-out must be passed together")
        if args.out or args.test_faults:
            parser.error("--prod-out/--test-out cannot be combined with --out or --test-faults")
        build_win_gpu_pair(REPO_ROOT, Path(args.prod_out), Path(args.test_out),
                           gpu_native_dir=args.gpu_native_dir, offline=args.offline)
        return 0
    out = args.out or default_out_path(test_faults=args.test_faults)
    build_win_gpu(REPO_ROOT, Path(out), test_faults=args.test_faults,
                  gpu_native_dir=args.gpu_native_dir, offline=args.offline)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
