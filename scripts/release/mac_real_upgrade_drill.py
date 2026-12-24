#!/usr/bin/env python3
"""macOS real-package in-place upgrade drill (zero GCP cost, stdlib only).

Exercises real signed R2 macOS Zan.app bundles and Ed25519-signed release feeds:
  Path 1 (coldLaunch): zan-updater check --force -> cold launch via Chromium
    ZAN_LAUNCHER_TRAMPOLINE_V1 -> ZanLauncher -> zan-updater apply -> exec new
    bundle, verifying full profile persistence and codesign integrity.
  Path 2 (relaunch): warmup base Zan.app -> full profile baseline (HTTP/JS
    Cookies, localStorage, IndexedDB, Bookmarks, History, Preferences.zan) ->
    live base Zan.app -> zan-updater check --force -> zan-updater relaunch
    --wait-pid <browser_pid> -> SIGTERM browser -> last-relaunch.json + live
    upgraded Chromium verification + codesign (with strict spctl) + full
    profile persistence re-verification (with lingering chrome_crashpad_handler
    SIGSTOP verification for #959 enabled by default).
"""
from __future__ import annotations

import argparse, ctypes, datetime, json, os, plistlib, secrets, shutil, signal, sqlite3, subprocess, sys, tempfile, time, urllib.parse, urllib.request
from pathlib import Path
from typing import Any, Callable

if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from adr010_real_upgrade_drill import (  # noqa: E402
    ALLOWED_FEED_BASE_URLS, DEFAULT_ZAN_PREFS, CdpClient, LocalDrillServer, MinimalWebSocket,
    _download_file, _extract_cookie, latest_feed_url,
    parse_signed_manifest, read_disk_persistence, seed_profile_files,
    validate_feed_base_url, validate_version,
)

EXPECTED_TEAM_ID = "D9AAN3VJK8"
EXPECTED_BUNDLE_ID = "surf.afk.zan"
COOKIE_STORE_RELPATHS = (
    "Default/Cookies",
    "Default/Network/Cookies",
)
PERSISTENCE_VALUE_FIELDS = (
    "preferencesZanSeed",
    "preferencesZanSha256",
    "httpCookie",
    "jsCookie",
    "localStorage",
    "indexedDb",
)
PERSISTENCE_BOOL_FIELDS = ("bookmarkPresent", "historyPresent")
PERSISTENCE_VERIFIED_FIELDS = (
    "httpCookie",
    "jsCookie",
    "localStorage",
    "indexedDb",
    "bookmarkPresent",
    "historyPresent",
    "preferencesZanSeed",
    "preferencesZanSha256",
    "crashDumps",
)


def relaunch_trigger_for_updater(relaunch_updater: str | Path | None) -> str:
    return "cli_override_updater" if relaunch_updater else "cli_bundle_updater"


