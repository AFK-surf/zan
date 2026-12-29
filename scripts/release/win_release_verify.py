#!/usr/bin/env python3
"""Windows signed release-package verifier (pure Python 3.12 stdlib).

Stage 1: downloads & SHA-256 verifies `Zan-<version>-win32-x64.zip` from allowlisted feeds, checks
Authenticode on `chrome.exe` and `zan-sync.exe`, launches signed `chrome.exe` with a fresh profile,
holds 15s checking browser liveness & polling `zan-sync.exe` every 0.5s, and asserts zero sync activity.

Stage 2 (`--run-crash-probe`): validates & host-redacts `zan-version.json` `crashUploadUrl`, clears
crash-disabling/override env vars, hard-asserts Crashpad readiness, triggers `chrome://crash` via CDP
requiring a post-navigate `targetCrashed` event, and verifies new report upload (`kAttributeUploaded`).
"""
from __future__ import annotations

import argparse, base64, contextlib, csv, ctypes, datetime, hashlib, io, ipaddress, json, os, re, secrets, select, shutil
import socket, struct, subprocess, sys, tempfile, threading, time, urllib.parse, urllib.request, uuid, zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any, Callable

SEMVER_RE = re.compile(
    r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)"
    r"(?:-(0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*)(?:\.(0|[1-9][0-9]*|[0-9]*[A-Za-z-][0-9A-Za-z-]*))*)?$",
    re.ASCII,
)
ALLOWED_FEED_BASE_URLS = ("https://zan.bz/r", "https://zan-surf.pages.dev/r")
DEFAULT_PUBLISHER = "Open Source Developer Peng Xiao"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
WAIT_OBJECT_0, WAIT_TIMEOUT, WAIT_FAILED = 0x00000000, 0x00000102, 0xFFFFFFFF

# Chromium Crashpad `CrashReportDatabaseWin` metadata binary layout
# (third_party/crashpad/crashpad/client/crash_report_database_win.cc):
#   MetadataFileHeader (16B): uint32 magic ('CPAD'), uint32 version (1),
#                             uint32 num_records, uint32 padding
#   MetadataFileReportRecord (56B): UUID(16B) + uint32 file_path_index(4B)
#     + uint32 id_index(4B) + int64 creation_time(8B)
#     + int64 last_upload_attempt_time(8B) + int32 upload_attempts(4B)
#     + int32 state(4B) + uint8 attributes(1B) + uint8 padding[7]
#   UTF-8 NUL-terminated string table immediately following the records.
CRASHPAD_METADATA_HEADER_SIZE = 16
CRASHPAD_REPORT_RECORD_SIZE = 56
CRASHPAD_STATE_NAMES = {0: "pending", 1: "uploading", 2: "completed"}
CRASHPAD_ATTR_UPLOADED = 1 << 0
CRASHPAD_ATTR_UPLOAD_EXPLICITLY_REQUESTED = 1 << 1


def _req(cond: bool, msg: str) -> None:
    if not cond:
        raise RuntimeError(msg)


def validate_version(version: str) -> str:
    v = version.strip()
    if not SEMVER_RE.match(v):
        raise ValueError(f"invalid semver version: {version!r}")
    return v


def validate_feed_base_url(url: str) -> str:
    cleaned = url.strip().rstrip("/")
    p = urllib.parse.urlparse(cleaned)
    if p.scheme != "https" or not p.netloc or p.query or p.fragment or cleaned not in ALLOWED_FEED_BASE_URLS:
        raise ValueError(f"feed_base_url {cleaned!r} not in official allowlist {ALLOWED_FEED_BASE_URLS}")
    return cleaned


def release_asset_url(feed_base_url: str, version: str, filename: str) -> str:
    base, ver = validate_feed_base_url(feed_base_url), validate_version(version)
    if "/" in filename or "\\" in filename or filename in ("", ".", ".."):
        raise ValueError(f"invalid release asset filename: {filename!r}")
    return f"{base}/releases/{ver}/{filename}"


def parse_latest_json_version(raw_json: str) -> str:
    try:
        envelope = json.loads(raw_json.lstrip("\ufeff"))
    except ValueError as exc:
        raise ValueError(f"invalid latest.json: {exc}") from exc
    if not isinstance(envelope, dict):
        raise ValueError("latest.json must be a JSON object")
    signed = envelope.get("signed")
    if not isinstance(signed, str) or not signed.strip():
        raise ValueError("latest.json missing non-empty string 'signed' field")
    try:
        payload_bytes = base64.b64decode(signed.strip(), validate=True)
        payload = json.loads(payload_bytes.decode("utf-8"))
    except (ValueError, UnicodeDecodeError) as exc:
        raise ValueError(f"invalid base64/JSON in latest.json 'signed' field: {exc}") from exc
    if not isinstance(payload, dict):
        raise ValueError("decoded latest.json 'signed' payload must be a JSON object")
    raw_version = payload.get("version")
    if not isinstance(raw_version, str):
        raise ValueError(f"latest.json signed payload missing string 'version' field: {raw_version!r}")
    return validate_version(raw_version)


def resolve_target_version(
    version: str | None,
    feed_base_url: str,
    *,
    fetch_text: Callable[[str], str] | None = None,
) -> str:
    cleaned = (version or "").strip()
    if cleaned:
        return validate_version(cleaned)
    base = validate_feed_base_url(feed_base_url)
    loader = fetch_text or _download_text
    return parse_latest_json_version(loader(f"{base}/latest.json"))


def parse_sha256sums(raw: str) -> dict[str, str]:
    sums: dict[str, str] = {}
    for lineno, line in enumerate(raw.lstrip("\ufeff").splitlines(), start=1):
        stripped = line.strip()
        if not stripped:
            continue
        m = re.match(r"^([0-9a-fA-F]{64})\s+\*?(.+)$", stripped)
        if not m:
            raise ValueError(f"malformed SHA256SUMS.txt line {lineno}: {line!r}")
        digest, name = m.group(1).lower(), m.group(2).strip()
        if not name or "/" in name or "\\" in name:
            raise ValueError(f"invalid asset name in SHA256SUMS.txt line {lineno}: {name!r}")
        if name in sums:
            raise ValueError(f"duplicate asset in SHA256SUMS.txt: {name!r}")
        sums[name] = digest
    if not sums:
        raise ValueError("SHA256SUMS.txt is empty")
    return sums


def resolve_expected_publisher(env_value: str | None) -> str:
    cleaned = (env_value or "").strip()
    return cleaned if cleaned else DEFAULT_PUBLISHER


