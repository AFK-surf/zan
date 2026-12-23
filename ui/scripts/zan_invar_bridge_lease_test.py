#!/usr/bin/env python3
"""Builds and runs zan_invar_bridge_lease_probe.c (zan_invar_bridge.c as it is,
its Pion and Invar calls stubbed; Mock host): the Peek rail lease the bridge
hands Pion at attach and what an attach keeps of an id's last host."""

import os
import platform
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from cpp_host_harness import cas_build, cas_check_call, run_capture

ROOT = Path(__file__).resolve().parents[2]
BRIDGE = "ui/packages/zan_shell/src/zan_invar_bridge.c"
PROBE = "ui/scripts/zan_invar_bridge_lease_probe.c"

# An IR symbol, bare or quoted with an asm-label \01 (and Mach-O _) prefix.
_SYM = r'@(?:"(?:\\01_?)?((?:mb_render|mb_embed|zan_pion)_\w+)"|((?:mb_render|mb_embed|zan_pion)_\w+))'
# What the link must resolve elsewhere: a declared function or an external
# global (a data symbol or function pointer the bridge reads).
_TARGET_UNDEFINED_RE = re.compile(
    rf"^(?:declare\b[^@\n]*{_SYM}\(|{_SYM} = (?:external|extern_weak)\b)", re.M)
_TARGET_DEFINED_RE = re.compile(
    rf"^(?:define\b[^@\n]*{_SYM}\(|{_SYM} = (?!external\b|extern_weak\b))", re.M)


def _ir_syms(regex, ir: str) -> set:
    return {next(g for g in m if g) for m in regex.findall(ir)}
# Also checked with each of these set: the probe-relevant macro a real build
# sets (build-mac-remote.sh). ZAN_REMOTE builds never compile the probe.
_EXTRA_MACROS = ("ZAN_TEST_ACTION_TRACE",)
# Win32 is checked on the real x86_64-pc-windows-msvc target (_M_X64, LLP64:
# 4-byte long, no __LP64__) with -ffreestanding: clang's own freestanding
# headers plus just enough of the CRT and windows.h / d3d11.h / dxgi.h / imm.h
# for the bridge's and probe's _WIN32 branches. A use the shim lacks fails the
# compile: extend the shim then.
_WIN32_TARGET = ["-target", "x86_64-pc-windows-msvc", "-ffreestanding"]
_WIN32_SHIM = {
    "stdio.h": """#pragma once
#include <stddef.h>
typedef struct FILE FILE;
int printf(const char*, ...); int fprintf(FILE*, const char*, ...);
int snprintf(char*, size_t, const char*, ...);
FILE* fopen(const char*, const char*); int fclose(FILE*);
""",
    "stdlib.h": """#pragma once
#include <stddef.h>
void* malloc(size_t); void free(void*); char* getenv(const char*);
""",
    "string.h": """#pragma once
#include <stddef.h>
void* memset(void*, int, size_t); void* memcpy(void*, const void*, size_t);
size_t strlen(const char*); int strcmp(const char*, const char*);
""",
    "math.h": """#pragma once
#define NAN __builtin_nanf("")
#define isfinite(x) __builtin_isfinite(x)
""",
    "windows.h": """#pragma once
typedef int BOOL; typedef unsigned long DWORD; typedef long LONG; typedef long HRESULT;
typedef unsigned int UINT; typedef void* LPVOID; typedef void* HINSTANCE;
typedef void* HWND; typedef void* HIMC; typedef unsigned short WCHAR;
#define WINAPI __stdcall
#define TRUE 1
#define FALSE 0
#define DLL_PROCESS_ATTACH 1
#define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#define NI_COMPOSITIONSTR 0x15
#define CPS_CANCEL 0x4
#define DXGI_ADAPTER_FLAG_SOFTWARE 2
typedef struct GUID { unsigned long Data1; unsigned short Data2, Data3; unsigned char Data4[8]; } GUID;
typedef struct LUID { DWORD LowPart; LONG HighPart; } LUID;
typedef struct DXGI_ADAPTER_DESC1 { WCHAR Description[128]; LUID AdapterLuid; UINT Flags; } DXGI_ADAPTER_DESC1;
typedef struct ID3D11Device ID3D11Device; typedef struct IDXGIDevice IDXGIDevice;
typedef struct IDXGIAdapter IDXGIAdapter; typedef struct IDXGIAdapter1 IDXGIAdapter1;
struct ID3D11DeviceVtbl { HRESULT (*QueryInterface)(ID3D11Device*, const GUID*, void**); UINT (*Release)(ID3D11Device*); };
struct ID3D11Device { const struct ID3D11DeviceVtbl* lpVtbl; };
struct IDXGIDeviceVtbl { HRESULT (*GetAdapter)(IDXGIDevice*, IDXGIAdapter**); UINT (*Release)(IDXGIDevice*); };
struct IDXGIDevice { const struct IDXGIDeviceVtbl* lpVtbl; };
struct IDXGIAdapterVtbl { HRESULT (*QueryInterface)(IDXGIAdapter*, const GUID*, void**); UINT (*Release)(IDXGIAdapter*); };
struct IDXGIAdapter { const struct IDXGIAdapterVtbl* lpVtbl; };
struct IDXGIAdapter1Vtbl { HRESULT (*GetDesc1)(IDXGIAdapter1*, DXGI_ADAPTER_DESC1*); UINT (*Release)(IDXGIAdapter1*); };
struct IDXGIAdapter1 { const struct IDXGIAdapter1Vtbl* lpVtbl; };
BOOL WINAPI DisableThreadLibraryCalls(HINSTANCE); HWND WINAPI GetFocus(void);
HIMC WINAPI ImmGetContext(HWND); BOOL WINAPI ImmReleaseContext(HWND, HIMC);
BOOL WINAPI ImmNotifyIME(HIMC, DWORD, DWORD, DWORD);
void WINAPI OutputDebugStringA(const char*);
""",
    "intrin.h": "#pragma once\nvoid __debugbreak(void);\n",
    "d3d11.h": "#include <windows.h>\n",
    "dxgi.h": "#include <windows.h>\n",
    "imm.h": "#include <windows.h>\n",
}