def _req(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def mac_archive_url(feed_base_url: str, version: str) -> str:
    ver = validate_version(version)
    return f"{validate_feed_base_url(feed_base_url)}/releases/{ver}/Zan-{ver}-darwin-arm64.tar.gz"


def validate_live_feed_preflight(
    manifest: dict[str, Any], base_version: str, target_version: str, *, allow_full_fallback: bool = False
) -> dict[str, Any]:
    live_ver, rollout = str(manifest.get("version", "")).strip(), manifest.get("rolloutPercent", 0)
    mac = (manifest.get("platforms") or {}).get("darwin-arm64") or {}
    archive = mac.get("archive") if isinstance(mac, dict) else None
    archive_url = str(archive.get("url", "")).strip() if isinstance(archive, dict) else ""
    deltas = [d for d in (mac.get("deltas") or []) if isinstance(d, dict) and d.get("fromVersion") == base_version] if isinstance(mac, dict) else []
    errors = [e for e in (
        f"live latest.json version={live_ver!r}, expected {target_version!r}" if live_ver != target_version else "",
        "live latest.json is paused" if manifest.get("paused") else "",
        f"live latest.json rolloutPercent={rollout!r}, expected 100" if not isinstance(rollout, int) or isinstance(rollout, bool) or rollout != 100 else "",
        "live latest.json missing darwin-arm64 archive.url" if not archive_url else "",
        f"live latest.json has no darwin-arm64 delta from {base_version!r} to {target_version!r}" if not deltas and not allow_full_fallback else "",
    ) if e]
    return {"ok": not errors, "skipReason": staged_skip_reason(manifest, errors), "liveVersion": live_ver, "rolloutPercent": rollout, "archiveUrl": archive_url, "matchingDelta": deltas[0] if deltas else None, "errors": errors}


def staged_skip_reason(manifest: dict[str, Any], errors: list[str]) -> str:
    """Why the drill cannot say anything about this feed: it is paused, or offered to only a share of installs, so the
    drill's install may rightly not be offered the update. Empty when the feed is fully rolled out, or wrong in any other way."""
    rollout = manifest.get("rolloutPercent", 0)
    staged = [e for e in (
        "live latest.json is paused" if manifest.get("paused") is True else "",
        f"live latest.json rolloutPercent={rollout!r}, expected 100" if isinstance(rollout, int) and not isinstance(rollout, bool) and 1 <= rollout < 100 else "",
    ) if e]
    return "; ".join(staged) if staged and all(e in staged for e in errors) else ""


def evaluate_updater_status(
    status: dict[str, Any], base_version: str, target_version: str, *, allow_full_fallback: bool = False
) -> dict[str, Any]:
    state, cur = str(status.get("state", "")), str(status.get("currentVersion", "")).strip()
    avail, layer = str(status.get("availableVersion", "")).strip(), str(status.get("layer", "")).strip()
    dl_bytes, full_bytes = status.get("downloadedBytes", 0), status.get("fullArchiveBytes", 0)
    delta_size_err = ""
    if layer == "delta" and not (isinstance(dl_bytes, int) and isinstance(full_bytes, int) and 0 < dl_bytes < full_bytes):
        delta_size_err = f"expected 0 < downloadedBytes ({dl_bytes!r}) < fullArchiveBytes ({full_bytes!r})"
    errors = [e for e in (
        f"state={state!r}, want 'staged_app'" if state != "staged_app" else "",
        f"currentVersion={cur!r}, want {base_version!r}" if cur and cur != base_version else "",
        f"availableVersion={avail!r}, want {target_version!r}" if avail != target_version else "",
        f"layer={layer!r}, want 'delta' (allow_full_fallback={allow_full_fallback})" if layer != "delta" and not (allow_full_fallback and layer == "full") else "",
        delta_size_err,
    ) if e]
    return {"ok": not errors, "layer": layer, "fullFallbackObserved": layer == "full", "errors": errors}


def evaluate_pending_update(pending: dict[str, Any], target_version: str) -> dict[str, Any]:
    ver, staged_raw = str(pending.get("version", "")).strip(), str(pending.get("stagedPath", "")).strip()
    staged = Path(staged_raw) if staged_raw else None
    errors = [e for e in (
        f"pending.version={ver!r}, want {target_version!r}" if ver != target_version else "",
        "pending.stagedPath is empty" if not staged_raw else "",
        f"pending.stagedPath does not exist: {staged_raw!r}" if staged and not staged.exists() else "",
    ) if e]
    return {"ok": not errors, "version": ver, "stagedPath": staged_raw, "errors": errors}


def evaluate_relaunch_diagnostics(
    diag: dict[str, Any], expected_target: Path, *, expected_wait_pid: int | None = None
) -> dict[str, Any]:
    err, apply_err = str(diag.get("error", "") or ""), str(diag.get("applyError", "") or "")
    applied_raw = str(diag.get("appliedTarget", "") or "").strip()
    want, got = os.path.realpath(str(expected_target)), (os.path.realpath(applied_raw) if applied_raw else "")
    wait_pid = diag.get("waitPid")
    wait_err = ""
    if expected_wait_pid is not None and (isinstance(wait_pid, bool) or wait_pid != expected_wait_pid):
        wait_err = f"last-relaunch.json waitPid={wait_pid!r}, want {expected_wait_pid!r}"
    errors = [e for e in (
        f"last-relaunch.json ok={diag.get('ok')!r}, want True" if diag.get("ok") is not True else "",
        f"last-relaunch.json error={err!r}" if err else "",
        f"last-relaunch.json applyError={apply_err!r}" if apply_err else "",
        f"last-relaunch.json appliedTarget={applied_raw!r} (real={got!r}), want {want!r}" if got != want else "",
        wait_err,
    ) if e]
    return {"ok": not errors, "appliedTarget": applied_raw, "applyError": apply_err, "waitPid": wait_pid, "errors": errors}


def is_clean_sigterm_exit(returncode: int) -> bool:
    return returncode in (0, -signal.SIGTERM, 128 + signal.SIGTERM)


def has_expected_codesign_identity(codesign_output: str) -> bool:
    lines = {ln.strip() for ln in codesign_output.splitlines()}
    return f"TeamIdentifier={EXPECTED_TEAM_ID}" in lines and f"Identifier={EXPECTED_BUNDLE_ID}" in lines


def read_info_plist_version(app_path: Path) -> str:
    plist_path = app_path / "Contents" / "Info.plist"
    if not plist_path.is_file():
        raise FileNotFoundError(f"missing Info.plist at {plist_path}")
    with plist_path.open("rb") as f:
        ver = str(plistlib.load(f).get("CFBundleShortVersionString", "")).strip()
    if not ver:
        raise ValueError(f"empty CFBundleShortVersionString in {plist_path}")
    return ver


def parse_ps_lines(ps_stdout: str) -> list[tuple[int, str]]:
    rows: list[tuple[int, str]] = []
    for raw in ps_stdout.splitlines():
        parts = raw.strip().split(None, 1)
        if len(parts) == 2 and parts[0].isdigit() and (pid := int(parts[0])) > 0:
            rows.append((pid, parts[1].strip()))
    return rows


def _norm_path(path_str: str) -> str:
    s = path_str.strip()
    return os.path.realpath(s).rstrip("/") if s.startswith("/") else s.rstrip("/")


def _is_inside_root(path_str: str, root: str) -> bool:
    p, r = _norm_path(path_str), _norm_path(root)
    return p == r or p.startswith(r + "/")


def _is_crashpad_helper(comm: str, root: str) -> bool:
    p, r = _norm_path(comm), _norm_path(root)
    if not (p == r or p.startswith(r + "/")):
        return False
    rel = p[len(r):]
    return rel.startswith("/Contents/Frameworks/") and rel.endswith("/Helpers/chrome_crashpad_handler")


def _is_crashpad_under_root(comm: str, root: str) -> bool:
    p, r = _norm_path(comm), _norm_path(root)
    if not (p == r or p.startswith(r + "/")):
        return False
    rel = p[len(r):]
    return "/Contents/Frameworks/" in rel and rel.endswith("/Helpers/chrome_crashpad_handler")


def find_bundle_pids(
    ps_comm_stdout: str, app_path: Path, *, exclude_pids: set[int] | None = None,
    only_crashpad: bool = False, self_pid: int | None = None,
) -> list[int]:
    root = _norm_path(str(app_path))
    excluded = set(exclude_pids or ()) | {os.getpid() if self_pid is None else self_pid}
    return [
        pid for pid, comm in parse_ps_lines(ps_comm_stdout)
        if pid not in excluded and _is_inside_root(comm, root) and (not only_crashpad or _is_crashpad_helper(comm, root))
    ]


def args_match_user_data_dir(args: str, user_data_dir: Path) -> bool:
    want = _norm_path(str(user_data_dir))
    for prefix in ("--user-data-dir=", "--user-data-dir "):
        idx = args.find(prefix)
        while idx != -1:
            if idx == 0 or args[idx - 1].isspace():
                tail = args[idx + len(prefix):]
                next_flag = tail.find(" --")
                raw_val = (tail[:next_flag] if next_flag != -1 else tail).strip().strip('"')
                if raw_val and _norm_path(raw_val) == want:
                    return True
            idx = args.find(prefix, idx + 1)
    return False


def find_relaunched_browser_pids(
    ps_comm_stdout: str, app_path: Path, user_data_dir: Path, *, old_browser_pid: int,
    args_lookup: Callable[[int], str] | None = None, self_pid: int | None = None,
) -> list[int]:
    want_exe = _norm_path(str(app_path / "Contents" / "MacOS" / "Chromium"))
    excluded = {old_browser_pid, os.getpid() if self_pid is None else self_pid}
    lookup = args_lookup or (lambda pid: _ps_pid_field(pid, "args="))
    matched: list[int] = []
    for pid, comm in parse_ps_lines(ps_comm_stdout):
        if pid in excluded or _norm_path(comm) != want_exe:
            continue
        if args_match_user_data_dir(lookup(pid), user_data_dir):
            matched.append(pid)
    return matched


def verify_stopped_crashpad_state(
    ps_state_comm: str, root_path: Path, *, expected_lstart: str = "", actual_lstart: str = ""
) -> bool:
    parts = ps_state_comm.strip().split(None, 1)
    if len(parts) != 2:
        return False
    state, comm = parts[0], parts[1].strip()
    if "T" not in state or not _is_crashpad_under_root(comm, str(root_path)):
        return False
    if expected_lstart and actual_lstart.strip() != expected_lstart.strip():
        return False
    return True


def _pid_matches_crashpad_identity(pid: int, root_path: Path, saved_lstart: str) -> bool:
    if pid <= 0 or not saved_lstart:
        return False
    return (
        _ps_pid_field(pid, "lstart=") == saved_lstart
        and _is_crashpad_under_root(_ps_pid_field(pid, "comm="), str(root_path))
    )


def _classify_enc_format(prefix: Any) -> str:
    if prefix is None:
        return "empty"
    raw = prefix.encode("utf-8") if isinstance(prefix, str) else bytes(prefix)
    if not raw:
        return "empty"
    if raw == b"v10":
        return "v10"
    if raw == b"v11":
        return "v11"
    return "unknown"


def inspect_cookie_store(profile: Path) -> dict[str, Any]:
    stores: dict[str, Any] = {}
    for rel in COOKIE_STORE_RELPATHS:
        p = profile / rel
        entry: dict[str, Any] = {
            "exists": p.is_file(),
            "sizeBytes": 0,
            "walExists": Path(f"{p}-wal").is_file(),
            "journalExists": Path(f"{p}-journal").is_file(),
            "rowCount": 0,
            "rows": [],
        }
        if entry["exists"]:
            try:
                entry["sizeBytes"] = p.stat().st_size
            except OSError:
                pass
            last_exc: Exception | None = None
            for attempt in range(3):
                conn: sqlite3.Connection | None = None
                try:
                    with tempfile.TemporaryDirectory(prefix="zan-cookie-inspect-") as snap_dir:
                        snap_db = Path(snap_dir) / "Cookies"
                        shutil.copy2(p, snap_db)
                        for suffix in ("-wal", "-shm", "-journal"):
                            side = Path(f"{p}{suffix}")
                            if side.is_file():
                                shutil.copy2(side, Path(f"{snap_db}{suffix}"))
                        uri_path = urllib.parse.quote(str(snap_db), safe="/:")
                        uri = f"file:{uri_path}?mode=ro"
                        try:
                            conn = sqlite3.connect(uri, uri=True, timeout=2.0)
                            cur = conn.execute(
                                "SELECT name, host_key, substr(encrypted_value, 1, 3), "
                                "length(encrypted_value), length(value) FROM cookies ORDER BY name"
                            )
                            rows = [
                                {
                                    "name": str(r[0] or ""),
                                    "hostKey": str(r[1] or ""),
                                    "encFormat": _classify_enc_format(r[2]),
                                    "encLen": int(r[3] or 0),
                                    "plainLen": int(r[4] or 0),
                                }
                                for r in cur.fetchall()
                            ]
                            entry["rowCount"] = len(rows)
                            entry["rows"] = rows
                            last_exc = None
                            break
                        finally:
                            if conn is not None:
                                try:
                                    conn.close()
                                except Exception:
                                    pass
                                conn = None
                except (sqlite3.Error, OSError) as exc:
                    last_exc = exc
                    if attempt < 2:
                        time.sleep(0.1)
            if last_exc is not None:
                entry["error"] = f"{type(last_exc).__name__}: {last_exc}"
        stores[rel] = entry

    local_state_path = profile / "Local State"
    local_state: dict[str, Any] = {
        "exists": local_state_path.is_file(),
        "osCryptKeys": [],
    }
    if local_state["exists"]:
        try:
            raw = json.loads(local_state_path.read_text(encoding="utf-8"))
            if isinstance(raw, dict) and isinstance(raw.get("os_crypt"), dict):
                local_state["osCryptKeys"] = sorted(str(k) for k in raw["os_crypt"].keys())
        except (OSError, ValueError, TypeError) as exc:
            local_state["error"] = f"{type(exc).__name__}: {exc}"

    return {"stores": stores, "localState": local_state}


def format_cookie_checkpoints_summary(checkpoints: dict[str, Any]) -> str:
    parts: list[str] = []
    for cp_name, snap in checkpoints.items():
        if not isinstance(snap, dict):
            continue
        store_parts: list[str] = []
        stores = snap.get("stores") if isinstance(snap.get("stores"), dict) else {}
        for rel in COOKIE_STORE_RELPATHS:
            st = stores.get(rel)
            if not isinstance(st, dict):
                continue
            label = rel.removeprefix("Default/")
            if not st.get("exists"):
                store_parts.append(f"{label}=absent")
                continue
            flags = [f for f, k in (("wal", "walExists"), ("journal", "journalExists")) if st.get(k)]
            flag_s = f",{'+'.join(flags)}" if flags else ""
            if st.get("error"):
                store_parts.append(f"{label}=err({st['error']},size={st.get('sizeBytes', 0)}{flag_s})")
                continue
            rows = st.get("rows") if isinstance(st.get("rows"), list) else []
            row_s = ",".join(
                f"{r.get('name', '')}:fmt={r.get('encFormat') or 'unknown'}/enc={r.get('encLen', 0)}/plain={r.get('plainLen', 0)}"
                for r in rows
                if isinstance(r, dict)
            )
            store_parts.append(f"{label}=rows:{st.get('rowCount', 0)},size:{st.get('sizeBytes', 0)}{flag_s}[{row_s}]")
        ls = snap.get("localState") if isinstance(snap.get("localState"), dict) else {}
        if ls.get("error"):
            ls_s = f"os_crypt=err({ls['error']})"
        elif ls.get("exists"):
            ls_s = f"os_crypt={ls.get('osCryptKeys', [])}"
        else:
            ls_s = "os_crypt=absent"
        parts.append(f"{cp_name}({'; '.join((*store_parts, ls_s))})")
    return " | ".join(parts)


def probe_keychain_status() -> dict[str, Any]:
    if sys.platform != "darwin":
        return {"supported": False, "platform": sys.platform}
    try:
        sec = ctypes.CDLL("/System/Library/Frameworks/Security.framework/Security")
        get_status = sec.SecKeychainGetStatus
        get_status.argtypes = [ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint32)]
        get_status.restype = ctypes.c_int32
        status = ctypes.c_uint32(0)
        rc = int(get_status(None, ctypes.byref(status)))
        return {
            "supported": True,
            "statusRc": rc,
            "unlocked": rc == 0 and bool(status.value & 1),
        }
    except Exception as exc:
        return {"supported": True, "error": f"{type(exc).__name__}: {exc}"}


