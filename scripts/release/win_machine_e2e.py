#!/usr/bin/env python3
"""Real %ProgramFiles%\\Zan machine-apply E2E for test-win-machine-installer.ps1.

The installed root zan-updater.exe (the E2E build, which trusts the key handed
to it in ZAN_TEST_PINNED_KEY_B64 as test-rel-1) applies signed full and delta
updates while the checks below watch the real install:

  self-replace  T12c: the running root updater replaces itself, 0.4.6 -> 0.4.7 -> 0.4.8
  apply-rows    T16: resume, conflict, receipt and replay rows from an installed 0.4.6
  delta         T17: signed machine deltas 0.4.6 -> 0.4.7 -> 0.4.8
  release-refuses  T5b: the release root updater trusts no test key and runs no unsigned Setup
  launch-apply  T18: ZanLauncher.exe alone applies a staged 0.4.7 on a cold start and starts its browser
  launch-apply-std  T18a: the same launcher without administrator rights gets as far as asking for them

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
import time
import winreg
from contextlib import contextmanager
from ctypes import wintypes
from datetime import datetime, timezone
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread

LAYOUT_LINE = "layout=machine-application-v1"
STAGING_MARKER = ".zan-staging"
CONFLICT_EXIT = 17
BUSY_EXIT = 3
UNINSTALL_KEY = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
PROGRAMS = ("Application/chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe")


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
    return f"zan={version}\r\n{LAYOUT_LINE}\r\n"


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
    return ROOT / "Application"


def complete(version: str) -> bool:
    """Committed fixed Application\\ install: marker, version, programs in place, no staging or current.json."""
    committed, ok = marker_fields(ROOT / ".zan-installed")
    staging = (ROOT / STAGING_MARKER).exists() or os.path.lexists(ROOT / STAGING_MARKER)
    if (ROOT / "current.json").exists() or os.path.lexists(ROOT / "current.json"):
        return False
    try:
        tree = json.loads((active_app() / "zan-version.json").read_bytes().removeprefix(b"\xef\xbb\xbf"))["version"]
    except (OSError, ValueError, KeyError):
        tree = ""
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

    def __init__(self, tool: Path, stage: Path, *, key_file: Path | None = None, public_key: str = ""):
        self.tool, self.stage = tool, stage
        if key_file is not None and public_key:
            self.key = key_file
            self.public = public_key
        else:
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
            "minBinaryVersion": "0.4.0", "winInstallLayout": "machine-application-v1",
            "rolloutPercent": 100, "platforms": {"win32-x64": platform},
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
    # Holding Application\chrome.exe must reject the delta with exit code 3 and leave 0.4.6 intact.
    with held(app / "chrome.exe"):
        busy_code = release.apply(ROOT, env47, delta=delta47)
    if busy_code != BUSY_EXIT:
        fail(f"busy Application\\chrome.exe: delta exited {busy_code}, want {BUSY_EXIT}")
    if not complete("0.4.6"):
        fail("busy delta modified existing 0.4.6 installation")
    with held(LAUNCHER):
        code = release.apply(ROOT, env47, delta=delta47)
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
    # The same through a cold start: the release updater's handoff refuses the test-signed update before any Setup
    # runs, and ZanLauncher.exe opens the installed version with the link it was given, asking once.
    with tempfile.TemporaryDirectory(prefix="zan-launch-refuse-") as tmp:
        _, relaunch, updates, offer = cold_start(release, setup47, tmp)
        if not relaunch.get("applyError") or tree_version() != before or asked_for(updates) != offer:
            fail(f"release cold start: tree={tree_version()!r} asked={asked_for(updates)!r} last-relaunch={relaunch}")
        print(f"release cold start refused: {relaunch['applyError']}", flush=True)


COLD_START_LINK = 'https://cold-start.test/?q="a b"&r=1'


def stage_cold_start(release: Release, setup47: Path, ud: Path) -> tuple[Path, str]:
    """Stages `setup47` in the fresh profile `ud` as a downloaded 0.4.7. Returns its updates directory and the offer."""
    envelope = release.full("0.4.7", setup47)
    updates = ud / "updates"
    (updates / "staged").mkdir(parents=True)
    payload = updates / "staged" / "Zan-Setup-0.4.7-win32-x64.exe"
    payload.write_bytes(setup47.read_bytes())
    staged_envelope = updates / "staged" / "Zan-Setup-0.4.7-latest.json"
    staged_envelope.write_bytes(envelope.read_bytes())
    now = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    (updates / "pending.json").write_text(json.dumps({
        "version": "0.4.7", "fromVersion": "0.4.6", "engineVersion": "160.0.8195.19", "treeSha256": "a" * 64,
        "stagedPath": str(payload), "installPath": str(ROOT), "method": "installer",
        "installerSha256": sha256(payload), "envelopePath": str(staged_envelope),
        "downloadedBytes": payload.stat().st_size, "fullArchiveBytes": 1024, "readyAt": now,
    }), encoding="utf-8")
    # A recent check: the background `zan-updater check` each launch starts exits at once.
    (updates / "state.json").write_text(json.dumps({"deviceBucket": 0, "lastCheckAt": now}), encoding="utf-8")
    return updates, f"0.4.7 {sha256(payload)}"


def start_cold(release: Release, ud: Path, *, relaunches: bool = True, env: dict | None = None) -> tuple[dict, dict]:
    """Starts ZanLauncher.exe, and nothing else, with a link on the profile `ud`. Returns the browser's probe and
    relaunch's report; with `relaunches` false the launcher must start the browser itself, relaunch never running."""
    updates = ud / "updates"
    probe, report = ud / "chrome-probe.json", updates / "last-relaunch.json"
    for old in (probe, report):
        old.unlink(missing_ok=True)
    # The test key is in the environment of every drill: only the E2E updater may honour it.
    lp = subprocess.run(f'"{LAUNCHER}" "--user-data-dir={ud}" --single-argument {COLD_START_LINK}',
                        env={**(env or os.environ), "ZAN_TEST_PINNED_KEY_B64": release.public}, capture_output=True, text=True)
    if lp.returncode != 0:
        fail(f"ZanLauncher.exe failed ({lp.returncode}): {lp.stdout}{lp.stderr}")
    deadline = time.monotonic() + 180.0
    while not (probe.is_file() and (report.is_file() or not relaunches)) and time.monotonic() < deadline:
        time.sleep(0.2)
    if not (probe.is_file() and (report.is_file() or not relaunches)):
        fail(f"cold start: browser started={probe.is_file()}, relaunch reported={report.is_file()}")
    time.sleep(0.5 if relaunches else 3.0)
    if not relaunches and report.is_file():
        fail(f"cold start was handed to relaunch: {report.read_text(encoding='utf-8')}")
    launched = json.loads(probe.read_text(encoding="utf-8"))
    relaunch = json.loads(report.read_text(encoding="utf-8")) if relaunches else {}
    if relaunches and not relaunch.get("ok"):
        fail(f"cold start: relaunch did not start Zan again: {relaunch}")
    if launched.get("exe", "").lower() != str(active_app() / "chrome.exe").lower():
        fail(f"cold start launched {launched.get('exe')!r}, want {active_app() / 'chrome.exe'}")
    if not launched.get("cmd", "").endswith(f"--single-argument {COLD_START_LINK}"):
        fail(f"the link did not reach the browser as written: {launched.get('cmd')!r}")
    # relaunch's window stays a while after a failure; nothing of ours may outlive the drill.
    deadline = time.monotonic() + 30.0
    while time.monotonic() < deadline:
        tasks = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout.lower()
        if not any(image in tasks for image in ("zan-updater.exe", "zan-setup-ui.exe", "zanlauncher.exe")):
            break
        time.sleep(0.5)
    else:
        fail("cold start left zan-updater.exe, zan-setup-ui.exe or ZanLauncher.exe running")
    return launched, relaunch