def parse_authenticode_result(raw_output: str, *, expected_publisher: str = DEFAULT_PUBLISHER) -> dict[str, Any]:
    lines = [ln.strip() for ln in raw_output.splitlines() if ln.strip()]
    if not lines:
        return {"ok": False, "status": "", "publisher": "", "thumbprint": "", "errors": ["empty Authenticode output"]}
    try:
        info = json.loads(lines[-1])
    except ValueError as exc:
        return {"ok": False, "status": "", "publisher": "", "thumbprint": "", "errors": [f"unparseable Authenticode JSON: {exc}"]}
    if not isinstance(info, dict):
        return {"ok": False, "status": "", "publisher": "", "thumbprint": "", "errors": ["Authenticode output is not a JSON object"]}
    status = str(info.get("status", "")).strip()
    publisher = str(info.get("publisher", "")).strip()
    thumbprint = str(info.get("thumbprint", "") or "").strip()
    want_pub = expected_publisher.strip()
    errors: list[str] = []
    if status != "Valid":
        errors.append(f"Authenticode status={status!r}, want 'Valid'")
    if not want_pub:
        errors.append("expected_publisher must be non-empty")
    elif publisher != want_pub:
        errors.append(f"Authenticode publisher={publisher!r}, want {want_pub!r}")
    return {"ok": not errors, "status": status, "publisher": publisher, "thumbprint": thumbprint, "errors": errors}


def parse_tasklist_csv(raw_output: str, target_image: str = "zan-sync.exe") -> list[int]:
    """Parse `tasklist.exe /FI "IMAGENAME eq <img.exe>" /FO CSV /NH` output into PIDs."""
    want = target_image.strip().lower()
    pids: list[int] = []
    for line in raw_output.splitlines():
        stripped = line.strip()
        if not stripped or stripped.upper().startswith("INFO:"):
            continue
        row = next(csv.reader(io.StringIO(stripped)), [])
        if len(row) >= 2 and row[0].strip().lower() == want:
            with contextlib.suppress(ValueError):
                pid = int(row[1].strip())
                if pid > 0 and pid not in pids:
                    pids.append(pid)
    return sorted(pids)


def find_sync_residue_files(profile_dir: Path) -> list[str]:
    return sorted(
        p.relative_to(profile_dir).as_posix()
        for p in profile_dir.rglob("*")
        if (p.is_file() or p.is_dir()) and ("zan-sync" in p.name.lower() or "zan_sync" in p.name.lower())
    ) if profile_dir.is_dir() else []


def run_sync_hold_window(
    *, hold_seconds: float, is_browser_alive: Callable[[], bool], poll_sync_pids: Callable[[], list[int]],
    sleep_fn: Callable[[float], None] = time.sleep, clock_fn: Callable[[], float] = time.monotonic,
) -> dict[str, Any]:
    """Observe a live browser for `hold_seconds`, checking liveness and polling `zan-sync.exe` every 0.5s."""
    observed_pids: set[int] = set()
    poll_count, browser_exited_early = 0, False
    t_hold_start = clock_fn()
    hold_deadline = t_hold_start + hold_seconds
    while True:
        if not is_browser_alive():
            browser_exited_early = True
            break
        poll_count += 1
        observed_pids.update(poll_sync_pids())
        if (remaining := hold_deadline - clock_fn()) <= 0:
            break
        sleep_fn(min(0.5, remaining))
    if not browser_exited_early and not is_browser_alive():
        browser_exited_early = True
    return {"observedSyncPids": sorted(observed_pids), "pollCount": poll_count,
            "holdSeconds": max(0.0, clock_fn() - t_hold_start), "browserExitedEarly": browser_exited_early}


def evaluate_sync_silence(
    profile_dir: Path, *, observed_sync_pids: list[int], poll_count: int,
    hold_seconds: float, browser_exited_early: bool = False,
) -> dict[str, Any]:
    sync_dir_exists = (profile_dir / "sync").exists()
    sync_files = find_sync_residue_files(profile_dir)
    pids = sorted({int(p) for p in observed_sync_pids if int(p) > 0})
    errors: list[str] = []
    if browser_exited_early:
        errors.append("browser exited prematurely during sync-silence observation window")
    if poll_count <= 0:
        errors.append(f"process poll_count={poll_count}, want > 0")
    if pids:
        errors.append(f"observed zan-sync.exe processes during default-off run: {pids}")
    if sync_dir_exists:
        errors.append("unexpected <user-data-dir>/sync directory created while sync is default-off")
    if sync_files:
        errors.append(f"unexpected *zan-sync*/*zan_sync* files created under user-data-dir: {sync_files}")
    return {
        "ok": not errors, "pollCount": poll_count, "holdSeconds": round(hold_seconds, 2),
        "browserExitedEarly": browser_exited_early, "observedSyncPids": pids,
        "syncDirExists": sync_dir_exists, "syncLogFiles": sync_files, "errors": errors,
    }


def redact_crash_upload_url(raw_url: str) -> str:
    """Validate release HTTPS minidump upload URL (aligned with version-metadata.mjs) and redact to `https://<host>`."""
    cleaned = raw_url.strip()
    if not cleaned:
        raise ValueError("crashUploadUrl is empty")
    parsed = urllib.parse.urlparse(cleaned)
    _ = parsed.port
    if parsed.scheme != "https":
        raise ValueError(f"crashUploadUrl must use https:// scheme, got {parsed.scheme!r}")
    if parsed.fragment:
        raise ValueError("crashUploadUrl must not contain a fragment")
    if parsed.username or parsed.password:
        raise ValueError("crashUploadUrl must not contain userinfo credentials")
    host = (parsed.hostname or "").strip().lower().rstrip(".")
    if not host:
        raise ValueError("crashUploadUrl is missing hostname")
    if host == "localhost" or host.endswith(".localhost") or host.endswith(".local"):
        raise ValueError(f"crashUploadUrl points to local/mock host: {host!r}")
    ip: ipaddress.IPv4Address | ipaddress.IPv6Address | None = None
    try:
        ip = ipaddress.ip_address(host)
    except ValueError:
        with contextlib.suppress(OSError):
            ip = ipaddress.IPv4Address(socket.inet_aton(host))
    if ip is not None:
        mapped = getattr(ip, "ipv4_mapped", None)
        check_ips = (ip, mapped) if mapped is not None else (ip,)
        if any(not addr.is_global or addr.is_multicast for addr in check_ips):
            raise ValueError(f"crashUploadUrl points to non-global IP: {host!r}")
    if host == "sentry.io" or host.endswith(".sentry.io"):
        if not re.match(r"^/api/\d+/minidump/?$", parsed.path):
            raise ValueError("Sentry crashUploadUrl path must match /api/<project>/minidump/")
    elif not re.search(r"/minidump/?$", parsed.path):
        raise ValueError("crashUploadUrl path must end with /minidump or /minidump/")
    sentry_key = (urllib.parse.parse_qs(parsed.query).get("sentry_key") or [""])[0].strip()
    if not sentry_key:
        raise ValueError("crashUploadUrl must include non-empty sentry_key")
    return f"https://{host}"


def validate_crash_version_meta(raw_json: str) -> dict[str, Any]:
    """Parse `zan-version.json` for crash probe without returning any secrets, tokens, or path segments."""
    try:
        data = json.loads(raw_json.lstrip("\ufeff"))
    except ValueError as exc:
        return {"ok": False, "errors": [f"invalid zan-version.json: {exc}"]}
    if not isinstance(data, dict):
        return {"ok": False, "errors": ["zan-version.json must be a JSON object"]}
    raw_url = str(data.get("crashUploadUrl") or "").strip()
    errors: list[str] = []
    redacted_url = ""
    try:
        redacted_url = redact_crash_upload_url(raw_url)
    except ValueError as exc:
        errors.append(str(exc))
    return {"ok": not errors, "version": str(data.get("version") or "").strip(), "engineVersion": str(data.get("engineVersion") or "").strip(), "crashEnvironment": str(data.get("crashEnvironment") or "").strip(), "crashUploadUrlRedacted": redacted_url, "errors": errors}