def _is_keychain_unlocked(keychain_info: dict[str, Any]) -> bool:
    if not isinstance(keychain_info, dict):
        return False
    rc = keychain_info.get("statusRc")
    unlocked = keychain_info.get("unlocked")
    return type(rc) is int and rc == 0 and unlocked is True


def resolve_keychain_mode(requested_mode: str, keychain_info: dict[str, Any]) -> str:
    if requested_mode in ("real", "mock"):
        return requested_mode
    if requested_mode != "auto":
        raise ValueError(f"unsupported keychain mode: {requested_mode!r}")
    return "real" if _is_keychain_unlocked(keychain_info) else "mock"


def build_chromium_launch_args(app_path: Path, profile: Path, *, use_mock_keychain: bool = False) -> list[str]:
    args = [
        str(app_path / "Contents" / "MacOS" / "Chromium"),
        f"--user-data-dir={profile}",
        "--no-first-run",
        "--zan-no-onboarding",
        "--no-default-browser-check",
    ]
    if use_mock_keychain:
        args.append("--use-mock-keychain")
    args.extend(["--remote-debugging-port=0", "--window-size=1280,800", "about:blank"])
    return args


def _is_empty_crash_dumps(snapshot: dict[str, Any]) -> bool:
    dumps = snapshot.get("crashDumps")
    return isinstance(dumps, list) and len(dumps) == 0


