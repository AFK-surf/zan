#!/usr/bin/env python3
"""Real %ProgramFiles%\\Zan machine-apply E2E for test-win-machine-installer.ps1.

The installed root zan-updater.exe (the E2E build, which trusts the key handed
to it in ZAN_TEST_PINNED_KEY_B64 as test-rel-1) applies signed full and delta
updates while the checks below watch the real install:

  self-replace  T12c: the running root updater replaces itself, 0.4.6 -> 0.4.7 -> 0.4.8
  apply-rows    T16: resume, conflict, receipt and replay rows from an installed 0.4.6
  delta         T17: signed machine deltas 0.4.6 -> 0.4.7 -> 0.4.8
  release-refuses  T5b: the release root updater trusts no test key and runs no unsigned Setup

Usage: python win_machine_e2e.py <check> --tool <zan-release-tool.exe>
Inputs come from the environment test-win-machine-installer.ps1 sets.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import subprocess
import sys
import tempfile
import winreg
from contextlib import contextmanager
from ctypes import wintypes
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread

LAYOUT_LINE = "layout=machine-versioned-v2"
STAGING_MARKER = ".zan-staging"
CONFLICT_EXIT = 17
UNINSTALL_KEY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
PROGRAMS = ("current.json", "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe")


def fail(message: str) -> None:
    raise SystemExit(f"FAIL: {message}")


def known_folder(csidl: int) -> Path:
    buf = ctypes.create_unicode_buffer(wintypes.MAX_PATH)
    if ctypes.windll.shell32.SHGetFolderPathW(None, csidl, None, 0, buf) != 0:
        fail(f"SHGetFolderPathW({csidl:#x})")
    return Path(buf.value)


PF64 = known_folder(0x26)  # CSIDL_PROGRAM_FILES (64-bit Python)
PROGRAM_DATA = known_folder(0x23)  # CSIDL_COMMON_APPDATA
ROOT = PF64 / "Zan"
UPDATER = ROOT / "zan-updater.exe"
LAUNCHER = ROOT / "ZanLauncher.exe"
UPDATER_DATA = PROGRAM_DATA / "Zan" / "Updater"


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def marker(version: str) -> str:
    return f"zan={version}\r\n{LAYOUT_LINE}\r\napp=app-{version}\r\nowned=app-{version}\r\n"


def marker_fields(path: Path) -> tuple[dict[str, str], bool]:
    try:
        raw = path.read_bytes().removeprefix(b"\xef\xbb\xbf").decode("utf-8", "replace")
    except OSError:
        return {}, False
    fields, ok = {}, False
    for line in raw.splitlines():
        line = line.strip()
        if line == LAYOUT_LINE:
            ok = True
        elif "=" in line:
            key, value = line.split("=", 1)
            fields[key] = value
    return fields, ok


def same_version(a: str, b: str) -> bool:
    return a.strip().removeprefix("v") == b.strip().removeprefix("v")


def active_app() -> Path:
    try:
        pointer = json.loads((ROOT / "current.json").read_bytes())
        version = pointer["version"]
        if not isinstance(version, str) or not version or pointer["appDir"] != f"app-{version}" or not pointer.get("updatedAt"):
            fail(f"invalid current pointer: {pointer}")
        return ROOT / pointer["appDir"]
    except (OSError, ValueError, KeyError, TypeError) as exc:
        fail(f"missing or corrupt current.json: {exc}")


def complete(version: str) -> bool:
    """Go's ReadMachineInstallState(root).Complete(version): committed, in place, every program there, nothing pending."""
    committed, ok = marker_fields(ROOT / ".zan-installed")
    staging = (ROOT / STAGING_MARKER).exists() or os.path.lexists(ROOT / STAGING_MARKER)
    try:
        tree = json.loads((active_app() / "zan-version.json").read_bytes().removeprefix(b"\xef\xbb\xbf"))["version"]
    except (OSError, ValueError, KeyError):
        tree = ""
    if active_app().name != f"app-{version}" or committed.get("app") != active_app().name:
        return False
    if active_app().name not in committed.get("owned", "").split(",") or not (active_app() / "chrome.exe").is_file():
        return False
    intact = all((ROOT / rel).is_file() and not (ROOT / rel).is_symlink() for rel in PROGRAMS)
    return ok and same_version(committed.get("zan", ""), version) and same_version(tree, version) and not staging and intact


def tree_version() -> str:
    try:
        return json.loads((active_app() / "zan-version.json").read_bytes().removeprefix(b"\xef\xbb\xbf"))["version"]
    except (OSError, ValueError, KeyError):
        return ""