def build_crash_probe_env(base_env: dict[str, str], crashpad_dir: Path) -> dict[str, str]:
    """Strip crash-disabling and server-override env vars (case-insensitively) for real Sentry probe."""
    strip_keys = {"zan_disable_crash_upload", "chrome_headless", "chrome_crashpad_server_url"}
    env = {k: v for k, v in base_env.items() if k.lower() not in strip_keys}
    env["BREAKPAD_DUMP_LOCATION"] = str(crashpad_dir.resolve())
    return env


def _read_utf8_cstr(table: bytes, offset: int) -> str | None:
    if offset < 0 or offset >= len(table):
        return None
    end = table.find(b"\x00", offset)
    if end == -1:
        return None
    return table[offset:end].decode("utf-8", errors="replace").strip()


def parse_win_crashpad_metadata(raw: bytes) -> list[dict[str, Any]]:
    """Parse Chromium Windows Crashpad `metadata` (16B header + N*56B records + UTF-8 string table)."""
    if len(raw) < CRASHPAD_METADATA_HEADER_SIZE:
        return []
    magic, version, num_records, _pad = struct.unpack_from("<4sIII", raw, 0)
    if magic not in (b"DAPC", b"CPAD") or version != 1:
        return []
    records_end = CRASHPAD_METADATA_HEADER_SIZE + num_records * CRASHPAD_REPORT_RECORD_SIZE
    if len(raw) < records_end:
        return []
    string_table = raw[records_end:]
    records: list[dict[str, Any]] = []
    for idx in range(num_records):
        off = CRASHPAD_METADATA_HEADER_SIZE + idx * CRASHPAD_REPORT_RECORD_SIZE
        report_uuid = str(uuid.UUID(bytes_le=raw[off : off + 16]))
        fp_idx, id_idx, created, last_attempt, attempts, state, attrs = struct.unpack_from("<IIqqiiB7x", raw, off + 16)
        file_name = _read_utf8_cstr(string_table, fp_idx)
        remote_id = _read_utf8_cstr(string_table, id_idx)
        if file_name is None or remote_id is None:
            return []
        uploaded = bool(attrs & CRASHPAD_ATTR_UPLOADED)
        upload_explicit = bool(attrs & CRASHPAD_ATTR_UPLOAD_EXPLICITLY_REQUESTED)
        records.append({
            "uuid": report_uuid, "fileName": Path(file_name).name if file_name else "",
            "remoteId": remote_id, "creationTime": created, "lastUploadAttemptTime": last_attempt,
            "uploadAttempts": attempts, "state": CRASHPAD_STATE_NAMES.get(state, str(state)),
            "attributes": attrs, "uploaded": uploaded,
            "uploadExplicitlyRequested": upload_explicit, "skipped": state == 2 and not uploaded,
        })
    return records


def parse_minidump_process_id(raw: bytes) -> int | None:
    """Extract ProcessId from Windows Minidump (MDMP) MiscInfoStream (StreamType=15, flags1 & 0x1)."""
    if len(raw) < 16 or raw[:4] != b"MDMP":
        return None
    _sig, _ver, num_streams, dir_rva = struct.unpack_from("<4sIII", raw, 0)
    if dir_rva > len(raw) or num_streams > (len(raw) - dir_rva) // 12:
        return None
    for idx in range(num_streams):
        stream_type, data_size, rva = struct.unpack_from("<III", raw, dir_rva + idx * 12)
        if stream_type == 15 and data_size >= 12 and rva + 12 <= len(raw):
            size_of_info, flags1, pid = struct.unpack_from("<III", raw, rva)
            if 12 <= size_of_info <= data_size and rva + size_of_info <= len(raw) and (flags1 & 0x1) and pid > 0:
                return pid
    return None


def list_crashpad_report_ids(crashpad_dir: Path) -> set[str]:
    """Enumerate all report UUIDs currently present in Crashpad `reports/` and `metadata`."""
    reports_dir = crashpad_dir / "reports"
    ids = {p.stem for p in reports_dir.iterdir() if p.is_file() and p.suffix.lower() == ".dmp"} if reports_dir.is_dir() else set()
    if (mp := crashpad_dir / "metadata").is_file():
        with contextlib.suppress(OSError):
            ids.update(r["uuid"] for r in parse_win_crashpad_metadata(mp.read_bytes()))
    return ids


def inspect_crashpad_db(
    crashpad_dir: Path,
    *,
    baseline_report_ids: set[str] | frozenset[str] = frozenset(),
    expected_process_id: int | None = None,
    report_pid_cache: dict[str, int | None] | None = None,
) -> dict[str, Any]:
    """Inspect Windows CrashReportDatabaseWin (`reports/` + `metadata`), requiring `expected_process_id` to confirm upload."""
    reports_dir = crashpad_dir / "reports"
    reports = sorted(p.stem for p in reports_dir.iterdir() if p.is_file() and p.suffix.lower() == ".dmp") if reports_dir.is_dir() else []
    metadata_records: list[dict[str, Any]] = []
    if (mp := crashpad_dir / "metadata").is_file():
        with contextlib.suppress(OSError):
            metadata_records = parse_win_crashpad_metadata(mp.read_bytes())

    base = set(baseline_report_ids)
    pid_map: dict[str, int | None] = dict(report_pid_cache) if report_pid_cache is not None else {}
    for stem in reports:
        if stem not in base and pid_map.get(stem) is None:
            with contextlib.suppress(OSError):
                pid = parse_minidump_process_id((reports_dir / f"{stem}.dmp").read_bytes())
                pid_map[stem] = pid
                if report_pid_cache is not None and pid is not None:
                    report_pid_cache[stem] = pid

    new_meta = [{**r, "mdmpProcessId": pid_map.get(r["uuid"])} for r in metadata_records if r["uuid"] not in base]
    new_all_ids = sorted((set(reports) | {r["uuid"] for r in metadata_records}) - base)
    valid_pid = isinstance(expected_process_id, int) and not isinstance(expected_process_id, bool) and expected_process_id > 0
    matched_ids = [u for u in new_all_ids if valid_pid and pid_map.get(u) == expected_process_id]
    matched_meta = [r for r in new_meta if valid_pid and pid_map.get(r["uuid"]) == expected_process_id]
    new_uploaded_ids = sorted({r["uuid"] for r in matched_meta if r["uploaded"]})
    new_remote_ids = sorted({r["remoteId"] for r in matched_meta if r["uploaded"] and r["remoteId"]})
    skipped_count = sum(1 for r in matched_meta if r["skipped"])
    pending_count = sum(1 for r in matched_meta if not r["uploaded"] and not r["skipped"])

    return {
        "exists": crashpad_dir.is_dir(), "baselineCount": len(base), "expectedProcessId": expected_process_id,
        "reportsCount": len([u for u in reports if u not in base and valid_pid and pid_map.get(u) == expected_process_id]),
        "completedCount": len(new_uploaded_ids), "skippedCount": skipped_count, "pendingCount": pending_count,
        "totalDumps": len(matched_ids), "reportIds": matched_ids,
        "uploadedReportIds": new_uploaded_ids, "remoteReportIds": new_remote_ids,
        "metadataRecordCount": len(new_meta), "metadataRecords": new_meta,
        "uploadConfirmed": valid_pid and bool(new_uploaded_ids),
    }


