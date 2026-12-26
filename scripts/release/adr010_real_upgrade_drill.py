#!/usr/bin/env python3
"""Windows real-package in-place upgrade drill (ADR-011 & legacy ADR-010, zero GCP cost, stdlib only).

Exercises real R2 Certum-signed installers and Ed25519-signed release feeds on Windows.
Auto-detects target layout from live latest.json (`winInstallLayout`):

ADR-011 mode (`winInstallLayout == "machine-application-v1"`, e.g. 0.5.14 -> 0.5.15 or 0.5.15 -> 0.5.16):
  Path 1: base signed install (0.5.14 v2 or 0.5.15 fixed Application\\) + full profile baseline
          (Preferences.zan, HTTP/JS Cookies, localStorage, IndexedDB, Bookmarks, History, Login Data,
          MV3 extension chrome.storage.local + real HKCU NativeMessaging echo round-trip)
  Path 2: real upgrade to fixed Application\\chrome.exe: 0.5.14 no-UAC ZanUpdateService handoff, or for an
          ADR-011 base the real PF64 `zan-updater.exe check` (signed zdelta) -> `machine-apply` refused with
          rc=3 while the base browser runs -> applied after exit; verifying Authenticode, retirement,
          registry/shortcuts, watermark, zero stage/old residue, stable chrome.exe path, extension +
          NativeMessaging + full profile persistence, 0 .dmp
  Path 3: real older Setup /S downgrade refusal (rc=17) + silent Uninstall.exe /S zero-residue check

Legacy ADR-010 mode (`machine-versioned-v2`, e.g. 0.5.11 -> 0.5.12 -> 0.5.13):
  Path 1a/1b: legacy v1 -> ProgramData handoff -> --layout-v2 migration
  Path 2:     live side-by-side no-UAC delta update via ZanUpdateService
  Path 3a/3b: corrupt current.json fallback + older Setup /S downgrade refusal (rc=17)
"""
from __future__ import annotations

import argparse, base64, contextlib, ctypes, datetime, hashlib, json, os, re, secrets, shutil
import socket, sqlite3, struct, subprocess, sys, tempfile, threading, time
import urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Callable

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT / "ui" / "scripts" / "real_browser") not in sys.path:
    sys.path.insert(0, str(REPO_ROOT / "ui" / "scripts" / "real_browser"))

try:
    from userdata import read as read_text_tolerant
except Exception:  # pragma: no cover
    def read_text_tolerant(path: Path) -> str | None:
        try:
            return path.read_text(encoding="utf-8")
        except (FileNotFoundError, PermissionError):
            return None

SEMVER_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?$")
SHA256_HEX_RE = re.compile(r"^[0-9a-f]{64}$")
ALLOWED_FEED_BASE_URLS = ("https://zan.bz/r", "https://zan-surf.pages.dev/r")
SERVICE_FEED_URLS = list(ALLOWED_FEED_BASE_URLS)
DEFAULT_PUBLISHER = "Open Source Developer Peng Xiao"
WIN_LAYOUT_APP_V1, WIN_LAYOUT_VERSIONED_V2 = "machine-application-v1", "machine-versioned-v2"
LAYOUT_V1, LAYOUT_V2 = f"layout={WIN_LAYOUT_APP_V1}", f"layout={WIN_LAYOUT_VERSIONED_V2}"
UNINSTALL_REG_PATH = r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
START_MENU_INTERNET_REG_PATH = r"SOFTWARE\Clients\StartMenuInternet\Zan"
ZAN_HTML_REG_PATH = r"SOFTWARE\Classes\ZanHTML"
REGISTERED_APPS_REG_PATH = r"SOFTWARE\RegisteredApplications"
SERVICE_NAME, TASK_NAME = "ZanUpdateService", "ZanUpdateTaskMachine"
DOWNGRADE_CONFLICT_EXIT, LAUNCHER_SPAWN_FAILED_EXIT, MACHINE_BUSY_EXIT = 17, 127, 3
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
EXPECTED_IU_RIGHTS = frozenset({"CC", "LC", "LO", "RP"})
ROOT_BINARIES = ("ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe")
BOOKMARK_GUID = "11111111-2222-4333-8444-555555555555"
LOGIN_DATA_SENTINEL_KEY = "zan_drill_login_sentinel"
DEFAULT_ZAN_PREFS = {"top_toolbar_visible": True, "sidebar_mode": "arc", "sidebar_side": "left", "little_zan_external_links": False}


def _req(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)

def validate_version(version: str) -> str:
    if not SEMVER_RE.match(v := version.strip()):
        raise ValueError(f"invalid semver version: {version!r}")
    return v


def compare_semver(a: str, b: str) -> int:
    ma, mb = SEMVER_RE.match(validate_version(a)), SEMVER_RE.match(validate_version(b))
    assert ma and mb
    core_a, core_b = (int(ma.group(1)), int(ma.group(2)), int(ma.group(3))), (int(mb.group(1)), int(mb.group(2)), int(mb.group(3)))
    if core_a != core_b:
        return 1 if core_a > core_b else -1
    pre_a, pre_b = ma.group(4), mb.group(4)
    if pre_a == pre_b:
        return 0
    if pre_a is None:
        return 1
    if pre_b is None:
        return -1
    for pa, pb in zip(pre_a.split("."), pre_b.split(".")):
        if pa == pb:
            continue
        na, nb = pa.isdigit(), pb.isdigit()
        if na and nb:
            return 1 if int(pa) > int(pb) else -1
        if na != nb:
            return -1 if na else 1
        return 1 if pa > pb else -1
    return 1 if len(pre_a.split(".")) > len(pre_b.split(".")) else -1


def _is_valid_installer_url(url: str) -> bool:
    u = url.strip()
    if not u:
        return False
    if "://" in u:
        p = urllib.parse.urlparse(u)
        if p.query or p.fragment or not p.netloc or not p.path or p.path == "/":
            return False
        return p.scheme == "https" or (p.scheme == "http" and p.hostname == "127.0.0.1")
    if u.startswith(("/", "\\")) or "\\" in u or "?" in u or "#" in u or ":" in u:
        return False
    segs = u.split("/")
    return all(s and s not in (".", "..") for s in segs)

def validate_feed_base_url(url: str) -> str:
    cleaned = url.strip().rstrip("/")
    p = urllib.parse.urlparse(cleaned)
    if p.scheme != "https" or not p.netloc or p.query or p.fragment or cleaned not in ALLOWED_FEED_BASE_URLS:
        raise ValueError(f"feed_base_url {cleaned!r} not in official allowlist {ALLOWED_FEED_BASE_URLS}")
    return cleaned

def setup_download_url(feed_base_url: str, version: str) -> str:
    return f"{validate_feed_base_url(feed_base_url)}/releases/{(ver := validate_version(version))}/Zan-Setup-{ver}-win32-x64.exe"

def latest_feed_url(feed_base_url: str) -> str:
    return f"{validate_feed_base_url(feed_base_url)}/latest.json"