def cold_start(release: Release, setup47: Path, tmp: str) -> tuple[dict, dict, Path, str]:
    """Stages `setup47` in a fresh profile and starts ZanLauncher.exe once. Returns the browser's probe, relaunch's
    report, the profile's updates directory and the offer."""
    ud = Path(os.path.realpath(tmp)) / "User Data"
    updates, offer = stage_cold_start(release, setup47, ud)
    launched, relaunch = start_cold(release, ud)
    return launched, relaunch, updates, offer


@contextmanager
def installer_busy():
    """Own the machine installer mutex, as a Setup at work does (T15c)."""
    kernel32 = ctypes.windll.kernel32
    kernel32.CreateMutexW.argtypes = (wintypes.LPVOID, wintypes.BOOL, wintypes.LPCWSTR)
    kernel32.CreateMutexW.restype = wintypes.HANDLE
    handle = kernel32.CreateMutexW(None, True, "Global\\ZanMachineInstallerLock")
    if not handle:
        fail(f"take the installer mutex: {ctypes.WinError()}")
    try:
        yield
    finally:
        kernel32.ReleaseMutex(wintypes.HANDLE(handle))
        kernel32.CloseHandle(wintypes.HANDLE(handle))


def asked_for(updates: Path) -> str:
    record = updates / "launch-apply-asked"
    return record.read_text(encoding="utf-8").strip() if record.is_file() else ""