def evaluate_crash_probe(
    *, version_meta: dict[str, Any], crash_triggered: bool, crashpad_state: dict[str, Any],
    wait_seconds: float, second_launch_flush_used: bool,
) -> dict[str, Any]:
    errors: list[str] = []
    if not version_meta.get("ok"):
        errors.extend(version_meta.get("errors") or ["invalid zan-version.json"])
    if not crash_triggered:
        errors.append("renderer crash (Inspector.targetCrashed / Target.targetCrashed) not observed after chrome://crash")
    if crashpad_state.get("totalDumps", 0) < 1:
        errors.append("no new Crashpad .dmp report generated after chrome://crash")
    if not crashpad_state.get("uploadConfirmed"):
        errors.append(
            f"new Crashpad report not confirmed uploaded within {wait_seconds:.1f}s "
            f"(uploaded={crashpad_state.get('completedCount', 0)}, skipped={crashpad_state.get('skippedCount', 0)}, "
            f"pending={crashpad_state.get('pendingCount', 0)}, reports={crashpad_state.get('reportsCount', 0)})"
        )
    return {
        "skipped": False, "ok": not errors,
        "versionMeta": {
            "version": version_meta.get("version", ""), "engineVersion": version_meta.get("engineVersion", ""),
            "crashEnvironment": version_meta.get("crashEnvironment", ""),
            "crashUploadUrlRedacted": version_meta.get("crashUploadUrlRedacted", ""),
        },
        "crashTriggered": crash_triggered, "waitSeconds": round(wait_seconds, 2),
        "secondLaunchFlushUsed": second_launch_flush_used, "crashpad": crashpad_state, "errors": errors,
    }


def locate_bundle_dir(extract_dir: Path) -> Path:
    if (extract_dir / "chrome.exe").is_file():
        return extract_dir
    if (extract_dir / "Zan" / "chrome.exe").is_file():
        return extract_dir / "Zan"
    candidates = [p.parent for p in extract_dir.glob("*/chrome.exe") if p.is_file()]
    if len(candidates) == 1:
        return candidates[0]
    raise RuntimeError(f"chrome.exe not found in extracted archive under {extract_dir}")


def safe_extract_zip(zip_path: Path, dest_dir: Path) -> Path:
    dest_resolved = dest_dir.resolve()
    dest_resolved.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        for info in zf.infolist():
            member = Path(info.filename)
            if member.is_absolute() or ".." in member.parts:
                raise ValueError(f"unsafe zip member path: {info.filename!r}")
            target = (dest_resolved / member).resolve()
            try:
                target.relative_to(dest_resolved)
            except ValueError as exc:
                raise ValueError(f"zip member escapes destination: {info.filename!r}") from exc
        zf.extractall(dest_resolved)
    return locate_bundle_dir(dest_resolved)


def build_report(
    *, version: str, feed_base_url: str, run_crash_probe: bool,
    package_info: dict[str, Any] | None = None, authenticode_info: dict[str, Any] | None = None,
    sync_silence: dict[str, Any] | None = None, crash_probe: dict[str, Any] | None = None, error: str = "",
) -> dict[str, Any]:
    pkg, auth = package_info or {}, authenticode_info or {}
    sync = sync_silence or {"ok": False}
    crash = crash_probe if crash_probe is not None else ({"skipped": True} if not run_crash_probe else {"skipped": False, "ok": False})
    auth_ok = bool(auth) and all(isinstance(v, dict) and v.get("ok") is True for v in auth.values())
    crash_ok = True if not run_crash_probe else (crash.get("ok") is True)
    overall = bool(pkg.get("sha256Matched")) and auth_ok and (sync.get("ok") is True) and crash_ok and not error
    return {
        "schemaVersion": 1, "timestampUtc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "platform": sys.platform, "version": version, "feedBaseUrl": feed_base_url, "runCrashProbe": run_crash_probe,
        "overallPassed": overall, "package": pkg, "authenticode": auth, "syncSilence": sync, "crashProbe": crash, "error": error,
    }


def _write_report(out_path: Path, report: dict[str, Any]) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, indent=2), encoding="utf-8")


# ---- Minimal stdlib WebSocket + CDP client ----

def encode_ws_client_frame(payload: bytes, *, opcode: int = 0x1, mask_key: bytes | None = None) -> bytes:
    mask = mask_key if mask_key is not None else secrets.token_bytes(4)
    if len(mask) != 4:
        raise ValueError("WebSocket mask key must be 4 bytes")
    n, hdr = len(payload), bytearray([0x80 | (opcode & 0x0F)])
    if n < 126:
        hdr.append(0x80 | n)
    elif n < 65536:
        hdr.extend(bytes([0x80 | 126]) + struct.pack("!H", n))
    else:
        hdr.extend(bytes([0x80 | 127]) + struct.pack("!Q", n))
    return bytes(hdr) + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload))


def decode_ws_frame(read_exact: Callable[[int], bytes]) -> tuple[bool, int, bytes]:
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

    def recv_text(self, timeout: float | None = None) -> str:
        old_timeout = self._sock.gettimeout()
        if timeout is not None:
            self._sock.settimeout(max(0.05, timeout))
        try:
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
        finally:
            if timeout is not None:
                self._sock.settimeout(old_timeout)

    def try_recv_text_nowait(self, timeout: float = 0.05) -> str | None:
        if not self._buf and not select.select([self._sock], [], [], 0.0)[0]:
            return None
        return self.recv_text(timeout=timeout)

    def close(self) -> None:
        for fn in (lambda: self._sock.sendall(encode_ws_client_frame(b"", opcode=0x8)), self._sock.close):
            with contextlib.suppress(OSError):
                fn()