def watermark() -> str:
    try:
        return json.loads((UPDATER_DATA / "watermark.json").read_text(encoding="utf-8")).get("highWaterVersion", "")
    except (OSError, ValueError):
        return ""


def display_version() -> str:
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
            return winreg.QueryValueEx(key, "DisplayVersion")[0]
    except OSError:
        return ""


def no_private_stages() -> None:
    left = [p.name for p in UPDATER_DATA.iterdir() if p.name.startswith(("apply-", "stage-"))]
    if left:
        fail(f"residual private staging dirs in {UPDATER_DATA}: {left}")


def no_application_old() -> None:
    if os.path.lexists(ROOT / "Application.old"):
        fail("Application.old was not cleanly removed")


@contextmanager
def held(path: Path):
    """Keep a file open as a running program does: shared read and delete, no write."""
    create = ctypes.windll.kernel32.CreateFileW
    create.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    create.restype = wintypes.HANDLE
    handle = create(str(path), 0x80000000, 0x1 | 0x4, None, 3, 0x80, None)
    if handle == wintypes.HANDLE(-1).value:
        fail(f"hold {path}: {ctypes.WinError()}")
    try:
        yield
    finally:
        ctypes.windll.kernel32.CloseHandle(handle)


class Release:
    """A throwaway test-rel-1 key and envelopes it signs, made by the Pion release tool."""

    def __init__(self, tool: Path, stage: Path):
        self.tool, self.stage = tool, stage
        self.key = stage / "test-rel-1.key"
        out = self.run("keygen", "--out-priv", str(self.key), "--key-id", "test-rel-1")
        self.public = json.loads(out)["publicKey"]

    def run(self, *args: str) -> str:
        p = subprocess.run([str(self.tool), *args], capture_output=True, text=True)
        if p.returncode != 0:
            fail(f"zan-release-tool {args[0]}: {p.returncode}\n{p.stdout}{p.stderr}")
        return p.stdout

    def envelope(self, name: str, version: str, platform: dict) -> Path:
        manifest = {
            "schemaVersion": 1, "channel": "stable", "version": version, "engineVersion": "160.0.8195.19",
            "minBinaryVersion": "0.4.0", "rolloutPercent": 100, "platforms": {"win32-x64": platform},
        }
        unsigned = self.stage / f"{name}.manifest.json"
        unsigned.write_text(json.dumps(manifest), encoding="utf-8")
        out = self.stage / f"{name}.json"
        self.run("build-manifest", "--in", str(unsigned), "--out", str(out), "--priv-key-file", str(self.key),
                 "--key-id", "test-rel-1", "--ttl-days", "7")
        return out

    def full(self, version: str, setup: Path) -> Path:
        data = setup.read_bytes()
        return self.envelope(f"latest-{version}", version, {
            "treeSha256": "a" * 64,
            "installer": {"url": f"releases/{version}/Zan-Setup-{version}-win32-x64.exe",
                          "sha256": hashlib.sha256(data).hexdigest(), "size": len(data)},
            "archive": {"url": f"releases/{version}/Zan-{version}-win32-x64.zip", "sha256": "b" * 64, "size": 1024},
        })

    def delta(self, base: Path, target: Path, from_version: str, to_version: str, *,
              fallback: Path | None = None) -> tuple[Path, Path]:
        patch = self.stage / f"Zan-Delta-{to_version}-from-{from_version}-win32-x64.zdelta"
        stats = json.loads(self.run("delta", "--old-dir", str(base), "--new-dir", str(target), "--platform", "win32-x64",
                                    "--from-version", from_version, "--to-version", to_version, "--out", str(patch)))
        size = stats["DeltaSize"]
        # The fallback fixture passes download verification but fails the target tree check.
        env = self.envelope(f"Zan-Delta-{to_version}-latest", to_version, {
            "treeSha256": "a" * 64 if fallback else stats["ToTreeSHA"],
            "installer": {"url": f"releases/{to_version}/Zan-Setup-{to_version}-win32-x64.exe",
                          "sha256": sha256(fallback) if fallback else "d" * 64,
                          "size": fallback.stat().st_size if fallback else size * 4},
            "archive": {"url": f"releases/{to_version}/Zan-{to_version}-win32-x64.zip", "sha256": "b" * 64, "size": size * 4},
            "deltas": [{"fromVersion": from_version, "fromTreeSha256": stats["FromTreeSHA"],
                        "url": f"releases/{to_version}/deltas/win32-x64-from-{from_version}.zdelta",
                        "sha256": stats["DeltaSHA256"], "size": size, "format": "zdelta-v1"}],
        })
        return env, patch

    def apply(self, cwd: Path, env: Path, *, installer: Path | None = None, delta: Path | None = None) -> int:
        payload = ["--installer", str(installer)] if installer else ["--delta", str(delta)]
        p = subprocess.run([str(UPDATER), "machine-apply", "--envelope", str(env), *payload], cwd=cwd,
                           env={**os.environ, "ZAN_TEST_PINNED_KEY_B64": self.public}, capture_output=True, text=True)
        print(f"machine-apply {env.name} -> {p.returncode}\n{p.stdout}{p.stderr}", flush=True)
        return p.returncode