def compare_persistence_snapshots(baseline: dict[str, Any], actual: dict[str, Any]) -> dict[str, Any]:
    mismatches: list[str] = []
    for k in PERSISTENCE_VALUE_FIELDS:
        want, got = baseline.get(k), actual.get(k)
        if not want or not got or want != got:
            status = "missing" if not got else ("missing_baseline" if not want else "mismatch")
            mismatches.append(f"{k}: {status}")
    for f in PERSISTENCE_BOOL_FIELDS:
        if actual.get(f) is not True:
            mismatches.append(f"{f}: expected True")
    if not _is_empty_crash_dumps(actual):
        mismatches.append(f"crashDumps: expected empty list [], got {actual.get('crashDumps')!r}")
    return {
        "ok": not mismatches,
        "mismatches": mismatches,
        "verifiedFields": list(PERSISTENCE_VERIFIED_FIELDS) if not mismatches else [],
    }


def _ps_output(fmt: str) -> str:
    res = subprocess.run(["/bin/ps", "-axo", fmt], capture_output=True, text=True, timeout=15)
    _req(res.returncode == 0, f"ps -axo {fmt} failed rc={res.returncode}: {res.stderr}")
    return res.stdout


def _ps_pid_field(pid: int, fmt: str) -> str:
    if pid <= 0:
        return ""
    res = subprocess.run(["/bin/ps", "-p", str(pid), "-o", fmt], capture_output=True, text=True, timeout=10)
    return res.stdout.strip() if res.returncode == 0 else ""


def _pid_in_bundle(pid: int, app_path: Path) -> bool:
    comm = _ps_pid_field(pid, "comm=")
    return bool(comm) and _is_inside_root(comm, str(app_path))


