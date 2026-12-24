#!/usr/bin/env python3
"""Run Windows native UI Pion/embed lane and offline C++/Python test lane concurrently."""

from __future__ import annotations

from collections.abc import Callable, Mapping, Sequence
import argparse
import concurrent.futures
import os
import subprocess
import sys
import tempfile
import time
import traceback

from cpp_host_harness import CAS_DIR_ENV, cas_build, run_capture

DEFAULT_CDB_PATH = r"C:\Program Files (x86)\Windows Kits\10\Debuggers\x64\cdb.exe"
DUMPBIN_TOKENS = ("entry point", "subsystem", "characteristics")
# Official opt-out variables for Visual Studio / .NET / vcpkg telemetry so background uploaders
# (such as vctip.exe) are less likely to spawn; temp-file output capture below eliminates the
# PIPE EOF deadlock even if a toolchain grandchild still outlives its parent.
DEFAULT_TELEMETRY_OPTOUT_ENV = {
    "VSCMD_SKIP_SENDTELEMETRY": "1",
    "DOTNET_CLI_TELEMETRY_OPTOUT": "1",
    "VCPKG_DISABLE_METRICS": "1",
}


def _configure_utf8_streams() -> None:
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def _normalize_exit_code(rc: int) -> int:
    if rc == 0:
        return 0
    if 1 <= rc <= 255:
        return rc
    return 1


def _clean_env(base_env: Mapping[str, str], *, set_vars: Mapping[str, str] | None = None,
               unset_vars: Sequence[str] = ()) -> dict[str, str]:
    env = dict(base_env)
    for key, val in DEFAULT_TELEMETRY_OPTOUT_ENV.items():
        env.setdefault(key, val)
    for key in unset_vars:
        env.pop(key, None)
    if set_vars:
        env.update(set_vars)
    return env


def _run_step(cmd: Sequence[str], *, env: Mapping[str, str], cwd: str | None = None) -> tuple[int, str]:
    proc = run_capture(
        list(cmd),
        cwd=cwd,
        env=dict(env),
        prefix="zan_win_ci_out_",
        runner=subprocess.run,
    )
    return proc.returncode, proc.stdout or ""


_DRM_CAPS_PAGE = """<!doctype html><meta charset=utf-8><title>Zan %s</title>
<style>body{margin:0;font:16px sans-serif}div,a,input{position:absolute;left:0;width:100%%;box-sizing:border-box}</style>
<input id=i style="top:0;height:120px" autofocus>
<a id=n href="/b.html" target="_blank" style="top:200px;height:200px;background:#cde">new tab</a>
<div id=s style="top:440px;height:160px;background:#edc">sound</div>
<script>
var say=function(t){try{invarHost.post(t)}catch(e){}};
var ctx=null,osc=null;
function zanAudio(on){try{
  if(on){ctx=ctx||new AudioContext();osc=ctx.createOscillator();var g=ctx.createGain();g.gain.value=0.05;
    osc.connect(g);g.connect(ctx.destination);osc.start();ctx.resume().then(function(){say('audio on '+ctx.state)},function(e){say('audio refused '+e)});
    say('audio asked '+ctx.state)}
  else{if(osc){osc.stop();osc=null}if(ctx){ctx.close();ctx=null}say('audio off')}
}catch(e){say('audio error '+e)}}
document.getElementById('s').addEventListener('click',function(){zanAudio(1)});
addEventListener('keydown',function(e){say('key '+e.key+' ctrl='+e.ctrlKey+' alt='+e.altKey+' shift='+e.shiftKey);
  if(e.key==='f'&&!e.ctrlKey&&!e.altKey){document.documentElement.requestFullscreen().then(function(){say('fullscreen ok')},function(x){say('fullscreen refused '+x)})}});
function zanSize(){say('size '+innerWidth+'x'+innerHeight+' dpr='+devicePixelRatio+' visible='+document.visibilityState)}
document.getElementById('i').addEventListener('input',function(e){var d=e.data||'';say('typed U+'+(d?d.codePointAt(0).toString(16):'none'))});
document.cookie='zan_page=1; path=/';
document.getElementById('i').focus();
</script>"""