class CdpClient:
    def __init__(self, ws: Any):
        self.ws = ws
        self.seq = 0
        self._events: list[dict[str, Any]] = []

    def call(self, method: str, *, session_id: str | None = None, **params: Any) -> dict[str, Any]:
        self.seq += 1
        msg: dict[str, Any] = {"id": self.seq, "method": method, "params": params}
        if session_id:
            msg["sessionId"] = session_id
        self.ws.send_text(json.dumps(msg))
        while True:
            resp = json.loads(self.ws.recv_text())
            if "id" not in resp:
                self._events.append(resp)
                continue
            if resp.get("id") == self.seq:
                if "error" in resp:
                    raise RuntimeError(f"CDP {method} failed: {resp['error']}")
                return resp.get("result", {})

    def wait_for_event(self, predicate: Callable[[dict[str, Any]], bool], timeout_s: float = 15.0) -> dict[str, Any] | None:
        for idx, ev in enumerate(self._events):
            if predicate(ev):
                return self._events.pop(idx)
        deadline = time.monotonic() + timeout_s
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                raw = self.ws.recv_text(timeout=remaining)
            except (TimeoutError, socket.timeout):
                return None
            except Exception:
                return None
            msg = json.loads(raw)
            if "id" not in msg:
                if predicate(msg):
                    return msg
                self._events.append(msg)
        return None

    def browser_pid(self) -> int:
        for p in self.call("SystemInfo.getProcessInfo").get("processInfo", []):
            if str(p.get("type", "")).lower() == "browser":
                return int(p["id"])
        raise RuntimeError("browser process not found in SystemInfo.getProcessInfo")

    def resolve_session_renderer_pid(self, session_id: str, timeout_s: float = 10.0) -> int | None:
        """Resolve exact renderer OS PID for `session_id` via `blink.user_timing` `performance.mark` trace event."""
        mark = f"zan-crash-probe-{secrets.token_hex(8)}"
        self.call("Tracing.start", categories="blink.user_timing", transferMode="ReportEvents")
        try:
            res = self.call("Runtime.evaluate", session_id=session_id, expression=f"performance.mark({json.dumps(mark)}); 2", returnByValue=True)
            if res.get("result", {}).get("value") != 2:
                return None
        finally:
            with contextlib.suppress(Exception):
                self.call("Tracing.end")
        matched_pids: set[int] = set()
        done, deadline = False, time.monotonic() + timeout_s

        def _consume() -> bool:
            nonlocal done
            keep: list[dict[str, Any]] = []
            for ev in self._events:
                m = ev.get("method")
                if m == "Tracing.dataCollected":
                    for item in (ev.get("params") or {}).get("value") or []:
                        if isinstance(item, dict) and item.get("name") == mark:
                            pid = item.get("pid")
                            if isinstance(pid, int) and not isinstance(pid, bool) and pid > 0:
                                matched_pids.add(pid)
                elif m == "Tracing.tracingComplete":
                    done = True
                else:
                    keep.append(ev)
            self._events = keep
            return done

        while not _consume():
            if (rem := deadline - time.monotonic()) <= 0:
                return None
            try:
                msg = json.loads(self.ws.recv_text(timeout=rem))
            except Exception:
                return None
            if "id" not in msg:
                self._events.append(msg)
        return next(iter(matched_pids)) if len(matched_pids) == 1 else None

    def navigate_and_wait(self, url: str, timeout_s: float = 20.0) -> str:
        tid = self.call("Target.createTarget", url=url)["targetId"]
        sid = self.call("Target.attachToTarget", targetId=tid, flatten=True)["sessionId"]
        try:
            deadline = time.monotonic() + timeout_s
            while time.monotonic() < deadline:
                val = self.call("Runtime.evaluate", session_id=sid, expression="document.readyState + '|' + location.href", returnByValue=True).get("result", {}).get("value", "")
                if isinstance(val, str) and val.startswith("complete|") and url in val:
                    return val
                time.sleep(0.15)
            raise TimeoutError(f"Timed out waiting for navigation to {url}")
        finally:
            for m, kw in (("Target.detachFromTarget", {"sessionId": sid}), ("Target.closeTarget", {"targetId": tid})):
                with contextlib.suppress(Exception):
                    self.call(m, **kw)

    def drain_pending_events(self) -> None:
        try_recv = getattr(self.ws, "try_recv_text_nowait", None)
        if try_recv is None:
            return
        while (raw := try_recv()) is not None:
            if "id" not in (msg := json.loads(raw)):
                self._events.append(msg)

    def trigger_renderer_crash(
        self, target_url: str = "about:blank", timeout_s: float = 15.0, *, on_before_navigate: Callable[[], None] | None = None,
    ) -> tuple[bool, int | None]:
        """Bind exact renderer OS PID via `blink.user_timing`, verify live, and require post-navigate `targetCrashed`."""
        tid = self.call("Target.createTarget", url=target_url)["targetId"]
        sid = self.call("Target.attachToTarget", targetId=tid, flatten=True)["sessionId"]
        is_match = lambda m: (
            (m.get("method") == "Inspector.targetCrashed" and m.get("sessionId") == sid)
            or (m.get("method") == "Target.targetCrashed" and (m.get("params") or {}).get("targetId") == tid)
        )
        target_pid: int | None = None
        try:
            self.call("Inspector.enable", session_id=sid)
            self.call("Page.enable", session_id=sid)
            try:
                load_dl = time.monotonic() + timeout_s
                while True:
                    val = self.call("Runtime.evaluate", session_id=sid, expression="document.readyState + '|' + location.href", returnByValue=True).get("result", {}).get("value", "")
                    if isinstance(val, str) and val.startswith("complete|") and target_url in val:
                        break
                    if time.monotonic() >= load_dl:
                        return False, None
                    time.sleep(0.15)
                target_pid = self.resolve_session_renderer_pid(sid, timeout_s=min(10.0, timeout_s))
                if target_pid is None:
                    return False, None
                if on_before_navigate is not None:
                    on_before_navigate()
                if self.call("Runtime.evaluate", session_id=sid, expression="1+1", returnByValue=True).get("result", {}).get("value") != 2:
                    return False, target_pid
                self.drain_pending_events()
            except Exception:
                return False, target_pid
            if any(is_match(ev) for ev in self._events):
                return False, target_pid
            self._events.clear()
            self.seq += 1
            nav_id = self.seq
            try:
                self.ws.send_text(json.dumps({"id": nav_id, "method": "Page.navigate", "sessionId": sid, "params": {"url": "chrome://crash"}}))
            except Exception:
                return False, target_pid
            with contextlib.suppress(Exception):
                while True:
                    resp = json.loads(self.ws.recv_text())
                    if "id" not in resp:
                        self._events.append(resp)
                        continue
                    if resp.get("id") == nav_id:
                        break
            return self.wait_for_event(is_match, timeout_s=timeout_s) is not None, target_pid
        finally:
            with contextlib.suppress(Exception):
                self.call("Target.detachFromTarget", sessionId=sid)

    def close(self) -> None:
        self.ws.close()


class LocalTestPageServer:
    def __init__(self) -> None:
        self.hits = 0
        outer = self

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, fmt: str, *args: Any) -> None:
                return

            def do_GET(self) -> None:
                outer.hits += 1
                body = b"<!doctype html><html><head><title>Zan Windows Release Verify</title></head><body>ok</body></html>"
                self.send_response(200)
                for k, v in (("Content-Type", "text/html; charset=utf-8"), ("Cache-Control", "no-store"), ("Content-Length", str(len(body)))):
                    self.send_header(k, v)
                self.end_headers()
                self.wfile.write(body)

        self._server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.port, self.url = self._server.server_port, f"http://127.0.0.1:{self._server.server_port}/verify"
        threading.Thread(target=self._server.serve_forever, daemon=True).start()

    def close(self) -> None:
        self._server.shutdown()
        self._server.server_close()


# ---- Windows runtime helpers ----

