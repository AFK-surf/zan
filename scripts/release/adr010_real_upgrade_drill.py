#!/usr/bin/env python3
"""ADR-010 real-package Windows in-place upgrade drill (zero GCP cost, stdlib only).

Exercises ADR-010 on a real Windows runner using live R2 Certum-signed installers
and Ed25519-signed release feeds:
  Path 1a: legacy 0.5.11 ProgramData stage handoff (/S keeps v1 Application\\)
  Path 1b: replacement updater --layout-v2 migration (v1 -> v2 app-<ver>\\ + service/task)
  Path 2:  live side-by-side no-UAC delta update via ZanUpdateService (base -> target)
  Path 3a: non-strict launcher fallback on corrupt current.json + strict restore
  Path 3b: real older Setup /S downgrade refusal (rc=17) + strict launch check
"""
from __future__ import annotations

import argparse, base64, contextlib, ctypes, datetime, hashlib, json, os, re, secrets, shutil
import socket, sqlite3, struct, subprocess, sys, tempfile, threading, time
import urllib.parse, urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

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

SEMVER_RE = re.compile(r"^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$")
ALLOWED_FEED_BASE_URLS = ("https://zan.bz/r", "https://zan-surf.pages.dev/r")
SERVICE_FEED_URLS = list(ALLOWED_FEED_BASE_URLS)
DEFAULT_PUBLISHER = "Open Source Developer Peng Xiao"
LAYOUT_V1, LAYOUT_V2 = "layout=machine-application-v1", "layout=machine-versioned-v2"
UNINSTALL_REG_PATH = r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
SERVICE_NAME, TASK_NAME = "ZanUpdateService", "ZanUpdateTaskMachine"
DOWNGRADE_CONFLICT_EXIT, LAUNCHER_SPAWN_FAILED_EXIT = 17, 127
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
EXPECTED_IU_RIGHTS = frozenset({"CC", "LC", "LO", "RP"})
ROOT_BINARIES = ("ZanLauncher.exe", "zan-updater.exe", "Uninstall.exe")
BOOKMARK_GUID = "11111111-2222-4333-8444-555555555555"
DEFAULT_ZAN_PREFS = {"top_toolbar_visible": True, "sidebar_mode": "arc", "sidebar_side": "left", "little_zan_external_links": False}


def _req(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)

def validate_version(version: str) -> str:
    if not SEMVER_RE.match(v := version.strip()):
        raise ValueError(f"invalid semver version: {version!r}")
    return v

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

def validate_live_feed_preflight(manifest: dict[str, Any], base_version: str, target_version: str, *, allow_full_fallback: bool = False) -> dict[str, Any]:
    live_ver, rollout = str(manifest.get("version", "")).strip(), manifest.get("rolloutPercent", 0)
    win = (manifest.get("platforms") or {}).get("win32-x64") or {}
    deltas = [d for d in (win.get("deltas") or []) if isinstance(d, dict) and d.get("fromVersion") == base_version]
    errors = [e for e in (
        f"live latest.json version={live_ver!r}, expected {target_version!r}" if live_ver != target_version else "",
        "live latest.json is paused" if manifest.get("paused") else "",
        f"live latest.json rolloutPercent={rollout!r}, expected 100" if not isinstance(rollout, int) or rollout < 100 else "",
        f"live latest.json has no win32-x64 delta from {base_version!r} to {target_version!r}" if not deltas and not allow_full_fallback else "",
    ) if e]
    return {"ok": not errors, "liveVersion": live_ver, "rolloutPercent": rollout, "matchingDelta": deltas[0] if deltas else None, "errors": errors}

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
    if layout == LAYOUT_V1:
        app, owned = "Application", ["Application"]
    elif layout == LAYOUT_V2 and app and app not in owned:
        owned.append(app)
    return {"layout": layout, "version": version, "app": app, "owned": owned, "sha256": sha256}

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
    """Mirror updater/pion/src/resolve.pion resolve_active_app_dir for machine v2 layout."""
    mp, pp = install_root / ".zan-installed", install_root / "current.json"
    marker = parse_machine_marker(mp.read_text(encoding="utf-8")) if mp.is_file() else {}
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

def classify_downgrade_result(exit_code: int, before_version: str, after_version: str, current_app_dir: str, display_version: str) -> dict[str, Any]:
    errors = [e for e in (
        f"older silent Setup exited {exit_code}, want {DOWNGRADE_CONFLICT_EXIT}" if exit_code != DOWNGRADE_CONFLICT_EXIT else "",
        f"active version changed {before_version!r} -> {after_version!r}" if after_version != before_version else "",
        f"current.json appDir={current_app_dir!r}, want {'app-' + before_version!r}" if current_app_dir != f"app-{before_version}" else "",
        f"HKLM DisplayVersion={display_version!r}, want {before_version!r}" if display_version != before_version else "",
    ) if e]
    return {"ok": not errors, "behavior": "safe_downgrade_refused" if exit_code == DOWNGRADE_CONFLICT_EXIT else "unexpected", "installerExitCode": exit_code, "expectedExitCode": DOWNGRADE_CONFLICT_EXIT, "beforeVersion": before_version, "afterVersion": after_version, "currentAppDir": current_app_dir, "displayVersion": display_version, "errors": errors}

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