def launch_apply(release: Release) -> None:
    """A staged update nobody restarted for: starting ZanLauncher.exe, and nothing else, installs it; not while the
    release is held or Zan runs on the profile, and after an installer was busy once more and no third time."""
    (setup47,) = need("ZAN_WIN_E2E_SFX47")
    before = tree_version()
    pin = r"SOFTWARE\ZanUpdaterE2E"
    with winreg.CreateKey(winreg.HKEY_LOCAL_MACHINE, pin) as key:
        winreg.SetValueEx(key, "TestKey", 0, winreg.REG_SZ, release.public)
    try:
        with tempfile.TemporaryDirectory(prefix="zan-launch-apply-") as tmp:
            ud = Path(os.path.realpath(tmp)) / "User Data"
            updates, offer = stage_cold_start(release, setup47, ud)
            # The last check found the release paused or not rolled out here: the browser starts, nothing is asked.
            (updates / "launch-apply-held").write_text("1", encoding="utf-8")
            start_cold(release, ud, relaunches=False)
            if asked_for(updates) or tree_version() != before:
                fail(f"a held release was asked for on a cold start: asked={asked_for(updates)!r} tree={tree_version()!r}")
            (updates / "launch-apply-held").unlink()
            # Zan runs on this profile (Chromium holds lockfile unshared): the same.
            (ud / "lockfile").write_bytes(b"")
            with held(ud / "lockfile"):
                start_cold(release, ud, relaunches=False)
            if asked_for(updates) or tree_version() != before:
                fail(f"asked beside a running Zan: asked={asked_for(updates)!r} tree={tree_version()!r}")
            (ud / "lockfile").unlink()
            # Another installer at work: the apply fails, relaunch starts the launcher once (it asks for nothing: a
            # second relaunch would leave " last"), and the offer is owed one more cold start.
            with installer_busy():
                _, relaunch = start_cold(release, ud)
            if not relaunch.get("applyError") or tree_version() != before or asked_for(updates) != offer + " again" \
                    or not (updates / "pending.json").exists():
                fail(f"busy installer: tree={tree_version()!r} asked={asked_for(updates)!r} last-relaunch={relaunch}")
            print(f"cold start beside a busy installer: {relaunch['applyError']}", flush=True)
            # That one more cold start installs it via ZanUpdateService, and is the last this offer gets.
            _, relaunch = start_cold(release, ud)
            if relaunch.get("applyError") or not complete("0.4.7"):
                fail(f"cold start did not commit 0.4.7: tree={tree_version()!r} last-relaunch={relaunch}")
            if asked_for(updates) != offer + " last" or (updates / "pending.json").exists():
                fail(f"offer not recorded or pending.json left behind: asked={asked_for(updates)!r}")
    finally:
        try:
            winreg.DeleteKey(winreg.HKEY_LOCAL_MACHINE, pin)
        except FileNotFoundError:
            pass
    no_private_stages()