def need(*names: str) -> list[Path]:
    values = [os.environ.get(name, "") for name in names]
    if not all(values):
        fail(f"{'/'.join(names)} not set (invoked by test-win-machine-installer.ps1)")
    return [Path(v) for v in values]


def self_replace(release: Release) -> None:
    # The installers stay where the build left them, on the runner's work drive.
    setup47, setup48 = need("ZAN_WIN_E2E_SETUP47", "ZAN_WIN_E2E_SETUP48")
    env47, env48 = release.full("0.4.7", setup47), release.full("0.4.8", setup48)
    updater46, launcher46 = sha256(UPDATER), sha256(LAUNCHER)
    # 1: the running 0.4.6 updater replaces itself, started inside Application\, with ZanLauncher.exe open.
    with held(LAUNCHER):
        code = release.apply(active_app(), env47, installer=setup47)
    if code != 0:
        fail(f"root zan-updater.exe 0.4.6 -> 0.4.7 exited {code}")
    if tree_version() != "0.4.7":
        fail(f"after 0.4.7: Application is {tree_version()!r}")
    updater47, launcher47 = sha256(UPDATER), sha256(LAUNCHER)
    if updater47 == updater46 or launcher47 == launcher46:
        fail("root zan-updater.exe or ZanLauncher.exe was not replaced during 0.4.6 -> 0.4.7")
    no_application_old()
    if watermark() != "0.4.7":
        fail(f"watermark after 0.4.7: {watermark()!r}")
    # 2: the new 0.4.7 updater refuses a replay of 0.4.7.
    if release.apply(ROOT, env47, installer=setup47) == 0:
        fail("the 0.4.7 root updater accepted a replay of 0.4.7")
    # 3: the new 0.4.7 updater moves on to 0.4.8 with its launcher open.
    with held(LAUNCHER):
        code = release.apply(ROOT, env48, installer=setup48)
    if code != 0:
        fail(f"root zan-updater.exe 0.4.7 -> 0.4.8 exited {code}")
    if tree_version() != "0.4.8":
        fail(f"after 0.4.8: Application is {tree_version()!r}")
    if sha256(UPDATER) == updater47 or sha256(LAUNCHER) == launcher47:
        fail("root binaries were not replaced during 0.4.7 -> 0.4.8")
    no_application_old()
    if watermark() != "0.4.8":
        fail(f"watermark after 0.4.8: {watermark()!r}")
    no_private_stages()