_DRM_CAPS_SHOW_ONLY_RUNS = 3


def _drm_caps_round(smoke_exec: str, dll_rel: str, env: Mapping[str, str], cwd: str | None,
                    show_only: bool = False) -> str:
    """SPIKE: serves the probe's pages on 127.0.0.1:18459 and runs `--drm-caps` under a hard limit."""
    import http.server
    import threading

    class Pages(http.server.BaseHTTPRequestHandler):
        def do_GET(self):  # noqa: N802
            name = self.path.split("?")[0].strip("/").removesuffix(".html")
            title = {"a": "A", "b": "B", "slow": "Slow"}.get(name)
            if title is None:
                self.send_error(404)
                return
            if name == "slow":
                time.sleep(3)
            body = (_DRM_CAPS_PAGE % title).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *_args):
            pass

    out_path = os.path.join(tempfile.gettempdir(), "zan_drm_caps_out.txt")
    try:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 18459), Pages)
    except OSError as err:
        return f"DRM_CAPS server could not start: {err}\n"
    threading.Thread(target=server.serve_forever, daemon=True).start()
    caps_env = dict(env)
    # (sound may start without a press, so that the runner's own input is not what the sound check hangs on)
    caps_env["WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS"] = "--autoplay-policy=no-user-gesture-required"
    if show_only:
        caps_env["ZAN_CAPS_SHOW_ONLY"] = "1"
    note = ""
    try:
        with open(out_path, "wb") as sink:
            proc = subprocess.Popen([smoke_exec, dll_rel, "--drm-caps"], stdout=sink, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL, env=caps_env, cwd=cwd)
            try:
                rc = proc.wait(timeout=240)
                note = f"smoke_drm_caps RC={rc}\n"
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=20)
                note = "smoke_drm_caps TIMEOUT after 240s (ended by its exact process)\n"
    finally:
        server.shutdown()
        server.server_close()
    with open(out_path, "rb") as got:
        text = got.read().decode("utf-8", "replace")
    print(text + note, flush=True)
    return text + note


def _filter_dumpbin_headers(text: str) -> str:
    return "".join(
        line for line in text.splitlines(keepends=True)
        if any(tok in line.lower() for tok in DUMPBIN_TOKENS)
    )


def _timed_step(timings: list[str], label: str, cmd: Sequence[str], *, env: Mapping[str, str],
                cwd: str | None = None) -> tuple[int, str]:
    started = time.monotonic()
    try:
        return _run_step(cmd, env=env, cwd=cwd)
    finally:
        timings.append(f"{label} {time.monotonic() - started:.1f}s")


def run_lane_a(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    on_pion_done: Callable[[], None] | None = None,
) -> tuple[int, str, float]:
    """Serial Pion steps (single PION_CACHE_DIR writer), then GPU builds alongside Win32 smoke, ending with one
    LANE_A_STEPS line that says how long each step it ran took. Invokes `on_pion_done` once all Pion steps finish
    so `prebuild_updater` can overlap with the non-Pion Win32 embed smoke tail."""
    timings: list[str] = []
    rc, out, secs = _run_lane_a(base_env, timings, cwd=cwd, python_exe=python_exe, on_pion_done=on_pion_done)
    if timings:
        out += ("" if not out or out.endswith("\n") else "\n") + "LANE_A_STEPS: " + ", ".join(timings) + "\n"
    return rc, out, secs


