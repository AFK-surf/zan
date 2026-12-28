#!/usr/bin/env python3
"""Build Windows windowless remote UI producer DLL (`zan_remote.dll`)."""

from __future__ import annotations

import argparse, os, re, shutil, sys, tempfile
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))
from cpp_host_harness import run_capture

REPO_ROOT = SCRIPT_DIR.parent.parent
EXPECTED_REMOTE_EXPORTS = frozenset({"zan_remote_v1"})
FORBIDDEN_REMOTE_IMPORTS = frozenset({
    "d3d11.dll", "dxgi.dll", "dcomp.dll", "zan_invar_gpu.dll", "zan_invar_gpu_test.dll",
})
_EXPORT_HEADER_RE = re.compile(r"^\s*ordinal\s+hint\s+RVA\s+name\b", re.IGNORECASE)
_EXPORT_ROW_RE = re.compile(r"^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+([^\s(=]+)")
_IMPORT_HEADER_RE = re.compile(r"section contains the following imports", re.IGNORECASE)
_IMPORT_DLL_RE = re.compile(r"^\s*([A-Za-z0-9_.-]+\.dll)\s*$", re.IGNORECASE)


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


def parse_dumpbin_imports(text: str) -> set[str]:
    imports: set[str] = set()
    in_imports = False
    for line in text.splitlines():
        if not in_imports:
            if _IMPORT_HEADER_RE.search(line):
                in_imports = True
            continue
        if line.strip().lower() == "summary":
            break
        m = _IMPORT_DLL_RE.match(line)
        if m:
            imports.add(m.group(1).lower())
    return imports


def render_remote_pion_toml(shell_toml: str, *, trace: bool = False) -> str:
    """Rewrite `ui/packages/zan_shell/pion.toml` for the Windows windowless remote DLL."""
    lines: list[str] = []
    section = ""
    replaced_host = False
    for raw in shell_toml.splitlines():
        stripped = raw.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            section = stripped
            if section in ("[package]", "[dependencies]"):
                lines.append(raw)
            continue
        if section == "[package]":
            lines.append(raw)
        elif section == "[dependencies]":
            if re.match(r"^host\s*=", stripped):
                lines.append('host_remote = { path = "../../deps/invar/packages/host_remote" }')
                replaced_host = True
            elif re.match(r"^host_gpu3d\s*=", stripped):
                continue
            else:
                lines.append(raw)
    if not replaced_host:
        raise RuntimeError("Could not find `host = ...` dependency in ui/packages/zan_shell/pion.toml")
    trace_flag = '"-DZAN_TEST_ACTION_TRACE", ' if trace else ""
    lines.extend([
        "", "[link.windows]",
        'c_sources = ["../../native/zan_remote_win.cpp", "../../deps/invar/packages/host/native/win_webview.cpp"]',
        f'cc_flags = [{trace_flag}"-std=c++17", "-O2", "-I../../../engine/overlay", '
        '"-I../../../engine/overlay/chrome/browser/ui/zan", '
        '"-I../../deps/invar/packages/host/compat", '
        '"-I../../deps/invar/packages/host/native", '
        '"-I../../deps/invar/packages/host/native/webview2/1.0.4258.31/build/native/include", '
        '"-I../../deps/invar/packages/host_remote/native", "-I../../native"]',
        'libs = ["advapi32", "gdi32", "ole32", "oleaut32", "shlwapi", "user32", "version"]',
        "", "[link.amd64_win]",
        'objects = ["../../deps/invar/packages/host/native/webview2/1.0.4258.31/build/native/x64/WebView2LoaderStatic.lib"]',
        "", "[link.arm64_win]",
        'objects = ["../../deps/invar/packages/host/native/webview2/1.0.4258.31/build/native/arm64/WebView2LoaderStatic.lib"]',
    ])
    return "\n".join(lines) + "\n"