def apply_rows(release: Release) -> None:
    setup47, setup48 = need("ZAN_WIN_E2E_SFX47", "ZAN_WIN_E2E_SFX48")
    env47, env48 = release.full("0.4.7", setup47), release.full("0.4.8", setup48)

    def setup(path: Path) -> int:
        return subprocess.run([str(path), "/S"]).returncode

    def write(rel: str, body: str) -> None:
        (ROOT / rel).write_bytes(body.encode())

    # resume: Setup 0.4.7 swapped its tree and stopped before its marker.
    if (code := setup(setup47)) != 0:
        fail(f"Setup 0.4.7: {code}")
    write(".zan-installed", marker("0.4.6"))
    write(STAGING_MARKER, marker("0.4.7") + f"sha256={sha256(setup47)}\r\n")
    if (code := release.apply(ROOT, env47, installer=setup47)) != 0:
        fail(f"resume: machine-apply exited {code}")
    if not complete("0.4.7"):
        fail("resume: 0.4.7 is not completely installed")
    # conflict: committed 0.4.6, Application 0.4.8 half installed, candidate 0.4.7.
    if (code := setup(setup48)) != 0:
        fail(f"Setup 0.4.8: {code}")
    write(".zan-installed", marker("0.4.6"))
    write(STAGING_MARKER, marker("0.4.8") + f"sha256={sha256(setup48)}\r\n")
    if (code := release.apply(ROOT, env47, installer=setup47)) != CONFLICT_EXIT:
        fail(f"conflict: machine-apply exited {code}, want {CONFLICT_EXIT}")
    if (code := setup(setup47)) != CONFLICT_EXIT:
        fail(f"conflict: Setup 0.4.7 by hand exited {code}, want {CONFLICT_EXIT}")
    if tree_version() != "0.4.8":
        fail(f"conflict: the 0.4.8 tree was replaced: {tree_version()!r}")
    # receipt: 0.4.8 finished but was never recorded; no Setup runs (the sentinel survives).
    write(".zan-installed", marker("0.4.8"))
    (ROOT / STAGING_MARKER).unlink()
    sentinel = active_app() / "receipt-sentinel"
    sentinel.write_bytes(b"x")
    if (code := release.apply(ROOT, env48, installer=setup48)) != 0:
        fail(f"receipt: machine-apply exited {code}")
    if not sentinel.exists():
        fail("receipt ran Setup")
    # replay: the same again is refused.
    if release.apply(ROOT, env48, installer=setup48) == 0:
        fail("replay of a recorded 0.4.8 succeeded")
    sentinel.unlink(missing_ok=True)


def delta(release: Release) -> None:
    stage47, stage48 = need("ZAN_WIN_E2E_DELTA_STAGE47", "ZAN_WIN_E2E_DELTA_STAGE48")
    app, uninstaller = active_app(), ROOT / "Uninstall.exe"
    updater46, launcher46, uninstaller46 = sha256(UPDATER), sha256(LAUNCHER), sha256(uninstaller)
    env47, delta47 = release.delta(app, stage47, "0.4.6", "0.4.7")
    with held(LAUNCHER), held(app / "chrome.exe"):
        code = release.apply(app, env47, delta=delta47)
        if not (app / "chrome.exe").exists():
            fail("delta collected a busy base")
    if code != 0:
        fail(f"delta machine-apply 0.4.6 -> 0.4.7 exited {code}")
    if not complete("0.4.7"):
        fail("after the 0.4.7 delta: 0.4.7 is not completely installed")
    updater47, launcher47 = sha256(UPDATER), sha256(LAUNCHER)
    if updater47 == updater46 or launcher47 == launcher46:
        fail("root binaries were not updated by the 0.4.7 delta")
    if sha256(uninstaller) != uninstaller46:
        fail("Uninstall.exe changed during the delta upgrade")
    if display_version() != "0.4.7":
        fail(f"HKLM DisplayVersion {display_version()!r}, want 0.4.7")
    no_application_old()
    if watermark() != "0.4.7":
        fail(f"watermark after the 0.4.7 delta: {watermark()!r}")
    if release.apply(ROOT, env47, delta=delta47) == 0:
        fail("a replay of the 0.4.7 delta succeeded")
    env48, delta48 = release.delta(active_app(), stage48, "0.4.7", "0.4.8")
    with held(LAUNCHER):
        code = release.apply(ROOT, env48, delta=delta48)
    if code != 0:
        fail(f"delta machine-apply 0.4.7 -> 0.4.8 exited {code}")
    if app.exists():
        fail("idle delta base was not collected")
    if not complete("0.4.8"):
        fail("after the 0.4.8 delta: 0.4.8 is not completely installed")
    if sha256(UPDATER) == updater47 or sha256(LAUNCHER) == launcher47:
        fail("root binaries were not updated by the 0.4.8 delta")
    if sha256(uninstaller) != uninstaller46:
        fail("Uninstall.exe changed during the 0.4.8 delta upgrade")
    if display_version() != "0.4.8":
        fail(f"HKLM DisplayVersion {display_version()!r}, want 0.4.8")
    if watermark() != "0.4.8":
        fail(f"watermark after the 0.4.8 delta: {watermark()!r}")
    no_private_stages()


def release_refuses(release: Release) -> None:
    (setup47,) = need("ZAN_WIN_E2E_SETUP47")
    env47 = release.full("0.4.7", setup47)
    before = tree_version()
    if release.apply(ROOT, env47, installer=setup47) == 0:
        fail("the release zan-updater.exe applied a test-key envelope with an unsigned Setup")
    if tree_version() != before:
        fail(f"the refused update changed Application from {before!r} to {tree_version()!r}")