def canonical_json_sha256(obj: Any) -> str:
    return hashlib.sha256(json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")).hexdigest()

def parse_signed_manifest(envelope_raw: str) -> dict[str, Any]:
    env = json.loads(envelope_raw.lstrip("\ufeff"))
    if not isinstance(env, dict) or not isinstance(env.get("signed"), str):
        raise ValueError("invalid signed manifest envelope")
    manifest = json.loads(base64.b64decode(env["signed"]).decode("utf-8"))
    if not isinstance(manifest, dict):
        raise ValueError("decoded manifest must be a JSON object")
    return manifest

def detect_target_win_layout(manifest: dict[str, Any]) -> str:
    raw = manifest.get("winInstallLayout")
    if raw is None or (isinstance(raw, str) and not raw.strip()):
        return WIN_LAYOUT_VERSIONED_V2
    if isinstance(raw, str) and (val := raw.strip()) in (WIN_LAYOUT_APP_V1, WIN_LAYOUT_VERSIONED_V2):
        return val
    raise ValueError(f"unsupported winInstallLayout: {raw!r}")

ADR011_FIRST_VERSION = "0.5.15"


def _is_adr011_base(version: str) -> bool:
    try:
        return compare_semver(version, ADR011_FIRST_VERSION) >= 0
    except ValueError:
        return False


def staged_skip_reason(manifest: dict[str, Any], errors: list[str]) -> str:
    """Why the drill cannot say anything about this feed: it is paused, or offered to only a share of installs, so the
    drill's install may rightly not be offered the update. Empty when the feed is fully rolled out, or wrong in any other way."""
    rollout = manifest.get("rolloutPercent", 0)
    staged = [e for e in (
        "live latest.json is paused" if manifest.get("paused") is True else "",
        f"live latest.json rolloutPercent={rollout!r}, expected 100" if isinstance(rollout, int) and not isinstance(rollout, bool) and 1 <= rollout < 100 else "",
    ) if e]
    return "; ".join(staged) if staged and all(e in staged for e in errors) else ""


def skip_staged_feed(out_path: Path, base_ver: str, target_ver: str, preflight: dict[str, Any]) -> dict[str, Any]:
    rep = {"skipped": True, "skipReason": preflight["skipReason"], "overallPassed": False, "baseVersion": base_ver, "targetVersion": target_ver, "preflight": preflight}
    _write_report(out_path, rep)
    print(f"::notice title=Upgrade drill skipped::{preflight['skipReason']}: nothing was installed or checked. Run the drill again once the release is at 100% and not paused.", flush=True)
    return rep


def validate_live_feed_preflight(manifest: dict[str, Any], base_version: str, target_version: str, *, allow_full_fallback: bool = False) -> dict[str, Any]:
    live_ver, rollout = str(manifest.get("version", "")).strip(), manifest.get("rolloutPercent", 0)
    errors: list[str] = []
    try:
        if compare_semver(target_version, base_version) <= 0:
            errors.append(f"target_version {target_version!r} must be strictly greater than base_version {base_version!r}")
    except ValueError as exc:
        errors.append(str(exc))
    try:
        win_layout = detect_target_win_layout(manifest)
    except ValueError as exc:
        win_layout = ""
        errors.append(str(exc))
    win = (manifest.get("platforms") or {}).get("win32-x64") or {}
    installer = win.get("installer") if isinstance(win, dict) and isinstance(win.get("installer"), dict) else {}
    installer_url = str(installer.get("url", "")).strip()
    installer_sha256 = str(installer.get("sha256", "")).strip().lower()
    deltas = [d for d in (win.get("deltas") or []) if isinstance(d, dict) and d.get("fromVersion") == base_version] if isinstance(win, dict) else []
    errors.extend(e for e in (
        f"live latest.json version={live_ver!r}, expected {target_version!r}" if live_ver != target_version else "",
        "live latest.json is paused" if manifest.get("paused") else "",
        f"live latest.json rolloutPercent={rollout!r}, expected 100" if not isinstance(rollout, int) or isinstance(rollout, bool) or rollout != 100 else "",
        f"live latest.json invalid or missing win32-x64 installer.url: {installer_url!r}" if win_layout == WIN_LAYOUT_APP_V1 and not _is_valid_installer_url(installer_url) else "",
        f"live latest.json invalid or missing win32-x64 installer.sha256: {installer_sha256!r}" if win_layout == WIN_LAYOUT_APP_V1 and not SHA256_HEX_RE.match(installer_sha256) else "",
        f"live latest.json has no win32-x64 delta from {base_version!r} to {target_version!r}" if (win_layout == WIN_LAYOUT_VERSIONED_V2 or (win_layout == WIN_LAYOUT_APP_V1 and _is_adr011_base(base_version))) and not deltas and not allow_full_fallback else "",
    ) if e)
    return {
        "ok": not errors, "skipReason": staged_skip_reason(manifest, errors), "liveVersion": live_ver, "rolloutPercent": rollout, "winInstallLayout": win_layout,
        "installerUrl": installer_url, "installerSha256": installer_sha256, "installerSize": installer.get("size"),
        "treeSha256": str(win.get("treeSha256", "")).strip().lower() if isinstance(win, dict) else "",
        "revokedKeyIds": manifest.get("revokedKeyIds") if isinstance(manifest.get("revokedKeyIds"), list) else [],
        "matchingDelta": deltas[0] if deltas else None, "errors": errors,
    }

def parse_machine_marker(raw: str) -> dict[str, Any]:
    layout = version = app = sha256 = ""
    owned: list[str] = []
    for f in (ln.strip() for ln in raw.lstrip("\ufeff").splitlines()):
        if f in (LAYOUT_V1, LAYOUT_V2):
            layout = f
        elif f.startswith("zan="):
            version = f[4:].strip()
        elif f.startswith("app="):
            app = f[4:].strip()
        elif f.startswith("sha256="):
            sha256 = f[7:].strip().lower()
        elif f.startswith("owned="):
            owned.extend(n for item in f[6:].split(",") if (n := item.strip()) and n not in owned)
    legacy_owned = [n for n in owned if n != "Application"]
    if layout == LAYOUT_V1:
        app, owned = "Application", ["Application", *legacy_owned]
    elif layout == LAYOUT_V2 and app and app not in owned:
        owned.append(app)
    return {"layout": layout, "version": version, "app": app, "owned": owned, "legacyOwned": legacy_owned, "sha256": sha256}

def parse_current_pointer(raw: str) -> dict[str, str]:
    data = json.loads(raw.lstrip("\ufeff"))
    if not isinstance(data, dict):
        raise ValueError("current.json must be a JSON object")
    v, a, u = str(data.get("version", "")).strip(), str(data.get("appDir", "")).strip(), str(data.get("updatedAt", "")).strip()
    if not v or not a:
        raise ValueError(f"incomplete current.json: {data!r}")
    return {"version": v, "appDir": a, "updatedAt": u}

def _read_bundle_version(path: Path) -> str:
    try:
        return str(json.loads(path.read_bytes().removeprefix(b"\xef\xbb\xbf").decode("utf-8")).get("version", "")).strip() if path.is_file() else ""
    except (OSError, ValueError, TypeError):
        return ""

def _is_launchable_app(install_root: Path, app_name: str) -> bool:
    app_dir = install_root / app_name if app_name else None
    if not app_dir or not app_dir.is_dir() or not (app_dir / "chrome.exe").is_file():
        return False
    ver = _read_bundle_version(app_dir / "zan-version.json")
    return bool(ver) and (app_name == "Application" or app_name == f"app-{ver}")

def resolve_expected_active_app(install_root: Path, *, strict_current: bool = False) -> str | None:
    """Mirror updater/pion/src/resolve.pion resolve_active_app_dir for machine v1 (ADR-011) and v2 (ADR-010)."""
    mp, sp, pp = install_root / ".zan-installed", install_root / ".zan-staging", install_root / "current.json"
    marker = parse_machine_marker(mp.read_text(encoding="utf-8")) if mp.is_file() else {}
    staging = parse_machine_marker(sp.read_text(encoding="utf-8")) if sp.is_file() else {}
    if marker.get("layout") == LAYOUT_V2 or staging.get("layout") == LAYOUT_V2:
        pointer_app = ""
        if pp.is_file():
            try:
                ptr = parse_current_pointer(pp.read_text(encoding="utf-8"))
                if ptr["appDir"] == f"app-{ptr['version']}" and (install_root / ptr["appDir"]).is_dir():
                    pointer_app = ptr["appDir"]
            except (OSError, ValueError):
                pass
        for active in (pointer_app, marker.get("app", ""), "Application"):
            if _is_launchable_app(install_root, active):
                return active
            if strict_current:
                break
        return None
    return "Application" if _is_launchable_app(install_root, "Application") else None

def _check_root_integrity(install_root: Path) -> list[str]:
    errs = [f"missing root binary {rb}" for rb in ROOT_BINARIES if not (install_root / rb).is_file() or (install_root / rb).is_symlink()]
    if os.path.lexists(install_root / ".zan-staging"):
        errs.append("residual .zan-staging marker present")
    return errs

def validate_v1_layout(install_root: Path, expected_version: str, display_version: str, *, forbid_current_json: bool = False) -> dict[str, Any]:
    mf = install_root / ".zan-installed"
    bver = _read_bundle_version(install_root / "Application" / "zan-version.json")
    marker = parse_machine_marker(mf.read_text(encoding="utf-8")) if mf.is_file() else {}
    errors = _check_root_integrity(install_root) + [e for e in (
        f"missing {install_root / 'Application' / 'chrome.exe'}" if not (install_root / "Application" / "chrome.exe").is_file() else "",
        f"Application/zan-version.json={bver!r}, want {expected_version!r}" if bver != expected_version else "",
        f".zan-installed={marker!r}, want {LAYOUT_V1} zan={expected_version!r}" if marker.get("layout") != LAYOUT_V1 or marker.get("version") != expected_version else "",
        "unexpected current.json in v1 layout" if forbid_current_json and (install_root / "current.json").exists() else "",
        f"HKLM DisplayVersion={display_version!r}, want {expected_version!r}" if display_version != expected_version else "",
    ) if e]
    return {"ok": not errors, "layout": marker.get("layout", ""), "bundleVersion": bver, "displayVersion": display_version, "errors": errors}

def validate_v2_layout(install_root: Path, expected_version: str, display_version: str, *, require_shell_dll: bool = False) -> dict[str, Any]:
    expected_app = f"app-{expected_version}"
    app_dir = install_root / expected_app
    bver = _read_bundle_version(app_dir / "zan-version.json")
    ptr, ptr_err, pp = {}, "", install_root / "current.json"
    if not pp.is_file():
        ptr_err = "missing current.json"
    else:
        try:
            ptr = parse_current_pointer(pp.read_text(encoding="utf-8"))
            if ptr["appDir"] != expected_app or ptr["version"] != expected_version:
                ptr_err = f"current.json mismatch: {ptr!r}, want {expected_app}/{expected_version}"
        except (OSError, ValueError) as exc:
            ptr_err = f"invalid current.json: {exc}"
    mp = install_root / ".zan-installed"
    marker = parse_machine_marker(mp.read_text(encoding="utf-8")) if mp.is_file() else {}
    residual = sorted(p.name for p in install_root.iterdir() if p.name.lower().startswith(".staging-")) if install_root.is_dir() else []
    errors = _check_root_integrity(install_root) + [e for e in (
        f"missing {app_dir / 'chrome.exe'}" if not (app_dir / "chrome.exe").is_file() else "",
        f"missing {app_dir / 'zan_invar_shell.dll'}" if require_shell_dll and not (app_dir / "zan_invar_shell.dll").is_file() else "",
        f"{expected_app}/zan-version.json={bver!r}, want {expected_version!r}" if bver != expected_version else "",
        ptr_err,
        f".zan-installed mismatch: {marker!r}, want {LAYOUT_V2}/{expected_version}/{expected_app}" if marker.get("layout") != LAYOUT_V2 or marker.get("version") != expected_version or marker.get("app") != expected_app or expected_app not in marker.get("owned", []) else "",
        f"HKLM DisplayVersion={display_version!r}, want {expected_version!r}" if display_version != expected_version else "",
        f"residual staging directories: {residual}" if residual else "",
    ) if e]
    return {"ok": not errors, "layout": marker.get("layout", ""), "current": ptr, "marker": marker, "bundleVersion": bver, "displayVersion": display_version, "residualStaging": residual, "errors": errors}


def _norm_win_path(p: str) -> str:
    return p.strip().replace("/", "\\").rstrip("\\").lower()


def is_task_absent(task_query_rc: int, task_query_stderr: str = "") -> bool:
    return task_query_rc == 1 and "access is denied" not in task_query_stderr.lower()


def _list_residual_updater_stages(updater_data_dir: Path | None) -> list[str]:
    if updater_data_dir is None or not updater_data_dir.is_dir():
        return []
    return sorted(p.name for p in updater_data_dir.iterdir() if p.name.lower().startswith(("stage-", "apply-")))


def validate_adr011_layout(
    install_root: Path,
    expected_version: str,
    display_version: str,
    *,
    require_shell_dll: bool = True,
    allowed_busy_legacy_apps: tuple[str, ...] = (),
) -> dict[str, Any]:
    base = validate_v1_layout(install_root, expected_version, display_version, forbid_current_json=True)
    mf = install_root / ".zan-installed"
    marker = parse_machine_marker(mf.read_text(encoding="utf-8")) if mf.is_file() else {}
    entries = sorted(p.name for p in install_root.iterdir()) if install_root.is_dir() else []
    residual_temp = [n for n in entries if n.lower().startswith(("application.old", "application.staging", ".staging-", ".trash-"))]
    legacy_dirs = [n for n in entries if n.lower().startswith("app-")]
    allowed_lower = {a.lower() for a in allowed_busy_legacy_apps}
    unexpected_legacy = [n for n in legacy_dirs if n.lower() not in allowed_lower]
    tracked_legacy = list(marker.get("legacyOwned", []))
    tracked_lower = {n.lower() for n in tracked_legacy}
    legacy_lower = {n.lower() for n in legacy_dirs}
    missing_tracked = [n for n in legacy_dirs if n.lower() in allowed_lower and n.lower() not in tracked_lower]
    stale_owned = [n for n in tracked_legacy if n.lower() not in legacy_lower]
    shell_dll = install_root / "Application" / "zan_invar_shell.dll"
    resolved = resolve_expected_active_app(install_root, strict_current=True)
    errors = list(base["errors"]) + [e for e in (
        f"missing {shell_dll}" if require_shell_dll and (not shell_dll.is_file() or shell_dll.is_symlink()) else "",
        f"residual temporary directories: {residual_temp}" if residual_temp else "",
        f"residual legacy app-* directories: {unexpected_legacy}" if unexpected_legacy else "",
        f"busy legacy app-* missing from .zan-installed owned=: {missing_tracked}" if missing_tracked else "",
        f"stale .zan-installed owned= entries not on disk: {stale_owned}" if stale_owned else "",
        f"strict launcher resolution={resolved!r}, want 'Application'" if resolved != "Application" else "",
    ) if e]
    return {
        "ok": not errors, "layout": marker.get("layout", ""), "marker": marker,
        "bundleVersion": base["bundleVersion"], "displayVersion": display_version,
        "legacyAppDirs": legacy_dirs, "residualTempDirs": residual_temp,
        "resolvedActiveApp": resolved, "errors": errors,
    }


ZERO_UAC_SERVICE_MIN_VERSION = "0.5.29"
UPDATE_INBOX_NAME_RE = re.compile(r"^ZanUpdateInbox-[0-9a-f]{32}$")


def version_registers_update_service(version: str) -> bool:
    """0.5.29+ fresh Setup and 0.5.29+ incremental machine-apply register/retain ZanUpdateService for 0-UAC updates."""
    return compare_semver(version, ZERO_UAC_SERVICE_MIN_VERSION) >= 0


def expect_service_after_adr011_upgrade(
    *,
    base_version: str,
    target_version: str,
    base_is_v2: bool = False,
    full_fallback_observed: bool = False,
) -> bool:
    """Whether ZanUpdateService should be registered after upgrading base_version -> target_version.

    - Legacy v2 handoff or full-installer fallback runs target_version Setup /S directly, so target_version >= 0.5.29 registers it.
    - ADR-011 incremental machine-apply runs base_version's zan-updater.exe: only a 0.5.29+ base updater
      registers/retains ZanUpdateService (e.g. 0.5.27 -> 0.5.29 runs <0.5.29 updater and leaves it absent;
      0.5.29 -> 0.5.30+ runs 0.5.29+ updater and registers/retains it via machine_delta).
    """
    if base_is_v2 or full_fallback_observed:
        return version_registers_update_service(target_version)
    return version_registers_update_service(base_version) and version_registers_update_service(target_version)


def validate_adr011_retirement(
    *,
    service_query_rc: int,
    task_query_rc: int,
    update_inbox_reg_value: str | None,
    residual_inbox_dirs: list[str],
    task_query_stderr: str = "",
    residual_updater_stages: list[str] = (),
    expect_service: bool = False,
) -> dict[str, Any]:
    inbox_dirs = list(residual_inbox_dirs)
    if expect_service:
        service_err = (
            f"{SERVICE_NAME} not registered (sc query rc={service_query_rc}, want 0)"
            if service_query_rc != 0
            else ""
        )
        valid_inbox_name = isinstance(update_inbox_reg_value, str) and bool(UPDATE_INBOX_NAME_RE.match(update_inbox_reg_value))
        inbox_reg_err = (
            f"HKLM UpdateInboxName missing or invalid (got {update_inbox_reg_value!r}, want ^ZanUpdateInbox-[0-9a-f]{{32}}$)"
            if not valid_inbox_name
            else ""
        )
        inbox_dir_err = (
            f"ProgramData inbox dirs={inbox_dirs!r}, want exact match [{update_inbox_reg_value!r}]"
            if valid_inbox_name and inbox_dirs != [update_inbox_reg_value]
            else ""
        )
    else:
        service_err = (
            f"{SERVICE_NAME} still registered (sc query rc={service_query_rc}, want 1060)"
            if service_query_rc != 1060
            else ""
        )
        inbox_reg_err = (
            f"HKLM UpdateInboxName still present: {update_inbox_reg_value!r}"
            if update_inbox_reg_value is not None
            else ""
        )
        inbox_dir_err = (
            f"residual legacy ProgramData inbox dirs: {inbox_dirs}"
            if inbox_dirs
            else ""
        )
    errors = [e for e in (
        service_err,
        f"{TASK_NAME} still registered or query failed (schtasks rc={task_query_rc}, stderr={task_query_stderr!r})" if not is_task_absent(task_query_rc, task_query_stderr) else "",
        inbox_reg_err,
        inbox_dir_err,
        f"residual ProgramData/Zan/Updater stage/apply dirs: {list(residual_updater_stages)}" if residual_updater_stages else "",
    ) if e]
    return {
        "ok": not errors, "expectService": expect_service, "serviceQueryRc": service_query_rc, "taskQueryRc": task_query_rc,
        "updateInboxRegValue": update_inbox_reg_value, "residualInboxDirs": inbox_dirs,
        "residualUpdaterStages": list(residual_updater_stages), "errors": errors,
    }


def validate_windows_integration(
    install_root: Path,
    expected_version: str,
    reg_state: dict[str, str | None],
    shortcuts: dict[str, str],
    *,
    expect_service: bool = False,
) -> dict[str, Any]:
    root_norm = _norm_win_path(str(install_root))
    want_launcher = f"{root_norm}\\zanlauncher.exe"
    want_uninst = f"{root_norm}\\uninstall.exe"
    want_smi_cmd = f'"{want_launcher}"'
    want_html_cmd = f'"{want_launcher}" --single-argument %1'
    want_reg_app = r"software\clients\startmenuinternet\zan\capabilities"
    smi_cmd = str(reg_state.get("StartMenuInternetCommand") or "").strip().lower()
    html_cmd = str(reg_state.get("ZanHTMLCommand") or "").strip().lower()
    reg_app = str(reg_state.get("RegisteredApplicationsZan") or "").strip().lower()
    inst_loc = _norm_win_path(str(reg_state.get("InstallLocation") or ""))
    disp_ver = str(reg_state.get("DisplayVersion") or "").strip()
    inbox_val = reg_state.get("UpdateInboxName")
    sm_zan = _norm_win_path(str(shortcuts.get("startMenuZan") or ""))
    desk_zan = _norm_win_path(str(shortcuts.get("desktopZan") or ""))
    sm_uninst = _norm_win_path(str(shortcuts.get("startMenuUninstall") or ""))
    if expect_service:
        inbox_err = (
            f"HKLM UpdateInboxName must match ^ZanUpdateInbox-[0-9a-f]{{32}}$, got {inbox_val!r}"
            if not (isinstance(inbox_val, str) and UPDATE_INBOX_NAME_RE.match(inbox_val))
            else ""
        )
    else:
        inbox_err = f"HKLM UpdateInboxName must be absent, got {inbox_val!r}" if inbox_val is not None else ""
    errors = [e for e in (
        f"HKLM DisplayVersion={disp_ver!r}, want {expected_version!r}" if disp_ver != expected_version else "",
        f"HKLM InstallLocation={inst_loc!r}, want {root_norm!r}" if inst_loc != root_norm else "",
        inbox_err,
        f"HKLM StartMenuInternet command={smi_cmd!r}, want {want_smi_cmd!r}" if smi_cmd != want_smi_cmd else "",
        f"HKLM ZanHTML command={html_cmd!r}, want {want_html_cmd!r}" if html_cmd != want_html_cmd else "",
        f"HKLM RegisteredApplications\\Zan={reg_app!r}, want {want_reg_app!r}" if reg_app != want_reg_app else "",
        f"Start Menu Zan.lnk target={sm_zan!r}, want {want_launcher!r}" if sm_zan != want_launcher else "",
        f"Desktop Zan.lnk target={desk_zan!r}, want {want_launcher!r}" if desk_zan != want_launcher else "",
        f"Start Menu Uninstall Zan.lnk target={sm_uninst!r}, want {want_uninst!r}" if sm_uninst != want_uninst else "",
        "integration target references legacy app-* directory" if any("app-" in v for v in (smi_cmd, html_cmd, sm_zan, desk_zan)) else "",
    ) if e]
    return {"ok": not errors, "expectService": expect_service, "registry": reg_state, "shortcuts": shortcuts, "errors": errors}


def validate_uninstall_zero_residue(
    *,
    install_root_exists: bool,
    service_query_rc: int,
    task_query_rc: int,
    residual_reg_keys: list[str],
    residual_shortcuts: list[str],
    residual_inbox_dirs: list[str],
    profile_intact: bool,
    task_query_stderr: str = "",
    residual_updater_stages: list[str] = (),
) -> dict[str, Any]:
    errors = [e for e in (
        "install root directory still exists after uninstall" if install_root_exists else "",
        f"{SERVICE_NAME} still registered after uninstall (rc={service_query_rc})" if service_query_rc != 1060 else "",
        f"{TASK_NAME} still registered or query failed after uninstall (rc={task_query_rc}, stderr={task_query_stderr!r})" if not is_task_absent(task_query_rc, task_query_stderr) else "",
        f"residual HKLM registry entries after uninstall: {residual_reg_keys}" if residual_reg_keys else "",
        f"residual shortcuts after uninstall: {residual_shortcuts}" if residual_shortcuts else "",
        f"residual ProgramData inbox dirs after uninstall: {residual_inbox_dirs}" if residual_inbox_dirs else "",
        f"residual ProgramData/Zan/Updater stage/apply dirs after uninstall: {list(residual_updater_stages)}" if residual_updater_stages else "",
        "user profile sentinel files were not preserved across uninstall" if not profile_intact else "",
    ) if e]
    return {
        "ok": not errors, "installRootExists": install_root_exists,
        "serviceQueryRc": service_query_rc, "taskQueryRc": task_query_rc,
        "residualRegKeys": list(residual_reg_keys), "residualShortcuts": list(residual_shortcuts),
        "residualInboxDirs": list(residual_inbox_dirs), "residualUpdaterStages": list(residual_updater_stages),
        "profileIntact": profile_intact, "errors": errors,
    }


ROOT_RESIDUE_RE = re.compile(r"^(?:application\.staging|\.zan-staging|.+\.new|.+\.old\d*)$", re.IGNORECASE)
SELF_BACKUP_RE = re.compile(r"^zan-updater\.exe\.old\d*$", re.IGNORECASE)


def classify_root_update_residue(entries: list[tuple[str, bool]]) -> dict[str, Any]:
    """Classify `<root>` (name, is_dir) entries left by a machine delta swap.

    machine-apply renames the running PF64 zan-updater.exe to `zan-updater.exe.old*` and cannot delete its own
    mapped image; the next Setup or machine-apply removes it. Every other `.old*`/`.new`/staging entry is residue.
    """
    residue = sorted((n, d) for n, d in entries if ROOT_RESIDUE_RE.match(n))
    deferred = [n for n, d in residue if not d and SELF_BACKUP_RE.match(n)]
    unexpected = [n for n, _ in residue if n not in deferred]
    return {"ok": not unexpected, "deferredSelfBackups": deferred, "unexpectedResidue": unexpected,
            "errors": [f"residual update stage/old entries under install root: {unexpected}"] if unexpected else []}


def evaluate_machine_delta_pending(
    pending: dict[str, Any], status: dict[str, Any], base_version: str, target_version: str, *,
    install_root: Path | str, profile: Path | str, preflight: dict[str, Any], allow_full_fallback: bool = False,
) -> dict[str, Any]:
    """Validate the ADR-011 machine offer staged by the real `zan-updater.exe check` (v0.5.15 semantics).

    v0.5.15 `machine_stage_payload` (updater/pion/src/machine_client.pion) always records machine offers with
    `method="installer"` (the PF64 transaction carrier); the delta layer is `deltaFromVersion == base`, a
    `<profile>\\updates\\staged\\Zan-Delta-<target>-from-<base>-win32-x64.zdelta` payload whose `installerSha256`
    and `downloadedBytes` are the signed delta's `sha256`/`size`, and status.json `layer="delta"`.
    """
    layer = str(status.get("layer", "")).strip()
    staged, env = str(pending.get("stagedPath", "")), str(pending.get("envelopePath", ""))
    staged_dir = _norm_win_path(str(profile)) + "\\updates\\staged"
    delta_from = str(pending.get("deltaFromVersion", "")).strip()
    dl, full = pending.get("downloadedBytes"), pending.get("fullArchiveBytes")
    md = preflight.get("matchingDelta") if isinstance(preflight.get("matchingDelta"), dict) else {}
    want_delta = f"zan-delta-{target_version}-from-{base_version}-win32-x64.zdelta"
    want_full = f"zan-setup-{target_version}-win32-x64.exe"
    is_delta = layer == "delta" and delta_from == base_version and _norm_win_path(staged) == f"{staged_dir}\\{want_delta}"
    is_full = allow_full_fallback and layer == "full" and not delta_from and _norm_win_path(staged) == f"{staged_dir}\\{want_full}"
    want_sha, want_size = (str(md.get("sha256", "")).lower(), md.get("size")) if is_delta else (preflight.get("installerSha256", ""), preflight.get("installerSize"))
    # machine_paths(): a delta offer's envelope is Zan-Delta-<v>-latest.json, a full offer's Zan-Setup-<v>-latest.json.
    want_env = f"{staged_dir}\\zan-{'delta' if is_delta or (layer == 'delta' and not is_full) else 'setup'}-{target_version}-latest.json"
    errors = [e for e in (
        f"status.state={status.get('state')!r}, want 'staged_app'" if status.get("state") != "staged_app" else "",
        f"status.currentVersion={status.get('currentVersion')!r}, want {base_version!r}" if status.get("currentVersion") != base_version else "",
        f"status.availableVersion={status.get('availableVersion')!r}, want {target_version!r}" if status.get("availableVersion") != target_version else "",
        f"pending.version={pending.get('version')!r}, want {target_version!r}" if pending.get("version") != target_version else "",
        f"pending.fromVersion={pending.get('fromVersion')!r}, want {base_version!r}" if pending.get("fromVersion") != base_version else "",
        f"pending.method={pending.get('method')!r}, want 'installer' (machine offer carrier)" if pending.get("method") != "installer" else "",
        f"pending.installPath={pending.get('installPath')!r}, want {str(install_root)!r}" if _norm_win_path(str(pending.get("installPath", ""))) != _norm_win_path(str(install_root)) else "",
        "" if is_delta or is_full else f"not this profile's {base_version}->{target_version} zdelta offer: layer={layer!r} deltaFromVersion={delta_from!r} stagedPath={staged!r} (allow_full_fallback={allow_full_fallback})",
        f"pending.envelopePath={env!r}, want {want_env!r}" if _norm_win_path(env) != want_env else "",
        f"fullArchiveBytes={full!r}, want live latest.json installer size {preflight.get('installerSize')!r}"
        if not isinstance(preflight.get("installerSize"), int) or full != preflight.get("installerSize") else "",
        f"pending.installerSha256={pending.get('installerSha256')!r}, want signed {'delta' if is_delta else 'installer'} sha256 {want_sha!r}"
        if not want_sha or str(pending.get("installerSha256", "")).lower() != want_sha else "",
        f"pending.downloadedBytes={dl!r}, want signed size {want_size!r}" if not isinstance(want_size, int) or dl != want_size else "",
        f"pending.treeSha256={pending.get('treeSha256')!r}, want live latest.json {preflight.get('treeSha256')!r}"
        if not preflight.get("treeSha256") or pending.get("treeSha256") != preflight.get("treeSha256") else "",
        f"downloadedBytes={dl!r} fullArchiveBytes={full!r}: want 0 < downloaded" + (" < full" if is_delta else "")
        if not (isinstance(dl, int) and isinstance(full, int) and dl > 0 and (dl < full if is_delta else True)) else "",
        f"status bytes {status.get('downloadedBytes')!r}/{status.get('fullArchiveBytes')!r} != pending {dl!r}/{full!r}"
        if status.get("downloadedBytes") != dl or status.get("fullArchiveBytes") != full else "",
    ) if e]
    return {
        "ok": not errors, "layer": "delta" if is_delta else ("full" if is_full else layer), "fullFallbackObserved": is_full,
        "applyFlag": "--delta" if is_delta else "--installer", "downloadedBytes": dl, "fullArchiveBytes": full,
        "installerSha256": pending.get("installerSha256", ""), "treeSha256": pending.get("treeSha256", ""),
        "envelopePath": env, "stagedPath": staged, "errors": errors,
    }


def read_watermark_state(path: Path) -> dict[str, Any]:
    """Raw watermark state: `missing` is never conflated with `{}` or a corrupt file."""
    try:
        raw = path.read_bytes()
    except FileNotFoundError:
        return {"state": "missing", "sha256": "", "parsed": None}
    try:
        parsed = json.loads(raw.decode("utf-8").lstrip("\ufeff"))
        state = "valid" if isinstance(parsed, dict) else "corrupt"
    except (UnicodeDecodeError, ValueError):
        parsed, state = None, "corrupt"
    return {"state": state, "sha256": hashlib.sha256(raw).hexdigest(), "parsed": parsed if state == "valid" else None}


def _valid_key_ids(raw: Any) -> list[str] | None:
    if raw is None:
        return []
    if not isinstance(raw, list) or not all(isinstance(i, str) and i and i == i.strip() for i in raw):
        return None
    return raw


def read_verified_check_revocations(updater_profile: Path) -> list[str]:
    """Root-authorized key revocations the real updater persisted to updates/state.json after Ed25519-verifying the live
    manifest (update_workflow.pion verified_release_for_update). Missing/null revokedKeyIds means none; anything else
    that is not a clean list of non-empty, unpadded strings fails."""
    path = updater_profile / "updates" / "state.json"
    try:
        state = json.loads(path.read_bytes().decode("utf-8").lstrip("\ufeff"))
    except (OSError, UnicodeDecodeError, ValueError) as exc:
        raise ValueError(f"updater state {path}: {exc}") from exc
    if not isinstance(state, dict):
        raise ValueError(f"updater state {path} is not a JSON object")
    if (ids := _valid_key_ids(state.get("revokedKeyIds"))) is None:
        raise ValueError(f"updater state {path} has invalid revokedKeyIds: {state.get('revokedKeyIds')!r}")
    return ids


def refusal_watermark_error(before: dict[str, Any], after: dict[str, Any], verified_ids: list[str] | tuple[str, ...]) -> str:
    """'' when the watermark is exactly what v0.5.15 machine_verify_release leaves before machine-apply refuses: it
    computes sorted(old ∪ verified) (manifest.pion check_manifest_policy) and rewrites the watermark iff that array
    differs from the old one, never moving high water. A corrupt baseline or invalid baseline revokedKeyIds fails."""
    verified = _valid_key_ids(list(verified_ids)) if isinstance(verified_ids, (list, tuple)) else None
    if verified is None:
        return f"invalid verified revocations: {verified_ids!r}"
    b = before.get("parsed") or {}
    rb = _valid_key_ids(b.get("revokedKeyIds")) if before.get("state") in ("missing", "valid") else None
    hv, hp = b.get("highWaterVersion"), b.get("highWaterPublishedAt")
    # machine_state.pion parse_machine_watermark: version and time come as a pair, and no high water needs revocations.
    if rb is None or (before.get("state") == "valid" and (set(b) - {"highWaterVersion", "highWaterPublishedAt", "revokedKeyIds"}
                                                          or bool(hv) != bool(hp) or (not hv and not rb))):
        return f"invalid baseline watermark state={before.get('state')!r} parsed={before.get('parsed')!r}"
    expected = sorted(set(rb) | set(verified))
    if rb == expected:
        return "" if before == after else "watermark changed by refused apply"
    if before == after:
        return f"refused apply did not persist verified revocations {expected}"
    a = after.get("parsed") or {}
    errs = [e for e in (
        f"watermark state={after.get('state')!r} after revocation write" if after.get("state") != "valid" else "",
        f"unexpected watermark keys {sorted(set(a) - {'highWaterVersion', 'highWaterPublishedAt', 'revokedKeyIds'})}"
        if set(a) - {"highWaterVersion", "highWaterPublishedAt", "revokedKeyIds"} else "",
        "watermark high water moved" if any(a.get(k, "") != b.get(k, "") for k in ("highWaterVersion", "highWaterPublishedAt")) else "",
        f"watermark revokedKeyIds={a.get('revokedKeyIds')!r}, want {expected}" if a.get("revokedKeyIds") != expected else "",
    ) if e]
    return "; ".join(errs)


def diff_install_trees(before: dict[str, str], after: dict[str, str]) -> list[str]:
    return sorted(
        [f"+{k}" for k in after.keys() - before.keys()] + [f"-{k}" for k in before.keys() - after.keys()]
        + [f"~{k}" for k in before.keys() & after.keys() if before[k] != after[k]]
    )


def evaluate_busy_refusal(
    exit_code: int, before: dict[str, Any], after: dict[str, Any], base_version: str, *, allowed_revocations: list[str] | tuple[str, ...] = (),
) -> dict[str, Any]:
    """machine-apply with the base browser alive must exit 3 and leave the whole machine install untouched:
    every path/type/SHA-256 under the install root, the HKLM registration and the watermark."""
    tree_diff = diff_install_trees(before.get("tree", {}), after.get("tree", {}))
    reg_diff = sorted(k for k in set(before.get("registry", {})) | set(after.get("registry", {})) if before.get("registry", {}).get(k) != after.get("registry", {}).get(k))
    wm_b, wm_a = before.get("watermark", {}), after.get("watermark", {})
    wm_err = refusal_watermark_error(wm_b, wm_a, allowed_revocations)
    wm_revocation = wm_b != wm_a and not wm_err
    errors = [e for e in (
        f"busy machine-apply exited {exit_code}, want {MACHINE_BUSY_EXIT}" if exit_code != MACHINE_BUSY_EXIT else "",
        "empty install tree snapshot" if not before.get("tree") else "",
        f"install tree changed by refused apply: {tree_diff[:20]}" if tree_diff else "",
        f"HKLM registration changed by refused apply: {reg_diff}" if reg_diff else "",
        f"{wm_err}: {wm_b.get('state')}/{wm_b.get('sha256')} -> {wm_a.get('state')}/{wm_a.get('sha256')}" if wm_err else "",
        f"Application version after refusal={after.get('bundleVersion')!r}, want {base_version!r}" if after.get("bundleVersion") != base_version else "",
        f".zan-installed version after refusal={after.get('markerVersion')!r}, want {base_version!r}" if after.get("markerVersion") != base_version else "",
        f"HKLM DisplayVersion after refusal={after.get('registry', {}).get('DisplayVersion')!r}, want {base_version!r}" if after.get("registry", {}).get("DisplayVersion") != base_version else "",
        f"update residue after refusal: {after.get('rootResidue')}" if after.get("rootResidue") else "",
        f"ProgramData updater stages after refusal: {after.get('updaterStages')}" if after.get("updaterStages") else "",
    ) if e]
    return {
        "ok": not errors, "busyRefusalExitCode": exit_code, "treeEntries": len(after.get("tree", {})),
        "treeDiff": tree_diff[:50], "registryDiff": reg_diff, "watermarkBefore": {k: wm_b.get(k) for k in ("state", "sha256")},
        "watermarkAfter": {k: wm_a.get(k) for k in ("state", "sha256")}, "watermarkRevocationOnlyChange": wm_revocation,
        "verifiedRevocations": list(allowed_revocations) if isinstance(allowed_revocations, (list, tuple)) else allowed_revocations, "errors": errors,
    }


def evaluate_busy_refusal_for_updater_profile(
    exit_code: int, before: dict[str, Any], after: dict[str, Any], base_version: str, updater_profile: Path,
) -> dict[str, Any]:
    """The drill's busy-refusal check: the revocation exception trusts only what the real updater verified and persisted
    to the explicit check's updates/state.json, never the drill's own unverified preflight fetch of latest.json."""
    return evaluate_busy_refusal(exit_code, before, after, base_version, allowed_revocations=read_verified_check_revocations(updater_profile))


def run_busy_refusal_step(
    apply_cmd: list[str], base_version: str, updater_profile: Path, *,
    snapshot_fn: Callable[[], dict[str, Any]], run_fn: Callable[[list[str]], subprocess.CompletedProcess],
) -> tuple[dict[str, Any], subprocess.CompletedProcess]:
    """Snapshot -> machine-apply while the base browser is alive -> snapshot -> check against the verified state.json."""
    before = snapshot_fn()
    t_busy = time.monotonic()
    busy = run_fn(apply_cmd)
    seconds = round(time.monotonic() - t_busy, 2)
    chk = evaluate_busy_refusal_for_updater_profile(busy.returncode, before, snapshot_fn(), base_version, updater_profile)
    return {**chk, "seconds": seconds, "stderr": (busy.stderr or "").strip()[-400:]}, busy


def snapshot_install_tree(root: Path) -> dict[str, str]:
    """Relative path -> 'dir' | 'link' | file SHA-256 for everything under the install root."""
    out: dict[str, str] = {}
    for dirpath, dirnames, filenames in os.walk(root):
        for name in dirnames + filenames:
            p = Path(dirpath) / name
            rel = p.relative_to(root).as_posix()
            if p.is_symlink():
                out[rel] = "link"
            elif p.is_dir():
                out[rel] = "dir"
            else:
                h = hashlib.sha256()
                with p.open("rb") as f:
                    for chunk in iter(lambda: f.read(1 << 20), b""):
                        h.update(chunk)
                out[rel] = h.hexdigest()
    return out


MACHINE_REG_VALUES = (
    (UNINSTALL_REG_PATH, "DisplayVersion"), (UNINSTALL_REG_PATH, "EstimatedSize"), (UNINSTALL_REG_PATH, "InstallLocation"),
    (UNINSTALL_REG_PATH, "UninstallString"), (UNINSTALL_REG_PATH, "UpdateInboxName"),
    (rf"{START_MENU_INTERNET_REG_PATH}\shell\open\command", ""), (rf"{ZAN_HTML_REG_PATH}\shell\open\command", ""), (REGISTERED_APPS_REG_PATH, "Zan"),
)


def snapshot_machine_state(install_root: Path, updater_data: Path, registry: dict[str, str | None]) -> dict[str, Any]:
    mf = install_root / ".zan-installed"
    tree = snapshot_install_tree(install_root) if install_root.is_dir() else {}
    return {
        "tree": tree, "registry": dict(registry),
        "bundleVersion": _read_bundle_version(install_root / "Application" / "zan-version.json"),
        "markerVersion": parse_machine_marker(mf.read_text(encoding="utf-8")).get("version", "") if mf.is_file() else "",
        "watermark": read_watermark_state(updater_data / "watermark.json"),
        "rootResidue": sorted(r for r in tree if "/" not in r and (ROOT_RESIDUE_RE.match(r) or r.lower().startswith(".staging-"))),
        "updaterStages": _list_residual_updater_stages(updater_data),
    }


# ---- MV3 extension + chrome.storage.local + NativeMessaging persistence probe ----
# Fixed RSA-2048 SubjectPublicKeyInfo so the unpacked drill extension has a stable ID on every host and run.
DRILL_EXTENSION_KEY = (
    "MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAwGsMxzFTnefjCmDGzHiRGnuciSkZwftZYVLxPH805lDjhrZGPkg3QNR8WWXGmkrvDiuuzNzo"
    "ymkpU+3WOfPQ7AbW2+hId/Pm633aZI1ON40cST+M779pP6e9c1i/hS5gsFg3bC+BdmhN5tQuNY8XdASwC37yvQyiW8GcoOdDq5Y91sskF58vYlhh+Ci"
    "k/zty2kPk6h+lijHGn0YXrcsF5eJhP/GiDHqUvcCKH/WNlPktyuijHJVoUvOmc9rGaw9775JzdvSSgwCZXITjp9dxrci4EJf4r32J1Gs9TVp0OxcWB2N"
    "DNe7t4A1BQqOH9JhNk/BNVmJGM6i+OinHg0zFbQIDAQAB"
)
# Chromium (and therefore Zan) reads Windows NativeMessaging hosts from the Google Chrome registry path.
NMH_HKCU_PARENT = r"Software\Google\Chrome\NativeMessagingHosts"
NMH_NAME_PREFIX = "surf.afk.zan.drill_nmh_"
NMH_NAME_RE = re.compile(r"^[a-z0-9_]+(\.[a-z0-9_]+)*$")


def chromium_extension_id(public_key_b64: str) -> str:
    digest = hashlib.sha256(base64.b64decode(public_key_b64)).hexdigest()[:32]
    return "".join(chr(ord("a") + int(c, 16)) for c in digest)


def nmh_host_name(nonce: str) -> str:
    name = f"{NMH_NAME_PREFIX}{nonce.lower()}"
    _req(bool(NMH_NAME_RE.match(name)), f"invalid NativeMessaging host name {name!r}")
    return name


def write_drill_extension(ext_dir: Path, host_name: str) -> str:
    ext_dir.mkdir(parents=True, exist_ok=True)
    manifest = {
        "manifest_version": 3, "name": "Zan Upgrade Drill", "version": "1.0", "key": DRILL_EXTENSION_KEY,
        "permissions": ["storage", "nativeMessaging"], "background": {"service_worker": "background.js"},
    }
    (ext_dir / "manifest.json").write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    (ext_dir / "background.js").write_text("chrome.runtime.onInstalled.addListener(() => {});\n", encoding="utf-8")
    (ext_dir / "drill.html").write_text('<!doctype html><html><head><title>Zan Extension Drill</title><script src="drill.js"></script></head><body></body></html>\n', encoding="utf-8")
    (ext_dir / "drill.js").write_text(
        f"const HOST = {json.dumps(host_name)};\n"
        "window.__extDrill = async (mode, sentinel, ping) => {\n"
        "  if (mode === 'write') await chrome.storage.local.set({zanDrillSentinel: sentinel});\n"
        "  const got = await chrome.storage.local.get('zanDrillSentinel');\n"
        "  let native = null, nativeError = '';\n"
        "  try { native = await chrome.runtime.sendNativeMessage(HOST, {ping}); } catch (e) { nativeError = String((e && e.message) || e); }\n"
        "  return {id: chrome.runtime.id, manifestVersion: chrome.runtime.getManifest().manifest_version,\n"
        "          stored: got.zanDrillSentinel || '', native, nativeError: nativeError || (chrome.runtime.lastError ? chrome.runtime.lastError.message : '')};\n"
        "};\n",
        encoding="utf-8",
    )
    return chromium_extension_id(DRILL_EXTENSION_KEY)


def write_native_host(host_dir: Path, host_name: str, ext_id: str, host_nonce: str, python_exe: str) -> Path:
    host_dir.mkdir(parents=True, exist_ok=True)
    script = host_dir / "nmh_echo.py"
    script.write_text(
        "import json, struct, sys\n"
        f"NONCE = {json.dumps(host_nonce)}\n"
        "hdr = sys.stdin.buffer.read(4)\n"
        "if len(hdr) == 4:\n"
        "    msg = json.loads(sys.stdin.buffer.read(struct.unpack('<I', hdr)[0]).decode('utf-8'))\n"
        "    out = json.dumps({'echo': msg.get('ping', ''), 'nonce': NONCE}).encode('utf-8')\n"
        "    sys.stdout.buffer.write(struct.pack('<I', len(out)) + out)\n"
        "    sys.stdout.buffer.flush()\n",
        encoding="utf-8",
    )
    launcher = host_dir / "nmh_echo.bat"
    launcher.write_text(f'@echo off\r\n"{python_exe}" -I -u "{script}" %*\r\n', encoding="utf-8")
    manifest = host_dir / f"{host_name}.json"
    manifest.write_text(json.dumps({
        "name": host_name, "description": "Zan upgrade drill echo host", "path": str(launcher),
        "type": "stdio", "allowed_origins": [f"chrome-extension://{ext_id}/"],
    }, indent=2), encoding="utf-8")
    return manifest


def evaluate_extension_probe(probe: Any, *, ext_id: str, sentinel: str, ping: str, host_nonce: str) -> dict[str, Any]:
    p = probe if isinstance(probe, dict) else {}
    native = p.get("native") if isinstance(p.get("native"), dict) else {}
    errors = [e for e in (
        f"unexpected extension probe result: {probe!r}" if not isinstance(probe, dict) else "",
        f"extension id={p.get('id')!r}, want {ext_id!r}" if p.get("id") != ext_id else "",
        f"extension manifest_version={p.get('manifestVersion')!r}, want 3" if p.get("manifestVersion") != 3 else "",
        f"chrome.storage.local sentinel={p.get('stored')!r}, want {sentinel!r}" if p.get("stored") != sentinel else "",
        f"NativeMessaging round-trip failed: native={p.get('native')!r} error={p.get('nativeError')!r}"
        if native.get("echo") != ping or native.get("nonce") != host_nonce else "",
    ) if e]
    return {
        "ok": not errors, "extensionId": p.get("id", ""), "extensionStorageSentinel": p.get("stored", ""),
        "nativeMessagingEcho": f"{native.get('echo', '')}|{native.get('nonce', '')}" if native else "",
        "nativeMessagingError": p.get("nativeError", ""), "errors": errors,
    }


def extension_storage_has_sentinel(profile: Path, ext_id: str, sentinel: str) -> bool:
    """Offline check that the extension's chrome.storage.local LevelDB on disk still carries the sentinel."""
    store = profile / "Default" / "Local Extension Settings" / ext_id
    if not sentinel or not store.is_dir():
        return False
    needle = sentinel.encode("utf-8")
    for f in store.iterdir():
        with contextlib.suppress(OSError):
            if f.is_file() and needle in f.read_bytes():
                return True
    return False


def extension_storage_manifest(profile: Path, ext_id: str) -> dict[str, str]:
    store = profile / "Default" / "Local Extension Settings" / ext_id
    return snapshot_install_tree(store) if store.is_dir() else {}


def _winreg_module(reg=None):
    if reg is not None:
        return reg
    import winreg
    return winreg


def _win_hkcu_key_exists(key_path: str, *, reg=None) -> bool:
    """Only FileNotFoundError means absent; access denied or any other OSError is an error, never 'deleted'."""
    wr = _winreg_module(reg)
    try:
        with wr.OpenKey(wr.HKEY_CURRENT_USER, key_path, 0, wr.KEY_READ):
            return True
    except FileNotFoundError:
        return False


def _win_register_native_host(host_name: str, manifest: Path, *, on_created, reg=None) -> str:
    """Create exactly this run's HKCU host key. Refuses an existing key, records ownership the moment the key exists
    (on_created) and rolls the key back if writing its manifest path fails."""
    _req(host_name.startswith(NMH_NAME_PREFIX) and bool(NMH_NAME_RE.match(host_name)), f"invalid drill host name {host_name!r}")
    wr = _winreg_module(reg)
    key = rf"{NMH_HKCU_PARENT}\{host_name}"
    _req(not _win_hkcu_key_exists(key, reg=wr), f"HKCU NativeMessaging key already exists, refusing to take it over: {key}")
    wr.CreateKeyEx(wr.HKEY_CURRENT_USER, key, 0, wr.KEY_WRITE).Close()
    on_created(key)
    try:
        with wr.OpenKey(wr.HKEY_CURRENT_USER, key, 0, wr.KEY_WRITE) as k:
            wr.SetValueEx(k, "", 0, wr.REG_SZ, str(manifest))
    except BaseException:
        with contextlib.suppress(FileNotFoundError):
            wr.DeleteKey(wr.HKEY_CURRENT_USER, key)
        raise
    return key


def _win_unregister_native_host(key: str, *, reg=None) -> None:
    _req(key.startswith(NMH_HKCU_PARENT + "\\" + NMH_NAME_PREFIX) and "\\" not in key[len(NMH_HKCU_PARENT) + 1:]
         and bool(NMH_NAME_RE.match(key[len(NMH_HKCU_PARENT) + 1:])), f"refusing to delete non-drill HKCU key {key!r}")
    wr = _winreg_module(reg)
    with contextlib.suppress(FileNotFoundError):
        wr.DeleteKey(wr.HKEY_CURRENT_USER, key)


def cleanup_native_host(key: str, *, reg=None, key_file: Path | None = None) -> dict[str, Any]:
    """Delete the drill's exact HKCU NativeMessaging key and prove it is gone (0 registry residue).
    The ownership file is removed only once absence is proven, so the workflow fallback keeps the exact key name."""
    if not key:
        return {"key": "", "removed": True}
    _win_unregister_native_host(key, reg=reg)
    _req(not _win_hkcu_key_exists(key, reg=reg), f"HKCU NativeMessaging drill key still present after cleanup: {key}")
    if key_file is not None:
        key_file.unlink(missing_ok=True)
    return {"key": key, "removed": True}


def read_explicit_check_offer(updater_profile: Path) -> str:
    """The explicit check runs against its own fresh user-data dir that no launcher-started background check ever
    sees, so the offer is read from there only: whatever a background check stages in the browser profile is ignored."""
    raw = read_text_tolerant(updater_profile / "updates" / "pending.json") or ""
    _req(bool(raw), f"explicit zan-updater.exe check staged no pending.json in {updater_profile} "
                    f"(last-delta-fallback: {read_text_tolerant(updater_profile / 'updates' / 'last-delta-fallback.log')!r})")
    return raw


def _updater_time_secs(raw: str) -> int:
    try:
        return int(datetime.datetime.strptime(raw, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=datetime.timezone.utc).timestamp())
    except ValueError:
        return -1


def validate_post_apply_status(status: dict[str, Any], target_version: str, *, base_is_v2: bool, status_before: dict[str, Any] | None = None) -> dict[str, Any]:
    state = status.get("state")
    if base_is_v2:
        ok = state != "staged_app"
        errors = [] if ok else [f"status polluted by legacy updater-status.json: {status}"]
    else:
        before = status_before or {}
        same_offer = state == "staged_app" and status.get("availableVersion") == target_version and bool(before) and all(
            status.get(k) == before.get(k) for k in ("currentVersion", "layer", "downloadedBytes", "fullArchiveBytes"))
        ok = same_offer or (state == "up_to_date" and status.get("currentVersion") == target_version)
        errors = [] if ok else [f"status={status!r}, want the applied {target_version} offer {before!r} (staged_app) or up_to_date at {target_version}"]
    return {"ok": ok, "state": state, "errors": errors}


def validate_service_dacl(sddl: str) -> dict[str, Any]:
    """Parse D: ACEs and require IU == {CC,LC,LO,RP} with zero AU grants."""
    m = re.search(r"D:([^(]*(\([^)]+\))+)", sddl)
    iu_rights: set[str] = set()
    has_au = False
    for ace in (re.findall(r"\(([^)]+)\)", m.group(1)) if m else []):
        parts = ace.split(";")
        if len(parts) == 6 and parts[0] == "A":
            if parts[5] == "AU":
                has_au = True
            elif parts[5] == "IU":
                iu_rights.update(re.findall(r"[A-Z]{2}", parts[2]))
    errors = [e for e in (
        f"IU rights={sorted(iu_rights)}, want {sorted(EXPECTED_IU_RIGHTS)}" if iu_rights != EXPECTED_IU_RIGHTS else "",
        "service DACL unexpectedly grants authenticated users (AU)" if has_au else "",
    ) if e]
    return {"ok": not errors, "iuRights": sorted(iu_rights), "hasAU": has_au, "sddl": sddl.strip(), "errors": errors}


def parse_sc_queryex(raw: str) -> dict[str, Any]:
    sm, wm, xm = re.search(r"STATE\s*:\s*(\d+)\s+(\w+)", raw), re.search(r"WIN32_EXIT_CODE\s*:\s*(\d+)", raw), re.search(r"SERVICE_EXIT_CODE\s*:\s*(\d+)", raw)
    return {"stateCode": int(sm.group(1)) if sm else -1, "stateName": sm.group(2) if sm else "", "win32ExitCode": int(wm.group(1)) if wm else -1, "serviceExitCode": int(xm.group(1)) if xm else -1}

def validate_trigger_result(trigger: dict[str, Any]) -> dict[str, Any]:
    errors = [e for e in (
        "service was not triggered by a non-admin interactive user" if not trigger.get("nonAdminTrigger") else "",
        f"non-admin sc stop exit={trigger.get('stopDeniedExitCode')!r}, want 5" if trigger.get("stopDeniedExitCode") != 5 else "",
        f"non-admin sc start exit={trigger.get('startExitCode')!r}, want 0" if trigger.get("startExitCode") != 0 else "",
    ) if e]
    return {"ok": not errors, "errors": errors}

def parse_updater_status(raw: str) -> dict[str, Any]:
    data = json.loads(raw.lstrip("\ufeff"))
    if not isinstance(data, dict):
        raise ValueError("updater-status.json must be a JSON object")
    return data

def evaluate_updater_status(status: dict[str, Any], base_version: str, target_version: str, *, allow_full_fallback: bool = False) -> dict[str, Any]:
    state, cur, avail, layer = str(status.get("state", "")), str(status.get("currentVersion", "")).strip(), str(status.get("availableVersion", "")).strip(), str(status.get("layer", "")).strip()
    errors = [e for e in (
        f"state={state!r}, want 'staged_app'" if state != "staged_app" else "",
        f"currentVersion={cur!r}, want {base_version!r}" if cur != base_version else "",
        f"availableVersion={avail!r}, want {target_version!r}" if avail != target_version else "",
        f"layer={layer!r}, want 'delta' (allow_full_fallback={allow_full_fallback})" if layer != "delta" and not (allow_full_fallback and layer == "full") else "",
    ) if e]
    return {"ok": not errors, "layer": layer, "fullFallbackObserved": layer == "full", "errors": errors}

def classify_downgrade_result(
    exit_code: int,
    before_version: str,
    after_version: str,
    current_app_dir: str,
    display_version: str,
    *,
    expected_app_dir: str | None = None,
) -> dict[str, Any]:
    want_app = expected_app_dir if expected_app_dir is not None else f"app-{before_version}"
    errors = [e for e in (
        f"older silent Setup exited {exit_code}, want {DOWNGRADE_CONFLICT_EXIT}" if exit_code != DOWNGRADE_CONFLICT_EXIT else "",
        f"active version changed {before_version!r} -> {after_version!r}" if after_version != before_version else "",
        f"active appDir={current_app_dir!r}, want {want_app!r}" if current_app_dir != want_app else "",
        f"HKLM DisplayVersion={display_version!r}, want {before_version!r}" if display_version != before_version else "",
    ) if e]
    return {"ok": not errors, "behavior": "safe_downgrade_refused" if exit_code == DOWNGRADE_CONFLICT_EXIT else "unexpected", "installerExitCode": exit_code, "expectedExitCode": DOWNGRADE_CONFLICT_EXIT, "beforeVersion": before_version, "afterVersion": after_version, "currentAppDir": current_app_dir, "expectedAppDir": want_app, "displayVersion": display_version, "errors": errors}

def _chromium_bookmark_checksum(roots: dict[str, Any]) -> str:
    md5 = hashlib.md5()
    def walk(node: dict[str, Any]) -> None:
        md5.update(str(node.get("id", "")).encode("ascii") + str(node.get("name", "")).encode("utf-16-le"))
        if node.get("type") == "url":
            md5.update(b"url" + str(node.get("url", "")).encode("utf-8"))
        else:
            md5.update(b"folder")
            for ch in node.get("children", []):
                walk(ch)
    for k in ("bookmark_bar", "other", "synced"):
        if k in roots:
            walk(roots[k])
    return md5.hexdigest()

def seed_profile_files(profile: Path, seed_url: str, bookmark_name: str, zan_prefs: dict[str, Any] | None = None) -> None:
    dd = profile / "Default"
    dd.mkdir(parents=True, exist_ok=True)
    pp = dd / "Preferences"
    prefs = json.loads(pp.read_text(encoding="utf-8")) if pp.is_file() else {}
    prefs["zan"] = dict(zan_prefs or DEFAULT_ZAN_PREFS)
    pp.write_text(json.dumps(prefs, indent=2), encoding="utf-8")
    now = str(int((time.time() + 11644473600) * 1_000_000))
    roots = {
        "bookmark_bar": {"children": [{"date_added": now, "date_last_used": "0", "guid": BOOKMARK_GUID, "id": "10", "name": bookmark_name, "type": "url", "url": seed_url}], "date_added": now, "date_last_used": "0", "date_modified": now, "guid": "0bc5d13f-2cba-5d74-951f-3f233fe6c908", "id": "1", "name": "Bookmarks bar", "type": "folder"},
        "other": {"children": [], "date_added": now, "date_last_used": "0", "date_modified": "0", "guid": "82b081ec-3dd3-529c-8475-ab6c344590dd", "id": "2", "name": "Other bookmarks", "type": "folder"},
        "synced": {"children": [], "date_added": now, "date_last_used": "0", "date_modified": "0", "guid": "4cf2e351-0e85-532b-bb37-df045d8f8d0f", "id": "3", "name": "Mobile bookmarks", "type": "folder"},
    }
    (dd / "Bookmarks").write_text(json.dumps({"checksum": _chromium_bookmark_checksum(roots), "roots": roots, "version": 1}, indent=2), encoding="utf-8")
    (profile / "updates").mkdir(parents=True, exist_ok=True)
    (profile / "updates" / "state.json").write_text(json.dumps({"deviceBucket": 0, "lastCheckAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}), encoding="utf-8")

def _find_bookmark(node: Any, url: str, name: str, guid: str = BOOKMARK_GUID) -> bool:
    if isinstance(node, dict):
        return (node.get("type") == "url" and node.get("url") == url and node.get("name") == name and node.get("guid") == guid) or any(_find_bookmark(v, url, name, guid) for v in node.values())
    return isinstance(node, list) and any(_find_bookmark(i, url, name, guid) for i in node)

def _query_history_url(history_path: Path, expected_url: str) -> bool:
    if not history_path.is_file():
        return False
    last_err: Exception | None = None
    for _ in range(5):
        try:
            with tempfile.TemporaryDirectory(prefix="zan-history-") as tmp:
                cp = Path(tmp) / "History"
                shutil.copy2(history_path, cp)
                for suf in ("-wal", "-shm"):
                    if (sc := Path(f"{history_path}{suf}")).is_file():
                        shutil.copy2(sc, Path(f"{cp}{suf}"))
                with contextlib.closing(sqlite3.connect(str(cp))) as conn:
                    row = conn.execute("SELECT url, visit_count FROM urls WHERE url = ? LIMIT 1", (expected_url,)).fetchone()
                    return bool(row and row[1] >= 1)
        except (PermissionError, sqlite3.OperationalError) as exc:
            last_err = exc
            time.sleep(0.2)
    raise RuntimeError(f"History DB locked/unreadable after retries: {last_err}")

def seed_login_data_sentinel(profile: Path, sentinel_value: str, sentinel_key: str = LOGIN_DATA_SENTINEL_KEY) -> None:
    """Write a sentinel row into Chromium's Default/Login Data meta table after first launch."""
    db_path = profile / "Default" / "Login Data"
    _req(db_path.is_file(), f"Login Data SQLite DB not created at {db_path}")
    last_err: Exception | None = None
    for _ in range(5):
        try:
            with contextlib.closing(sqlite3.connect(str(db_path))) as conn:
                tables = {r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()}
                _req("meta" in tables and "logins" in tables, f"Login Data missing expected Chromium tables: {sorted(tables)}")
                conn.execute("INSERT OR REPLACE INTO meta (key, value) VALUES (?, ?)", (sentinel_key, sentinel_value))
                conn.commit()
                return
        except (PermissionError, sqlite3.OperationalError) as exc:
            last_err = exc
            time.sleep(0.2)
    raise RuntimeError(f"Login Data DB locked/unwritable after retries: {last_err}")


def _query_login_data(login_data_path: Path, sentinel_key: str = LOGIN_DATA_SENTINEL_KEY) -> tuple[bool, str]:
    if not login_data_path.is_file():
        return False, ""
    last_err: Exception | None = None
    for _ in range(5):
        try:
            with tempfile.TemporaryDirectory(prefix="zan-logindata-") as tmp:
                cp = Path(tmp) / "Login Data"
                shutil.copy2(login_data_path, cp)
                for suf in ("-wal", "-shm"):
                    if (sc := Path(f"{login_data_path}{suf}")).is_file():
                        shutil.copy2(sc, Path(f"{cp}{suf}"))
                with contextlib.closing(sqlite3.connect(str(cp))) as conn:
                    tables = {r[0] for r in conn.execute("SELECT name FROM sqlite_master WHERE type='table'").fetchall()}
                    if "logins" not in tables:
                        return False, ""
                    if "meta" not in tables or not sentinel_key:
                        return True, ""
                    row = conn.execute("SELECT value FROM meta WHERE key = ? LIMIT 1", (sentinel_key,)).fetchone()
                    return True, (str(row[0]) if row and row[0] is not None else "")
        except (PermissionError, sqlite3.OperationalError) as exc:
            last_err = exc
            time.sleep(0.2)
    raise RuntimeError(f"Login Data DB locked/unreadable after retries: {last_err}")


def read_disk_persistence(profile: Path, bm_url: str, bm_name: str, hist_url: str, *, login_sentinel_key: str = LOGIN_DATA_SENTINEL_KEY) -> dict[str, Any]:
    dd = profile / "Default"
    prefs = json.loads(raw) if (raw := read_text_tolerant(dd / "Preferences")) else {}
    zan = prefs.get("zan") if isinstance(prefs.get("zan"), dict) else {}
    bm = json.loads(braw) if (braw := read_text_tolerant(dd / "Bookmarks")) else {}
    login_present, login_sentinel = _query_login_data(dd / "Login Data", login_sentinel_key)
    return {
        "preferencesZan": zan, "preferencesZanSeed": {k: zan.get(k) for k in DEFAULT_ZAN_PREFS},
        "preferencesZanSha256": canonical_json_sha256(zan), "bookmarkPresent": _find_bookmark(bm, bm_url, bm_name),
        "historyPresent": _query_history_url(dd / "History", hist_url),
        "loginDataPresent": login_present, "loginDataSentinel": login_sentinel,
        "crashDumps": sorted(str(p.relative_to(profile)) for p in profile.rglob("*.dmp")),
    }

def compare_persistence_snapshots(baseline: dict[str, Any], actual: dict[str, Any]) -> dict[str, Any]:
    mismatches = [f"{k}: got {actual.get(k)!r}, want {baseline.get(k)!r}" for k in ("preferencesZanSeed", "httpCookie", "jsCookie", "localStorage", "indexedDb") if baseline.get(k) != actual.get(k)]
    mismatches.extend(f"{f}: expected True" for f in ("bookmarkPresent", "historyPresent") if not actual.get(f))
    if baseline.get("loginDataSentinel"):
        if not actual.get("loginDataPresent"):
            mismatches.append("loginDataPresent: expected True")
        if actual.get("loginDataSentinel") != baseline.get("loginDataSentinel"):
            mismatches.append(f"loginDataSentinel: got {actual.get('loginDataSentinel')!r}, want {baseline.get('loginDataSentinel')!r}")
    if baseline.get("extensionId"):
        mismatches.extend(
            f"{k}: got {actual.get(k)!r}, want {baseline.get(k)!r}"
            for k in ("extensionId", "extensionStorageSentinel", "nativeMessagingEcho") if not actual.get(k) or actual.get(k) != baseline.get(k)
        )
    if baseline.get("chromeImagePath") and _norm_win_path(str(actual.get("chromeImagePath", ""))) != _norm_win_path(str(baseline["chromeImagePath"])):
        mismatches.append(f"chromeImagePath drifted: got {actual.get('chromeImagePath')!r}, want {baseline['chromeImagePath']!r}")
    if actual.get("crashDumps"):
        mismatches.append(f"crashDumps: {actual.get('crashDumps')!r}")
    return {"ok": not mismatches, "mismatches": mismatches, "preferencesZanSha256Matched": baseline.get("preferencesZanSha256") == actual.get("preferencesZanSha256"), "actualPreferencesZanSha256": actual.get("preferencesZanSha256", "")}

def build_report(
    *,
    legacy_version: str,
    base_version: str,
    target_version: str,
    package_source_url: str,
    path1: dict[str, Any],
    path2: dict[str, Any],
    path3: dict[str, Any],
    preflight: dict[str, Any] | None = None,
    error: str = "",
    target_layout: str = WIN_LAYOUT_VERSIONED_V2,
    summary: dict[str, Any] | None = None,
) -> dict[str, Any]:
    paths = (path1, path2, path3)
    passed, persisted = sum(p.get("passed") is True for p in paths), sum(p.get("persistencePassed") is True for p in paths)
    path_map = (
        {"path1_base_install_and_baseline": path1, "path2_adr011_upgrade_handoff": path2, "path3_downgrade_refusal_and_uninstall": path3}
        if target_layout == WIN_LAYOUT_APP_V1
        else {"path1_v1_to_v2_handoff": path1, "path2_live_no_uac_update": path2, "path3_recovery_and_downgrade": path3}
    )
    return {
        "schemaVersion": 1, "timestampUtc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "platform": sys.platform, "targetLayout": target_layout,
        "versions": {"legacy": legacy_version, "base": base_version, "target": target_version},
        "packageSourceUrl": package_source_url, "serviceFeedUrls": SERVICE_FEED_URLS, "preflight": preflight or {},
        "overallPassed": passed == 3 and persisted == 3 and not error, "pathsPassed": f"{passed}/3", "persistenceVerified": f"{persisted}/3", "error": error,
        "summary": dict(summary or {}), "paths": path_map,
    }

def encode_ws_client_frame(payload: bytes, *, opcode: int = 0x1, mask_key: bytes | None = None) -> bytes:
    mask = mask_key if mask_key is not None else secrets.token_bytes(4)
    if len(mask) != 4:
        raise ValueError("WebSocket mask key must be 4 bytes")
    n, hdr = len(payload), bytearray([0x80 | (opcode & 0x0F)])
    hdr.extend([0x80 | n] if n < 126 else (bytes([0x80 | 126]) + struct.pack("!H", n) if n < 65536 else bytes([0x80 | 127]) + struct.pack("!Q", n)))
    return bytes(hdr) + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload))

def decode_ws_frame(read_exact) -> tuple[bool, int, bytes]:
    b1, b2 = read_exact(2)
    fin, op, masked, n = bool(b1 & 0x80), b1 & 0x0F, bool(b2 & 0x80), b2 & 0x7F
    if n == 126:
        (n,) = struct.unpack("!H", read_exact(2))
    elif n == 127:
        (n,) = struct.unpack("!Q", read_exact(8))
    mask, data = (read_exact(4) if masked else b""), read_exact(n)
    return fin, op, (bytes(b ^ mask[i & 3] for i, b in enumerate(data)) if masked else data)


class MinimalWebSocket:
    def __init__(self, sock: socket.socket, leftover: bytes = b""):
        self._sock, self._buf = sock, bytearray(leftover)

    @classmethod
    def connect(cls, host: str, port: int, path: str, timeout: float = 15.0) -> "MinimalWebSocket":
        sock = socket.create_connection((host, port), timeout=timeout)
        sock.settimeout(timeout)
        key = base64.b64encode(secrets.token_bytes(16)).decode("ascii")
        sock.sendall(f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode("ascii"))
        raw = bytearray()
        while b"\r\n\r\n" not in raw:
            if not (chunk := sock.recv(4096)):
                sock.close()
                raise RuntimeError("WebSocket handshake closed prematurely")
            raw.extend(chunk)
        head, rest = bytes(raw).split(b"\r\n\r\n", 1)
        lines = head.decode("iso-8859-1").split("\r\n")
        exp = base64.b64encode(hashlib.sha1((key + WS_GUID).encode("ascii")).digest()).decode("ascii")
        hdrs = {k.lower(): v.strip() for k, sep, v in (ln.partition(":") for ln in lines[1:]) if sep}
        if "101" not in lines[0] or hdrs.get("sec-websocket-accept") != exp:
            sock.close()
            raise RuntimeError(f"WebSocket handshake failed: {lines[0]}")
        return cls(sock, rest)

    def _read_exact(self, n: int) -> bytes:
        while len(self._buf) < n:
            if not (chunk := self._sock.recv(max(4096, n - len(self._buf)))):
                raise RuntimeError("WebSocket closed while reading frame")
            self._buf.extend(chunk)
        out = bytes(self._buf[:n])
        del self._buf[:n]
        return out

    def send_text(self, text: str) -> None:
        self._sock.sendall(encode_ws_client_frame(text.encode("utf-8"), opcode=0x1))

    def recv_text(self) -> str:
        chunks: list[bytes] = []
        while True:
            fin, op, payload = decode_ws_frame(self._read_exact)
            if op == 0x9:
                self._sock.sendall(encode_ws_client_frame(payload, opcode=0xA))
            elif op == 0x8:
                raise RuntimeError("WebSocket closed by peer")
            elif op != 0xA:
                chunks.append(payload)
                if fin:
                    return b"".join(chunks).decode("utf-8")

    def close(self) -> None:
        for fn in (lambda: self._sock.sendall(encode_ws_client_frame(b"", opcode=0x8)), self._sock.close):
            try:
                fn()
            except OSError:
                pass


class CdpClient:
    def __init__(self, ws: MinimalWebSocket):
        self.ws, self.seq = ws, 0

    def call(self, method: str, *, session_id: str | None = None, **params: Any) -> dict[str, Any]:
        self.seq += 1
        msg: dict[str, Any] = {"id": self.seq, "method": method, "params": params}
        if session_id:
            msg["sessionId"] = session_id
        self.ws.send_text(json.dumps(msg))
        while True:
            resp = json.loads(self.ws.recv_text())
            if resp.get("id") == self.seq:
                if "error" in resp:
                    raise RuntimeError(f"CDP {method} failed: {resp['error']}")
                return resp.get("result", {})

    def browser_pid(self) -> int:
        for p in self.call("SystemInfo.getProcessInfo").get("processInfo", []):
            if str(p.get("type", "")).lower() == "browser":
                return int(p["id"])
        raise RuntimeError("browser process not found in SystemInfo.getProcessInfo")

    def navigate_and_eval(self, url: str, expression: str, timeout_s: float = 20.0) -> Any:
        tid = self.call("Target.createTarget", url=url)["targetId"]
        sid = self.call("Target.attachToTarget", targetId=tid, flatten=True)["sessionId"]
        try:
            deadline, loaded = time.monotonic() + timeout_s, False
            while time.monotonic() < deadline:
                val = self.call("Runtime.evaluate", session_id=sid, expression="document.readyState + '|' + location.href", returnByValue=True).get("result", {}).get("value", "")
                if isinstance(val, str) and val.startswith("complete|") and url in val:
                    loaded = True
                    break
                time.sleep(0.15)
            if not loaded:
                raise TimeoutError(f"Timed out waiting for navigation to {url}")
            ev = self.call("Runtime.evaluate", session_id=sid, expression=expression, awaitPromise=True, returnByValue=True)
            if "exceptionDetails" in ev:
                raise RuntimeError(f"CDP Runtime.evaluate exception: {ev['exceptionDetails']}")
            return ev.get("result", {}).get("value")
        finally:
            for m, kw in (("Target.detachFromTarget", {"sessionId": sid}), ("Target.closeTarget", {"targetId": tid})):
                try:
                    self.call(m, **kw)
                except Exception:
                    pass

    def close(self) -> None:
        self.ws.close()


class LocalDrillServer:
    def __init__(self, nonce: str):
        self.http_cookie_val, self.js_cookie_val, self.ls_val, self.idb_val = f"http_{nonce}", f"js_{nonce}", f"ls_{nonce}", f"idb_{nonce}"
        self.verify_cookies: dict[str, str] = {}
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: Any) -> None:
                return

            def do_GET(self) -> None:
                parsed = urllib.parse.urlsplit(self.path)
                if parsed.path == "/seed":
                    body = (
                        f"<!doctype html><html><head><title>Zan ADR-010 Seed</title></head><body><script>"
                        f'window.__drillSeed=async()=>{{document.cookie="zan_adr010_js={outer.js_cookie_val}; path=/; max-age=86400; SameSite=Lax";'
                        f'localStorage.setItem("zan_adr010_ls","{outer.ls_val}");'
                        f'await new Promise((res,rej)=>{{const r=indexedDB.open("zan_adr010_idb",1);r.onupgradeneeded=()=>r.result.createObjectStore("kv");'
                        f'r.onerror=()=>rej(r.error);r.onsuccess=()=>{{const tx=r.result.transaction("kv","readwrite");tx.objectStore("kv").put("{outer.idb_val}","drill");'
                        f'tx.oncomplete=()=>{{r.result.close();res(true);}};tx.onerror=()=>rej(tx.error);}};}});'
                        f'return{{cookie:document.cookie,ls:localStorage.getItem("zan_adr010_ls"),idb:"{outer.idb_val}"}};}};</script></body></html>'
                    ).encode("utf-8")
                    self.send_response(200)
                    self.send_header("Set-Cookie", f"zan_adr010_http={outer.http_cookie_val}; Path=/; Max-Age=86400; SameSite=Lax")
                elif parsed.path == "/verify":
                    if req_id := urllib.parse.parse_qs(parsed.query).get("req", [""])[0]:
                        outer.verify_cookies[req_id] = self.headers.get("Cookie", "")
                    body = (
                        '<!doctype html><html><head><title>Zan ADR-010 Verify</title></head><body><script>'
                        'window.__drillVerify=async()=>{const idb=await new Promise((res,rej)=>{const r=indexedDB.open("zan_adr010_idb",1);'
                        'r.onupgradeneeded=()=>{if(!r.result.objectStoreNames.contains("kv"))r.result.createObjectStore("kv");};r.onerror=()=>rej(r.error);'
                        'r.onsuccess=()=>{const tx=r.result.transaction("kv","readonly");const g=tx.objectStore("kv").get("drill");'
                        'g.onsuccess=()=>{const v=g.result??"";r.result.close();res(v);};g.onerror=()=>rej(g.error);};});'
                        'return{cookie:document.cookie,ls:localStorage.getItem("zan_adr010_ls")||"",idb};};</script></body></html>'
                    ).encode("utf-8")
                    self.send_response(200)
                else:
                    self.send_error(404)
                    return
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Cache-Control", "no-store")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

        self._server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port = self._server.server_port
        self.seed_url = f"http://127.0.0.1:{self.port}/seed"
        threading.Thread(target=self._server.serve_forever, daemon=True).start()

    def make_verify_url(self) -> tuple[str, str]:
        rid = secrets.token_hex(8)
        return rid, f"http://127.0.0.1:{self.port}/verify?req={rid}"

    def close(self) -> None:
        self._server.shutdown()
        self._server.server_close()


def _extract_cookie(cookie_str: str, name: str) -> str:
    for part in cookie_str.split(";"):
        k, _, v = part.strip().partition("=")
        if k == name:
            return v
    return ""


def _win_reg_read_str(key_path: str, value_name: str = "") -> str | None:
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_path, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
            return str(winreg.QueryValueEx(key, value_name)[0])
    except OSError:
        return None


def _win_reg_key_exists(key_path: str) -> bool:
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_path, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY):
            return True
    except OSError:
        return False