def launch_apply_std(release: Release, work: Path, setup: Path, env: dict, *,
                     target_version: str = "0.4.7", expect_uac: bool = False,
                     expect_uac_policy_denied: bool = False) -> None:
    """The cold start as standard users meet it: ZanLauncher.exe without administrator rights.
    With ZanUpdateService present (expect_uac=False, expect_uac_policy_denied=False), applies with 0 UAC and starts the new version.
    With ZanUpdateService absent/disabled:
      - expect_uac=True expects interactive/timeout UAC cancel (rc=1223) and opens the old version;
      - expect_uac_policy_denied=True expects ConsentPromptBehaviorUser=0 auto-deny (OS error 1260) and opens the old version."""
    before = tree_version()
    ud = work / "User Data"
    updates, offer = stage_cold_start(release, setup, ud)
    if target_version != "0.4.7":
        # Rewrite pending.json & envelope for target_version (e.g. 0.4.8 UAC fallback drill).
        envelope = release.full(target_version, setup)
        payload = updates / "staged" / f"Zan-Setup-{target_version}-win32-x64.exe"
        payload.write_bytes(setup.read_bytes())
        staged_envelope = updates / "staged" / f"Zan-Setup-{target_version}-latest.json"
        staged_envelope.write_bytes(envelope.read_bytes())
        now = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        (updates / "pending.json").write_text(json.dumps({
            "version": target_version, "fromVersion": before, "engineVersion": "160.0.8195.19", "treeSha256": "a" * 64,
            "stagedPath": str(payload), "installPath": str(ROOT), "method": "installer",
            "installerSha256": sha256(payload), "envelopePath": str(staged_envelope),
            "downloadedBytes": payload.stat().st_size, "fullArchiveBytes": 1024, "readyAt": now,
        }), encoding="utf-8")
        offer = f"{target_version} {sha256(payload)}"
    launched, relaunch = start_cold(release, ud, env=env)
    if expect_uac_policy_denied:
        if asked_for(updates) != offer:
            fail(f"standard user (UAC policy denied): the offer was not recorded once: asked={asked_for(updates)!r}")
        if not (updates / "pending.json").exists():
            fail("standard user (UAC policy denied): pending.json was unexpectedly removed")
        if relaunch.get("applyError") != "OS error 1260: ShellExecuteExW failed (0x000004ec)" or tree_version() != before:
            fail(f"standard user (UAC policy denied): tree={tree_version()!r} (was {before!r}) last-relaunch={relaunch}")
        print(f"standard-user UAC fallback (policy denied) as {launched.get('user')!r}: asked once, "
              f"{relaunch['applyError']!r}, browser started with the link", flush=True)
    elif expect_uac:
        if asked_for(updates) != offer:
            fail(f"standard user (UAC fallback): the offer was not recorded once: asked={asked_for(updates)!r}")
        if relaunch.get("applyError") != "machine-apply exit 1223" or tree_version() != before:
            fail(f"standard user (UAC fallback): tree={tree_version()!r} (was {before!r}) last-relaunch={relaunch}")
        print(f"standard-user UAC fallback as {launched.get('user')!r}: asked once, "
              f"{relaunch['applyError']!r}, browser started with the link", flush=True)
    else:
        if relaunch.get("applyError") or not complete(target_version):
            fail(f"standard user (0 UAC service): did not commit {target_version}: "
                 f"tree={tree_version()!r} last-relaunch={relaunch}")
        if asked_for(updates) != offer or (updates / "pending.json").exists():
            fail(f"standard user (0 UAC service): offer not cleared: asked={asked_for(updates)!r}")
        print(f"standard-user 0-UAC service apply as {launched.get('user')!r}: committed {target_version}, "
              f"browser started at {launched.get('exe')!r} with the link", flush=True)