_PS_MATCH_FLAG_PIDS = (
    "$ErrorActionPreference='Stop';$want=[IO.Path]::GetFullPath($env:ZAN_VERIFY_TARGET_PATH).TrimEnd('\\');"
    "$ef=[regex]::Escape($env:ZAN_VERIFY_FLAG);$mode=$env:ZAN_VERIFY_MODE;$pids=@();"
    "foreach($p in Get-CimInstance Win32_Process){if($p.ProcessId -eq $PID -or -not $p.CommandLine){continue};$n=[string]$p.Name;"
    "if($mode -eq 'crashpad'){if(-not(($n -ilike '*crashpad*') -or ($n -ieq 'chrome.exe' -and $p.CommandLine -match '(?:^|\\s)\"?--type=crashpad-handler\"?(?:\\s|$)'))){continue}}"
    "elseif($n -ine 'chrome.exe' -and $n -notlike '*crashpad*'){continue};"
    "if($p.CommandLine -match ('(?:^|\\s)(?:\"'+$ef+'([^\"]+)\"|'+$ef+'(?:\"([^\"]+)\"|(\\S+)))')){$raw=if($Matches[1]){$Matches[1]}elseif($Matches[2]){$Matches[2]}else{$Matches[3]};"
    "try{if([IO.Path]::GetFullPath($raw).TrimEnd('\\') -ieq $want){$pids+=[int]$p.ProcessId}}catch{}}};"
    "ConvertTo-Json -InputObject @($pids) -Compress"
)


def _read_text_tolerant(path: Path) -> str | None:
    try:
        return path.read_text(encoding="utf-8")
    except OSError:
        return None