def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    try:
        os.kill(pid, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True


def _wait_pid_exit(pid: int, timeout_s: float) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if not _pid_alive(pid):
            return True
        time.sleep(0.15)
    return not _pid_alive(pid)


def _terminate_bundle_pid(pid: int, app_path: Path, *, timeout_s: float = 10.0, allow_sigkill: bool = True) -> bool:
    if pid <= 0 or not _pid_in_bundle(pid, app_path):
        return True
    try:
        os.kill(pid, signal.SIGTERM)
    except ProcessLookupError:
        return True
    if _wait_pid_exit(pid, timeout_s):
        return True
    if not allow_sigkill or not _pid_in_bundle(pid, app_path):
        return False
    try:
        os.kill(pid, signal.SIGKILL)
    except ProcessLookupError:
        return True
    return _wait_pid_exit(pid, 5.0)


def _wait_no_bundle_pids(app_path: Path, timeout_s: float = 12.0) -> list[int]:
    deadline, rem = time.monotonic() + timeout_s, []
    while time.monotonic() < deadline:
        if not (rem := find_bundle_pids(_ps_output("pid=,comm="), app_path)):
            return []
        time.sleep(0.2)
    return rem


def is_spctl_accepted(app_path: Path, spctl_out: str) -> bool:
    accepted_targets = {
        f"{str(app_path).rstrip('/')}: accepted".lower(),
        f"{str(app_path.resolve()).rstrip('/')}: accepted".lower(),
        f"{app_path.name}: accepted".lower(),
    }
    has_accepted = False
    for raw in spctl_out.splitlines():
        line = raw.strip().lower()
        if not line:
            continue
        if any(tok in line for tok in (": rejected", ": not accepted", ": unaccepted")):
            return False
        if line in accepted_targets:
            has_accepted = True
    return has_accepted


def _verify_codesign(app_path: Path) -> dict[str, Any]:
    v = subprocess.run(["/usr/bin/codesign", "--verify", "--deep", "--strict", str(app_path)], capture_output=True, text=True, timeout=60)
    _req(v.returncode == 0, f"codesign --verify failed on {app_path}: {v.stderr.strip()}")
    d = subprocess.run(["/usr/bin/codesign", "-dvv", str(app_path)], capture_output=True, text=True, timeout=30)
    _req(d.returncode == 0, f"codesign -dvv failed on {app_path}: {d.stderr.strip()}")
    _req(has_expected_codesign_identity(f"{d.stderr}\n{d.stdout}"), f"unexpected codesign identity on {app_path}")
    sp = subprocess.run(["/usr/sbin/spctl", "-a", "-t", "exec", "-vv", str(app_path)], capture_output=True, text=True, timeout=30)
    sp_out = "\n".join(s for s in ((sp.stderr or "").strip(), (sp.stdout or "").strip()) if s)
    _req(sp.returncode == 0 and is_spctl_accepted(app_path, sp_out), f"spctl assessment failed on {app_path} rc={sp.returncode}: {sp_out}")
    return {"verified": True, "spctlRc": sp.returncode, "spctlOutput": sp_out}


def _unpack_app(archive: Path, dest_dir: Path) -> Path:
    dest_dir.mkdir(parents=True, exist_ok=True)
    res = subprocess.run(["/usr/bin/tar", "-xzf", str(archive), "-C", str(dest_dir)], capture_output=True, text=True, timeout=120)
    _req(res.returncode == 0, f"tar extract failed rc={res.returncode}: {res.stderr.strip()}")
    app = dest_dir / "Zan.app"
    _req(app.is_dir(), f"extracted archive missing {app}")
    return app.resolve()


def _launch_chromium(
    app_path: Path, profile: Path, tracked_procs: list[subprocess.Popen[Any]], *, use_mock_keychain: bool = False
) -> tuple[subprocess.Popen[bytes], CdpClient, int]:
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    (profile / "Crashpad").mkdir(parents=True, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if k not in ("ZAN_LAUNCHER_DONE", "ZAN_UPDATE_APPLIED")}
    env.update({"ZAN_DISABLE_CRASH_UPLOAD": "1", "BREAKPAD_DUMP_LOCATION": str((profile / "Crashpad").resolve())})
    args = build_chromium_launch_args(app_path, profile, use_mock_keychain=use_mock_keychain)
    proc = subprocess.Popen(args, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    tracked_procs.append(proc)
    deadline = time.monotonic() + 45.0
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"Chromium exited prematurely with rc={proc.returncode}")
        if endpoint.is_file():
            lines = [ln.strip() for ln in endpoint.read_text(encoding="utf-8").splitlines() if ln.strip()]
            if len(lines) >= 2 and lines[0].isdigit():
                try:
                    cdp = CdpClient(MinimalWebSocket.connect("127.0.0.1", int(lines[0]), lines[1], timeout=10.0))
                    return proc, cdp, cdp.browser_pid()
                except Exception:
                    pass
        time.sleep(0.2)
    raise TimeoutError(f"Timed out waiting for DevToolsActivePort in {profile}")


def _close_browser_clean(
    proc: subprocess.Popen[bytes], cdp: CdpClient, bpid: int, app_path: Path, tracked_procs: list[subprocess.Popen[Any]], *, wait_residual: bool = True
) -> tuple[int, bool]:
    try:
        cdp.call("Browser.close")
    except Exception:
        pass
    try:
        cdp.close()
    except Exception:
        pass
    sent_sigterm = False
    try:
        rc = proc.wait(timeout=8.0)
    except subprocess.TimeoutExpired:
        if bpid == proc.pid or _pid_in_bundle(bpid, app_path):
            try:
                os.kill(bpid, signal.SIGTERM)
                sent_sigterm = True
            except ProcessLookupError:
                pass
        rc = proc.wait(timeout=10.0)
    if proc in tracked_procs:
        tracked_procs.remove(proc)
    ok = is_clean_sigterm_exit(rc) if sent_sigterm else (rc == 0)
    _req(ok, f"Chromium exited abnormally after Browser.close/SIGTERM (sent_sigterm={sent_sigterm}): rc={rc}")
    if wait_residual:
        _req(not (rem := _wait_no_bundle_pids(app_path, timeout_s=10.0)), f"Residual processes remained after closing browser: {rem}")
    return rc, sent_sigterm


def _verify_web_persistence(cdp: CdpClient, server: LocalDrillServer) -> dict[str, Any]:
    rid, vurl = server.make_verify_url()
    res = cdp.navigate_and_eval(vurl, "window.__drillVerify()")
    _req(isinstance(res, dict), f"unexpected verify result: {res!r}")
    return {
        "httpCookie": _extract_cookie(server.verify_cookies.get(rid, ""), "zan_adr010_http"),
        "jsCookie": _extract_cookie(str(res.get("cookie", "")), "zan_adr010_js"),
        "localStorage": str(res.get("ls", "")),
        "indexedDb": str(res.get("idb", "")),
    }


def _seed_and_capture_baseline(
    path_label: str, app_path: Path, profile: Path, server: LocalDrillServer, bookmark_name: str,
    tracked_procs: list[subprocess.Popen[Any]], *, use_mock_keychain: bool = False,
) -> dict[str, Any]:
    seed_profile_files(profile, server.seed_url, bookmark_name)
    proc, cdp, bpid = _launch_chromium(app_path, profile, tracked_procs, use_mock_keychain=use_mock_keychain)
    cdp.navigate_and_eval(server.seed_url, "window.__drillSeed()")
    web_base = _verify_web_persistence(cdp, server)
    _close_browser_clean(proc, cdp, bpid, app_path, tracked_procs)
    baseline = {**web_base, **read_disk_persistence(profile, server.seed_url, bookmark_name, server.seed_url)}
    failed_checks = [
        name
        for name, ok in (
            ("httpCookie", baseline["httpCookie"] == server.http_cookie_val),
            ("jsCookie", baseline["jsCookie"] == server.js_cookie_val),
            ("localStorage", baseline["localStorage"] == server.ls_val),
            ("indexedDb", baseline["indexedDb"] == server.idb_val),
            ("preferencesZanSeed", baseline["preferencesZanSeed"] == DEFAULT_ZAN_PREFS),
            ("bookmarkPresent", bool(baseline["bookmarkPresent"])),
            ("historyPresent", bool(baseline["historyPresent"])),
            ("crashDumps", _is_empty_crash_dumps(baseline)),
        )
        if not ok
    ]
    _req(not failed_checks, f"{path_label}: baseline persistence failed: {failed_checks}")
    return baseline


def _verify_upgraded_persistence(
    path_label: str, app_path: Path, profile: Path, server: LocalDrillServer, bookmark_name: str,
    baseline: dict[str, Any], tracked_procs: list[subprocess.Popen[Any]],
    *, cookie_checkpoints: dict[str, Any] | None = None, use_mock_keychain: bool = False,
    on_checkpoint: Callable[[], None] | None = None,
) -> tuple[dict[str, Any], dict[str, Any], list[str]]:
    proc, cdp, bpid = _launch_chromium(app_path, profile, tracked_procs, use_mock_keychain=use_mock_keychain)
    web_after = _verify_web_persistence(cdp, server)
    _close_browser_clean(proc, cdp, bpid, app_path, tracked_procs)
    if cookie_checkpoints is not None:
        cookie_checkpoints["afterVerify"] = inspect_cookie_store(profile)
        if on_checkpoint is not None:
            on_checkpoint()
    disk_after = read_disk_persistence(profile, server.seed_url, bookmark_name, server.seed_url)
    diff = compare_persistence_snapshots(baseline, {**web_after, **disk_after})
    if not diff["ok"]:
        suffix = (
            f" | cookieCheckpoints: {format_cookie_checkpoints_summary(cookie_checkpoints)}"
            if cookie_checkpoints
            else ""
        )
        _req(False, f"{path_label}: persistence mismatch: {diff['mismatches']}{suffix}")
    return web_after, disk_after, diff["verifiedFields"]


def _run_updater_check(
    app_path: Path, profile: Path, feed_base: str, base_ver: str, target_ver: str, *, allow_full_fallback: bool
) -> dict[str, Any]:
    cmd = [
        str(app_path / "Contents" / "MacOS" / "zan-updater"), "check", "--force",
        "--user-data-dir", str(profile), "--bundle-dir", str(app_path),
        "--running-bundle-dir", str(app_path), "--base-url", feed_base,
    ]
    res = subprocess.run(cmd, capture_output=True, text=True, timeout=240)
    _req(res.returncode == 0, f"zan-updater check --force failed rc={res.returncode}: {res.stdout}\n{res.stderr}")
    status_path, pending_path = profile / "updates" / "status.json", profile / "updates" / "pending.json"
    _req(status_path.is_file() and pending_path.is_file(), f"missing status.json or pending.json in {profile / 'updates'}")
    status, pending = json.loads(status_path.read_text(encoding="utf-8")), json.loads(pending_path.read_text(encoding="utf-8"))
    st_eval = evaluate_updater_status(status, base_ver, target_ver, allow_full_fallback=allow_full_fallback)
    _req(st_eval["ok"], f"updates/status.json check failed: {st_eval['errors']} ({status})")
    pd_eval = evaluate_pending_update(pending, target_ver)
    _req(pd_eval["ok"], f"updates/pending.json check failed: {pd_eval['errors']} ({pending})")
    return {"status": status, "pending": pending, "statusEval": st_eval}


def initial_cold_launch_report() -> dict[str, Any]:
    return {
        "passed": False,
        "persistencePassed": False,
        "persistenceVerifiedFields": [],
        "cookieCheckpoints": {},
    }


def initial_relaunch_report(*, simulate_lingering_requested: bool) -> dict[str, Any]:
    return {
        "passed": False,
        "persistencePassed": False,
        "relaunchTrigger": "",
        "lingeringCrashpadRequested": bool(simulate_lingering_requested),
        "lingeringCrashpadSimulated": False,
        "lingeringCrashpadVerified": False,
        "persistenceVerifiedFields": [],
        "cookieCheckpoints": {},
    }


def _cleanup_paused_crashpads(
    paused_crashpads: list[tuple[int, Path, str]], cleanup_errs: list[str]
) -> None:
    for entry in list(paused_crashpads):
        cp, cp_root, cp_lstart = entry
        try:
            if not _pid_alive(cp):
                paused_crashpads.remove(entry)
                continue
            if not _pid_matches_crashpad_identity(cp, cp_root, cp_lstart):
                cleanup_errs.append(f"SIGCONT {cp}: crashpad identity not confirmed")
                continue
            try:
                os.kill(cp, signal.SIGCONT)
            except ProcessLookupError:
                paused_crashpads.remove(entry)
                continue
            if _wait_pid_exit(cp, 5.0):
                paused_crashpads.remove(entry)
                continue
            if _pid_matches_crashpad_identity(cp, cp_root, cp_lstart):
                if _terminate_bundle_pid(cp, cp_root, timeout_s=5.0, allow_sigkill=True):
                    paused_crashpads.remove(entry)
                else:
                    cleanup_errs.append(f"terminate paused crashpad {cp}: still alive")
            elif not _pid_alive(cp):
                paused_crashpads.remove(entry)
            else:
                cleanup_errs.append(f"terminate paused crashpad {cp}: identity not confirmed")
        except (OSError, subprocess.SubprocessError) as exc:
            cleanup_errs.append(f"SIGCONT {cp}: {exc}")


def build_report(
    *, base_version: str, target_version: str, feed_base_url: str, relaunch_updater_source: str,
    cold_launch: dict[str, Any], relaunch: dict[str, Any], preflight: dict[str, Any] | None = None,
    elapsed_sec: float = 0.0, error: str = "",
) -> dict[str, Any]:
    paths = (cold_launch, relaunch)
    passed, persisted = sum(p.get("passed") is True for p in paths), sum(p.get("persistencePassed") is True for p in paths)
    return {
        "schemaVersion": 1, "timestampUtc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "platform": sys.platform, "overallPassed": passed == 2 and persisted == 2 and not error,
        "pathsPassed": f"{passed}/2", "persistenceVerified": f"{persisted}/2",
        "baseVersion": base_version, "targetVersion": target_version, "feedBaseUrl": feed_base_url,
        "relaunchUpdaterSource": relaunch_updater_source, "preflight": preflight or {},
        "paths": {"coldLaunch": cold_launch, "relaunch": relaunch}, "elapsedSec": round(elapsed_sec, 2), "error": error,
    }


def _write_report(path: Path, report: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    payload = json.dumps(report, indent=2) + "\n"
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "w", encoding="utf-8") as f:
            f.write(payload)
            f.flush()
        os.replace(tmp_path, path)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def run_drill(args: argparse.Namespace) -> dict[str, Any]:
    _req(sys.platform == "darwin", "macOS real-package upgrade drill must run on macOS")
    t0 = time.monotonic()
    base_ver, target_ver = validate_version(args.base_version), validate_version(args.target_version)
    feed_base, out_path = validate_feed_base_url(args.feed_base_url), Path(args.report_out)
    relaunch_override = Path(args.relaunch_updater).resolve() if args.relaunch_updater else None
    if relaunch_override is not None:
        _req(relaunch_override.is_file(), f"--relaunch-updater not found: {relaunch_override}")
    relaunch_source = "override" if relaunch_override is not None else "bundle"
    relaunch_trigger = relaunch_trigger_for_updater(relaunch_override)
    simulate_lingering = bool(args.simulate_lingering_crashpad)

    with urllib.request.urlopen(urllib.request.Request(latest_feed_url(feed_base), headers={"User-Agent": "Zan-Mac-Upgrade-Drill/1.0"}), timeout=30) as resp:
        preflight = validate_live_feed_preflight(
            parse_signed_manifest(resp.read().decode("utf-8")), base_ver, target_ver, allow_full_fallback=args.allow_full_fallback
        )
    if preflight["skipReason"]:
        return skip_staged_feed(out_path, base_ver, target_ver, preflight)
    _req(preflight["ok"], f"Live feed preflight failed: {preflight['errors']}")
    keychain_info = probe_keychain_status()
    preflight["keychainInfo"] = keychain_info
    preflight["keychainModeRequested"] = args.keychain_mode
    _req(
        not (args.keychain_mode == "mock" and _is_keychain_unlocked(keychain_info)),
        "--keychain-mode=mock cannot align with zan-updater relaunch on a host with an unlocked macOS Keychain "
        "(relaunch does not pass --use-mock-keychain); use --keychain-mode=auto or real",
    )
    keychain_mode_used = resolve_keychain_mode(args.keychain_mode, keychain_info)
    preflight["keychainModeUsed"] = keychain_mode_used
    preflight["keychainAlignment"] = "real-aligned" if keychain_mode_used == "real" else "headless-mock-fallback"
    use_mock_keychain = keychain_mode_used == "mock"

    work_dir = Path(tempfile.mkdtemp(prefix="zan-mac-drill-")).resolve()
    nonce = secrets.token_hex(8)
    bookmark_name, server = f"Zan Mac Drill {nonce}", LocalDrillServer(nonce)
    tracked_procs: list[subprocess.Popen[Any]] = []
    paused_crashpads: list[tuple[int, Path, str]] = []
    tracked_apps: list[Path] = []
    cold_launch = initial_cold_launch_report()
    relaunch = initial_relaunch_report(simulate_lingering_requested=simulate_lingering)
    primary_err = ""

    def _finalize(err: str) -> dict[str, Any]:
        rep = build_report(
            base_version=base_ver, target_version=target_ver, feed_base_url=feed_base, relaunch_updater_source=relaunch_source,
            cold_launch=cold_launch, relaunch=relaunch, preflight=preflight, elapsed_sec=time.monotonic() - t0, error=err,
        )
        _write_report(out_path, rep)
        return rep

    try:
        archive = work_dir / f"Zan-{base_ver}-darwin-arm64.tar.gz"
        preflight["baseDownload"] = _download_file(mac_archive_url(feed_base, base_ver), archive)

        # ---- PATH 1: Cold-launch in-place upgrade via ZanLauncher trampoline ----
        app1, udd1 = _unpack_app(archive, work_dir / "path1"), (work_dir / "path1" / "profile").resolve()
        tracked_apps.append(app1)
        _req((v1 := read_info_plist_version(app1)) == base_ver, f"Path 1: Info.plist={v1!r}, want {base_ver!r}")
        preflight["baseCodesign"] = _verify_codesign(app1)

        baseline = _seed_and_capture_baseline(
            "Path 1", app1, udd1, server, bookmark_name, tracked_procs, use_mock_keychain=use_mock_keychain,
        )
        cold_launch["cookieCheckpoints"]["afterBaseline"] = inspect_cookie_store(udd1)

        chk1 = _run_updater_check(app1, udd1, feed_base, base_ver, target_ver, allow_full_fallback=args.allow_full_fallback)
        _, disk_after, verified_fields1 = _verify_upgraded_persistence(
            "Path 1", app1, udd1, server, bookmark_name, baseline, tracked_procs,
            cookie_checkpoints=cold_launch["cookieCheckpoints"], use_mock_keychain=use_mock_keychain,
            on_checkpoint=lambda: _finalize(""),
        )

        _req((after_ver1 := read_info_plist_version(app1)) == target_ver, f"Path 1: upgraded Info.plist={after_ver1!r}, want {target_ver!r}")
        cs1_after = _verify_codesign(app1)
        cold_launch.update({
            "passed": True, "persistencePassed": True, "layer": chk1["statusEval"]["layer"],
            "downloadedBytes": chk1["status"].get("downloadedBytes"), "fullArchiveBytes": chk1["status"].get("fullArchiveBytes"),
            "upgradedVersion": after_ver1, "codesign": cs1_after, "preferencesZanSha256": disk_after["preferencesZanSha256"],
            "persistenceVerifiedFields": verified_fields1,
        })
        _finalize("")

        # ---- PATH 2: Real Restart to Update (zan-updater relaunch) ----
        app2, udd2 = _unpack_app(archive, work_dir / "path2"), (work_dir / "path2" / "profile").resolve()
        tracked_apps.append(app2)
        _req(read_info_plist_version(app2) == base_ver, "Path 2: base Info.plist mismatch")

        # Warmup base run with full local HTTP + disk seed so cookies, storage, bookmarks, history, and Preferences.zan settle on disk.
        baseline2 = _seed_and_capture_baseline(
            "Path 2", app2, udd2, server, bookmark_name, tracked_procs, use_mock_keychain=use_mock_keychain,
        )
        relaunch["cookieCheckpoints"]["afterBaseline"] = inspect_cookie_store(udd2)
        _finalize("")

        p2, cdp2, bpid2 = _launch_chromium(app2, udd2, tracked_procs, use_mock_keychain=use_mock_keychain)
        chk2 = _run_updater_check(app2, udd2, feed_base, base_ver, target_ver, allow_full_fallback=args.allow_full_fallback)

        crashpad_pids = find_bundle_pids(_ps_output("pid=,comm="), app2, only_crashpad=True)
        _req(bool(crashpad_pids), f"Path 2: no active chrome_crashpad_handler found under {app2}")
        if simulate_lingering:
            for cp in crashpad_pids:
                cp_lstart = _ps_pid_field(cp, "lstart=")
                _req(
                    bool(cp_lstart) and _pid_matches_crashpad_identity(cp, app2, cp_lstart),
                    f"Path 2: PID {cp} failed chrome_crashpad_handler identity check under {app2} before SIGSTOP",
                )
                os.kill(cp, signal.SIGSTOP)
                paused_crashpads.append((cp, work_dir, cp_lstart))
                relaunch["lingeringCrashpadSimulated"] = True
            _req(bool(paused_crashpads), f"Path 2: failed to capture and pause chrome_crashpad_handler ({crashpad_pids})")

        relaunch["cookieCheckpoints"]["beforeRelaunch"] = inspect_cookie_store(udd2)
        _finalize("")
        relaunch_bin = relaunch_override if relaunch_override is not None else (app2 / "Contents" / "MacOS" / "zan-updater")
        relaunch_proc = subprocess.Popen(
            [str(relaunch_bin), "relaunch", "--wait-pid", str(bpid2), "--user-data-dir", str(udd2), "--target", str(app2), "--running-bundle-dir", str(app2), "--timeout", "30s"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        relaunch["relaunchTrigger"] = relaunch_trigger
        tracked_procs.append(relaunch_proc)
        time.sleep(0.3)
        _req(relaunch_proc.poll() is None, f"Path 2: relaunch helper exited before browser quit: rc={relaunch_proc.returncode}")

        close_rc, close_sent_sigterm = _close_browser_clean(p2, cdp2, bpid2, app2, tracked_procs, wait_residual=False)
        relaunch["closeBeforeRelaunch"] = {"rc": close_rc, "sentSigterm": close_sent_sigterm}
        r_out, r_err = relaunch_proc.communicate(timeout=60.0)
        if relaunch_proc in tracked_procs:
            tracked_procs.remove(relaunch_proc)
        _req(relaunch_proc.returncode == 0, f"Path 2: relaunch exited {relaunch_proc.returncode}: {r_out}\n{r_err}")

        lingering_verified = lingering_exited_naturally = False
        if simulate_lingering:
            _req(
                any(
                    verify_stopped_crashpad_state(
                        _ps_pid_field(cp, "state=,comm="),
                        cp_root,
                        expected_lstart=cp_lstart,
                        actual_lstart=_ps_pid_field(cp, "lstart="),
                    )
                    for cp, cp_root, cp_lstart in paused_crashpads
                ),
                f"Path 2: simulated lingering crashpad was not in stopped state after relaunch ({crashpad_pids})",
            )
            lingering_verified = True
            relaunch["lingeringCrashpadVerified"] = True
            natural_all = True
            for entry in list(paused_crashpads):
                cp, cp_root, cp_lstart = entry
                if not _pid_alive(cp):
                    paused_crashpads.remove(entry)
                    continue
                if not _pid_matches_crashpad_identity(cp, cp_root, cp_lstart):
                    natural_all = False
                    continue
                try:
                    os.kill(cp, signal.SIGCONT)
                except ProcessLookupError:
                    paused_crashpads.remove(entry)
                    continue
                if _wait_pid_exit(cp, 5.0):
                    paused_crashpads.remove(entry)
                    continue
                natural_all = False
                terminated = False
                if _pid_matches_crashpad_identity(cp, cp_root, cp_lstart):
                    terminated = _terminate_bundle_pid(cp, cp_root, timeout_s=5.0)
                elif not _pid_alive(cp):
                    terminated = True
                _req(terminated, f"Path 2: failed to terminate resumed lingering crashpad PID {cp}")
                paused_crashpads.remove(entry)
            lingering_exited_naturally = natural_all
            relaunch["lingeringCrashpadNaturalExit"] = lingering_exited_naturally

        diag_path = udd2 / "updates" / "last-relaunch.json"
        _req(diag_path.is_file(), f"Path 2: missing {diag_path}")
        diag = json.loads(diag_path.read_text(encoding="utf-8"))
        _req((diag_eval := evaluate_relaunch_diagnostics(diag, app2, expected_wait_pid=bpid2))["ok"],
             f"Path 2: last-relaunch.json failed: {diag_eval['errors']} ({diag})")
        _req((after_ver2 := read_info_plist_version(app2)) == target_ver, f"Path 2: upgraded Info.plist={after_ver2!r}, want {target_ver!r}")
        cs2_after = _verify_codesign(app2)

        relaunched_pids: list[int] = []
        dl_spawn = time.monotonic() + 20.0
        while time.monotonic() < dl_spawn:
            if relaunched_pids := find_relaunched_browser_pids(_ps_output("pid=,comm="), app2, udd2, old_browser_pid=bpid2):
                break
            time.sleep(0.25)
        _req(bool(relaunched_pids), f"Path 2: upgraded Chromium main process did not launch within 20s for {app2}")
        time.sleep(1.5)
        _req(any(_pid_in_bundle(rp, app2) for rp in relaunched_pids), f"Path 2: relaunched Chromium exited prematurely ({relaunched_pids})")
        for rp in relaunched_pids:
            _req(_terminate_bundle_pid(rp, app2, timeout_s=15.0, allow_sigkill=False), f"Path 2: relaunched Chromium PID {rp} did not exit cleanly on SIGTERM")
        _req(not (rem2 := _wait_no_bundle_pids(app2, timeout_s=10.0)), f"Path 2: residual processes remained: {rem2}")
        relaunch["cookieCheckpoints"]["afterRelaunchClose"] = inspect_cookie_store(udd2)
        _finalize("")

        _, disk_after2, verified_fields2 = _verify_upgraded_persistence(
            "Path 2", app2, udd2, server, bookmark_name, baseline2, tracked_procs,
            cookie_checkpoints=relaunch["cookieCheckpoints"], use_mock_keychain=use_mock_keychain,
            on_checkpoint=lambda: _finalize(""),
        )
        relaunch.update({
            "passed": True, "persistencePassed": True, "layer": chk2["statusEval"]["layer"],
            "relaunchTrigger": relaunch_trigger,
            "crashpadPidsObserved": crashpad_pids,
            "lingeringCrashpadRequested": simulate_lingering,
            "lingeringCrashpadSimulated": bool(relaunch["lingeringCrashpadSimulated"]),
            "lingeringCrashpadVerified": lingering_verified, "lingeringCrashpadNaturalExit": lingering_exited_naturally,
            "lastRelaunch": diag, "upgradedVersion": after_ver2, "codesign": cs2_after,
            "relaunchedBrowserPids": relaunched_pids, "preferencesZanSha256": disk_after2["preferencesZanSha256"],
            "persistenceVerifiedFields": verified_fields2,
        })
        return _finalize("")
    except Exception as exc:
        primary_err = f"{type(exc).__name__}: {exc}"
        exc._report_written = True  # type: ignore[attr-defined]
        try:
            _finalize(primary_err)
        except OSError:
            pass
        raise
    finally:
        cleanup_errs: list[str] = []
        _cleanup_paused_crashpads(paused_crashpads, cleanup_errs)
        skipped_pids = {cp for cp, _, _ in paused_crashpads}
        for proc in list(tracked_procs):
            try:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5.0)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=5.0)
            except (OSError, subprocess.SubprocessError) as exc:
                cleanup_errs.append(f"reap proc {proc.pid}: {exc}")
        for root in (*tracked_apps, work_dir):
            try:
                for pid in find_bundle_pids(_ps_output("pid=,comm="), root):
                    if pid in skipped_pids:
                        continue
                    try:
                        if not _terminate_bundle_pid(pid, root, timeout_s=5.0, allow_sigkill=True):
                            cleanup_errs.append(f"residual pid {pid} in {root}")
                    except (OSError, subprocess.SubprocessError) as exc:
                        cleanup_errs.append(f"terminate pid {pid} in {root}: {exc}")
            except Exception as exc:
                cleanup_errs.append(f"cleanup {root}: {exc}")
        try:
            server.close()
        except Exception as exc:
            cleanup_errs.append(f"server.close: {exc}")
        if not args.keep_work:
            try:
                shutil.rmtree(work_dir)
            except OSError as exc:
                cleanup_errs.append(f"rmtree {work_dir}: {exc}")
        if cleanup_errs:
            combined = "; ".join(p for p in (primary_err, f"cleanup: {'; '.join(cleanup_errs)}") if p)
            try:
                _finalize(combined)
            except OSError:
                pass
            if not primary_err:
                err = RuntimeError(f"Cleanup failed: {'; '.join(cleanup_errs)}")
                err._report_written = True  # type: ignore[attr-defined]
                raise err


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="macOS real-package in-place upgrade drill")
    for flag, default in (("--base-version", "0.5.14"), ("--target-version", "0.5.15"), ("--feed-base-url", "https://zan.bz/r"), ("--relaunch-updater", ""), ("--report-out", "mac-real-upgrade-report.json")):
        ap.add_argument(flag, default=default)
    ap.add_argument("--keychain-mode", choices=("auto", "real", "mock"), default="auto")
    ap.add_argument("--simulate-lingering-crashpad", action=argparse.BooleanOptionalAction, default=True)
    for flag in ("--allow-full-fallback", "--keep-work"):
        ap.add_argument(flag, action="store_true")
    return ap.parse_args(argv)