def v0514_handoff(release: Release) -> None:
    """Real v0.5.14 (01999a6c) ZanUpdateService full-Setup handoff against ADR-011 manifest."""
    (setup_exe,) = need("ZAN_WIN_E2E_SETUP_TARGET")
    target_ver = os.environ.get("ZAN_WIN_E2E_TARGET_VERSION", "0.5.15")
    legacy_app_name = os.environ.get("ZAN_WIN_E2E_LEGACY_APP", "app-0.5.14")
    expect_busy = os.environ.get("ZAN_WIN_E2E_EXPECT_LEGACY_BUSY", "0") == "1"

    env_path = release.full(target_ver, setup_exe)
    setup_url = f"/releases/{target_ver}/Zan-Setup-{target_ver}-win32-x64.exe"
    files = {"/latest.json": env_path, setup_url: setup_exe}
    requests: list[str] = []

    class Feed(BaseHTTPRequestHandler):
        def do_GET(self):
            req_path = self.path.split("?", 1)[0]
            requests.append(req_path)
            if req_path not in files:
                self.send_error(404)
                return
            body = files[req_path].read_bytes()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, fmt, *args):
            pass

    config = UPDATER_DATA / "test-service-config.json"
    state_file = UPDATER_DATA / "service-state.json"
    pin = r"SOFTWARE\ZanUpdaterE2E"
    if state_file.exists():
        state_file.unlink()
    with ThreadingHTTPServer(("127.0.0.1", 0), Feed) as server:
        url = f"http://127.0.0.1:{server.server_port}/"
        Thread(target=server.serve_forever, daemon=True).start()
        with winreg.CreateKey(winreg.HKEY_LOCAL_MACHINE, pin) as key:
            winreg.SetValueEx(key, "TestKey", 0, winreg.REG_SZ, release.public)
        config.write_text(
            json.dumps({"feedUrl": url, "allowHttp": True, "testKeyB64": release.public, "cooldownSecs": 0}),
            encoding="utf-8",
        )
        try:
            start = subprocess.run(["sc.exe", "start", "ZanUpdateService"], capture_output=True, text=True)
            if start.returncode not in (0, 1056):
                fail(f"sc start ZanUpdateService failed ({start.returncode}): {start.stdout}{start.stderr}")
            deadline = time.monotonic() + 90.0
            svc_stopped = False
            last_query = ""
            while time.monotonic() < deadline:
                q = subprocess.run(["sc.exe", "queryex", "ZanUpdateService"], capture_output=True, text=True)
                last_query = f"rc={q.returncode} {q.stdout.strip()} {q.stderr.strip()}"
                if q.returncode == 0 and "STOPPED" in q.stdout:
                    svc_stopped = True
                    break
                time.sleep(0.25)
            if not svc_stopped:
                pub = (ROOT / "updater-status.json").read_text(encoding="utf-8") if (ROOT / "updater-status.json").exists() else ""
                fail(f"v0.5.14 ZanUpdateService did not stop cleanly: {last_query}; requests={requests}; status={pub}")
        finally:
            if config.exists():
                config.unlink()
            try:
                winreg.DeleteKey(winreg.HKEY_LOCAL_MACHINE, pin)
            except FileNotFoundError:
                pass
            server.shutdown()

    if "/latest.json" not in requests or setup_url not in requests:
        fail(f"v0.5.14 service did not fetch expected feed + full Setup: {requests}")
    if not complete(target_ver):
        fail(f"v0.5.14 handoff did not commit fixed Application {target_ver}: tree={tree_version()!r}")
    if watermark() != target_ver:
        fail(f"watermark not advanced to {target_ver}: got {watermark()!r}")
    if display_version() != target_ver:
        fail(f"HKLM DisplayVersion not {target_ver}: got {display_version()!r}")

    legacy_dir = ROOT / legacy_app_name
    committed, ok = marker_fields(ROOT / ".zan-installed")
    if not ok:
        fail("missing layout=machine-application-v1 after v0.5.14 handoff")
    if expect_busy:
        if not legacy_dir.is_dir():
            fail(f"busy legacy {legacy_app_name} unexpectedly removed")
        if legacy_app_name not in committed.get("owned", "").split(","):
            fail(f"busy legacy {legacy_app_name} missing from owned=: {committed}")
    else:
        if legacy_dir.exists():
            fail(f"idle legacy {legacy_app_name} was not cleaned up")
        if committed.get("owned"):
            fail(f"unexpected owned= in clean marker after idle migration: {committed}")

    # Verify new zan-updater.exe status is unaffected by v0.5.14 service_complete's <root>\updater-status.json.
    with tempfile.TemporaryDirectory(prefix="zan-v0514-check-") as tmp:
        ud = Path(tmp) / "User Data"
        st = subprocess.run(
            [str(UPDATER), "status", "--user-data-dir", str(ud)],
            capture_output=True, text=True,
        )
        if st.returncode != 0:
            fail(f"new zan-updater.exe status failed ({st.returncode}): {st.stdout}{st.stderr}")
        st_json = json.loads(st.stdout)
        if st_json.get("state") == "staged_app":
            fail(f"new zan-updater.exe status was polluted by legacy updater-status.json: {st_json}")

        # Seed recent lastCheckAt (matching test-win-machine-installer.ps1 $seedLastCheck) so
        # ZanLauncher.exe's background `zan-updater check` exits immediately instead of sleeping
        # 15s and holding <root>\zan-updater.exe open when Uninstall.exe runs next.
        updates_dir = ud / "updates"
        updates_dir.mkdir(parents=True, exist_ok=True)
        (updates_dir / "state.json").write_text(
            json.dumps({"deviceBucket": 0, "lastCheckAt": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}),
            encoding="utf-8",
        )

        # Verify ZanLauncher.exe directly launches <root>\Application\chrome.exe (new version) without any 2nd Setup.
        lp = subprocess.run([str(LAUNCHER), f"--user-data-dir={ud}"], capture_output=True, text=True)
        if lp.returncode != 0:
            fail(f"ZanLauncher.exe failed ({lp.returncode}): {lp.stdout}{lp.stderr}")
        probe = ud / "chrome-probe.json"
        probe_deadline = time.monotonic() + 10.0
        while not probe.is_file() and time.monotonic() < probe_deadline:
            time.sleep(0.1)
        if not probe.is_file():
            fail(f"ZanLauncher.exe did not launch chrome probe at {probe}")
        launched_exe = json.loads(probe.read_text(encoding="utf-8")).get("exe", "")
        want_exe = str(ROOT / "Application" / "chrome.exe")
        if launched_exe.lower() != want_exe.lower():
            fail(f"ZanLauncher launched {launched_exe!r}, want {want_exe!r}")
        time.sleep(0.5)

    no_private_stages()
    print(
        f"PASS v0514-handoff (busy={int(expect_busy)}): requests={requests}, watermark={watermark()}, "
        f"status={st_json.get('state')}, launched={launched_exe}, svc_stopped=True",
        flush=True,
    )


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("check", choices=("self-replace", "apply-rows", "delta", "release-refuses", "launch-apply",
                                      "launch-apply-std", "v0514-handoff"))
    ap.add_argument("--tool", required=True, type=Path, help="Pion zan-release-tool.exe")
    ap.add_argument("--home", type=Path, help="launch-apply-std: the standard user's profile directory")
    ap.add_argument("--setup", type=Path, help="launch-apply-std: the E2E Setup")
    ap.add_argument("--key-file", type=Path, help="launch-apply-std: pre-generated test-rel-1 private key")
    ap.add_argument("--public-key", default="", help="launch-apply-std: base64 public key matching --key-file")
    ap.add_argument("--target-version", default="0.4.7", help="launch-apply-std: target version to stage")
    ap.add_argument("--expect-uac", action="store_true", help="launch-apply-std: expect UAC fallback (rc=1223)")
    ap.add_argument("--expect-uac-policy-denied", action="store_true",
                    help="launch-apply-std: expect UAC fallback auto-denied by ConsentPromptBehaviorUser=0 (OS error 1260)")
    args = ap.parse_args()
    admin = bool(ctypes.windll.shell32.IsUserAnAdmin())
    if args.check == "launch-apply-std":
        if admin or not (args.home and args.setup):
            fail("launch-apply-std runs without administrator rights, with --home and --setup")
        # A process started with other credentials is handed the starting user's environment.
        local = args.home / "AppData" / "Local"
        env = {**os.environ, "USERPROFILE": str(args.home), "LOCALAPPDATA": str(local),
               "APPDATA": str(args.home / "AppData" / "Roaming"), "TEMP": str(local / "Temp"), "TMP": str(local / "Temp")}
        work = local / ("ZanColdStartStdUac" if (args.expect_uac or args.expect_uac_policy_denied) else "ZanColdStartStd")
        (work / "stage").mkdir(parents=True, exist_ok=True)
        rel = Release(args.tool.resolve(), work / "stage", key_file=args.key_file, public_key=args.public_key)
        launch_apply_std(rel, work, args.setup, env, target_version=args.target_version,
                         expect_uac=args.expect_uac, expect_uac_policy_denied=args.expect_uac_policy_denied)
        print(f"PASS {args.check}", flush=True)
        return
    if not admin:
        fail("requires administrator privileges")
    with tempfile.TemporaryDirectory(prefix="zan-machine-e2e-") as stage:
        release = Release(args.tool.resolve(), Path(os.path.realpath(stage)))
        {"self-replace": self_replace, "apply-rows": apply_rows, "delta": delta,
         "release-refuses": release_refuses, "launch-apply": launch_apply, "v0514-handoff": v0514_handoff}[args.check](release)
    print(f"PASS {args.check}", flush=True)


if __name__ == "__main__":
    sys.exit(main())