def stage_remote_package(root: Path, pkg_dir: Path, *, trace: bool = False) -> None:
    """Populate a temporary remote package at `ui/packages/.remote_win.*`."""
    src_dir = pkg_dir / "src"
    src_dir.mkdir(parents=True, exist_ok=True)
    shell_dir = root / "ui" / "packages" / "zan_shell"
    shell_src = shell_dir / "src"
    for pion_file in sorted(shell_src.glob("*.pion")):
        if pion_file.name == "local_host.pion" or pion_file.name.endswith("_test.pion"):
            continue
        shutil.copy2(pion_file, src_dir / pion_file.name)
    for shader_ext in ("*.metal", "*.hlsl"):
        for shader_file in sorted(shell_src.glob(shader_ext)):
            shutil.copy2(shader_file, src_dir / shader_file.name)
    shutil.copy2(root / "ui" / "native" / "remote_host.pion", src_dir / "remote_host.pion")
    (pkg_dir / "pion.toml").write_text(
        render_remote_pion_toml((shell_dir / "pion.toml").read_text(encoding="utf-8"), trace=trace),
        encoding="utf-8",
    )
    shutil.copy2(shell_dir / "pion.lock", pkg_dir / "pion.lock")


def verify_remote_dll(dll_path: Path, *, dumpbin: str, run=run_capture) -> None:
    exp = run([dumpbin, "/exports", str(dll_path)])
    if exp.returncode != 0:
        raise RuntimeError(f"{dumpbin} /exports failed (rc={exp.returncode}):\n{exp.stdout}")
    exports = parse_dumpbin_exports(exp.stdout or "")
    if exports != EXPECTED_REMOTE_EXPORTS:
        raise RuntimeError(f"Unexpected exports in {dll_path}: got {sorted(exports)}, expected {sorted(EXPECTED_REMOTE_EXPORTS)}")

    imp = run([dumpbin, "/imports", str(dll_path)])
    if imp.returncode != 0:
        raise RuntimeError(f"{dumpbin} /imports failed (rc={imp.returncode}):\n{imp.stdout}")
    imports = parse_dumpbin_imports(imp.stdout or "")
    if not imports:
        raise RuntimeError(f"{dumpbin} /imports returned no DLL imports for {dll_path}")
    forbidden = sorted(imports & FORBIDDEN_REMOTE_IMPORTS)
    if forbidden:
        raise RuntimeError(f"Windowless {dll_path} must not import GPU/DComp DLLs: {forbidden}")


def build_win_remote(root: Path, out_path: Path, *, env: dict[str, str] | None = None,
                     run=run_capture, trace: bool = False) -> Path:
    env_map = dict(os.environ if env is None else env)
    pionc = env_map.get("PIONC") or "pionc"
    dumpbin = env_map.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    out_abs = out_path if out_path.is_absolute() else (root / out_path)
    out_abs.parent.mkdir(parents=True, exist_ok=True)
    pkg_dir = Path(tempfile.mkdtemp(prefix=".remote_win.", dir=str(root / "ui" / "packages")))
    try:
        stage_remote_package(root, pkg_dir, trace=trace)
        cmd = [pionc, "build", "--no-main", "--emit-cdylib",
               os.path.relpath(out_abs, root), os.path.relpath(pkg_dir, root)]
        proc = run(cmd, cwd=str(root), env=env_map)
        if proc.stdout:
            sys.stdout.write(proc.stdout)
        if proc.returncode != 0:
            raise RuntimeError(f"zan_remote.dll build failed (rc={proc.returncode})")
    finally:
        shutil.rmtree(pkg_dir, ignore_errors=True)
    verify_remote_dll(out_abs, dumpbin=dumpbin, run=run)
    print(f"{out_path} ({out_abs.stat().st_size} bytes, exports=zan_remote_v1, gpu_imports=0)", flush=True)
    return out_abs


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", default="ui/out/zan_remote.dll", help="Output DLL path")
    parser.add_argument("--trace", action="store_true", help="Compile with -DZAN_TEST_ACTION_TRACE")
    args = parser.parse_args(argv)
    build_win_remote(REPO_ROOT, Path(args.out), trace=args.trace)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