def _win_read_machine_registry() -> dict[str, str | None]:
    return {(name or f"{key}\\(default)") if key == UNINSTALL_REG_PATH else f"{key}\\{name or '(default)'}": _win_reg_read_str(key, name) for key, name in MACHINE_REG_VALUES}


def _win_display_version() -> str:
    return _win_reg_read_str(UNINSTALL_REG_PATH, "DisplayVersion") or ""


def _win_shortcut_paths() -> dict[str, Path]:
    prog_data = Path(os.environ.get("ProgramData", r"C:\ProgramData"))
    public_dir = Path(os.environ.get("PUBLIC", r"C:\Users\Public"))
    return {
        "startMenuZan": prog_data / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "Zan" / "Zan.lnk",
        "startMenuUninstall": prog_data / "Microsoft" / "Windows" / "Start Menu" / "Programs" / "Zan" / "Uninstall Zan.lnk",
        "desktopZan": public_dir / "Desktop" / "Zan.lnk",
    }


def _win_read_shortcuts() -> dict[str, str]:
    paths = _win_shortcut_paths()
    ps = (
        "$ErrorActionPreference='Stop';$w=New-Object -ComObject WScript.Shell;$o=@{};"
        "foreach($k in @('startMenuZan','startMenuUninstall','desktopZan')){"
        "$p=[Environment]::GetEnvironmentVariable('ZAN_LNK_' + $k);"
        "$o[$k]=if($p -and (Test-Path -LiteralPath $p)){$w.CreateShortcut($p).TargetPath}else{''}};"
        "$o|ConvertTo-Json -Compress"
    )
    env = {**os.environ, **{f"ZAN_LNK_{k}": str(v) for k, v in paths.items()}}
    res = subprocess.run(["pwsh", "-NoProfile", "-Command", ps], env=env, capture_output=True, text=True, timeout=20)
    _req(res.returncode == 0 and bool(res.stdout.strip()), f"Shortcut query failed rc={res.returncode}: {res.stdout}{res.stderr}")
    return json.loads(res.stdout.strip().splitlines()[-1])