def read_disk_persistence(profile: Path, bm_url: str, bm_name: str, hist_url: str) -> dict[str, Any]:
    dd = profile / "Default"
    prefs = json.loads(raw) if (raw := read_text_tolerant(dd / "Preferences")) else {}
    zan = prefs.get("zan") if isinstance(prefs.get("zan"), dict) else {}
    bm = json.loads(braw) if (braw := read_text_tolerant(dd / "Bookmarks")) else {}
    return {
        "preferencesZan": zan, "preferencesZanSeed": {k: zan.get(k) for k in DEFAULT_ZAN_PREFS},
        "preferencesZanSha256": canonical_json_sha256(zan), "bookmarkPresent": _find_bookmark(bm, bm_url, bm_name),
        "historyPresent": _query_history_url(dd / "History", hist_url),
        "crashDumps": sorted(str(p.relative_to(profile)) for p in profile.rglob("*.dmp")),
    }

def compare_persistence_snapshots(baseline: dict[str, Any], actual: dict[str, Any]) -> dict[str, Any]:
    mismatches = [f"{k}: got {actual.get(k)!r}, want {baseline.get(k)!r}" for k in ("preferencesZanSeed", "httpCookie", "jsCookie", "localStorage", "indexedDb") if baseline.get(k) != actual.get(k)]
    mismatches.extend(f"{f}: expected True" for f in ("bookmarkPresent", "historyPresent") if not actual.get(f))
    if actual.get("crashDumps"):
        mismatches.append(f"crashDumps: {actual.get('crashDumps')!r}")
    return {"ok": not mismatches, "mismatches": mismatches, "preferencesZanSha256Matched": baseline.get("preferencesZanSha256") == actual.get("preferencesZanSha256"), "actualPreferencesZanSha256": actual.get("preferencesZanSha256", "")}