def service(release: Release) -> None:
    """Serve only the signed feed and payloads. PowerShell owns the standard-user token."""
    target, setup = need("ZAN_WIN_E2E_DELTA_STAGE47", "ZAN_WIN_E2E_SETUP48")
    env47, delta = release.delta(active_app(), target, "0.4.6", "0.4.7")
    env48 = release.full("0.4.8", setup)
    files = {"/releases/0.4.7/deltas/win32-x64-from-0.4.6.zdelta": delta,
             "/releases/0.4.8/Zan-Setup-0.4.8-win32-x64.exe": setup}
    requests = []
    offline = "/offline/latest.json"

    class Feed(BaseHTTPRequestHandler):
        def do_GET(self):
            path = self.path.split("?", 1)[0]
            requests.append(path)
            if path == offline:
                # Fail the service transport before any HTTP response. Connecting to
                # a closed port instead adds Windows TCP retries to every attempt.
                self.log_message("dropping service GET %s", path)
                self.close_connection = True
                return
            if path not in files:
                self.send_error(404)
                return
            body = files[path].read_bytes()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    config = UPDATER_DATA / "test-service-config.json"
    pin = r"SOFTWARE\ZanUpdaterE2E"
    with ThreadingHTTPServer(("127.0.0.1", 0), Feed) as server:
        url = f"http://127.0.0.1:{server.server_port}/"
        Thread(target=server.serve_forever, daemon=True).start()
        with winreg.CreateKey(winreg.HKEY_LOCAL_MACHINE, pin) as key:
            winreg.SetValueEx(key, "TestKey", 0, winreg.REG_SZ, release.public)
        try:
            print(json.dumps(dict(url=url, key=release.public)), flush=True)
            retry = None
            feed = url
            for command in sys.stdin:
                step = command.strip()
                if step == "quit":
                    break
                if step in ("delta", "full", "proxy", "proxy-retry"):
                    if step == "proxy-retry":
                        stage48, = need("ZAN_WIN_E2E_DELTA_STAGE48")
                        env48, retry = release.delta(active_app(), stage48, "0.4.7", "0.4.8", fallback=setup)
                        files["/releases/0.4.8/deltas/win32-x64-from-0.4.7.zdelta"] = retry
                    files["/latest.json"] = env48 if step in ("full", "proxy-retry") else env47
                    feed = url + "offline/" if step.startswith("proxy") else url
                    config.write_text(json.dumps(dict(feedUrl=feed, allowHttp=True, testKeyB64=release.public,
                                                      cooldownSecs=0)), encoding="utf-8")
                    requests.clear()
                else:
                    version = step
                    if not complete(version) or watermark() != version or display_version() != version:
                        fail(f"service did not commit {version} to disk, watermark and HKLM")
                    status = json.loads((ROOT / "updater-status.json").read_bytes())
                    layer = "delta" if version == "0.4.7" else "full"
                    if status["state"] != "staged_app" or status["layer"] != layer or status["availableVersion"] != version:
                        fail(f"unexpected public status {status}")
                    if "/latest.json" not in requests or not any(path.startswith("/releases/") for path in requests):
                        fail(f"missing HTTP transfers {requests}")
                    if feed != url and requests[:3] != [offline] * 3:
                        fail(f"expected three failed service attempts before proxy delivery: {requests}")
                    if retry:
                        state = json.loads((UPDATER_DATA / "service-state.json").read_bytes())
                        if state.get("failedDeltaSha") != sha256(retry) or not any(p.endswith(".zdelta") for p in requests):
                            fail(f"proxy delta failure was not recorded before full Setup: {requests}")
                    no_private_stages()
                print("OK", flush=True)
        finally:
            server.shutdown()
            config.unlink(missing_ok=True)
            winreg.DeleteKey(winreg.HKEY_LOCAL_MACHINE, pin)


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("check", choices=("self-replace", "apply-rows", "delta", "release-refuses", "service"))
    ap.add_argument("--tool", required=True, type=Path, help="Pion zan-release-tool.exe")
    args = ap.parse_args()
    if not ctypes.windll.shell32.IsUserAnAdmin():
        fail("requires administrator privileges")
    with tempfile.TemporaryDirectory(prefix="zan-machine-e2e-") as stage:
        release = Release(args.tool.resolve(), Path(os.path.realpath(stage)))
        {"self-replace": self_replace, "apply-rows": apply_rows, "delta": delta,
         "release-refuses": release_refuses, "service": service}[args.check](release)
    print(f"PASS {args.check}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