def _win_read_integration_state() -> tuple[dict[str, str | None], dict[str, str]]:
    reg_state = {
        "DisplayVersion": _win_reg_read_str(UNINSTALL_REG_PATH, "DisplayVersion"),
        "InstallLocation": _win_reg_read_str(UNINSTALL_REG_PATH, "InstallLocation"),
        "UpdateInboxName": _win_reg_read_str(UNINSTALL_REG_PATH, "UpdateInboxName"),
        "StartMenuInternetCommand": _win_reg_read_str(rf"{START_MENU_INTERNET_REG_PATH}\shell\open\command", ""),
        "ZanHTMLCommand": _win_reg_read_str(rf"{ZAN_HTML_REG_PATH}\shell\open\command", ""),
        "RegisteredApplicationsZan": _win_reg_read_str(REGISTERED_APPS_REG_PATH, "Zan"),
    }
    return reg_state, _win_read_shortcuts()


def _win_list_residual_inboxes(prog_data_parent: Path | None = None) -> list[str]:
    base = prog_data_parent if prog_data_parent is not None else Path(os.environ.get("ProgramData", r"C:\ProgramData"))
    if not base.is_dir():
        return []
    return sorted(p.name for p in base.glob("ZanUpdateInbox-*"))


def is_profile_intact(profile: Path, *, expected_login_sentinel: str = "") -> bool:
    dd = profile / "Default"
    if not all((dd / name).is_file() for name in ("Preferences", "Bookmarks", "History", "Login Data")):
        return False
    if expected_login_sentinel:
        present, val = _query_login_data(dd / "Login Data")
        return present and val == expected_login_sentinel
    return True