def _download_text(url: str) -> str:
    req = urllib.request.Request(url, headers={"User-Agent": "Zan-Win-Release-Verify/1.0"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        return resp.read().decode("utf-8")


def _download_file(url: str, dest: Path) -> dict[str, Any]:
    sha, total = hashlib.sha256(), 0
    req = urllib.request.Request(url, headers={"User-Agent": "Zan-Win-Release-Verify/1.0"})
    with urllib.request.urlopen(req, timeout=240) as resp, dest.open("wb") as out:
        while chunk := resp.read(1024 * 1024):
            out.write(chunk)
            sha.update(chunk)
            total += len(chunk)
    return {"url": url, "size": total, "sha256": sha.hexdigest()}


def _win_verify_authenticode(path: Path) -> dict[str, Any]:
    pub = resolve_expected_publisher(os.environ.get("ZAN_WIN_SIGN_PUBLISHER"))
    ps = "$ErrorActionPreference='Stop';$s=Get-AuthenticodeSignature -LiteralPath $env:ZAN_SIG_FILE;$p=if($s.SignerCertificate){$s.SignerCertificate.GetNameInfo('SimpleName',$false)}else{''};$t=if($s.SignerCertificate){$s.SignerCertificate.Thumbprint}else{''};@{status=[string]$s.Status;publisher=$p;thumbprint=$t}|ConvertTo-Json -Compress"
    env = {k: v for k, v in os.environ.items() if k.lower() != "psmodulepath"} | {"ZAN_SIG_FILE": str(path)}
    res = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", ps], env=env, capture_output=True, text=True, timeout=30)
    _req(res.returncode == 0 and bool(res.stdout.strip()), f"Authenticode check failed for {path}: {res.stdout}{res.stderr}")
    parsed = parse_authenticode_result(res.stdout, expected_publisher=pub)
    _req(parsed["ok"], f"Invalid Authenticode signature on {path.name}: {parsed['errors']}")
    return parsed


def _win_poll_sync_pids() -> list[int]:
    res = subprocess.run(["tasklist.exe", "/FI", "IMAGENAME eq zan-sync.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True, timeout=15)
    _req(res.returncode == 0, f"tasklist.exe failed rc={res.returncode}: {res.stdout}{res.stderr}")
    return parse_tasklist_csv(res.stdout, "zan-sync.exe")


def _win_query_flag_pids(flag: str, target_path: Path, mode: str) -> list[int]:
    env = {**os.environ, "ZAN_VERIFY_TARGET_PATH": str(target_path.resolve()), "ZAN_VERIFY_FLAG": flag, "ZAN_VERIFY_MODE": mode}
    res = subprocess.run(["pwsh", "-NoProfile", "-Command", _PS_MATCH_FLAG_PIDS], env=env, capture_output=True, text=True, timeout=20)
    _req(res.returncode == 0 and bool(res.stdout.strip()), f"Process query ({mode}/{flag}) failed rc={res.returncode}: {res.stdout}{res.stderr}")
    parsed = json.loads(res.stdout.strip().splitlines()[-1])
    _req(isinstance(parsed, list) and all(isinstance(x, int) for x in parsed), f"Unexpected PID query JSON: {parsed!r}")
    return parsed


def _win_is_handle_alive(handle: int, *, kernel32=None) -> bool:
    k32 = kernel32 if kernel32 is not None else ctypes.windll.kernel32
    return k32.WaitForSingleObject(handle, 0) == WAIT_TIMEOUT


_PS_TERMINATE_PROFILE_PROCS = (
    "$ErrorActionPreference='Stop';"
    "$prof=[IO.Path]::GetFullPath($env:ZAN_VERIFY_PROFILE_PATH).TrimEnd('\\');"
    "$db=[IO.Path]::GetFullPath($env:ZAN_VERIFY_CRASHPAD_PATH).TrimEnd('\\');"
    "$reUdd='(?:^|\\s)(?:\"--user-data-dir=([^\"]+)\"|--user-data-dir=(?:\"([^\"]+)\"|(\\S+)))';"
    "$reDb='(?:^|\\s)(?:\"--database=([^\"]+)\"|--database=(?:\"([^\"]+)\"|(\\S+)))';"
    "foreach($p in Get-CimInstance Win32_Process){if($p.ProcessId -eq $PID -or -not $p.CommandLine){continue};$n=[string]$p.Name;"
    "$hit=$false;"
    "if(($n -ieq 'chrome.exe' -or $n -ilike '*crashpad*') -and $p.CommandLine -match $reUdd){"
    "$raw=if($Matches[1]){$Matches[1]}elseif($Matches[2]){$Matches[2]}else{$Matches[3]};"
    "try{if([IO.Path]::GetFullPath($raw).TrimEnd('\\') -ieq $prof){$hit=$true}}catch{}}"
    "if(-not $hit -and (($n -ilike '*crashpad*') -or ($n -ieq 'chrome.exe' -and $p.CommandLine -match '(?:^|\\s)\"?--type=crashpad-handler\"?(?:\\s|$)')) -and $p.CommandLine -match $reDb){"
    "$raw=if($Matches[1]){$Matches[1]}elseif($Matches[2]){$Matches[2]}else{$Matches[3]};"
    "try{if([IO.Path]::GetFullPath($raw).TrimEnd('\\') -ieq $db){$hit=$true}}catch{}}"
    "if($hit){try{Invoke-CimMethod -InputObject $p -MethodName Terminate|Out-Null}catch{}}}"
)


def _win_kill_profile_processes(profile: Path, *, session: "BrowserSession | None" = None) -> None:
    """Terminate only processes proven to belong to this run's handle or unique `--user-data-dir`/`--database`."""
    if session is not None and session.proc_handle is not None and not session.closed:
        k32 = ctypes.windll.kernel32
        with contextlib.suppress(Exception):
            if _win_is_handle_alive(session.proc_handle, kernel32=k32):
                k32.TerminateProcess(session.proc_handle, 1)
        with contextlib.suppress(Exception):
            k32.CloseHandle(session.proc_handle)
        session.proc_handle = None
        session.closed = True
    env = {**os.environ, "ZAN_VERIFY_PROFILE_PATH": str(profile.resolve()), "ZAN_VERIFY_CRASHPAD_PATH": str((profile / "Crashpad").resolve())}
    with contextlib.suppress(Exception):
        subprocess.run(["pwsh", "-NoProfile", "-Command", _PS_TERMINATE_PROFILE_PROCS], env=env, capture_output=True, text=True, timeout=20)


def _win_wait_crashpad_ready(crashpad_dir: Path, timeout_s: float = 12.0) -> list[int]:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if (pids := _win_query_flag_pids("--database=", crashpad_dir, "crashpad")) and crashpad_dir.is_dir():
            return pids
        time.sleep(0.2)
    raise RuntimeError(f"Crashpad handler not ready for {crashpad_dir} within {timeout_s}s (dir_exists={crashpad_dir.is_dir()})")


def _win_wait_crashpad_wind_down(profile: Path, timeout_s: float = 10.0) -> None:
    deadline, last = time.monotonic() + timeout_s, []
    while time.monotonic() < deadline:
        if not (last := _win_query_flag_pids("--database=", profile / "Crashpad", "crashpad")):
            return
        time.sleep(0.25)
    raise RuntimeError(f"Crashpad writers for {profile / 'Crashpad'} still running after {timeout_s}s: {last}")


def _win_open_proc(pid: int) -> int:
    h = ctypes.windll.kernel32.OpenProcess(0x0001 | 0x1000 | 0x00100000, False, pid)
    _req(bool(h), f"OpenProcess({pid}) failed: {ctypes.WinError()}")
    return int(h)


class BrowserSession:
    def __init__(self, proc: subprocess.Popen[bytes], cdp: CdpClient, pid: int, proc_handle: int):
        self.proc, self.cdp, self.pid = proc, cdp, pid
        self.proc_handle: int | None = proc_handle
        self.closed = False

    def is_alive(self) -> bool:
        return not self.closed and self.proc_handle is not None and _win_is_handle_alive(self.proc_handle)


def _launch_chrome_direct(chrome_exe: Path, profile: Path, initial_url: str, *, env: dict[str, str]) -> BrowserSession:
    profile.mkdir(parents=True, exist_ok=True)
    (profile / "Crashpad").mkdir(parents=True, exist_ok=True)
    endpoint = profile / "DevToolsActivePort"
    endpoint.unlink(missing_ok=True)
    cmd = [
        str(chrome_exe), f"--user-data-dir={profile}", "--remote-debugging-port=0", "--lang=en-US",
        "--no-first-run", "--zan-no-onboarding", "--no-default-browser-check", "--window-size=1000,640",
        "--use-angle=d3d11-warp", "--ignore-gpu-blocklist", initial_url,
    ]
    proc = subprocess.Popen(cmd, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline, last_err = time.monotonic() + 30.0, None
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            raise RuntimeError(f"chrome.exe exited prematurely with rc={proc.returncode}")
        raw = _read_text_tolerant(endpoint)
        if raw and len(lines := raw.splitlines()) >= 2 and lines[0].isdigit() and lines[1].strip():
            ws: MinimalWebSocket | None = None
            handle: int | None = None
            try:
                ws = MinimalWebSocket.connect("127.0.0.1", int(lines[0]), lines[1].strip(), timeout=10.0)
                cdp = CdpClient(ws)
                pid = cdp.browser_pid()
                handle = _win_open_proc(pid)
                return BrowserSession(proc, cdp, pid, handle)
            except Exception as exc:
                last_err = exc
                if handle is not None:
                    ctypes.windll.kernel32.CloseHandle(handle)
                if ws is not None:
                    ws.close()
        time.sleep(0.15)
    with contextlib.suppress(OSError):
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
    _win_kill_profile_processes(profile)
    raise RuntimeError(f"Failed to attach CDP to chrome.exe within 30s: {last_err}")


def _graceful_close_browser(session: BrowserSession, profile: Path, *, allow_nonzero_exit: bool = False) -> None:
    if session.closed or session.proc_handle is None:
        return
    handle = session.proc_handle
    session.proc_handle = None
    session.closed = True
    k32 = ctypes.windll.kernel32
    try:
        with contextlib.suppress(Exception):
            session.cdp.call("Browser.close")
        session.cdp.close()
        wait_rc = k32.WaitForSingleObject(handle, 20000)
        if wait_rc == WAIT_TIMEOUT:
            k32.TerminateProcess(handle, 1)
            raise RuntimeError(f"Browser PID {session.pid} did not exit cleanly within 20s")
        if wait_rc != WAIT_OBJECT_0:
            raise RuntimeError(f"WaitForSingleObject returned {wait_rc:#x} for PID {session.pid}")
        code = ctypes.c_uint32(1)
        if not allow_nonzero_exit and (not k32.GetExitCodeProcess(handle, ctypes.byref(code)) or code.value != 0):
            raise RuntimeError(f"Browser PID {session.pid} non-zero exit code: {code.value}")
    finally:
        k32.CloseHandle(handle)
        with contextlib.suppress(Exception):
            session.proc.wait(timeout=5)
    _win_wait_crashpad_wind_down(profile)


def _run_stage1_sync_silence(chrome_exe: Path, work_dir: Path, *, hold_seconds: float) -> dict[str, Any]:
    profile = work_dir / "sync-profile"
    crashpad_dir = profile / "Crashpad"
    server = LocalTestPageServer()
    session: BrowserSession | None = None
    hold_res: dict[str, Any] = {"observedSyncPids": [], "pollCount": 0, "holdSeconds": 0.0, "browserExitedEarly": False}
    try:
        env = {**os.environ, "ZAN_DISABLE_CRASH_UPLOAD": "1", "BREAKPAD_DUMP_LOCATION": str(crashpad_dir.resolve())}
        session = _launch_chrome_direct(chrome_exe, profile, server.url, env=env)
        session.cdp.navigate_and_wait(server.url, timeout_s=20.0)
        hold_res = run_sync_hold_window(hold_seconds=hold_seconds, is_browser_alive=session.is_alive, poll_sync_pids=_win_poll_sync_pids)
        if not hold_res["browserExitedEarly"]:
            _graceful_close_browser(session, profile)
            session = None
            hold_res["pollCount"] += 1
            hold_res["observedSyncPids"] = sorted(set(hold_res["observedSyncPids"]) | set(_win_poll_sync_pids()))
    finally:
        if session is not None and not session.closed:
            with contextlib.suppress(Exception):
                _graceful_close_browser(session, profile, allow_nonzero_exit=True)
        _win_kill_profile_processes(profile, session=session)
        server.close()

    result = evaluate_sync_silence(profile, observed_sync_pids=hold_res["observedSyncPids"], poll_count=hold_res["pollCount"], hold_seconds=hold_res["holdSeconds"], browser_exited_early=hold_res["browserExitedEarly"])
    result["testPageHits"] = server.hits
    return result


def _run_stage2_crash_probe(bundle_dir: Path, chrome_exe: Path, work_dir: Path, *, wait_seconds: float) -> dict[str, Any]:
    version_json_path = bundle_dir / "zan-version.json"
    _req(version_json_path.is_file(), f"missing {version_json_path}")
    version_meta = validate_crash_version_meta(version_json_path.read_text(encoding="utf-8"))
    _req(version_meta["ok"], f"zan-version.json crash config invalid: {version_meta['errors']}")
    print(f"Stage 2 crash probe using real upload host: {version_meta['crashUploadUrlRedacted']} (env={version_meta['crashEnvironment'] or 'default'})", flush=True)
    profile, crashpad_dir = work_dir / "crash-profile", work_dir / "crash-profile" / "Crashpad"
    env, server = build_crash_probe_env(dict(os.environ), crashpad_dir), LocalTestPageServer()
    session: BrowserSession | None = None
    crash_triggered, second_launch_flush_used, target_renderer_pid = False, False, None
    baseline_ids: set[str] = set()
    pid_cache: dict[str, int | None] = {}
    t0 = time.monotonic()

    try:
        session = _launch_chrome_direct(chrome_exe, profile, "about:blank", env=env)
        _win_wait_crashpad_ready(crashpad_dir, timeout_s=12.0)
        crash_triggered, target_renderer_pid = session.cdp.trigger_renderer_crash(server.url, timeout_s=15.0, on_before_navigate=lambda: baseline_ids.update(list_crashpad_report_ids(crashpad_dir)))
        deadline, flush_trigger_at = time.monotonic() + wait_seconds, time.monotonic() + min(20.0, wait_seconds * 0.5)
        while time.monotonic() < deadline and target_renderer_pid is not None:
            state = inspect_crashpad_db(crashpad_dir, baseline_report_ids=baseline_ids, expected_process_id=target_renderer_pid, report_pid_cache=pid_cache)
            if state["uploadConfirmed"]:
                break
            if not second_launch_flush_used and state["totalDumps"] >= 1 and time.monotonic() >= flush_trigger_at:
                second_launch_flush_used = True
                print("New Crashpad dump pending; performing short second launch to flush upload...", flush=True)
                _graceful_close_browser(session, profile, allow_nonzero_exit=True)
                session = _launch_chrome_direct(chrome_exe, profile, "about:blank", env=env)
            time.sleep(1.0)
        if session is not None and not session.closed:
            _graceful_close_browser(session, profile, allow_nonzero_exit=True)
            session = None
    finally:
        if session is not None and not session.closed:
            with contextlib.suppress(Exception):
                _graceful_close_browser(session, profile, allow_nonzero_exit=True)
        _win_kill_profile_processes(profile, session=session)
        server.close()

    final_state = inspect_crashpad_db(crashpad_dir, baseline_report_ids=baseline_ids, expected_process_id=target_renderer_pid, report_pid_cache=pid_cache)
    return evaluate_crash_probe(version_meta=version_meta, crash_triggered=crash_triggered, crashpad_state=final_state, wait_seconds=time.monotonic() - t0, second_launch_flush_used=second_launch_flush_used)


def run_verify(args: argparse.Namespace) -> dict[str, Any]:
    if sys.platform != "win32":
        raise RuntimeError("Windows release package verifier must run on Windows")
    feed_base = validate_feed_base_url(args.feed_base_url)
    version = resolve_target_version(args.version, feed_base)
    out_path, run_crash_probe = Path(args.report_out), bool(args.run_crash_probe)
    zip_name = f"Zan-{version}-win32-x64.zip"

    work_dir = Path(tempfile.mkdtemp(prefix="zan-win-release-verify-"))
    package_info: dict[str, Any] = {}
    authenticode_info: dict[str, Any] = {}
    sync_silence: dict[str, Any] | None = None
    crash_probe: dict[str, Any] | None = None
    primary_err = ""

    try:
        sums_url = release_asset_url(feed_base, version, "SHA256SUMS.txt")
        sums = parse_sha256sums(_download_text(sums_url))
        _req(zip_name in sums, f"{zip_name} not found in {sums_url}")
        expected_sha = sums[zip_name]

        zip_url = release_asset_url(feed_base, version, zip_name)
        zip_path = work_dir / zip_name
        dl = _download_file(zip_url, zip_path)
        sha_matched = dl["sha256"] == expected_sha
        package_info = {
            "url": zip_url, "zipName": zip_name, "size": dl["size"],
            "sha256": dl["sha256"], "expectedSha256": expected_sha, "sha256Matched": sha_matched,
        }
        _req(sha_matched, f"{zip_name} SHA-256 mismatch: got {dl['sha256']!r}, expected {expected_sha!r}")

        bundle_dir = safe_extract_zip(zip_path, work_dir / "bundle")
        chrome_exe, sync_exe = bundle_dir / "chrome.exe", bundle_dir / "zan-sync.exe"
        _req(chrome_exe.is_file() and not chrome_exe.is_symlink(), f"missing signed chrome.exe in {bundle_dir}")
        _req(sync_exe.is_file() and not sync_exe.is_symlink(), f"missing signed zan-sync.exe in {bundle_dir}")

        authenticode_info = {
            "chromeExe": _win_verify_authenticode(chrome_exe),
            "zanSyncExe": _win_verify_authenticode(sync_exe),
        }

        sync_silence = _run_stage1_sync_silence(chrome_exe, work_dir, hold_seconds=float(args.sync_hold_seconds))
        _req(sync_silence["ok"], f"Stage 1 (sync default-off silence) failed: {sync_silence['errors']}")

        if run_crash_probe:
            crash_probe = _run_stage2_crash_probe(bundle_dir, chrome_exe, work_dir, wait_seconds=float(args.crash_wait_seconds))
            _req(crash_probe["ok"], f"Stage 2 (real Sentry crash probe) failed: {crash_probe['errors']}")
    except Exception as exc:
        primary_err = f"{type(exc).__name__}: {exc}"
        raise
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)
        report = build_report(version=version, feed_base_url=feed_base, run_crash_probe=run_crash_probe, package_info=package_info, authenticode_info=authenticode_info, sync_silence=sync_silence, crash_probe=crash_probe, error=primary_err)
        _write_report(out_path, report)
        print(f"Wrote Windows release verify report to {out_path} (overallPassed={report['overallPassed']})", flush=True)

    return report


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description="Windows signed release-package verifier (sync silence + optional Sentry crash probe)")
    for k, d in (("--version", ""), ("--feed-base-url", "https://zan.bz/r"), ("--report-out", "win-release-verify-report.json")):
        ap.add_argument(k, default=d)
    ap.add_argument("--run-crash-probe", action="store_true")
    ap.add_argument("--sync-hold-seconds", type=float, default=15.0)
    ap.add_argument("--crash-wait-seconds", type=float, default=45.0)
    return ap.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    try:
        args = parse_args(argv)
        rep = run_verify(args)
        return 0 if rep["overallPassed"] else 1
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr, flush=True)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