def _run_lane_a(
    base_env: Mapping[str, str],
    timings: list[str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    on_pion_done: Callable[[], None] | None = None,
) -> tuple[int, str, float]:
    started = time.monotonic()
    chunks: list[str] = []
    pionc = base_env["PIONC"]
    cc = base_env["CC"]
    dumpbin = base_env.get("ZAN_WIN_DUMPBIN") or "dumpbin"
    cdb_path = base_env.get("ZAN_WIN_CDB_PATH") or DEFAULT_CDB_PATH
    browser_changed = base_env.get("ZAN_BROWSER_CHANGED", "").strip().lower() == "true"

    work_root = cwd or os.getcwd()
    out_dir = os.path.join(work_root, "ui", "out")
    os.makedirs(out_dir, exist_ok=True)
    dll_rel = os.path.join("ui", "out", "zan_invar_shell.dll")
    dll_abs = os.path.join(work_root, dll_rel)
    smoke_rel = os.path.join("ui", "out", "win_embed_smoke.exe")
    corners_rel = os.path.join("ui", "out", "corners")

    clean_env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )

    # 1. shell_ui Pion tests
    shell_ui_cmd = [pionc, "test", "ui/packages/shell_ui"]
    if base_env.get("ZAN_REACH_DIR"):
        shell_ui_cmd = [python_exe, "ui/scripts/pion_reach_cache.py", pionc, "shell_ui"]
    rc, out = _timed_step(timings, "shell_ui", shell_ui_cmd, env=clean_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 2. zan_shell Pion tests (with PION_CAS_TRACE=1 to stderr, plus runtime inventory when browser cases are due)
    inventory = base_env.get("INVENTORY", "")
    zan_shell_set = {"PION_CAS_TRACE": "1"}
    if browser_changed:
        if not inventory:
            runner_temp = base_env.get("RUNNER_TEMP", "")
            run_id = base_env.get("GITHUB_RUN_ID", "")
            run_attempt = base_env.get("GITHUB_RUN_ATTEMPT", "")
            if not (runner_temp and run_id and run_attempt):
                chunks.append("ERROR: INVENTORY (or RUNNER_TEMP/GITHUB_RUN_ID/GITHUB_RUN_ATTEMPT) is required when ZAN_BROWSER_CHANGED=true\n")
                return 1, "".join(chunks), time.monotonic() - started
            inventory = os.path.join(runner_temp, f"zan-inventory-{run_id}-{run_attempt}.tsv")
        if os.path.exists(inventory):
            chunks.append(f"ERROR: runtime inventory path already exists: {inventory}\n")
            return 1, "".join(chunks), time.monotonic() - started
        zan_shell_set["ZAN_RUNTIME_INVENTORY_OUT"] = inventory
    zan_shell_env = _clean_env(clean_env, set_vars=zan_shell_set)

    zan_shell_cmd = [pionc, "test", "ui/packages/zan_shell"]
    if base_env.get("ZAN_REACH_DIR"):
        zan_shell_cmd = [python_exe, "ui/scripts/pion_reach_cache.py", pionc, "zan_shell"]
    rc, out = _timed_step(timings, "zan_shell", zan_shell_cmd, env=zan_shell_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 3. Build zan_invar_shell.dll and report size
    rc, out = _timed_step(
        timings, "dll",
        [pionc, "build", "--no-main", "--emit-cdylib", dll_rel, "ui/packages/zan_shell"],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started
    if os.path.isfile(dll_abs):
        chunks.append(f"{dll_rel}: {os.path.getsize(dll_abs)} bytes\n")

    # 4. Build trace DLL when browser cases are due
    if browser_changed:
        rc, out = _timed_step(
            timings, "build_trace",
            [python_exe, "-B", "ui/scripts/real_browser/build_trace.py", "--inventory", inventory],
            env=clean_env,
            cwd=cwd,
        )
        chunks.append(out)
        if rc != 0:
            return rc, "".join(chunks), time.monotonic() - started

    # 4b. Build Windows windowless remote UI producer DLL (writes PION_CACHE_DIR; must finish before on_pion_done)
    remote_dll_rel = os.path.join("ui", "out", "zan_remote.dll")
    rc, out = _timed_step(
        timings, "remote_dll",
        [python_exe, "-B", "ui/scripts/build-win-remote.py", "--out", remote_dll_rel],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 4c. Resolve pion-native gpu/native once via `pionc fetch --locked --json` before releasing PION_CACHE_DIR.
    rc, out = _timed_step(
        timings, "gpu_native_fetch",
        [python_exe, "-B", "ui/scripts/build-win-gpu.py", "--resolve-gpu-native-dir"],
        env=clean_env,
        cwd=cwd,
    )
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started
    gpu_native_dir = next((ln.strip() for ln in reversed(out.splitlines()) if ln.strip()), "")
    if not gpu_native_dir:
        chunks.append("gpu_native_fetch returned empty path\n")
        return 1, "".join(chunks), time.monotonic() - started

    # All PION_CACHE_DIR writers in Lane A are now done; release prebuild_updater to overlap with win_embed_smoke.
    if on_pion_done is not None:
        on_pion_done()

    # 5. Compile win_embed_smoke.exe with exact original flags (reuse ZAN_CPP_CAS_DIR when configured)
    smoke_cmd = [
        cc,
        "-O2",
        "-Iengine/overlay/chrome/browser/ui/zan",
        "ui/scripts/win_embed_smoke.c",
        "-lgdi32",
        "-luser32",
        "-ladvapi32",
        "-lole32",
        "-loleaut32",
        "-luuid",
        "-Wl,/STACK:16777216",
        "-o",
        smoke_rel,
    ]
    if base_env.get(CAS_DIR_ENV) and os.environ.get(CAS_DIR_ENV) == base_env.get(CAS_DIR_ENV):
        smoke_started = time.monotonic()
        rc, out, _ = cas_build(
            smoke_cmd,
            os.path.join(work_root, smoke_rel),
            work=cwd,
            run=lambda cmd: _run_step(cmd, env=clean_env, cwd=cwd),
        )
        timings.append(f"win_embed_smoke.c {time.monotonic() - smoke_started:.1f}s")
    else:
        rc, out = _timed_step(timings, "win_embed_smoke.c", smoke_cmd, env=clean_env, cwd=cwd)
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    # 6. Inspect DLL headers
    rc, out = _timed_step(timings, "dumpbin", [dumpbin, "/headers", dll_rel], env=clean_env, cwd=cwd)
    filtered = _filter_dumpbin_headers(out)
    if filtered:
        chunks.append(filtered)
    if rc != 0:
        if not filtered and out:
            chunks.append(out)
        return rc, "".join(chunks), time.monotonic() - started

    # Only compile during smoke. WARP loads all three DLLs and must run alone.
    gpu_dll_rel = os.path.join("ui", "out", "zan_invar_gpu.dll")
    gpu_test_dll_rel = os.path.join("ui", "out", "zan_invar_gpu_test.dll")
    remote_test_rel = os.path.join("ui", "out", "remote_win_gpu_test.exe")

    def run_smoke(chunks: list[str], timings: list[str]) -> int:
        smoke_exec = os.path.join(work_root, smoke_rel)
        env_r1 = _clean_env(clean_env, set_vars={"INVAR_NO_DCOMP": "1"}, unset_vars=("INVAR_ALLOW_OPAQUE_CLEAR",))
        rc, out = _timed_step(timings, "smoke_r1", [smoke_exec, dll_rel, "--expect-clear-fail"], env=env_r1, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        env_r2 = _clean_env(clean_env, unset_vars=("INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"))
        rc, out = _timed_step(timings, "smoke_r2", [smoke_exec, dll_rel, "--sidebar-corners", corners_rel], env=env_r2, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        # SPIKE (never merged): Invar's system web view in an embedded surface. Its findings are read from the log.
        # SPIKE (never merged): the container as the Mixed DRM Tab would open it, on pages of this test's own.
        for run in range(_DRM_CAPS_SHOW_ONLY_RUNS):
            chunks.append(f"DRM_CAPS show_only process={run}\n")
            chunks.append(_drm_caps_round(smoke_exec, dll_rel, env_r2, cwd, show_only=True))
        if _DRM_CAPS_SHOW_ONLY_RUNS:
            return 1
        chunks.append(_drm_caps_round(smoke_exec, dll_rel, env_r2, cwd))
        for mode in ("--drm-probe", "--drm-probe-kept"):
            rc, out = _run_step([smoke_exec, dll_rel, mode], env=env_r2, cwd=cwd)
            chunks.append(out)
            chunks.append(f"smoke_drm_probe {mode} RC={rc}\n")
            if rc != 0 and os.path.isfile(cdb_path):
                _, cdb_out = _run_step(
                    [cdb_path, "-g", "-c", ".lastevent; .exr -1; r; kp 60; lm; q", smoke_exec, dll_rel, mode],
                    env=env_r2, cwd=cwd,
                )
                chunks.append(f"DRM_PROBE_CDB {mode} BEGIN\n{cdb_out}\nDRM_PROBE_CDB {mode} END\n")

        env_r3 = _clean_env(clean_env, set_vars={"INVAR_ALLOW_OPAQUE_CLEAR": "1"}, unset_vars=("INVAR_NO_DCOMP",))
        rc, out = _timed_step(timings, "smoke_r3", [smoke_exec, dll_rel], env=env_r3, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            chunks.append(f"win_embed_smoke failed with RC={rc}\n")
            if os.path.isfile(cdb_path):
                try:
                    _, cdb_out = _timed_step(
                        timings, "cdb",
                        [cdb_path, "-g", "-c", "r; .exr -1; kp; q", smoke_exec, dll_rel],
                        env=env_r3,
                        cwd=cwd,
                    )
                    if cdb_out:
                        chunks.append(cdb_out)
                except Exception:
                    # A diagnostic launch failure must not replace the smoke exit code.
                    chunks.append(traceback.format_exc())
        return rc

    def build_gpu(chunks: list[str], timings: list[str]) -> int:
        rc, out = _timed_step(
            timings, "gpu_dlls",
            [
                python_exe, "-B", "ui/scripts/build-win-gpu.py",
                "--gpu-native-dir", gpu_native_dir,
                "--prod-out", gpu_dll_rel,
                "--test-out", gpu_test_dll_rel,
            ],
            env=clean_env,
            cwd=cwd,
        )
        chunks.append(out)
        if rc != 0:
            return rc

        iv_wire_obj_rel = os.path.join("ui", "out", "remote_win_gpu_iv_wire.o")
        iv_wire_cmd = [
            cc,
            "-O2",
            "-c",
            "-Iui/deps/invar/packages/host/wire",
            "ui/deps/invar/packages/host/wire/iv_wire.c",
            "-o",
            iv_wire_obj_rel,
        ]
        rc, out = _timed_step(timings, "iv_wire.c", iv_wire_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        remote_ops_obj_rel = os.path.join("ui", "out", "remote_win_gpu_remote_ops.o")
        remote_ops_cmd = [
            cc,
            "-O2",
            "-c",
            "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote",
            "-Iui/deps/invar/packages/host_remote/native",
            "ui/deps/invar/packages/host_remote/native/remote_ops.c",
            "-o",
            remote_ops_obj_rel,
        ]
        rc, out = _timed_step(timings, "remote_ops.c", remote_ops_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        # Split compile (-c) from link so cpp_host_harness.cas_build caches the TU instead of bypassing on .o inputs.
        cxx = base_env.get("CXX") or cc
        remote_test_obj_rel = os.path.join("ui", "out", "remote_win_gpu_test.o")
        remote_test_obj_abs = os.path.join(work_root, remote_test_obj_rel)
        remote_test_compile_cmd = [
            cxx,
            "-std=c++20",
            "-O2",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Iengine/overlay/gpu/ipc/service/zan",
            "-Iengine/overlay/chrome/browser/ui/zan",
            "-Iui/native",
            "-Iui/deps/invar/packages/host/wire",
            "-Iui/deps/invar/packages/host/remote",
            "-Iui/deps/invar/packages/host_remote/native",
            "-c",
            "ui/scripts/remote_win_gpu_test.cpp",
            "-o",
            remote_test_obj_abs,
        ]
        if base_env.get(CAS_DIR_ENV) and os.environ.get(CAS_DIR_ENV) == base_env.get(CAS_DIR_ENV):
            rt_started = time.monotonic()
            rc, out, kind = cas_build(
                remote_test_compile_cmd,
                remote_test_obj_abs,
                work=cwd,
                run=lambda cmd: _run_step(cmd, env=clean_env, cwd=cwd),
            )
            chunks.append(f"remote_win_gpu_test.cpp cas={kind}\n")
            timings.append(f"remote_win_gpu_test.cpp {time.monotonic() - rt_started:.1f}s")
        else:
            rc, out = _timed_step(timings, "remote_win_gpu_test.cpp", remote_test_compile_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        if rc != 0:
            return rc

        remote_test_link_cmd = [
            cxx,
            remote_test_obj_rel,
            iv_wire_obj_rel,
            remote_ops_obj_rel,
            "-ld3d11",
            "-ldxgi",
            "-lole32",
            "-o",
            remote_test_rel,
        ]
        rc, out = _timed_step(timings, "remote_win_gpu_test.link", remote_test_link_cmd, env=clean_env, cwd=cwd)
        chunks.append(out)
        return rc

    # Each side owns its output until both finish. Keep partial logs on launch errors.
    def capture(step: Callable[[list[str], list[str]], int]) -> tuple[int, str, list[str], float]:
        output: list[str] = []
        steps: list[str] = []
        begin = time.monotonic()
        try:
            code = step(output, steps)
        except Exception:
            output.append(traceback.format_exc())
            code = 1
        return code, "".join(output), steps, time.monotonic() - begin

    parallel_start = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=1) as worker:
        build = worker.submit(capture, build_gpu)
        smoke_rc, smoke_out, smoke_steps, smoke_secs = capture(run_smoke)
        gpu_rc, gpu_out, gpu_steps, gpu_secs = build.result()
    parallel_secs = time.monotonic() - parallel_start
    chunks.append(smoke_out)
    if smoke_out and not smoke_out.endswith("\n"):
        chunks.append("\n")
    chunks.append(gpu_out)
    timings.extend(smoke_steps)
    timings.extend(gpu_steps)
    timings.extend((f"smoke {smoke_secs:.1f}s", f"gpu_build {gpu_secs:.1f}s", f"parallel_wall {parallel_secs:.1f}s"))
    # Preserve the original failure priority even when the compiler finishes first.
    if smoke_rc or gpu_rc:
        chunks.append(f"\nsmoke rc={smoke_rc}, gpu_build rc={gpu_rc}\n")
        return smoke_rc or gpu_rc, "".join(chunks), time.monotonic() - started

    # Cross-DLL WARP E2E + IV_DEVICE_LOST + COM refcount gate.
    remote_test_exec = os.path.join(work_root, remote_test_rel)
    try:
        rc, out = _timed_step(
            timings, "remote_win_gpu_test",
            [remote_test_exec, remote_dll_rel, gpu_dll_rel, gpu_test_dll_rel],
            env=clean_env,
            cwd=cwd,
        )
    except OSError:
        rc, out = 1, traceback.format_exc()
    chunks.append(out)
    if rc != 0:
        return rc, "".join(chunks), time.monotonic() - started

    return 0, "".join(chunks), time.monotonic() - started


def run_lane_b(
    base_env: Mapping[str, str],
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
    boost_file: str = "",
    updater_bin: str = "",
    updater_ready_file: str = "",
) -> tuple[int, str, float]:
    """Offline Windows C++20 and Python test harness lane."""
    started = time.monotonic()
    set_vars = {
        "ZAN_WIN_TEST_WORKERS": base_env.get("ZAN_WIN_TEST_WORKERS") or "2",
        "PYTHONUTF8": "1",
    }
    if updater_bin:
        set_vars["ZAN_PREBUILT_UPDATER_BIN"] = updater_bin
    if updater_ready_file:
        set_vars["ZAN_PREBUILT_UPDATER_READY_FILE"] = updater_ready_file
    if boost_file:
        set_vars["ZAN_WIN_TEST_BOOST_FILE"] = boost_file
        set_vars["ZAN_WIN_TEST_BOOST_WORKERS"] = base_env.get("ZAN_WIN_TEST_BOOST_WORKERS") or "4"
    lane_b_env = _clean_env(
        base_env,
        set_vars=set_vars,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    script = base_env.get("ZAN_WIN_TESTS_SCRIPT") or "ui/scripts/run_win_tests.py"
    args = ["--windows-only"] if base_env.get("ZAN_WIN_ONLY") == "1" else []
    rc, out = _run_step([python_exe, script, *args], env=lane_b_env, cwd=cwd)
    return rc, out, time.monotonic() - started


def prebuild_updater(
    base_env: Mapping[str, str],
    out_dir: str,
    *,
    cwd: str | None = None,
) -> tuple[int, str, float, str]:
    """Build zan-updater once, ahead of Lane A on the same thread, so only one pionc writes PION_CACHE_DIR at a time
    and updater_wire_parity_test.py (Lane B) runs the binary instead of building it beside Lane A."""
    started = time.monotonic()
    pionc = base_env.get("PIONC")
    if not pionc:
        return 0, "", 0.0, ""
    updater_bin = os.path.join(out_dir, "zan-updater.exe" if os.name == "nt" else "zan-updater")
    env = _clean_env(
        base_env,
        unset_vars=("ZAN_RUNTIME_INVENTORY_OUT", "INVAR_NO_DCOMP", "INVAR_ALLOW_OPAQUE_CLEAR"),
    )
    rc, out = _run_step([pionc, "build", "--locked", "updater/pion/updater", "-o", updater_bin], env=env, cwd=cwd)
    return rc, out, time.monotonic() - started, updater_bin


def _write_ready_file(path: str, ok: bool) -> None:
    """Atomically publish the prebuild outcome ("ok" or "fail") that Lane B waits on before updater_wire_parity_test.py."""
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write("ok\n" if ok else "fail\n")
    os.replace(tmp, path)


def _print_block(title: str, out: str) -> None:
    print(title, flush=True)
    if out:
        print(out, end="" if out.endswith("\n") else "\n", flush=True)


def run_win_ci(
    base_env: Mapping[str, str] | None = None,
    *,
    cwd: str | None = None,
    python_exe: str = sys.executable,
) -> int:
    _configure_utf8_streams()
    env = dict(os.environ if base_env is None else base_env)
    started = time.monotonic()
    with tempfile.TemporaryDirectory(prefix="zan_win_ci_boost_") as boost_dir:
        boost_file = os.path.join(boost_dir, "lane_a_done")
        updater_bin = ""
        updater_ready_file = ""
        if env.get("PIONC"):
            updater_bin = os.path.join(boost_dir, "zan-updater.exe" if os.name == "nt" else "zan-updater")
            updater_ready_file = os.path.join(boost_dir, "updater_ready")
        prebuild: dict[str, object] = {"rc": 0, "secs": 0.0, "out": "", "started": False}
        prebuild_fut_box: list[concurrent.futures.Future[None]] = []

        # Lane A runs its Pion steps (shell_ui, zan_shell, dll, optional build_trace) first, then launches
        # prebuild_updater in parallel with Lane A's non-Pion Win32 embed smoke tail (~10s). Only one pionc
        # ever writes PION_CACHE_DIR at a time, while prebuild_updater overlaps with win_embed_smoke instead of
        # blocking Lane A's start. updater_ready_file is always written so Lane B never waits forever.
        with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
            def _run_prebuild_job() -> None:
                rc_u = 1
                try:
                    rc_u, out_u, secs_u, _ = prebuild_updater(env, boost_dir, cwd=cwd)
                    prebuild.update(rc=rc_u, secs=secs_u, out=out_u)
                finally:
                    if updater_ready_file:
                        try:
                            _write_ready_file(updater_ready_file, rc_u == 0)
                        except OSError as exc:
                            print(f"WARNING: could not write {updater_ready_file}: {exc}", flush=True)

            def _signal_boost() -> None:
                if not os.path.exists(boost_file):
                    try:
                        with open(boost_file, "wb"):
                            pass
                    except OSError:
                        pass

            def _start_prebuild() -> None:
                # Pion steps are done; boost Lane B (2->4) while win_embed_smoke runs its DWM/WARP tail.
                _signal_boost()
                if updater_bin and not prebuild["started"]:
                    prebuild["started"] = True
                    prebuild_fut_box.append(pool.submit(_run_prebuild_job))

            def run_lane_a_then_prebuild() -> tuple[int, str, float]:
                try:
                    lane_a_res = run_lane_a(env, cwd=cwd, python_exe=python_exe, on_pion_done=_start_prebuild)
                    if prebuild_fut_box:
                        prebuild_fut_box[0].result()
                    elif updater_ready_file:
                        # Lane A failed before Pion steps finished; unblock Lane B's deferred updater parity test.
                        try:
                            _write_ready_file(updater_ready_file, False)
                        except OSError as exc:
                            print(f"WARNING: could not write {updater_ready_file}: {exc}", flush=True)
                    return lane_a_res
                finally:
                    if updater_ready_file and not os.path.exists(updater_ready_file):
                        try:
                            _write_ready_file(updater_ready_file, False)
                        except OSError:
                            pass
                    _signal_boost()

            fut_a = pool.submit(run_lane_a_then_prebuild)
            fut_b = pool.submit(
                run_lane_b, env, cwd=cwd, python_exe=python_exe, boost_file=boost_file, updater_bin=updater_bin,
                updater_ready_file=updater_ready_file,
            )
            rc_a, out_a, secs_a = fut_a.result()
            rc_b, out_b, secs_b = fut_b.result()
    total = time.monotonic() - started
    rc_u = int(prebuild["rc"])
    secs_u = float(prebuild["secs"])
    out_u = str(prebuild["out"])

    if prebuild["started"]:
        _print_block(f"=== Prebuild zan-updater (rc={rc_u}, {secs_u:.1f}s) ===", out_u)
    _print_block(f"=== Lane A: Pion tests, zan_invar_shell.dll & Win32 embed smoke (rc={rc_a}, {secs_a:.1f}s) ===", out_a)
    _print_block(f"=== Lane B: Offline C++20 & Python tests (rc={rc_b}, {secs_b:.1f}s) ===", out_b)
    print(
        f"WIN_CI_LANES: prebuild updater {secs_u:.1f}s (rc={rc_u}), Lane A {secs_a:.1f}s (rc={rc_a}), "
        f"Lane B {secs_b:.1f}s (rc={rc_b}), total {total:.1f}s",
        flush=True,
    )
    if rc_a != 0:
        return _normalize_exit_code(rc_a)
    if rc_u != 0:
        return _normalize_exit_code(rc_u)
    if rc_b != 0:
        return _normalize_exit_code(rc_b)
    return 0


def main() -> int:
    _configure_utf8_streams()
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--windows-only", action="store_true")
    args = parser.parse_args()
    return run_win_ci(dict(os.environ, ZAN_WIN_ONLY="1" if args.windows_only else "0"))


if __name__ == "__main__":
    raise SystemExit(main())