def _read_watermark_version(watermark_path: Path) -> str:
    raw = read_text_tolerant(watermark_path)
    if not raw:
        return ""
    try:
        data = json.loads(raw.lstrip("\ufeff"))
    except ValueError:
        return ""
    return str(data.get("highWaterVersion", "")).strip() if isinstance(data, dict) else ""


def _win_check_adr011_retirement(prog_data_parent: Path, *, expect_service: bool = False) -> dict[str, Any]:
    svc = subprocess.run(["sc.exe", "queryex", SERVICE_NAME], capture_output=True, text=True, timeout=15)
    tsk = subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, text=True, timeout=15)
    return validate_adr011_retirement(
        service_query_rc=svc.returncode,
        task_query_rc=tsk.returncode,
        task_query_stderr=tsk.stderr,
        update_inbox_reg_value=_win_reg_read_str(UNINSTALL_REG_PATH, "UpdateInboxName"),
        residual_inbox_dirs=_win_list_residual_inboxes(prog_data_parent),
        residual_updater_stages=_list_residual_updater_stages(prog_data_parent / "Zan" / "Updater"),
        expect_service=expect_service,
    )


def _win_check_uninstall_residue(install_root: Path, prog_data_parent: Path, profile: Path, *, expected_login_sentinel: str = "") -> dict[str, Any]:
    svc = subprocess.run(["sc.exe", "queryex", SERVICE_NAME], capture_output=True, text=True, timeout=15)
    tsk = subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, text=True, timeout=15)
    residual_reg = [k for k in (UNINSTALL_REG_PATH, START_MENU_INTERNET_REG_PATH, ZAN_HTML_REG_PATH) if _win_reg_key_exists(k)]
    if _win_reg_read_str(REGISTERED_APPS_REG_PATH, "Zan") is not None:
        residual_reg.append(rf"{REGISTERED_APPS_REG_PATH}\Zan")
    residual_lnks = [str(p) for p in _win_shortcut_paths().values() if p.exists()]
    return validate_uninstall_zero_residue(
        install_root_exists=install_root.exists(),
        service_query_rc=svc.returncode,
        task_query_rc=tsk.returncode,
        task_query_stderr=tsk.stderr,
        residual_reg_keys=residual_reg,
        residual_shortcuts=residual_lnks,
        residual_inbox_dirs=_win_list_residual_inboxes(prog_data_parent),
        residual_updater_stages=_list_residual_updater_stages(prog_data_parent / "Zan" / "Updater"),
        profile_intact=is_profile_intact(profile, expected_login_sentinel=expected_login_sentinel),
    )


def _wait_for_service_removal(
    install_root: Path,
    *,
    target_version: str,
    watermark_path: Path,
    pre_status_raw: str = "",
    timeout_s: float = 300.0,
    expect_service: bool = False,
    runner=subprocess.run,
    sleep_fn=time.sleep,
) -> dict[str, Any]:
    """Wait for legacy v0.5.14 ZanUpdateService to apply ADR-011 Setup and exit cleanly.

    When expect_service=False (< 0.5.29 targets), waits for the service to vanish from SCM (rc=1060).
    When expect_service=True (0.5.29+ targets), Setup updates and retains ZanUpdateService in SCM,
    so we wait for STOPPED with exit code 0 once watermark.json reaches target_version.
    """
    status_path = install_root / "updater-status.json"
    seen_states: list[str] = []
    t0, deadline = time.monotonic(), time.monotonic() + timeout_s
    last_query = ""

    def _check_status_raw(raw: str | None, *, allow_unchanged: bool = False) -> None:
        if not raw or (not allow_unchanged and raw == pre_status_raw):
            return
        try:
            st = parse_updater_status(raw)
        except ValueError:
            return
        sn = str(st.get("state", ""))
        if sn and (not seen_states or seen_states[-1] != sn):
            seen_states.append(sn)
        _req(sn != "error", f"{SERVICE_NAME} reported error during ADR-011 handoff: {st}")

    def _assert_stopped_exit_zero(raw_out: str) -> None:
        q_info = parse_sc_queryex(raw_out)
        if q_info["stateName"] == "STOPPED":
            _req(
                q_info["win32ExitCode"] == 0 and q_info["serviceExitCode"] == 0,
                f"{SERVICE_NAME} stopped with non-zero exit code during ADR-011 handoff: {q_info}",
            )

    def _finalize_on_removed() -> dict[str, Any]:
        _check_status_raw(read_text_tolerant(status_path), allow_unchanged=True)
        wm = _read_watermark_version(watermark_path)
        _req(wm == target_version, f"watermark.json highWaterVersion={wm!r}, want {target_version!r} ({watermark_path})")
        return {"scmRemoved": True, "seenStates": seen_states, "watermarkVersion": wm, "elapsedSeconds": round(time.monotonic() - t0, 2)}

    while time.monotonic() < deadline:
        _check_status_raw(read_text_tolerant(status_path), allow_unchanged=False)
        q = runner(["sc.exe", "queryex", SERVICE_NAME], capture_output=True, text=True, timeout=15)
        last_query = f"rc={q.returncode} {q.stdout.strip()} {q.stderr.strip()}"
        if expect_service:
            _req(q.returncode != 1060, f"{SERVICE_NAME} unexpectedly vanished from SCM during 0.5.29+ handoff: {last_query}")
            if q.returncode == 0 and "STOPPED" in q.stdout:
                _assert_stopped_exit_zero(q.stdout)
                wm = _read_watermark_version(watermark_path)
                if wm == target_version:
                    _check_status_raw(read_text_tolerant(status_path), allow_unchanged=True)
                    return {
                        "scmRemoved": False,
                        "serviceRetained": True,
                        "seenStates": seen_states,
                        "watermarkVersion": wm,
                        "elapsedSeconds": round(time.monotonic() - t0, 2),
                    }
            sleep_fn(0.5)
            continue
        if q.returncode == 1060:
            return _finalize_on_removed()
        if q.returncode == 0 and "STOPPED" in q.stdout:
            _assert_stopped_exit_zero(q.stdout)
            for _ in range(40):
                q2 = runner(["sc.exe", "queryex", SERVICE_NAME], capture_output=True, text=True, timeout=15)
                last_query = f"rc={q2.returncode} {q2.stdout.strip()} {q2.stderr.strip()}"
                if q2.returncode == 1060:
                    return _finalize_on_removed()
                if q2.returncode == 0 and "STOPPED" in q2.stdout:
                    _assert_stopped_exit_zero(q2.stdout)
                sleep_fn(0.25)
            break
        sleep_fn(0.5)
    pub = read_text_tolerant(status_path) or ""
    if expect_service:
        raise RuntimeError(f"v0.5.14 {SERVICE_NAME} did not reach STOPPED with watermark={target_version!r} within {timeout_s}s: {last_query}; seen={seen_states}; status={pub}")
    raise RuntimeError(f"v0.5.14 {SERVICE_NAME} did not exit and vanish from SCM within {timeout_s}s: {last_query}; seen={seen_states}; status={pub}")

WAIT_OBJECT_0, WAIT_TIMEOUT, WAIT_FAILED = 0x00000000, 0x00000102, 0xFFFFFFFF

class BrowserSession:
    def __init__(self, cdp: CdpClient, pid: int, proc_handle: int, image: str):
        self.cdp, self.pid, self.image, self.proc_handle, self.closed = cdp, pid, image, proc_handle, False

def _win_open_proc(pid: int) -> int:
    _req(bool(h := ctypes.windll.kernel32.OpenProcess(0x0001 | 0x1000 | 0x00100000, False, pid)), f"OpenProcess({pid}) failed: {ctypes.WinError()}")
    return int(h)

def _win_image_from_handle(handle: int) -> str:
    size, buf = ctypes.c_uint32(32768), ctypes.create_unicode_buffer(32768)
    _req(bool(ctypes.windll.kernel32.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size))), f"QueryFullProcessImageNameW failed: {ctypes.WinError()}")
    return buf.value

def extract_cmdline_flag(cmdline: str, flag: str) -> str | None:
    m = re.search(rf'(?:^|\s)(?:"{re.escape(flag)}([^"]+)"|{re.escape(flag)}(?:"([^"]+)"|(\S+)))', cmdline)
    return (m.group(1) or m.group(2) or m.group(3)) if m else None

_PS_MATCH_FLAG_PIDS = (
    "$ErrorActionPreference='Stop';$want=[IO.Path]::GetFullPath($env:ZAN_DRILL_TARGET_PATH).TrimEnd('\\');"
    "$ef=[regex]::Escape($env:ZAN_DRILL_FLAG);$mode=$env:ZAN_DRILL_MODE;$pids=@();"
    "foreach($p in Get-CimInstance Win32_Process){if($p.ProcessId -eq $PID -or -not $p.CommandLine){continue};$n=[string]$p.Name;"
    "if($mode -eq 'crashpad'){if(-not(($n -ilike '*crashpad*') -or ($n -ieq 'chrome.exe' -and $p.CommandLine -match '(?:^|\\s)\"?--type=crashpad-handler\"?(?:\\s|$)'))){continue}}"
    "elseif($n -ine 'chrome.exe' -and $n -notlike '*crashpad*'){continue};"
    "if($p.CommandLine -match ('(?:^|\\s)(?:\"'+$ef+'([^\"]+)\"|'+$ef+'(?:\"([^\"]+)\"|(\\S+)))')){$raw=if($Matches[1]){$Matches[1]}elseif($Matches[2]){$Matches[2]}else{$Matches[3]};"
    "try{if([IO.Path]::GetFullPath($raw).TrimEnd('\\') -ieq $want){$pids+=[int]$p.ProcessId}}catch{}}};"
    "ConvertTo-Json -InputObject @($pids) -Compress"
)