def _ir_cc() -> str:
    cc = os.environ.get("CC", "clang")
    return cc if "clang" in os.path.basename(cc) else "clang"


def parity_targets(td: str) -> list:
    """(name, flags) per target checked: the host's own, plus Win32 on a
    non-Windows host (whose own CI compiles only the host's #if branch).
    A Windows host's UCRT marks getenv/fopen deprecated, which -Werror turns
    fatal: silence it as every other Windows clang build here does."""
    if platform.system() == "Windows":
        return [("windows", ["-D_CRT_SECURE_NO_WARNINGS"])]
    shim = os.path.join(td, "win32-shim")
    os.makedirs(shim, exist_ok=True)
    for h, text in _WIN32_SHIM.items():
        Path(shim, h).write_text(text, encoding="utf-8")
    return [(platform.system().lower(), []), ("win32", [*_WIN32_TARGET, "-I", shim])]


def _compile_ir(probe: Path, includes: list, flags: list, td: str, tag: str, *,
                cas_work: str | None = None):
    out = os.path.join(td, f"{tag}.ll")
    cmd = [_ir_cc(), "-std=c11", "-Wall", "-Wextra", "-Werror", "-S", "-emit-llvm", "-O0",
           *[f"-I{i}" for i in includes], *flags, str(probe), "-o", out]

    def _run_ir(run_cmd):
        proc = run_capture(run_cmd, prefix="zan_bridge_ir_")
        return proc.returncode, proc.stdout

    # Only IR declaration/definition symbols are scanned from `out`, so the
    # source_filename comment inside the .ll file does not affect behavior.
    rc, output, _ = cas_build(cmd, out, work=cas_work or td, run=_run_ir)
    if rc != 0:
        return None, f"{tag} (rc={rc}, hex=0x{rc & 0xFFFFFFFF:08x}): {' '.join(cmd)}\n{output}"
    return Path(out).read_text(encoding="utf-8"), None


def check_bridge_extern_stub_parity(probe: Path, includes: list, td: str,
                                    extras=_EXTRA_MACROS, *, cas_work: str | None = None):
    """Compiles the probe (which #includes the bridge) to LLVM IR with clang
    for each target x {default, each extra macro}: an IR `declare` or
    `= external global` of an mb_render_*/mb_embed_*/zan_pion_* symbol is a
    function or global the bridge references there that no probe defines,
    i.e. the link error that target's
    probe build would hit (LNK2019 on Windows). Returns (missing "SYM (TAG)"
    list, compile errors, stubbed symbols)."""
    jobs = []
    for name, flags in parity_targets(td):
        for extra in ("", *extras):
            tag = name + (f"+{extra}" if extra else "")
            jobs.append((tag, flags + ([f"-D{extra}=1"] if extra else [])))
    # Run sequentially: CI runners (run_win_tests.py / verify-native-ui.sh) already
    # schedule test scripts in parallel; nested ThreadPoolExecutors spawning bursts
    # of clang subprocesses are a suspected contributor to intermittent Windows
    # 0xC0020043 crashes, so eliminate the nested burst and emit stage/rc diagnostics.
    work = cas_work or td
    results = [(tag, *_compile_ir(probe, includes, job_flags, td, tag, cas_work=work)) for tag, job_flags in jobs]
    missing, errors, stubbed = [], [], set()
    for tag, ir, err in results:
        if err:
            errors.append(err)
            continue
        missing += [f"{s} ({tag})" for s in sorted(_ir_syms(_TARGET_UNDEFINED_RE, ir))]
        stubbed |= _ir_syms(_TARGET_DEFINED_RE, ir)
    return missing, errors, stubbed