def skip_staged_feed(out_path: Path, base_ver: str, target_ver: str, preflight: dict[str, Any]) -> dict[str, Any]:
    rep = {"skipped": True, "skipReason": preflight["skipReason"], "overallPassed": False, "baseVersion": base_ver, "targetVersion": target_ver, "preflight": preflight}
    _write_report(out_path, rep)
    print(f"::notice title=Upgrade drill skipped::{preflight['skipReason']}: nothing was installed or checked. Run the drill again once the release is at 100% and not paused.", flush=True)
    return rep


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        rep = run_drill(args)
        return 0 if rep.get("skipped") or rep["overallPassed"] else 1
    except Exception as exc:
        if not getattr(exc, "_report_written", False):
            try:
                _write_report(Path(args.report_out), build_report(
                    base_version=args.base_version, target_version=args.target_version, feed_base_url=args.feed_base_url,
                    relaunch_updater_source="override" if args.relaunch_updater else "bundle",
                    cold_launch=initial_cold_launch_report(),
                    relaunch=initial_relaunch_report(simulate_lingering_requested=bool(args.simulate_lingering_crashpad)),
                    error=f"{type(exc).__name__}: {exc}",
                ))
            except OSError:
                pass
        raise


if __name__ == "__main__":
    sys.exit(main())