def _win_query_flag_pids(flag: str, target_path: Path, mode: str, *, runner=subprocess.run) -> list[int]:
    env = {**os.environ, "ZAN_DRILL_TARGET_PATH": str(target_path.resolve()), "ZAN_DRILL_FLAG": flag, "ZAN_DRILL_MODE": mode}
    res = runner(["pwsh", "-NoProfile", "-Command", _PS_MATCH_FLAG_PIDS], env=env, capture_output=True, text=True, timeout=20)
    _req(res.returncode == 0 and bool(res.stdout.strip()), f"Process query ({mode}/{flag}) failed rc={res.returncode}: {res.stdout}{res.stderr}")
    try:
        parsed = json.loads(res.stdout.strip().splitlines()[-1])
    except ValueError as exc:
        raise RuntimeError(f"Process query ({mode}/{flag}) unparseable output: {res.stdout!r}") from exc
    _req(isinstance(parsed, list) and all(isinstance(x, int) for x in parsed), f"Process query ({mode}/{flag}) unexpected JSON: {parsed!r}")
    return parsed

def _win_kill_profile_browsers(profile: Path, *, runner=subprocess.run) -> None:
    pids = set(_win_query_flag_pids("--user-data-dir=", profile, "browser", runner=runner)) | set(_win_query_flag_pids("--database=", profile / "Crashpad", "crashpad", runner=runner))
    for pid in sorted(p for p in pids if p > 0):
        res = runner(["taskkill.exe", "/T", "/F", "/PID", str(pid)], capture_output=True, text=True, timeout=15)
        _req(res.returncode in (0, 128), f"Failed to terminate residual PID {pid} rc={res.returncode}: {res.stdout}{res.stderr}")

def _win_verify_crashpad_running(profile: Path, timeout_s: float = 12.0, *, query_fn=None) -> list[int]:
    db, q, dl = (profile / "Crashpad").resolve(), query_fn or (lambda: _win_query_flag_pids("--database=", (profile / "Crashpad").resolve(), "crashpad")), time.monotonic() + timeout_s
    while time.monotonic() < dl:
        if (pids := q()) and db.is_dir():
            return pids
        time.sleep(0.2)
    raise RuntimeError(f"No live Crashpad handler bound to {db} (dir_exists={db.is_dir()})")

def _win_wait_crashpad_wind_down(profile: Path, timeout_s: float = 10.0, *, query_fn=None) -> None:
    db, q, dl, last = (profile / "Crashpad").resolve(), query_fn or (lambda: _win_query_flag_pids("--database=", (profile / "Crashpad").resolve(), "crashpad")), time.monotonic() + timeout_s, []
    while time.monotonic() < dl:
        if not (last := q()):
            return
        time.sleep(0.25)
    raise RuntimeError(f"Crashpad writers for {db} still running after {timeout_s}s: {last}")

def _win_ensure_admin_only_dir(path: Path, *, exist_ok: bool = True) -> bool:
    created = (not path.exists()) or (not exist_ok)
    if created:
        path.mkdir(exist_ok=False)
    icacls = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32" / "icacls.exe"
    res = subprocess.run([str(icacls), str(path), "/inheritance:r", "/grant:r", "*S-1-5-18:(OI)(CI)F", "*S-1-5-32-544:(OI)(CI)F", "/Q"], capture_output=True, text=True, timeout=20)
    _req(res.returncode == 0, f"icacls failed on {path} rc={res.returncode}: {res.stdout}{res.stderr}")
    ps = "$ErrorActionPreference='Stop';$a=Get-Acl -LiteralPath $env:ZAN_ACL_DIR;if(-not $a.AreAccessRulesProtected){throw 'inheritance not protected'};$ok=@('S-1-5-18','S-1-5-32-544');$own=([Security.Principal.NTAccount]$a.Owner).Translate([Security.Principal.SecurityIdentifier]).Value;if($ok -notcontains $own){throw \"unexpected owner $own\"};$fc=@{};foreach($r in $a.Access){$s=$r.IdentityReference.Translate([Security.Principal.SecurityIdentifier]).Value;if($ok -notcontains $s){throw \"unexpected ACE SID $s\"};if($r.AccessControlType -eq 'Allow' -and ($r.FileSystemRights -band [Security.AccessControl.FileSystemRights]::FullControl) -eq [Security.AccessControl.FileSystemRights]::FullControl){$fc[$s]=$true}};foreach($q in $ok){if(-not $fc[$q]){throw \"missing FullControl for $q\"}};'ACL_OK'"
    chk = subprocess.run(["pwsh", "-NoProfile", "-Command", ps], env={**os.environ, "ZAN_ACL_DIR": str(path)}, capture_output=True, text=True, timeout=20)
    _req(chk.returncode == 0 and "ACL_OK" in chk.stdout, f"AdminOnly ACL check failed on {path}: {chk.stdout}{chk.stderr}")
    return created

def ensure_clean_host(install_root: Path, prog_data: Path, *, platform: str | None = None, runner=subprocess.run) -> None:
    _req(not (install_root.exists() or prog_data.exists()), f"Host already has Zan installation ({install_root} or {prog_data}); refusing to touch existing install")
    if (inboxes := _win_list_residual_inboxes(prog_data.parent)):
        raise RuntimeError(f"Host not clean: residual ProgramData inbox directories present: {inboxes}")
    if (platform or sys.platform) == "win32":
        svc = runner(["sc.exe", "query", SERVICE_NAME], capture_output=True, text=True, timeout=15)
        _req(svc.returncode == 1060, f"Host not clean: {SERVICE_NAME} query rc={svc.returncode} (want 1060): {svc.stdout}{svc.stderr}")
        tsk = runner(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, text=True, timeout=15)
        _req(is_task_absent(tsk.returncode, tsk.stderr), f"Host not clean: {TASK_NAME} query rc={tsk.returncode} (want 1/not-found): {tsk.stdout}{tsk.stderr}")

def _cleanup_owned_install(install_root: Path, created_prog_dirs: list[Path], prog_data_parent: Path | None = None) -> None:
    if (uninst := install_root / "Uninstall.exe").is_file():
        res = subprocess.run([str(uninst), "/S"], timeout=120, capture_output=True, text=True)
        _req(res.returncode == 0, f"Uninstall.exe /S failed rc={res.returncode}: {res.stdout}{res.stderr}")
        dl = time.monotonic() + 30.0
        while install_root.exists() and time.monotonic() < dl:
            time.sleep(0.25)
    _req(not install_root.exists(), f"Residual install directory remained after uninstall: {install_root}")
    _req(subprocess.run(["sc.exe", "query", SERVICE_NAME], capture_output=True, timeout=15).returncode == 1060, f"{SERVICE_NAME} still registered after uninstall")
    tsk = subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, text=True, timeout=15)
    _req(is_task_absent(tsk.returncode, tsk.stderr), f"{TASK_NAME} still registered or query failed after uninstall (rc={tsk.returncode}): {tsk.stderr}")
    _req(not (inboxes := _win_list_residual_inboxes(prog_data_parent)), f"Residual ProgramData inbox directories remained after uninstall: {inboxes}")
    if prog_data_parent is not None:
        _req(not (stages := _list_residual_updater_stages(prog_data_parent / "Zan" / "Updater")), f"Residual ProgramData/Zan/Updater stage/apply dirs remained: {stages}")
    for d in reversed(created_prog_dirs):
        if d.exists():
            shutil.rmtree(d)

def _win_verify_authenticode(path: Path) -> dict[str, Any]:
    pub = os.environ.get("ZAN_WIN_SIGN_PUBLISHER", DEFAULT_PUBLISHER)
    ps = "$ErrorActionPreference='Stop';$s=Get-AuthenticodeSignature -LiteralPath $env:ZAN_SIG_FILE;$p=if($s.SignerCertificate){$s.SignerCertificate.GetNameInfo('SimpleName',$false)}else{''};@{status=[string]$s.Status;publisher=$p;thumbprint=$s.SignerCertificate.Thumbprint}|ConvertTo-Json -Compress"
    env = {k: v for k, v in os.environ.items() if k.lower() != "psmodulepath"} | {"ZAN_SIG_FILE": str(path)}
    res = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", ps], env=env, capture_output=True, text=True, timeout=30)
    _req(res.returncode == 0 and bool(res.stdout.strip()), f"Authenticode check failed for {path}: {res.stdout}{res.stderr}")
    info = json.loads(res.stdout.strip().splitlines()[-1])
    _req(info.get("status") == "Valid" and info.get("publisher") == pub, f"Invalid Authenticode signature on {path}: {info!r}, want publisher {pub!r}")
    return info

def _download_file(url: str, dest: Path) -> dict[str, Any]:
    sha, total = hashlib.sha256(), 0
    with urllib.request.urlopen(urllib.request.Request(url, headers={"User-Agent": "Zan-ADR010-Drill/1.0"}), timeout=180) as resp, dest.open("wb") as out:
        while chunk := resp.read(1024 * 1024):
            out.write(chunk)
            sha.update(chunk)
            total += len(chunk)
    return {"url": url, "size": total, "sha256": sha.hexdigest()}

def _run_setup_silent(installer: Path, extra_args: tuple[str, ...] = (), timeout_s: int = 180) -> int:
    return subprocess.run([str(installer), "/S", *extra_args], timeout=timeout_s, capture_output=True, text=True).returncode


def _launch_via_launcher(install_root: Path, profile: Path, initial_url: str, *, strict_current: bool = False, extra_args: tuple[str, ...] = ()) -> BrowserSession:
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    (profile / "Crashpad").mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "ZAN_DISABLE_CRASH_UPLOAD": "1", "BREAKPAD_DUMP_LOCATION": str((profile / "Crashpad").resolve())}
    if strict_current:
        env["ZAN_LAUNCHER_STRICT_CURRENT"] = "1"
    else:
        env.pop("ZAN_LAUNCHER_STRICT_CURRENT", None)
    args = [str(install_root / "ZanLauncher.exe"), f"--user-data-dir={profile}", "--remote-debugging-port=0", "--lang=en-US", "--no-first-run", "--zan-no-onboarding", "--no-default-browser-check", "--window-size=1000,640", "--use-angle=d3d11-warp", "--ignore-gpu-blocklist", *extra_args, initial_url]
    res = subprocess.run(args, env=env, timeout=30, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"ZanLauncher.exe exited {res.returncode}: {res.stdout}{res.stderr}")
    deadline, last_err = time.monotonic() + 30.0, None
    while time.monotonic() < deadline:
        raw = read_text_tolerant(endpoint)
        if raw and len(lines := raw.splitlines()) >= 2 and lines[0].isdigit() and lines[1].strip():
            ws, h, sess = None, None, None
            try:
                ws = MinimalWebSocket.connect("127.0.0.1", int(lines[0]), lines[1].strip(), timeout=10.0)
                cdp = CdpClient(ws)
                pid = cdp.browser_pid()
                h = _win_open_proc(pid)
                sess = BrowserSession(cdp, pid, h, _win_image_from_handle(h))
                h = None
                _win_verify_crashpad_running(profile)
                return sess
            except Exception as exc:
                last_err = exc
                if sess is not None and sess.proc_handle is not None:
                    ctypes.windll.kernel32.CloseHandle(sess.proc_handle)
                    sess.proc_handle, sess.closed = None, True
                elif h is not None:
                    ctypes.windll.kernel32.CloseHandle(h)
                if ws is not None:
                    ws.close()
        time.sleep(0.15)
    _win_kill_profile_browsers(profile)
    raise RuntimeError(f"Failed to attach CDP/Crashpad after ZanLauncher.exe: {last_err}")


def _graceful_close_browser(session: BrowserSession, profile: Path, *, kernel32=None, wait_crashpad=None) -> None:
    if session.closed or session.proc_handle is None:
        return
    handle = session.proc_handle
    session.proc_handle = None
    session.closed = True
    k32 = kernel32 if kernel32 is not None else ctypes.windll.kernel32
    try:
        try:
            session.cdp.call("Browser.close")
        except Exception:
            pass
        session.cdp.close()
        wait_rc = k32.WaitForSingleObject(handle, 20000)
        if wait_rc == WAIT_TIMEOUT:
            k32.TerminateProcess(handle, 1)
            raise RuntimeError(f"Browser PID {session.pid} did not exit cleanly within 20s")
        if wait_rc == WAIT_FAILED:
            raise RuntimeError(f"WaitForSingleObject failed for PID {session.pid} (WAIT_FAILED)")
        if wait_rc != WAIT_OBJECT_0:
            raise RuntimeError(f"WaitForSingleObject returned {wait_rc:#x} for PID {session.pid}")
        code = ctypes.c_uint32(1)
        if not k32.GetExitCodeProcess(handle, ctypes.byref(code)) or code.value != 0:
            raise RuntimeError(f"Browser PID {session.pid} non-zero exit code: {code.value}")
    finally:
        k32.CloseHandle(handle)
    (wait_crashpad or _win_wait_crashpad_wind_down)(profile)
    if not (profile / "Crashpad").is_dir():
        raise RuntimeError(f"Crashpad database dir missing in {profile}")


def extension_launch_args(ext: dict[str, Any] | None) -> tuple[str, ...]:
    # Command-line extensions are uninstalled (and their storage wiped) on a launch without the switch, so every
    # launch of a drill profile carries it (same switch ui/scripts/real_browser/profiles.py uses on real Zan).
    return (f"--load-extension={ext['dir']}",) if ext else ()


def _probe_extension(session: BrowserSession, ext: dict[str, Any], mode: str) -> dict[str, Any]:
    url = f"chrome-extension://{ext['id']}/drill.html"
    expr = f"window.__extDrill({json.dumps(mode)}, {json.dumps(ext['sentinel'])}, {json.dumps(ext['ping'])})"
    last: Any = None
    for _ in range(4):
        try:
            res = evaluate_extension_probe(session.cdp.navigate_and_eval(url, expr, timeout_s=8.0), ext_id=ext["id"], sentinel=ext["sentinel"], ping=ext["ping"], host_nonce=ext["hostNonce"])
            if res["ok"]:
                return res
            last = res["errors"]
        except Exception as exc:  # extension still registering right after startup
            last = f"{type(exc).__name__}: {exc}"
        time.sleep(1.0)
    raise RuntimeError(f"Extension/NativeMessaging probe ({mode}) failed: {last}")


def _verify_browser_persistence(session: BrowserSession, server: LocalDrillServer, profile: Path, bookmark_name: str, ext: dict[str, Any] | None = None) -> dict[str, Any]:
    rid, vurl = server.make_verify_url()
    web = session.cdp.navigate_and_eval(vurl, "window.__drillVerify()")
    if not isinstance(web, dict):
        raise RuntimeError(f"Unexpected __drillVerify result: {web!r}")
    ext_res = _probe_extension(session, ext, "read") if ext else {}
    _graceful_close_browser(session, profile)
    ext_fields = {k: ext_res[k] for k in ("extensionId", "extensionStorageSentinel", "nativeMessagingEcho")} if ext else {}
    if ext:
        ext_fields["extensionStorageOnDisk"] = extension_storage_has_sentinel(profile, ext["id"], ext["sentinel"])
    return {
        **ext_fields, "chromeImagePath": session.image,
        "httpCookie": _extract_cookie(server.verify_cookies.get(rid, ""), "zan_adr010_http"),
        "jsCookie": _extract_cookie(str(web.get("cookie", "")), "zan_adr010_js"),
        "localStorage": str(web.get("ls", "")), "indexedDb": str(web.get("idb", "")),
        **read_disk_persistence(profile, server.seed_url, bookmark_name, server.seed_url),
    }


def _query_service_ex() -> dict[str, Any]:
    res = subprocess.run(["sc.exe", "queryex", SERVICE_NAME], capture_output=True, text=True, timeout=15)
    if res.returncode != 0:
        raise RuntimeError(f"sc queryex {SERVICE_NAME} failed rc={res.returncode}: {res.stdout}{res.stderr}")
    return parse_sc_queryex(res.stdout)


def _trigger_service_no_uac() -> dict[str, Any]:
    if (pre := _query_service_ex())["stateName"] != "STOPPED":
        raise RuntimeError(f"ZanUpdateService must be STOPPED before trigger, got {pre}")
    u, p = f"zanadr{secrets.token_hex(3)}", f"Zan!{secrets.token_hex(6)}9a"
    ps = r"""
param([string]$u,[string]$p);$ErrorActionPreference='Stop'
Add-Type -Namespace ZanDrill -Name NetApi -MemberDefinition '[StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)]public struct USER_INFO_1{public string usri1_name,usri1_password;public uint usri1_password_age,usri1_priv;public string usri1_home_dir,usri1_comment;public uint usri1_flags;public string usri1_script_path;}[StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)]public struct LOCALGROUP_MEMBERS_INFO_3{public string lgrmi3_domainandname;}[DllImport("netapi32.dll",CharSet=CharSet.Unicode)]public static extern uint NetUserAdd(string s,uint l,ref USER_INFO_1 b,out uint e);[DllImport("netapi32.dll",CharSet=CharSet.Unicode)]public static extern uint NetUserDel(string s,string u);[DllImport("netapi32.dll",CharSet=CharSet.Unicode)]public static extern uint NetLocalGroupAddMembers(string s,string g,uint l,LOCALGROUP_MEMBERS_INFO_3[] b,uint c);'
$i=New-Object ZanDrill.NetApi+USER_INFO_1;$i.usri1_name=$u;$i.usri1_password=$p;$i.usri1_priv=1;$i.usri1_flags=0x10241;$pe=[uint32]0
if(($rc=[ZanDrill.NetApi]::NetUserAdd($null,1,[ref]$i,[ref]$pe))-ne 0){throw "NetUserAdd:$rc"}
try{
  $g=(New-Object Security.Principal.SecurityIdentifier([Security.Principal.WellKnownSidType]::BuiltinUsersSid,$null)).Translate([Security.Principal.NTAccount]).Value.Split('\')[-1]
  $m=New-Object ZanDrill.NetApi+LOCALGROUP_MEMBERS_INFO_3;$m.lgrmi3_domainandname="$env:COMPUTERNAME\$u"
  if(($grc=[ZanDrill.NetApi]::NetLocalGroupAddMembers($null,$g,3,@($m),1))-ne 0 -and $grc -ne 1378){throw "NetLocalGroupAddMembers:$grc"}
  $c=New-Object Management.Automation.PSCredential("$env:COMPUTERNAME\$u",(ConvertTo-SecureString $p -AsPlainText -Force))
  $sp=Start-Process "$env:SystemRoot\System32\sc.exe" -ArgumentList "stop ZanUpdateService" -Credential $c -WindowStyle Hidden -Wait -PassThru
  $st=Start-Process "$env:SystemRoot\System32\sc.exe" -ArgumentList "start ZanUpdateService" -Credential $c -WindowStyle Hidden -Wait -PassThru
  @{user=$u;stopExit=$sp.ExitCode;startExit=$st.ExitCode}|ConvertTo-Json -Compress
}finally{[void][ZanDrill.NetApi]::NetUserDel($null,$u)}
"""
    with tempfile.NamedTemporaryFile("w", suffix=".ps1", delete=False, encoding="utf-8") as tf:
        tf.write(ps)
        sp = Path(tf.name)
    try:
        proc = subprocess.run(["pwsh", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(sp), "-u", u, "-p", p], capture_output=True, text=True, timeout=60)
        if proc.returncode != 0 or not proc.stdout.strip():
            raise RuntimeError(f"Non-admin trigger failed (rc={proc.returncode}): {proc.stdout}{proc.stderr}")
        d = json.loads(proc.stdout.strip().splitlines()[-1])
        trig = {"triggerAccount": f"{d['user']} (standard non-admin, IU DACL)", "nonAdminTrigger": True, "stopDeniedExitCode": d.get("stopExit"), "startExitCode": d.get("startExit")}
        if not (chk := validate_trigger_result(trig))["ok"]:
            raise RuntimeError(f"Non-admin trigger contract failed: {chk['errors']}")
        return trig
    finally:
        sp.unlink(missing_ok=True)