def build_report(*, legacy_version: str, base_version: str, target_version: str, package_source_url: str, path1: dict[str, Any], path2: dict[str, Any], path3: dict[str, Any], preflight: dict[str, Any] | None = None, error: str = "") -> dict[str, Any]:
    paths = (path1, path2, path3)
    passed, persisted = sum(p.get("passed") is True for p in paths), sum(p.get("persistencePassed") is True for p in paths)
    return {
        "schemaVersion": 1, "timestampUtc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "platform": sys.platform, "versions": {"legacy": legacy_version, "base": base_version, "target": target_version},
        "packageSourceUrl": package_source_url, "serviceFeedUrls": SERVICE_FEED_URLS, "preflight": preflight or {},
        "overallPassed": passed == 3 and persisted == 3 and not error, "pathsPassed": f"{passed}/3", "persistenceVerified": f"{persisted}/3", "error": error,
        "paths": {"path1_v1_to_v2_handoff": path1, "path2_live_no_uac_update": path2, "path3_recovery_and_downgrade": path3},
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


def _win_display_version() -> str:
    import winreg
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, UNINSTALL_REG_PATH, 0, winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
            return str(winreg.QueryValueEx(key, "DisplayVersion")[0])
    except OSError:
        return ""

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
    if (platform or sys.platform) == "win32":
        svc = runner(["sc.exe", "query", SERVICE_NAME], capture_output=True, text=True, timeout=15)
        _req(svc.returncode == 1060, f"Host not clean: {SERVICE_NAME} query rc={svc.returncode} (want 1060): {svc.stdout}{svc.stderr}")
        tsk = runner(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, text=True, timeout=15)
        _req(tsk.returncode != 0, f"Host not clean: {TASK_NAME} already registered")

def _cleanup_owned_install(install_root: Path, created_prog_dirs: list[Path]) -> None:
    if (uninst := install_root / "Uninstall.exe").is_file():
        res = subprocess.run([str(uninst), "/S"], timeout=120, capture_output=True, text=True)
        _req(res.returncode == 0, f"Uninstall.exe /S failed rc={res.returncode}: {res.stdout}{res.stderr}")
        dl = time.monotonic() + 30.0
        while install_root.exists() and time.monotonic() < dl:
            time.sleep(0.25)
    _req(not install_root.exists(), f"Residual install directory remained after uninstall: {install_root}")
    _req(subprocess.run(["sc.exe", "query", SERVICE_NAME], capture_output=True, timeout=15).returncode != 0, f"{SERVICE_NAME} still registered after uninstall")
    _req(subprocess.run(["schtasks.exe", "/Query", "/TN", TASK_NAME], capture_output=True, timeout=15).returncode != 0, f"{TASK_NAME} still registered after uninstall")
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


def _launch_via_launcher(install_root: Path, profile: Path, initial_url: str, *, strict_current: bool = False) -> BrowserSession:
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    (profile / "Crashpad").mkdir(parents=True, exist_ok=True)
    env = {**os.environ, "ZAN_DISABLE_CRASH_UPLOAD": "1", "BREAKPAD_DUMP_LOCATION": str((profile / "Crashpad").resolve())}
    if strict_current:
        env["ZAN_LAUNCHER_STRICT_CURRENT"] = "1"
    else:
        env.pop("ZAN_LAUNCHER_STRICT_CURRENT", None)
    args = [str(install_root / "ZanLauncher.exe"), f"--user-data-dir={profile}", "--remote-debugging-port=0", "--lang=en-US", "--no-first-run", "--no-default-browser-check", "--window-size=1000,640", "--use-angle=d3d11-warp", "--ignore-gpu-blocklist", initial_url]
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


def _verify_browser_persistence(session: BrowserSession, server: LocalDrillServer, profile: Path, bookmark_name: str) -> dict[str, Any]:
    rid, vurl = server.make_verify_url()
    web = session.cdp.navigate_and_eval(vurl, "window.__drillVerify()")
    if not isinstance(web, dict):
        raise RuntimeError(f"Unexpected __drillVerify result: {web!r}")
    _graceful_close_browser(session, profile)
    return {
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
    install_root = Path(os.environ.get("ProgramFiles", r"C:\Program Files")) / "Zan"
    prog_data = Path(os.environ.get("ProgramData", r"C:\ProgramData")) / "Zan"
    ensure_clean_host(install_root, prog_data)

    with urllib.request.urlopen(urllib.request.Request(latest_feed_url(feed_base), headers={"User-Agent": "Zan-ADR010-Drill/1.0"}), timeout=30) as resp:
        preflight = validate_live_feed_preflight(parse_signed_manifest(resp.read().decode("utf-8")), base_ver, target_ver, allow_full_fallback=args.allow_full_fallback)
    _req(preflight["ok"], f"Live feed preflight failed: {preflight['errors']}")
    work_dir = Path(tempfile.mkdtemp(prefix="zan-adr010-drill-"))
    profile = work_dir / "profile"
    profile.mkdir(parents=True, exist_ok=True)
    nonce = secrets.token_hex(8)
    bookmark_name, server = f"Zan ADR-010 {nonce}", LocalDrillServer(nonce)
    path1, path2, path3 = {"passed": False, "persistencePassed": False}, {"passed": False, "persistencePassed": False}, {"passed": False, "persistencePassed": False}
    live_session: BrowserSession | None = None
    owned_install, created_prog_dirs = False, []

    def _build_final(primary_err: str, cleanup_err: str) -> dict[str, Any]:
        return build_report(legacy_version=legacy_ver, base_version=base_ver, target_version=target_ver, package_source_url=feed_base, path1=path1, path2=path2, path3=path3, preflight=preflight, error=f"{primary_err}; {cleanup_err}".strip("; "))

    def flush() -> dict[str, Any]:
        rep = _build_final("", "")
        _write_report(out_path, rep)
        return rep

    def launch_verify_close(label: str, expected_rel: str, baseline: dict[str, Any], *, strict: bool = True) -> tuple[str, dict[str, Any]]:
        nonlocal live_session
        live_session = (sess := _launch_via_launcher(install_root, profile, "about:blank", strict_current=strict))
        _req(Path(sess.image).resolve() == (install_root / expected_rel).resolve(), f"{label}: image={sess.image!r}, expected {expected_rel!r}")
        diff = compare_persistence_snapshots(baseline, _verify_browser_persistence(sess, server, profile, bookmark_name))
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
        server.close()
        if owned_install:
            try:
                _cleanup_owned_install(install_root, created_prog_dirs)
            except Exception as exc:
                errs.append(f"install cleanup: {exc}")
        shutil.rmtree(work_dir, ignore_errors=True)
        if errs:
            raise RuntimeError("; ".join(errs))
        if owned_install and ownership_marker is not None:
            ownership_marker.unlink(missing_ok=True)

    def _body() -> None:
        nonlocal live_session, owned_install, path1, path2, path3
        # ---- PATH 1: v1 install -> 1a ProgramData compat handoff -> 1b --layout-v2 migration ----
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
    ap = argparse.ArgumentParser(description="ADR-010 real-package Windows in-place upgrade drill")
    for name, default in (("--legacy-version", "0.5.11"), ("--base-version", "0.5.12"), ("--target-version", "0.5.13"), ("--feed-base-url", "https://zan.bz/r"), ("--report-out", "adr010-real-upgrade-report.json"), ("--ownership-marker", "")):
        ap.add_argument(name, default=default)
    ap.add_argument("--allow-full-fallback", action="store_true")
    return ap.parse_args(argv)

def main(argv: list[str] | None = None) -> int:
    out_path = _extract_report_out_from_argv(argv)
    args: argparse.Namespace | None = None
    try:
        args = parse_args(argv)
        out_path = Path(args.report_out)
        return 0 if run_drill(args)["overallPassed"] else 1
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