def self_test_parity_checker(abi_include: Path) -> None:
    """Red/green cases, each a bridge + probe pair compiled for real."""
    bridge = """#include "zan_invar_abi.h"
#if defined(_WIN32)
extern int mb_render_is_software_fallback(void);
extern void (*mb_render_get_cb(void))(int);
extern void mb_embed_one(void), (mb_embed_two)(void);
typedef int mb_render_result_t;
extern mb_render_result_t mb_render_new(void);
extern int (*mb_render_dispatch)(void);
_Static_assert(sizeof(long) == 4 && sizeof(void*) == 8, "Win32 x64 is LLP64");
#endif
extern int mb_render_labeled(void) __asm__("mb_render_labeled");
extern void zan_pion_tick(void);
static const char* k_fake = "void mb_render_fake(void) {}";
int bridge_use(void) {
  zan_pion_tick();
#if defined(_WIN32)
  void (*cb)(int) = mb_render_get_cb();
  (void)cb;
  mb_embed_one();
  mb_embed_two();
  return mb_render_is_software_fallback() + mb_render_new() + mb_render_dispatch() +
         mb_render_labeled() + (k_fake != 0);
#else
  return mb_render_labeled() + (k_fake != 0);
#endif
}
"""
    fallback = "int mb_render_is_software_fallback(void) { return 0; }\n"
    two = "void mb_embed_two(void) {}\n"
    dispatch = "int (*mb_render_dispatch)(void) = 0;\n"
    labeled = ('int mb_render_labeled(void) __asm__("mb_render_labeled");\n'
               "int mb_render_labeled(void) { return 0; }\n")
    green = """#include "zan_invar_abi.h"
#if defined(_WIN32)
typedef int mb_render_result_t;
static void cb_impl(int x) { (void)x; }
void (*mb_render_get_cb(void))(int) { return cb_impl; }
void mb_embed_one(void) {}
""" + two + fallback + dispatch + """mb_render_result_t mb_render_new(void) { return 0; }
#endif
""" + labeled + """#if 0 && 1/0
#endif
void zan_pion_tick(void) {}
#include "bridge.c"
"""
    cases = [
        ("every stub present (#if 0 && 1/0, typedef return, sizeof(long) == 4) passes",
         green, []),
        ("deleted Windows stub fails", green.replace(fallback, ""),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #ifdef __APPLE__ fails",
         green.replace(fallback, "#ifdef __APPLE__\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #if 0 fails",
         green.replace(fallback, "#if 0\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #if _MSC_VER < 1900 fails",
         green.replace(fallback, "#if _MSC_VER < 1900\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #if ZAN_INVAR_CAP_TEXTURE_SURFACE < 2 fails",
         green.replace(fallback, "#if ZAN_INVAR_CAP_TEXTURE_SURFACE < 2\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #ifndef _M_X64 fails",
         green.replace(fallback, "#ifndef _M_X64\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("Windows stub under #ifdef __LP64__ fails",
         green.replace(fallback, "#ifdef __LP64__\n" + fallback + "#endif\n"),
         ["mb_render_is_software_fallback"]),
        ("undefined external function pointer the bridge calls fails",
         green.replace(dispatch, ""), ["mb_render_dispatch"]),
        ("unstubbed asm-labelled (quoted \\01 IR name) function fails",
         green.replace(labeled, ""), ["mb_render_labeled"]),
        ("missing function-pointer-returning stub fails",
         green.replace("void (*mb_render_get_cb(void))(int) { return cb_impl; }\n",
                       "").replace("static void cb_impl(int x) { (void)x; }\n", ""),
         ["mb_render_get_cb"]),
        ("second of extern a(void), (b)(void) unstubbed fails", green.replace(two, ""),
         ["mb_embed_two"]),
        ("stub body inside a string literal fails",
         green.replace(fallback, 'const char* s = "' + fallback.strip() + '";\n'),
         ["mb_render_is_software_fallback"]),
    ]
    with tempfile.TemporaryDirectory() as td:
        shared = os.path.join(td, "shared")
        os.makedirs(shared, exist_ok=True)
        Path(shared, "bridge.c").write_text(bridge, encoding="utf-8")
        results = []
        for idx, (name, probe_src, want) in enumerate(cases):
            d = os.path.join(td, f"case_{idx:02d}")
            os.makedirs(d, exist_ok=True)
            probe = Path(d, "probe.c")
            probe.write_text(probe_src, encoding="utf-8")
            missing, errors, _ = check_bridge_extern_stub_parity(
                probe, [shared, str(abi_include)], d, extras=(), cas_work=td)
            results.append((name, missing, errors, want))
    for name, missing, errors, want in results:
        if errors:
            raise SystemExit(f"parity self-test '{name}': compile failed\n" + "\n".join(errors))
        got = sorted({m.split(" ")[0] for m in missing})
        if got != want:
            raise SystemExit(f"parity self-test '{name}': got {got} {missing}, want {want}")
    print(f"zan_invar_bridge_lease_test: parity self-test passed ({len(cases)} cases)", flush=True)


def main() -> int:
    include = ROOT / "engine/overlay/chrome/browser/ui/zan"
    self_test_parity_checker(include)
    with tempfile.TemporaryDirectory() as td:
        missing, errors, stubbed = check_bridge_extern_stub_parity(ROOT / PROBE, [include], td)
        targets = [name for name, _ in parity_targets(td)]
    if errors:
        print("zan_invar_bridge_lease_test: probe IR compile failed:\n" + "\n".join(errors),
              file=sys.stderr, flush=True)
        return 1
    if missing:
        for sym in missing:
            print(f"zan_invar_bridge_lease_test: {BRIDGE} calls {sym} "
                  f"but {PROBE} has no stub for it there", file=sys.stderr, flush=True)
        print(f"zan_invar_bridge_lease_test: add the matching stubs to {PROBE}, "
              "or that target's probe link fails (LNK2019 on Windows)", file=sys.stderr, flush=True)
        return 1
    print(f"zan_invar_bridge_lease_test: {len(stubbed)} Invar/Pion stubs, no unresolved "
          f"bridge call on {'/'.join(targets)} x default/{'/'.join(_EXTRA_MACROS)}", flush=True)
    cc = os.environ.get("CC", "clang")
    probe = ROOT / PROBE
    flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", f"-I{include}"]
    sys_name = platform.system()
    if sys_name in ("Darwin", "Linux"):
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    if sys_name == "Darwin":
        libs = ["-lobjc"]
    elif sys_name == "Windows":
        libs = ["-luser32", "-lcomctl32", "-limm32"]
    else:
        libs = []
    with tempfile.TemporaryDirectory() as td:
        obj = os.path.join(td, "probe.o")
        out = os.path.join(td, "probe.exe" if sys_name == "Windows" else "probe")
        compile_cmd = [cc, *flags, "-c", str(probe), "-o", obj]
        link_flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"] if sys_name in ("Darwin", "Linux") else []
        link_cmd = [cc, *link_flags, obj, "-o", out, *libs]
        try:
            cas_check_call(compile_cmd, obj, work=td)
        except subprocess.CalledProcessError as exc:
            print(
                f"zan_invar_bridge_lease_test: probe compile failed "
                f"(rc={exc.returncode}, hex=0x{exc.returncode & 0xFFFFFFFF:08x}): {' '.join(compile_cmd)}",
                file=sys.stderr,
                flush=True,
            )
            return 1
        link = run_capture(link_cmd, prefix="zan_bridge_link_")
        if link.returncode != 0:
            print(
                f"zan_invar_bridge_lease_test: probe link failed "
                f"(rc={link.returncode}, hex=0x{link.returncode & 0xFFFFFFFF:08x}): {' '.join(link_cmd)}\n{link.stdout}",
                file=sys.stderr,
                flush=True,
            )
            return 1
        run = run_capture([out], prefix="zan_bridge_probe_")
    print(run.stdout, end="", flush=True)
    if run.returncode != 0 or "ZAN_INVAR_BRIDGE_LEASE_PASS" not in run.stdout:
        print(
            f"zan_invar_bridge_lease_test: probe run failed "
            f"(rc={run.returncode}, hex=0x{run.returncode & 0xFFFFFFFF:08x})",
            file=sys.stderr,
            flush=True,
        )
        return 1
    print("zan_invar_bridge_lease_test: PASS", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