def _write_report(out_path: Path, report: dict[str, Any]) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2), encoding="utf-8")


def run_drill(args: argparse.Namespace) -> dict[str, Any]:
    if sys.platform != "win32":
        raise RuntimeError("ADR-010 real-package drill must run on Windows")
    legacy_ver, base_ver, target_ver = validate_version(args.legacy_version), validate_version(args.base_version), validate_version(args.target_version)
    feed_base, out_path = validate_feed_base_url(args.feed_base_url), Path(args.report_out)
    ownership_marker = Path(args.ownership_marker) if args.ownership_marker else None
    nmh_key_file = Path(args.nmh_key_file) if args.nmh_key_file else None
    install_root = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Zan"
    prog_data = Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "Zan"
    ensure_clean_host(install_root, prog_data)

    with urllib.request.urlopen(urllib.request.Request(latest_feed_url(feed_base), headers={"User-Agent": "Zan-ADR010-Drill/1.0"}), timeout=30) as resp:
        preflight = validate_live_feed_preflight(parse_signed_manifest(resp.read().decode("utf-8")), base_ver, target_ver, allow_full_fallback=args.allow_full_fallback)
    if preflight["skipReason"]:
        return skip_staged_feed(out_path, base_ver, target_ver, preflight)
    _req(preflight["ok"], f"Live feed preflight failed: {preflight['errors']}")
    target_layout = preflight["winInstallLayout"]
    work_dir = Path(tempfile.mkdtemp(prefix="zan-win-upgrade-drill-"))
    profile = work_dir / "profile"
    profile.mkdir(parents=True, exist_ok=True)
    nonce = secrets.token_hex(8)
    bookmark_name, server = f"Zan Upgrade Drill {nonce}", LocalDrillServer(nonce)
    path1, path2, path3 = {"passed": False, "persistencePassed": False}, {"passed": False, "persistencePassed": False}, {"passed": False, "persistencePassed": False}
    live_session: BrowserSession | None = None
    owned_install, created_prog_dirs = False, []
    ext_ctx: dict[str, Any] | None = None
    nmh_reg_key = ""
    summary: dict[str, Any] = {}

    def _build_final(primary_err: str, cleanup_err: str) -> dict[str, Any]:
        return build_report(
            legacy_version=legacy_ver, base_version=base_ver, target_version=target_ver,
            package_source_url=feed_base, path1=path1, path2=path2, path3=path3,
            preflight=preflight, error=f"{primary_err}; {cleanup_err}".strip("; "),
            target_layout=target_layout, summary=summary,
        )

    def flush() -> dict[str, Any]:
        rep = _build_final("", "")
        _write_report(out_path, rep)
        return rep

    def launch_verify_close(label: str, expected_rel: str, baseline: dict[str, Any], *, strict: bool = True) -> tuple[str, dict[str, Any]]:
        nonlocal live_session
        live_session = (sess := _launch_via_launcher(install_root, profile, "about:blank", strict_current=strict, extra_args=extension_launch_args(ext_ctx)))
        _req(Path(sess.image).resolve() == (install_root / expected_rel).resolve(), f"{label}: image={sess.image!r}, expected {expected_rel!r}")
        diff = compare_persistence_snapshots(baseline, _verify_browser_persistence(sess, server, profile, bookmark_name, ext_ctx))
        live_session = None
        _req(diff["ok"], f"{label}: persistence mismatch: {diff['mismatches']}")
        return sess.image, diff

    def _do_cleanup() -> None:
        errs: list[str] = []
        try:
            if live_session is not None and not live_session.closed:
                try:
                    _graceful_close_browser(live_session, profile)
                except Exception:
                    _win_kill_profile_browsers(profile)
            else:
                _win_kill_profile_browsers(profile)
        except Exception as exc:
            errs.append(f"browser cleanup: {exc}")
        try:
            server.close()
        except Exception as exc:
            errs.append(f"drill server close: {exc}")
        if nmh_reg_key:
            try:
                summary["nativeMessagingHostKeyRemoved"] = cleanup_native_host(nmh_reg_key, key_file=nmh_key_file)["removed"]
            except Exception as exc:
                summary["nativeMessagingHostKeyRemoved"] = False
                errs.append(f"NativeMessaging HKCU cleanup: {exc}")
        if owned_install:
            try:
                _cleanup_owned_install(install_root, created_prog_dirs, prog_data.parent)
            except Exception as exc:
                errs.append(f"install cleanup: {exc}")
        shutil.rmtree(work_dir, ignore_errors=True)
        if errs:
            raise RuntimeError("; ".join(errs))
        if owned_install and ownership_marker is not None:
            ownership_marker.unlink(missing_ok=True)

    def _adr011_delta_machine_apply() -> dict[str, Any]:
        """Real v<base> PF64 updater: check -> signed zdelta staged -> busy refusal (rc=3) -> apply after browser exit."""
        nonlocal live_session
        updater, updater_data = install_root / "zan-updater.exe", prog_data / "Updater"
        live_session = (sess := _launch_via_launcher(install_root, profile, "about:blank", strict_current=True, extra_args=extension_launch_args(ext_ctx)))
        _req(Path(sess.image).resolve() == (install_root / "Application" / "chrome.exe").resolve(), f"Path 2: base image={sess.image!r}")
        # A launcher start spawns `check --startup-delay 15s` on the browser profile and a check that loses
        # check.lock still exits 0, so the explicit check gets its own fresh user-data dir no launcher ever saw.
        updater_profile = work_dir / "updater-check-profile"
        updater_profile.mkdir(exist_ok=False)
        t_check, check_wall = time.monotonic(), int(time.time())
        chk = subprocess.run([str(updater), "check", "--user-data-dir", str(updater_profile), "--bundle-dir", str(install_root / "Application"),
                              "--base-url", feed_base, "--force"], capture_output=True, text=True, timeout=600)
        _req(chk.returncode == 0, f"Path 2: zan-updater.exe check rc={chk.returncode}: {chk.stdout}{chk.stderr}")
        check_s = round(time.monotonic() - t_check, 2)
        pending_raw = read_explicit_check_offer(updater_profile)
        st = subprocess.run([str(updater), "status", "--user-data-dir", str(updater_profile)], capture_output=True, text=True, timeout=30)
        _req(st.returncode == 0 and bool(st.stdout.strip()), f"Path 2: zan-updater.exe status rc={st.returncode}: {st.stdout}{st.stderr}")
        pending, status = json.loads(pending_raw.lstrip("\ufeff")), json.loads(st.stdout.strip().splitlines()[-1])
        _req(_updater_time_secs(str(pending.get("readyAt", ""))) >= check_wall - 2, f"Path 2: pending.json readyAt={pending.get('readyAt')!r} predates this check")
        offer = evaluate_machine_delta_pending(pending, status, base_ver, target_ver, install_root=install_root, profile=updater_profile,
                                               preflight=preflight, allow_full_fallback=args.allow_full_fallback)
        _req(offer["ok"], f"Path 2: staged machine offer invalid: {offer['errors']} pending={pending} status={status}")
        apply_cmd = [str(updater), "machine-apply", "--envelope", offer["envelopePath"], offer["applyFlag"], offer["stagedPath"]]

        busy_chk, busy = run_busy_refusal_step(
            apply_cmd, base_ver, updater_profile, snapshot_fn=lambda: snapshot_machine_state(install_root, updater_data, _win_read_machine_registry()),
            run_fn=lambda cmd: subprocess.run(cmd, capture_output=True, text=True, timeout=300))
        _req(busy_chk["ok"], f"Path 2: busy machine-apply refusal failed: {busy_chk['errors']} stderr={busy.stderr.strip()!r}")
        live_product = sess.cdp.call("Browser.getVersion").get("product", "")  # browser survived the refused apply
        _graceful_close_browser(sess, profile)
        live_session = None

        t_apply = time.monotonic()
        done = subprocess.run(apply_cmd, capture_output=True, text=True, timeout=600)
        apply_s = round(time.monotonic() - t_apply, 2)
        _req(done.returncode == 0, f"Path 2: machine-apply after browser exit rc={done.returncode}: {done.stdout}{done.stderr}")
        residue = classify_root_update_residue([(p.name, p.is_dir()) for p in install_root.iterdir()])
        _req(residue["ok"], f"Path 2: {residue['errors']}")
        wm = _read_watermark_version(updater_data / "watermark.json")
        _req(wm == target_ver, f"Path 2: watermark.json highWaterVersion={wm!r}, want {target_ver!r}")
        return {
            "updaterProfile": str(updater_profile), "checkExitCode": chk.returncode, "checkSeconds": check_s, "pending": pending, "statusBeforeApply": status, "offer": offer,
            "busyRefusal": {**busy_chk, "liveBrowserProductAfterRefusal": live_product},
            "applyExitCode": done.returncode, "applySeconds": apply_s, "rootResidue": residue, "watermarkVersion": wm,
        }

    def _body_adr011() -> None:
        nonlocal live_session, owned_install, path1, path2, path3, ext_ctx, nmh_reg_key
        # ---- PATH 1: Base signed install (0.5.14 v2 or 0.5.15 v1) + full profile baseline ----
        base_exe = work_dir / f"Zan-Setup-{base_ver}-win32-x64.exe"
        target_exe = work_dir / f"Zan-Setup-{target_ver}-win32-x64.exe"
        base_dl = {**_download_file(setup_download_url(feed_base, base_ver), base_exe), "authenticode": _win_verify_authenticode(base_exe)}
        target_dl = {**_download_file(setup_download_url(feed_base, target_ver), target_exe), "authenticode": _win_verify_authenticode(target_exe)}
        _req(target_dl["sha256"] == preflight["installerSha256"], f"Path 1: target installer sha256={target_dl['sha256']!r} != latest.json {preflight['installerSha256']!r}")

        owned_install = True
        if ownership_marker is not None:
            ownership_marker.parent.mkdir(parents=True, exist_ok=True)
            ownership_marker.write_text(f"nonce={nonce}\n", encoding="utf-8")

        _req((rc := _run_setup_silent(base_exe)) == 0, f"Path 1: base {base_ver} Setup /S failed rc={rc}")
        base_marker = parse_machine_marker((install_root / ".zan-installed").read_text(encoding="utf-8"))
        base_is_v2 = base_marker.get("layout") == LAYOUT_V2
        if base_is_v2:
            base_layout_check = validate_v2_layout(install_root, base_ver, _win_display_version(), require_shell_dll=True)
            _req(base_layout_check["ok"], f"Path 1: base v2 layout failed: {base_layout_check['errors']}")
            _req(subprocess.run(["sc.exe", "query", SERVICE_NAME], capture_output=True).returncode == 0 and subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True).returncode == 0, "Path 1: base v2 ZanUpdateService or ZanUpdateTaskMachine missing")
            base_dacl: dict[str, Any] = validate_service_dacl(subprocess.run(["sc.exe", "sdshow", SERVICE_NAME], capture_output=True, text=True, check=True).stdout)
            _req(base_dacl["ok"], f"Path 1: base service DACL failed: {base_dacl['errors']}")
            base_expected_rel = rf"app-{base_ver}\chrome.exe"
        else:
            base_layout_check = validate_adr011_layout(install_root, base_ver, _win_display_version(), require_shell_dll=True)
            _req(base_layout_check["ok"], f"Path 1: base ADR-011 layout failed: {base_layout_check['errors']}")
            base_retire = _win_check_adr011_retirement(
                prog_data.parent,
                expect_service=version_registers_update_service(base_ver),
            )
            _req(base_retire["ok"], f"Path 1: base ADR-011 service/retirement check failed: {base_retire['errors']}")
            base_dacl = {}
            base_expected_rel = r"Application\chrome.exe"

        # MV3 extension + fixed ID + HKCU NativeMessaging echo host (1Password/Bitwarden-style channel).
        host_name = nmh_host_name(nonce)
        ext_dir = work_dir / "drill-extension"
        ext_id = write_drill_extension(ext_dir, host_name)
        nmh_manifest = write_native_host(work_dir / "drill-nmh", host_name, ext_id, nonce, sys.executable)
        def _own_nmh_key(key: str) -> None:
            nonlocal nmh_reg_key
            nmh_reg_key = key
            if nmh_key_file is not None:  # exact key for the workflow's always() fallback, never a prefix sweep
                nmh_key_file.parent.mkdir(parents=True, exist_ok=True)
                nmh_key_file.write_text(key, encoding="utf-8")

        _win_register_native_host(host_name, nmh_manifest, on_created=_own_nmh_key)
        ext_ctx = {"dir": str(ext_dir), "id": ext_id, "sentinel": f"ext_{nonce}", "ping": f"ping_{nonce}", "hostNonce": nonce}
        ext_args = extension_launch_args(ext_ctx)

        seed_profile_files(profile, server.seed_url, bookmark_name)
        live_session = (sess1 := _launch_via_launcher(install_root, profile, "about:blank", strict_current=True, extra_args=ext_args))
        _req(Path(sess1.image).resolve() == (install_root / base_expected_rel).resolve(), f"Path 1: base image={sess1.image!r}, want {base_expected_rel!r}")
        sess1.cdp.navigate_and_eval(server.seed_url, "window.__drillSeed()")
        ext_write = _probe_extension(sess1, ext_ctx, "write")
        _graceful_close_browser(sess1, profile)
        live_session = None

        login_sentinel = f"login_{nonce}"
        seed_login_data_sentinel(profile, login_sentinel)
        live_session = (sess1b := _launch_via_launcher(install_root, profile, "about:blank", strict_current=True, extra_args=ext_args))
        _req(Path(sess1b.image).resolve() == (install_root / base_expected_rel).resolve(), f"Path 1: baseline verify image={sess1b.image!r}")
        baseline = _verify_browser_persistence(sess1b, server, profile, bookmark_name, ext_ctx)
        live_session = None
        if base_is_v2:
            baseline.pop("chromeImagePath", None)  # app-<base>\chrome.exe legitimately moves to Application\chrome.exe
        _req(
            baseline["extensionId"] == ext_id and baseline["extensionStorageSentinel"] == ext_ctx["sentinel"]
            and baseline["nativeMessagingEcho"] == f"{ext_ctx['ping']}|{nonce}" and baseline["extensionStorageOnDisk"],
            f"Path 1: extension/NativeMessaging baseline failed: { {k: baseline.get(k) for k in ('extensionId', 'extensionStorageSentinel', 'nativeMessagingEcho', 'extensionStorageOnDisk')} }",
        )
        _req(
            baseline["httpCookie"] == server.http_cookie_val and baseline["jsCookie"] == server.js_cookie_val
            and baseline["localStorage"] == server.ls_val and baseline["indexedDb"] == server.idb_val
            and baseline["preferencesZanSeed"] == DEFAULT_ZAN_PREFS and baseline["bookmarkPresent"]
            and baseline["historyPresent"] and baseline["loginDataPresent"]
            and baseline["loginDataSentinel"] == login_sentinel and not baseline["crashDumps"],
            f"Path 1: baseline persistence failed: {baseline}",
        )
        path1 = {
            "passed": True, "persistencePassed": True,
            "baseDownload": base_dl, "targetDownload": target_dl,
            "baseLayout": base_marker.get("layout", ""), "baseLayoutCheck": base_layout_check,
            "baseServiceDacl": base_dacl, "baseBrowserImage": sess1b.image,
            "extension": {
                "extensionId": ext_id, "manifestVersion": 3, "writeProbe": ext_write,
                "storageSentinel": baseline["extensionStorageSentinel"], "nativeMessagingEcho": baseline["nativeMessagingEcho"],
                "nativeMessagingHost": host_name, "nativeMessagingHkcuKey": nmh_reg_key, "chromeImagePath": sess1b.image,
            },
        }
        summary.update(extensionId=ext_id, storageSentinel=baseline["extensionStorageSentinel"], nativeMessagingEcho=baseline["nativeMessagingEcho"])
        flush()

        # ---- PATH 2: Real ADR-011 upgrade handoff to fixed Application\chrome.exe ----
        t0 = time.monotonic()
        if base_is_v2:
            handoff_mode = "v0514_service_live_handoff"
            pre_status_raw = read_text_tolerant(install_root / "updater-status.json") or ""
            trigger_info = _trigger_service_no_uac()
            handoff_detail = _wait_for_service_removal(
                install_root,
                target_version=target_ver,
                watermark_path=prog_data / "Updater" / "watermark.json",
                pre_status_raw=pre_status_raw,
                timeout_s=300.0,
                expect_service=version_registers_update_service(target_ver),
            )
        else:
            handoff_mode = "adr011_delta_machine_apply"
            trigger_info = {}
            handoff_detail = _adr011_delta_machine_apply()
            summary.update(layer=handoff_detail["offer"]["layer"], downloadedBytes=handoff_detail["offer"]["downloadedBytes"],
                           fullArchiveBytes=handoff_detail["offer"]["fullArchiveBytes"], busyRefusalExitCode=handoff_detail["busyRefusal"]["busyRefusalExitCode"])

        adr011_layout = validate_adr011_layout(install_root, target_ver, _win_display_version(), require_shell_dll=True)
        _req(adr011_layout["ok"], f"Path 2: ADR-011 layout check failed: {adr011_layout['errors']}")
        expect_service_p2 = expect_service_after_adr011_upgrade(
            base_version=base_ver,
            target_version=target_ver,
            base_is_v2=base_is_v2,
            full_fallback_observed=bool((handoff_detail.get("offer") or {}).get("fullFallbackObserved")),
        )
        retirement = _win_check_adr011_retirement(prog_data.parent, expect_service=expect_service_p2)
        _req(retirement["ok"], f"Path 2: ADR-011 service/task/inbox retirement failed: {retirement['errors']}")
        reg_state, shortcuts = _win_read_integration_state()
        integration = validate_windows_integration(install_root, target_ver, reg_state, shortcuts, expect_service=expect_service_p2)
        _req(integration["ok"], f"Path 2: Windows registry/shortcut integration failed: {integration['errors']}")

        installed_sigs = {
            rel: _win_verify_authenticode(install_root / rel)
            for rel in (r"Application\chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe")
        }
        status_profile = handoff_detail.get("updaterProfile") or str(profile)  # ADR-011 delta: the explicit check's own user-data dir
        st_proc = subprocess.run([str(install_root / "zan-updater.exe"), "status", "--user-data-dir", status_profile], capture_output=True, text=True, timeout=30)
        _req(st_proc.returncode == 0 and bool(st_proc.stdout.strip()), f"Path 2: new zan-updater.exe status failed rc={st_proc.returncode}: {st_proc.stdout}{st_proc.stderr}")
        updater_status = json.loads(st_proc.stdout.strip().splitlines()[-1])
        # v2 handoffs must not leak the legacy machine updater-status.json into the new updater. A direct machine-apply
        # does not settle the per-user offer (only the user-triggered `apply`/`relaunch` path runs machine_settle; the
        # launcher only starts `check`), so the ADR-011 status may still show that same offer, or the target as current.
        status_chk = validate_post_apply_status(updater_status, target_ver, base_is_v2=base_is_v2, status_before=handoff_detail.get("statusBeforeApply"))
        _req(status_chk["ok"], f"Path 2: new zan-updater.exe status invalid: {status_chk['errors']}")

        img2, diff_p2 = launch_verify_close("Path 2 ADR-011", r"Application\chrome.exe", baseline, strict=True)
        image_stable = None if base_is_v2 else _norm_win_path(img2) == _norm_win_path(path1["extension"]["chromeImagePath"])
        _req(image_stable is not False, f"Path 2: chrome.exe path drifted across ADR-011 upgrade: {path1['extension']['chromeImagePath']!r} -> {img2!r}")
        summary.update(imagePathStable=image_stable)
        path2 = {
            "passed": True, "persistencePassed": True,
            "handoffMode": handoff_mode, "trigger": trigger_info, "handoffDetail": handoff_detail,
            "upgradeElapsedSeconds": round(time.monotonic() - t0, 2),
            "adr011Layout": adr011_layout, "retirement": retirement, "integration": integration,
            "installedAuthenticode": installed_sigs, "updaterStatus": updater_status,
            "postUpgradeBrowserImage": img2, "imagePathStable": image_stable, "persistenceDiff": diff_p2,
        }
        flush()

        # ---- PATH 3: (a) Older Setup /S downgrade refusal (rc=17) + (b) Silent uninstall zero-residue ----
        rc_dg = _run_setup_silent(base_exe)
        after_ver = _read_bundle_version(install_root / "Application" / "zan-version.json")
        after_app = resolve_expected_active_app(install_root, strict_current=True) or ""
        dg_chk = classify_downgrade_result(rc_dg, target_ver, after_ver, after_app, _win_display_version(), expected_app_dir="Application")
        post_dg_layout = validate_adr011_layout(install_root, target_ver, _win_display_version(), require_shell_dll=True)
        post_dg_retire = _win_check_adr011_retirement(prog_data.parent, expect_service=expect_service_p2)
        _req(dg_chk["ok"] and post_dg_layout["ok"] and post_dg_retire["ok"], f"Path 3a: downgrade/layout/retirement check failed: {dg_chk['errors']} {post_dg_layout['errors']} {post_dg_retire['errors']}")
        img_dg, diff_p3 = launch_verify_close("Path 3a post-downgrade-refusal", r"Application\chrome.exe", baseline, strict=True)
        # Browser has exited: freeze the extension's chrome.storage.local files before the uninstall touches anything.
        ext_store_before = extension_storage_manifest(profile, ext_id)
        _req(bool(ext_store_before) and extension_storage_has_sentinel(profile, ext_id, ext_ctx["sentinel"]), f"Path 3a: extension storage empty or missing sentinel: {sorted(ext_store_before)}")

        uninst_res = subprocess.run([str(install_root / "Uninstall.exe"), "/S"], timeout=120, capture_output=True, text=True)
        _req(uninst_res.returncode == 0, f"Path 3b: Uninstall.exe /S failed rc={uninst_res.returncode}: {uninst_res.stdout}{uninst_res.stderr}")
        dl = time.monotonic() + 30.0
        while install_root.exists() and time.monotonic() < dl:
            time.sleep(0.25)
        uninst_chk = _win_check_uninstall_residue(install_root, prog_data.parent, profile, expected_login_sentinel=login_sentinel)
        ext_store_after = extension_storage_manifest(profile, ext_id)
        uninst_chk["extensionStorageFiles"] = len(ext_store_before)
        uninst_chk["extensionStorageDiff"] = diff_install_trees(ext_store_before, ext_store_after)
        uninst_chk["extensionStorageIntact"] = not uninst_chk["extensionStorageDiff"] and extension_storage_has_sentinel(profile, ext_id, ext_ctx["sentinel"])
        _req(uninst_chk["ok"] and uninst_chk["extensionStorageIntact"], f"Path 3b: silent uninstall residue/profile check failed: {uninst_chk['errors']} extensionStorageIntact={uninst_chk['extensionStorageIntact']}")
        path3 = {
            "passed": True, "persistencePassed": True,
            "downgradeRefusal": {**dg_chk, "postRefusalLayout": post_dg_layout, "postRefusalRetirement": post_dg_retire, "postRefusalBrowserImage": img_dg, "persistenceDiff": diff_p3},
            "silentUninstall": uninst_chk,
        }
        flush()

    def _body() -> None:
        nonlocal live_session, owned_install, path1, path2, path3
        if target_layout == WIN_LAYOUT_APP_V1:
            _body_adr011()
            return
        # ---- Legacy ADR-010 PATH 1: v1 install -> 1a ProgramData compat handoff -> 1b --layout-v2 migration ----
        legacy_exe, base_exe = work_dir / f"Zan-Setup-{legacy_ver}-win32-x64.exe", work_dir / f"Zan-Setup-{base_ver}-win32-x64.exe"
        legacy_dl = {**_download_file(setup_download_url(feed_base, legacy_ver), legacy_exe), "authenticode": _win_verify_authenticode(legacy_exe)}
        base_dl = {**_download_file(setup_download_url(feed_base, base_ver), base_exe), "authenticode": _win_verify_authenticode(base_exe)}

        owned_install = True
        if ownership_marker is not None:
            ownership_marker.parent.mkdir(parents=True, exist_ok=True)
            ownership_marker.write_text(f"nonce={nonce}\n", encoding="utf-8")

        _req((rc := _run_setup_silent(legacy_exe)) == 0, f"Path 1: legacy {legacy_ver} Setup /S failed rc={rc}")
        _req((v1_legacy := validate_v1_layout(install_root, legacy_ver, _win_display_version(), forbid_current_json=True))["ok"], f"Path 1: v1 layout failed: {v1_legacy['errors']}")

        seed_profile_files(profile, server.seed_url, bookmark_name)
        live_session = (sess1 := _launch_via_launcher(install_root, profile, "about:blank"))
        _req(Path(sess1.image).resolve() == (install_root / "Application" / "chrome.exe").resolve(), f"Path 1: legacy image={sess1.image!r}")
        sess1.cdp.navigate_and_eval(server.seed_url, "window.__drillSeed()")
        baseline = _verify_browser_persistence(sess1, server, profile, bookmark_name)
        baseline.pop("chromeImagePath", None)  # legacy ADR-010 moves Application\ -> app-<ver>\ by design
        live_session = None
        _req(baseline["httpCookie"] == server.http_cookie_val and baseline["jsCookie"] == server.js_cookie_val and baseline["localStorage"] == server.ls_val
             and baseline["indexedDb"] == server.idb_val and baseline["preferencesZanSeed"] == DEFAULT_ZAN_PREFS
             and baseline["bookmarkPresent"] and baseline["historyPresent"] and not baseline["crashDumps"], f"Path 1: baseline persistence failed: {baseline}")

        created_prog_dirs.extend(d for d in (prog_data, prog_data / "Updater") if _win_ensure_admin_only_dir(d, exist_ok=True))
        compat_stage = prog_data / "Updater" / f"stage-{nonce}"
        _win_ensure_admin_only_dir(compat_stage, exist_ok=False)
        compat_exe = compat_stage / "Zan-Setup.exe"
        shutil.copy2(base_exe, compat_exe)
        try:
            _req((rc := _run_setup_silent(compat_exe)) == 0, f"Path 1a: ProgramData compat /S failed rc={rc}")
            _req((v1_handoff := validate_v1_layout(install_root, base_ver, _win_display_version(), forbid_current_json=True))["ok"], f"Path 1a: v1 compat check failed: {v1_handoff['errors']}")
            img1a, diff_p1a = launch_verify_close("Path 1a", r"Application\chrome.exe", baseline, strict=False)
            _req((rc := _run_setup_silent(compat_exe, ("--layout-v2",))) == 0, f"Path 1b: --layout-v2 failed rc={rc}")
        finally:
            shutil.rmtree(compat_stage, ignore_errors=True)

        _req((v2_base := validate_v2_layout(install_root, base_ver, _win_display_version(), require_shell_dll=True))["ok"], f"Path 1b: v2 layout failed: {v2_base['errors']}")
        _req(subprocess.run(["sc.exe", "query", SERVICE_NAME], capture_output=True).returncode == 0 and subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True).returncode == 0, "Path 1b: ZanUpdateService or ZanUpdateTaskMachine missing")
        img1b, diff_p1b = launch_verify_close("Path 1b", rf"app-{base_ver}\chrome.exe", baseline, strict=True)
        path1 = {
            "passed": True, "persistencePassed": True, "legacyDownload": legacy_dl, "baseDownload": base_dl,
            "v1LegacyLayout": v1_legacy, "legacyBrowserImage": sess1.image,
            "path1aCompatHandoff": {"v1Layout": v1_handoff, "browserImage": img1a, "persistenceDiff": diff_p1a},
            "path1bV2Migration": {"v2Layout": v2_base, "browserImage": img1b, "persistenceDiff": diff_p1b},
        }
        flush()

        # ---- PATH 2: Live side-by-side no-UAC delta update via ZanUpdateService (base -> target) ----
        live_session = (sess2 := _launch_via_launcher(install_root, profile, "about:blank", strict_current=True))
        _req(Path(sess2.image).resolve() == (install_root / f"app-{base_ver}" / "chrome.exe").resolve(), f"Path 2: live base image={sess2.image!r}")
        _req((dacl_check := validate_service_dacl(subprocess.run(["sc.exe", "sdshow", SERVICE_NAME], capture_output=True, text=True, check=True).stdout))["ok"], f"Path 2: service DACL failed: {dacl_check['errors']}")
        status_path = install_root / "updater-status.json"
        pre_status_raw = read_text_tolerant(status_path) or ""
        trigger_info = _trigger_service_no_uac()
        seen_states, final_status, t0, deadline = [], {}, time.monotonic(), time.monotonic() + 300.0
        while time.monotonic() < deadline:
            if (raw := read_text_tolerant(status_path)) and raw != pre_status_raw:
                try:
                    st = parse_updater_status(raw)
                    sn = str(st.get("state", ""))
                    if sn and (not seen_states or seen_states[-1] != sn):
                        seen_states.append(sn)
                    _req(sn != "error", f"Path 2: ZanUpdateService error status: {st}")
                    if sn == "staged_app":
                        final_status = st
                        break
                except ValueError:
                    pass
            time.sleep(1.0)
        _req(bool(final_status), f"Path 2: timed out waiting for staged_app {target_ver}; seen={seen_states}")
        _req((status_eval := evaluate_updater_status(final_status, base_ver, target_ver, allow_full_fallback=args.allow_full_fallback))["ok"], f"Path 2: updater-status check failed: {status_eval['errors']}")
        svc_done, svc_dl = {}, time.monotonic() + 60.0
        while time.monotonic() < svc_dl:
            if (svc_done := _query_service_ex())["stateName"] == "STOPPED":
                break
            time.sleep(0.5)
        _req(svc_done.get("stateName") == "STOPPED" and svc_done.get("win32ExitCode") == 0 and svc_done.get("serviceExitCode") == 0, f"Path 2: ZanUpdateService did not stop cleanly: {svc_done}")
        live_ver = sess2.cdp.call("Browser.getVersion").get("product", "")
        _req(not list(profile.rglob("*.dmp")), "Path 2: crash dump during live update")
        v2_target = validate_v2_layout(install_root, target_ver, _win_display_version(), require_shell_dll=True)
        _req(v2_target["ok"] and (install_root / f"app-{base_ver}" / "chrome.exe").is_file(), f"Path 2: target/side-by-side check failed: {v2_target['errors']}")
        _graceful_close_browser(sess2, profile)
        live_session = None
        img3, diff_p2 = launch_verify_close("Path 2", rf"app-{target_ver}\chrome.exe", baseline, strict=True)
        path2 = {
            "passed": True, "persistencePassed": True, "serviceDacl": dacl_check, "trigger": trigger_info,
            "serviceExit": svc_done, "seenStates": seen_states, "updaterStatus": final_status,
            "layer": status_eval["layer"], "fullFallbackObserved": status_eval["fullFallbackObserved"],
            "updateElapsedSeconds": round(time.monotonic() - t0, 2), "liveBrowserProductDuringUpdate": live_ver,
            "v2TargetLayout": v2_target, "postRestartBrowserImage": img3, "persistenceDiff": diff_p2,
        }
        flush()

        # ---- PATH 3: (a) Fallback recovery on corrupt current.json + (b) Downgrade refusal ----
        current_path = install_root / "current.json"
        saved_current, broken_ver = current_path.read_text(encoding="utf-8"), f"0.5.99-drill.{nonce[:8]}"
        broken_dir = install_root / f"app-{broken_ver}"
        broken_dir.mkdir(exist_ok=False)
        try:
            current_path.write_text(json.dumps({"version": broken_ver, "appDir": broken_dir.name, "updatedAt": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")}), encoding="utf-8")
            strict_res = subprocess.run([str(install_root / "ZanLauncher.exe"), f"--user-data-dir={profile}"], env={**os.environ, "ZAN_LAUNCHER_STRICT_CURRENT": "1", "ZAN_DISABLE_CRASH_UPLOAD": "1"}, timeout=15, capture_output=True, text=True)
            _req(strict_res.returncode == LAUNCHER_SPAWN_FAILED_EXIT, f"Path 3a: strict launcher exited {strict_res.returncode}, want {LAUNCHER_SPAWN_FAILED_EXIT}")
            expected_fb = resolve_expected_active_app(install_root, strict_current=False)
            img_fb, diff_fb = launch_verify_close("Path 3a fallback", rf"app-{target_ver}\chrome.exe", baseline, strict=False)
        finally:
            current_path.write_text(saved_current, encoding="utf-8")
            shutil.rmtree(broken_dir, ignore_errors=True)

        _req((v2_restored := validate_v2_layout(install_root, target_ver, _win_display_version(), require_shell_dll=True))["ok"], f"Path 3a: post-restore layout failed: {v2_restored['errors']}")
        img_rest, diff_rest = launch_verify_close("Path 3a restore", rf"app-{target_ver}\chrome.exe", baseline, strict=True)

        rc_dg = _run_setup_silent(base_exe)
        after_ptr = parse_current_pointer(current_path.read_text(encoding="utf-8"))
        dg_chk = classify_downgrade_result(rc_dg, target_ver, after_ptr["version"], after_ptr["appDir"], _win_display_version())
        v2_post_dg = validate_v2_layout(install_root, target_ver, _win_display_version(), require_shell_dll=True)
        _req(dg_chk["ok"] and v2_post_dg["ok"], f"Path 3b: downgrade/layout check failed: {dg_chk['errors']} {v2_post_dg['errors']}")
        img_dg, diff_p3 = launch_verify_close("Path 3b post-refusal", rf"app-{target_ver}\chrome.exe", baseline, strict=True)
        path3 = {
            "passed": True, "persistencePassed": True,
            "fallbackRecovery": {"strictRefusedExitCode": strict_res.returncode, "expectedFallbackApp": expected_fb, "fallbackBrowserImage": img_fb, "fallbackPersistenceDiff": diff_fb, "restoredLayout": v2_restored, "restoredStrictBrowserImage": img_rest, "restoredPersistenceDiff": diff_rest},
            "downgradeRefusal": {**dg_chk, "postRefusalLayout": v2_post_dg, "postRefusalStrictBrowserImage": img_dg, "persistenceDiff": diff_p3},
        }
        flush()

    return run_with_cleanup(out_path, _body, _do_cleanup, _build_final)


def run_with_cleanup(out_path: Path, body_fn, cleanup_fn, report_builder) -> dict[str, Any]:
    """Run body then cleanup; write final report after cleanup and never swallow cleanup errors."""
    top_exc: BaseException | None = None
    primary_err = ""
    final_rep: dict[str, Any] = {}
    try:
        body_fn()
    except Exception as exc:
        top_exc, primary_err = exc, f"{type(exc).__name__}: {exc}"
        exc._report_written = True  # type: ignore[attr-defined]
        raise
    finally:
        try:
            final_rep = finalize_with_cleanup(out_path, lambda cerr: report_builder(primary_err, cerr), cleanup_fn)
            print(f"Wrote ADR-010 drill report to {out_path} (overallPassed={final_rep['overallPassed']})", flush=True)
        except Exception as cleanup_exc:
            cleanup_exc._report_written = True  # type: ignore[attr-defined]
            if top_exc is None:
                raise
    return final_rep

def finalize_with_cleanup(out_path: Path, report_builder, cleanup_fn) -> dict[str, Any]:
    cleanup_err = ""
    try:
        cleanup_fn()
    except Exception as exc:
        cleanup_err = f"{type(exc).__name__}: {exc}"
    rep = report_builder(cleanup_err)
    _write_report(out_path, rep)
    if cleanup_err:
        raise RuntimeError(f"Cleanup failed: {cleanup_err}")
    return rep

def _extract_report_out_from_argv(argv: list[str] | None) -> Path:
    items = list(sys.argv[1:] if argv is None else argv)
    for i, tok in enumerate(items):
        if tok == "--report-out" and i + 1 < len(items):
            return Path(items[i + 1])
        if tok.startswith("--report-out="):
            return Path(tok.split("=", 1)[1])
    return Path("adr010-real-upgrade-report.json")

def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Windows real-package in-place upgrade drill (ADR-011 / ADR-010)")
    for name, default in (("--legacy-version", "0.5.11"), ("--base-version", "0.5.15"), ("--target-version", "0.5.16"), ("--feed-base-url", "https://zan.bz/r"), ("--report-out", "adr010-real-upgrade-report.json"), ("--ownership-marker", ""), ("--nmh-key-file", "")):
        ap.add_argument(name, default=default)
    ap.add_argument("--allow-full-fallback", action="store_true")
    return ap.parse_args(argv)

def main(argv: list[str] | None = None) -> int:
    out_path = _extract_report_out_from_argv(argv)
    args: argparse.Namespace | None = None
    try:
        args = parse_args(argv)
        out_path = Path(args.report_out)
        rep = run_drill(args)
        return 0 if rep.get("skipped") or rep["overallPassed"] else 1
    except (SystemExit, Exception) as exc:
        if isinstance(exc, SystemExit) and exc.code in (0, None):
            return 0
        if not getattr(exc, "_report_written", False):
            empty = {"passed": False, "persistencePassed": False}
            _write_report(out_path, build_report(
                legacy_version=getattr(args, "legacy_version", ""), base_version=getattr(args, "base_version", ""),
                target_version=getattr(args, "target_version", ""), package_source_url=getattr(args, "feed_base_url", ""),
                path1=empty, path2=empty, path3=empty, error=f"{type(exc).__name__}: {exc}",
            ))
        raise

if __name__ == "__main__":
    sys.exit(main())
