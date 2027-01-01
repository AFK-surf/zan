#!/usr/bin/env python3
"""Real-browser two-device five-scope sync E2E verifier for Zan (v0.6.7).

Exercises genuine Chromium / Zan.app (macOS & Windows) sync end-to-end against
the reused loopback OAuth2 + Google Drive v3 mock server from
`pin_sync_two_profiles.py` (never fabricates `outbox.json`):

  Stage 0: Helper provenance preflight (same-dir `zan-sync` / `zan-sync.exe`
           exists, executable, and matches `--zan-sync-bin` SHA-256 if given).
  Stage 1: Default-OFF dual-spelling silence check (fresh UserDataDir, 0 sync
           flags, 10-15s live hold, 0 `zan-sync` child processes, no `sync/`
           dir, 0 `*zan-sync*` / `*zan_sync*` files or dirs, 0 `.dmp` crashes).
  Stage 2: Same-account (`alice@example.com`) two-device (`devA` / `devB`)
           bidirectional sync across all 5 scopes + restart non-resurrection:
             - Default-scope gate: `extensions` OFF -> no
               `Default/zan_sync_extensions_state.json` and no Drive upload.
             - Scope 1 (Open Tabs): bidirectional A->B (`/sync-tab-a1`) & B->A
               (`/sync-tab-b1`) verified in both `inbox.json` and real browser
               `Library -> Other Devices` UI view.
             - Scope 2 (Spaces / Pinned Tabs): `/sync-pin-a1` pin -> B receives
               -> B unpins -> A syncs + restarts -> no resurrection.
             - Scope 3 (History): bidirectional A->B (`/sync-hist-a1`,
               `/sync-hist-a2`) & B->A (`/sync-hist-b1`) in real Chromium
               `History` SQLite -> A deletes `/sync-hist-a1` -> B syncs +
               restarts -> deleted URL does not resurrect, kept URL survives.
             - Scope 4 (Bookmarks): `SyncBM-A1` (`/sync-bm-a1`) via real
               `BookmarkModel` (`chrome://bookmarks/`) -> B `Default/Bookmarks`
               -> B renames & deletes -> A syncs + restarts -> no resurrection.
             - Scope 5 (Extensions, explicit opt-in): enable `syncPrefs.extensions`
               on A & B across clean restarts (#1812 removed per-scope UI toggles
               while keeping backend `syncPrefs.extensions`) -> inject non-empty
               Web Store extension manifest (valid CRX IDs per `schema.pion`) ->
               Device B consumes non-empty manifest into both `inbox.json` and
               `Default/zan_sync_extensions_state.json` (plus restart re-export)
               -> disable `syncPrefs.extensions` freezes uploads.
               (Transparently marks real Chrome Web Store CRX downloads out of
               scope for loopback runs.)
  Stage 3: Cross-account restart isolation with offline pending delete: Device A
           (while offline/unsynced) deletes `/sync-hist-a2`, verifies persisted
           `pending_deletes` on disk, signs out `alice@example.com`, restarts,
           signs in `bob@example.com`, syncs -> zero Alice sync-state leaks
           (history incl. offline pending delete + bookmarks guid tombstone +
           device_id) in Bob's Drive files, upload history, or `inbox.json`.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import hashlib
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import shutil
import socket
from socketserver import ThreadingTCPServer
import sqlite3
import sys
import tempfile
import threading
import time
from typing import Any, Callable

REAL_BROWSER_DIR = Path(__file__).resolve().parent
if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

# Reuse existing loopback mock Google Drive/OAuth2 server and helpers from
# `pin_sync_two_profiles.py` without duplicating any mock HTTP server.
import pin_sync_two_profiles as p2p  # noqa: E402

PROFILE_ID = "Default"
PROFILE_SLUG = "default"
ALICE_EMAIL = "alice@example.com"
BOB_EMAIL = "bob@example.com"

TAB_PATH = "/sync-tab-a1"
TAB_TITLE = "Sync Tab A1"
TAB_B_PATH = "/sync-tab-b1"
TAB_B_TITLE = "Sync Tab B1"
PIN_PATH = "/sync-pin-a1"
PIN_TITLE = "Sync Pin A1"
HIST_DEL_PATH = "/sync-hist-a1"
HIST_DEL_TITLE = "Sync History A1 DeleteMe"
HIST_KEEP_PATH = "/sync-hist-a2"
HIST_KEEP_TITLE = "Sync History A2 KeepMe"
HIST_B_PATH = "/sync-hist-b1"
HIST_B_TITLE = "Sync History B1 Reverse"
BM_PATH = "/sync-bm-a1"
BM_TITLE = "SyncBM-A1"
BM_TITLE_RENAMED = "SyncBM-A1-Renamed"

EXTENSIONS_STATE_FILENAME = "zan_sync_extensions_state.json"
HISTORY_STATE_FILENAME = "zan_sync_history_state.json"

# Deterministic 32-char `[a-p]` Chrome Web Store CRX IDs (per `zan_sync_extensions_policy.h`).
EXT_LIVE_ID = "cjpalhdlnbpafiamejdnhcphjbkeiagm"
EXT_TOMBSTONE_ID = "ghbmnnjooekpmoecnnnilnnbdlolhkhi"


# ---------------------------------------------------------------------------
# Local HTML fixture server for the 5 sync scopes
# ---------------------------------------------------------------------------


@contextmanager
def five_scope_fixture_server():
    """Serve deterministic local HTML fixtures for tabs, pins, history, bookmarks."""
    pages = {
        TAB_PATH: f"<!doctype html><title>{TAB_TITLE}</title><h1>{TAB_TITLE}</h1>".encode("utf-8"),
        TAB_B_PATH: f"<!doctype html><title>{TAB_B_TITLE}</title><h1>{TAB_B_TITLE}</h1>".encode("utf-8"),
        PIN_PATH: f"<!doctype html><title>{PIN_TITLE}</title><h1>{PIN_TITLE}</h1>".encode("utf-8"),
        HIST_DEL_PATH: (
            f"<!doctype html><title>{HIST_DEL_TITLE}</title><h1>{HIST_DEL_TITLE}</h1>"
        ).encode("utf-8"),
        HIST_KEEP_PATH: (
            f"<!doctype html><title>{HIST_KEEP_TITLE}</title><h1>{HIST_KEEP_TITLE}</h1>"
        ).encode("utf-8"),
        HIST_B_PATH: (
            f"<!doctype html><title>{HIST_B_TITLE}</title><h1>{HIST_B_TITLE}</h1>"
        ).encode("utf-8"),
        BM_PATH: f"<!doctype html><title>{BM_TITLE}</title><h1>{BM_TITLE}</h1>".encode("utf-8"),
    }

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            body = pages.get(self.path)
            if body is None:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    with ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
        server.daemon_threads = True
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        base = f"http://127.0.0.1:{server.server_address[1]}"
        try:
            yield {
                "base": base,
                "tab_a1": f"{base}{TAB_PATH}",
                "tab_b1": f"{base}{TAB_B_PATH}",
                "pin_a1": f"{base}{PIN_PATH}",
                "hist_a1": f"{base}{HIST_DEL_PATH}",
                "hist_a2": f"{base}{HIST_KEEP_PATH}",
                "hist_b1": f"{base}{HIST_B_PATH}",
                "bm_a1": f"{base}{BM_PATH}",
            }
        finally:
            server.shutdown()
            thread.join()


# ---------------------------------------------------------------------------
# Stage 0: Helper provenance preflight
# ---------------------------------------------------------------------------


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def expected_helper_name(platform: str | None = None) -> str:
    plat = platform or sys.platform
    return "zan-sync.exe" if plat == "win32" else "zan-sync"


def resolve_browser_executable(exe: str | Path) -> Path:
    exe_path = Path(exe)
    if exe_path.suffix == ".app":
        import profiles as profiles_gate  # noqa: E402

        exe_path = profiles_gate.mac_executable(exe_path)
    return exe_path.resolve(strict=True)


def verify_helper_provenance(
    browser_exe: Path,
    explicit_zan_sync_bin: str | Path | None = None,
    *,
    platform: str | None = None,
) -> tuple[Path, str]:
    """Verify same-directory `zan-sync` helper exists, is executable, and matches CLI override."""
    plat = platform or sys.platform
    helper_name = expected_helper_name(plat)
    bundled_helper = browser_exe.parent / helper_name
    if not bundled_helper.is_file():
        raise AssertionError(
            f"Stage 0 failed: missing {helper_name} beside browser executable {browser_exe} "
            f"(expected {bundled_helper})"
        )
    if plat != "win32" and not os.access(bundled_helper, os.X_OK):
        raise AssertionError(
            f"Stage 0 failed: {bundled_helper} is not executable"
        )
    bundled_sha = sha256_file(bundled_helper)

    if explicit_zan_sync_bin:
        explicit_path = Path(explicit_zan_sync_bin).resolve()
        if not explicit_path.is_file():
            raise AssertionError(
                f"Stage 0 failed: --zan-sync-bin does not exist: {explicit_path}"
            )
        if plat != "win32" and not os.access(explicit_path, os.X_OK):
            raise AssertionError(
                f"Stage 0 failed: --zan-sync-bin is not executable: {explicit_path}"
            )
        explicit_sha = sha256_file(explicit_path)
        if explicit_sha != bundled_sha:
            raise AssertionError(
                f"Stage 0 failed: helper SHA-256 mismatch between browser-bundled "
                f"{bundled_helper} ({bundled_sha}) and --zan-sync-bin "
                f"{explicit_path} ({explicit_sha})"
            )

    print(
        f"[stage0] OK helper={bundled_helper} sha256={bundled_sha}",
        flush=True,
    )
    return bundled_helper, bundled_sha


# ---------------------------------------------------------------------------
# Stage 1: Default-OFF dual-spelling silence checks
# ---------------------------------------------------------------------------


def scan_sync_artifacts(user_data_dir: Path) -> dict[str, list[str]]:
    """Scan `user_data_dir` for `sync/` dir, `*zan-sync*`/`*zan_sync*` entries, and `*.dmp`."""
    sync_dir_present: list[str] = []
    dual_spelling_hits: list[str] = []
    crash_dumps: list[str] = []

    if not user_data_dir.exists():
        return {
            "sync_dir": sync_dir_present,
            "dual_spelling": dual_spelling_hits,
            "crash_dumps": crash_dumps,
        }

    sync_dir = user_data_dir / "sync"
    if sync_dir.exists():
        sync_dir_present.append("sync")

    for root, dirs, files in os.walk(user_data_dir):
        root_path = Path(root)
        for dname in dirs:
            low = dname.lower()
            if "zan-sync" in low or "zan_sync" in low:
                rel = (root_path / dname).relative_to(user_data_dir).as_posix()
                dual_spelling_hits.append(f"{rel}/")
        for fname in files:
            low = fname.lower()
            rel = (root_path / fname).relative_to(user_data_dir).as_posix()
            if "zan-sync" in low or "zan_sync" in low:
                dual_spelling_hits.append(rel)
            if low.endswith(".dmp"):
                crash_dumps.append(rel)

    return {
        "sync_dir": sorted(sync_dir_present),
        "dual_spelling": sorted(dual_spelling_hits),
        "crash_dumps": sorted(crash_dumps),
    }


def assert_default_off_silence_artifacts(
    user_data_dir: Path,
    observed_helper_pids: list[int] | None = None,
) -> None:
    """Assert zero sync processes, no `sync/` dir, zero `*zan-sync*`/`*zan_sync*`, zero `.dmp`."""
    errors: list[str] = []
    if observed_helper_pids:
        errors.append(
            f"observed zan-sync child processes during default-OFF run: {observed_helper_pids}"
        )
    scan = scan_sync_artifacts(user_data_dir)
    if scan["sync_dir"]:
        errors.append(f"unexpected <UserDataDir>/sync/ directory created: {scan['sync_dir']}")
    if scan["dual_spelling"]:
        errors.append(
            f"unexpected *zan-sync*/*zan_sync* files or dirs under UserDataDir: {scan['dual_spelling']}"
        )
    if scan["crash_dumps"]:
        errors.append(f"unexpected crash dumps (.dmp) under UserDataDir: {scan['crash_dumps']}")
    if errors:
        raise AssertionError("Stage 1 default-OFF silence failed: " + "; ".join(errors))


def _find_zan_sync_child_pids(browser_pid: int, user_data_dir: Path) -> list[int]:
    """Return PIDs of any `zan-sync` child process of `browser_pid` or referencing `user_data_dir`."""
    import psutil  # noqa: E402

    found: list[int] = []
    udd_str = str(user_data_dir.resolve())
    try:
        root = psutil.Process(browser_pid)
        children = root.children(recursive=True)
    except psutil.Error:
        children = []
    child_pids = {p.pid for p in children}

    for proc in psutil.process_iter(["pid", "name"]):
        try:
            name = (proc.info.get("name") or "").lower()
            is_sync_name = "zan-sync" in name or "zan_sync" in name
            if not is_sync_name and proc.pid not in child_pids:
                continue
            cmdline = proc.cmdline()
            cmd_joined = " ".join(cmdline)
            if is_sync_name and (proc.pid in child_pids or udd_str in cmd_joined):
                found.append(proc.pid)
        except (psutil.NoSuchProcess, psutil.AccessDenied, psutil.ZombieProcess):
            continue
    return sorted(set(found))


def run_stage1_default_off_silence(
    browser_exe: Path,
    override: Path | None,
    profiles_gate,
    hold_seconds: float = 12.0,
) -> None:
    """Launch real Zan with fresh UserDataDir and 0 sync switches; verify total silence."""
    hold_seconds = max(10.0, min(15.0, float(hold_seconds)))
    observed_pids: list[int] = []
    with profiles_gate.scratch("sync-5scope-off-") as data_dir:
        with profiles_gate.launch(
            browser_exe,
            data_dir,
            override,
            profile_id=PROFILE_ID,
            title="Sync Default OFF",
        ) as browser:
            browser.check("Stage 1 default-OFF launched")
            deadline = time.monotonic() + hold_seconds
            while time.monotonic() < deadline:
                if browser.proc.poll() is not None:
                    raise RuntimeError(
                        f"Stage 1 browser exited early with code {browser.proc.returncode}"
                    )
                pids = _find_zan_sync_child_pids(browser.proc.pid, data_dir)
                if pids:
                    observed_pids.extend(pids)
                time.sleep(0.5)
            browser.check("Stage 1 default-OFF hold complete")
        assert_default_off_silence_artifacts(data_dir, sorted(set(observed_pids)))
    print(f"[stage1] OK default-OFF silence verified ({hold_seconds:.1f}s hold)", flush=True)


# ---------------------------------------------------------------------------
# Scope verification helpers (SQLite History, Bookmarks JSON, Inbox, Drive)
# ---------------------------------------------------------------------------


def query_history_urls_from_sqlite(history_db: Path) -> dict[str, str]:
    """Copy Chromium `History` SQLite (+ WAL/SHM/journal) to a temp file and return `{url: title}`."""
    if not history_db.is_file():
        return {}
    last_err: Exception | None = None
    for attempt in range(4):
        try:
            with tempfile.TemporaryDirectory(prefix="zan-hist-copy-") as tmp:
                dst = Path(tmp) / "History"
                shutil.copy2(history_db, dst)
                for suffix in ("-wal", "-shm", "-journal"):
                    sidecar = history_db.with_name(history_db.name + suffix)
                    try:
                        shutil.copy2(sidecar, Path(tmp) / ("History" + suffix))
                    except FileNotFoundError:
                        pass
                # Open temp copy read-write so SQLite can recover a copied hot journal/WAL.
                conn = sqlite3.connect(str(dst))
                try:
                    cur = conn.execute("SELECT url, title FROM urls")
                    return {str(row[0]): str(row[1] or "") for row in cur.fetchall()}
                finally:
                    conn.close()
        except (sqlite3.Error, OSError) as exc:
            last_err = exc
            if attempt < 3:
                time.sleep(0.05)
    assert last_err is not None
    raise last_err


def assert_history_sqlite_state(
    history_db: Path,
    *,
    expected_present: tuple[str, ...] = (),
    expected_absent: tuple[str, ...] = (),
    context: str = "History SQLite",
) -> dict[str, str]:
    """Assert expected URLs are present and deleted URLs are absent in Chromium `History` DB."""
    urls = query_history_urls_from_sqlite(history_db)
    missing = [u for u in expected_present if u not in urls]
    resurrected = [u for u in expected_absent if u in urls]
    if missing or resurrected:
        raise AssertionError(
            f"{context} assertion failed: missing={missing} resurrected={resurrected} "
            f"actual_urls={sorted(urls.keys())}"
        )
    return urls


def collect_bookmarks_from_file(bookmarks_file: Path) -> list[dict[str, str]]:
    """Parse Chromium `Default/Bookmarks` JSON and return all URL bookmark entries."""
    if not bookmarks_file.is_file():
        return []
    raw = bookmarks_file.read_text(encoding="utf-8")
    if not raw.strip():
        return []
    data = json.loads(raw)
    roots = data.get("roots")
    if not isinstance(roots, dict):
        return []

    found: list[dict[str, str]] = []

    def _walk(node: Any) -> None:
        if not isinstance(node, dict):
            return
        if node.get("type") == "url":
            found.append(
                {
                    "id": str(node.get("id", "")),
                    "guid": str(node.get("guid", "")),
                    "name": str(node.get("name", "")),
                    "url": str(node.get("url", "")),
                }
            )
        children = node.get("children")
        if isinstance(children, list):
            for child in children:
                _walk(child)

    for root_node in roots.values():
        _walk(root_node)
    return found


def assert_bookmarks_file_state(
    bookmarks_file: Path,
    *,
    expected_entries: tuple[tuple[str, str], ...] = (),
    expected_absent_urls: tuple[str, ...] = (),
    context: str = "Default/Bookmarks",
) -> list[dict[str, str]]:
    """Assert `(title, url)` entries exist and deleted URLs do not exist in `Default/Bookmarks`."""
    entries = collect_bookmarks_from_file(bookmarks_file)
    by_url = {e["url"]: e["name"] for e in entries}
    missing = [
        (title, url)
        for title, url in expected_entries
        if by_url.get(url) != title
    ]
    resurrected = [url for url in expected_absent_urls if url in by_url]
    if missing or resurrected:
        raise AssertionError(
            f"{context} assertion failed: missing={missing} resurrected={resurrected} "
            f"actual={[(e['name'], e['url']) for e in entries]}"
        )
    return entries


def read_inbox_json(user_data_dir: Path, slug: str = PROFILE_SLUG) -> dict[str, Any]:
    path = user_data_dir / "sync" / "profiles" / slug / "inbox.json"
    if not path.is_file():
        return {}
    raw = path.read_text(encoding="utf-8")
    return json.loads(raw) if raw.strip() else {}


def read_status_json(user_data_dir: Path, slug: str = PROFILE_SLUG) -> dict[str, Any]:
    path = user_data_dir / "sync" / "profiles" / slug / "status.json"
    if not path.is_file():
        return {}
    raw = path.read_text(encoding="utf-8")
    return json.loads(raw) if raw.strip() else {}


def inbox_contains_other_device_tab(inbox: dict[str, Any], target_url: str) -> bool:
    devices = inbox.get("other_devices")
    if not isinstance(devices, list):
        devices = inbox.get("otherDevices")
    if not isinstance(devices, list):
        return False
    for dev in devices:
        if not isinstance(dev, dict):
            continue
        tabs = dev.get("tabs")
        if not isinstance(tabs, list):
            continue
        for tab in tabs:
            if isinstance(tab, dict) and tab.get("url") == target_url:
                return True
    return False


def find_drive_file_meta(account_files: dict[str, dict], exact_name: str) -> dict | None:
    matches = [
        meta
        for meta in account_files.values()
        if isinstance(meta, dict) and meta.get("name") == exact_name
    ]
    if len(matches) > 1:
        raise AssertionError(
            f"Duplicate Drive files for {exact_name}: {[m.get('id') for m in matches]}"
        )
    return matches[0] if matches else None


def find_drive_json_doc(account_files: dict[str, dict], exact_name: str) -> dict | None:
    meta = find_drive_file_meta(account_files, exact_name)
    if not meta:
        return None
    raw = meta.get("content", b"")
    if not raw:
        return None
    try:
        parsed = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    return parsed if isinstance(parsed, dict) else None


def drive_jsonl_contains_url(
    account_files: dict[str, dict],
    name_predicate: Callable[[str], bool],
    target_url: str,
) -> bool:
    for meta in account_files.values():
        if not isinstance(meta, dict):
            continue
        name = str(meta.get("name", ""))
        if not name_predicate(name):
            continue
        raw = meta.get("content", b"")
        if not raw:
            continue
        text = raw.decode("utf-8", errors="replace")
        for line in text.splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError:
                continue
            if isinstance(obj, dict) and obj.get("url") == target_url:
                return True
    return False


def is_valid_crx_extension_id(ext_id: Any) -> bool:
    """Validate 32-char lowercase `[a-p]` Chrome Web Store CRX extension ID."""
    return (
        isinstance(ext_id, str)
        and len(ext_id) == 32
        and all("a" <= ch <= "p" for ch in ext_id)
    )


def validate_extensions_drive_doc(
    doc: Any,
    *,
    require_non_empty: bool = True,
    required_ids: tuple[str, ...] = (),
) -> dict[str, Any]:
    """Validate `ExtensionsDoc` per `schema.pion` and `zan_sync_extensions_policy.h`."""
    if not isinstance(doc, dict):
        raise AssertionError(f"Invalid extensions doc (not a JSON object): {doc!r}")
    updated = doc.get("updated_at_ms")
    if isinstance(updated, bool) or not isinstance(updated, (int, float)) or updated < 0:
        raise AssertionError(f"Invalid extensions doc updated_at_ms: {doc!r}")
    exts = doc.get("extensions")
    if not isinstance(exts, list):
        raise AssertionError(f"Invalid extensions doc extensions field: {doc!r}")
    if require_non_empty and len(exts) == 0:
        raise AssertionError(
            f"Invalid extensions doc: expected non-empty extensions list, got empty: {doc!r}"
        )
    seen_ids: set[str] = set()
    for entry in exts:
        if not isinstance(entry, dict) or not is_valid_crx_extension_id(entry.get("id")):
            raise AssertionError(
                f"Invalid extension entry (must have 32-char [a-p] CRX id): {entry!r}"
            )
        if "updated_at_ms" in entry:
            u = entry["updated_at_ms"]
            if isinstance(u, bool) or not isinstance(u, (int, float)) or u < 0:
                raise AssertionError(f"Invalid extension entry updated_at_ms: {entry!r}")
        if "deleted_at_ms" in entry and entry["deleted_at_ms"] is not None:
            d = entry["deleted_at_ms"]
            if isinstance(d, bool) or not isinstance(d, (int, float)) or d <= 0:
                raise AssertionError(f"Invalid extension entry deleted_at_ms: {entry!r}")
        if "enabled" in entry and not isinstance(entry["enabled"], bool):
            raise AssertionError(f"Invalid extension entry enabled flag: {entry!r}")
        seen_ids.add(entry["id"])
    missing = [rid for rid in required_ids if rid not in seen_ids]
    if missing:
        raise AssertionError(
            f"Extensions doc missing required extension IDs {missing}; actual={sorted(seen_ids)}"
        )
    return doc


def upsert_drive_json_doc(
    state: p2p._LoopbackMockGoogleState,
    email: str,
    exact_name: str,
    doc: dict[str, Any],
) -> str:
    """Create or patch a JSON document in mock Drive without creating duplicate names."""
    raw = (json.dumps(doc, sort_keys=True) + "\n").encode("utf-8")
    existing = find_drive_file_meta(state.account_files(email), exact_name)
    if existing is not None:
        state.patch_file(existing["id"], raw, email)
        return str(existing["id"])
    return state.add_file(exact_name, raw, email=email)


def read_extensions_state_json(state_file: Path) -> dict[str, Any] | None:
    if not state_file.is_file():
        return None
    raw = state_file.read_text(encoding="utf-8")
    if not raw.strip():
        return None
    parsed = json.loads(raw)
    return parsed if isinstance(parsed, dict) else None


def read_history_pending_deletes(state_file: Path) -> list[str]:
    """Return pending delete URLs persisted in `Default/zan_sync_history_state.json`."""
    if not state_file.is_file():
        return []
    raw = state_file.read_text(encoding="utf-8")
    if not raw.strip():
        return []
    parsed = json.loads(raw)
    if not isinstance(parsed, dict):
        return []
    dels = parsed.get("pending_deletes")
    if not isinstance(dels, list):
        return []
    return [str(item["url"]) for item in dels if isinstance(item, dict) and item.get("url")]


def assert_history_pending_delete_persisted(
    state_file: Path,
    expected_url: str,
    *,
    context: str = "History pending_deletes",
) -> list[str]:
    pending = read_history_pending_deletes(state_file)
    if expected_url not in pending:
        raise AssertionError(
            f"{context} assertion failed: {expected_url!r} not in pending_deletes={pending}"
        )
    return pending


def assert_other_device_tab_in_inbox(
    inbox: dict[str, Any],
    target_url: str,
    *,
    context: str = "inbox.json other_devices",
) -> None:
    if not inbox_contains_other_device_tab(inbox, target_url):
        raise AssertionError(f"{context} missing tab URL {target_url!r}: {inbox}")


def assert_cross_account_inbox_isolation(
    user_data_dir: Path,
    new_email: str,
    forbidden_tokens: tuple[str, ...],
    *,
    slug: str = PROFILE_SLUG,
) -> None:
    """Assert `new_email`'s local `inbox.json` contains zero forbidden old-account tokens."""
    inbox_path = user_data_dir / "sync" / "profiles" / slug / "inbox.json"
    if not inbox_path.is_file():
        return
    raw = inbox_path.read_bytes()
    p2p._assert_payload_no_leak(new_email, "inbox.json", raw, forbidden_tokens)


def _unused_loopback_base_url() -> str:
    """Allocate and immediately close an ephemeral loopback port to simulate offline Drive."""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    return f"http://127.0.0.1:{port}"


def assert_extensions_frozen_after_disable(
    version_before: int,
    version_after: int,
    upload_count_before: int,
    upload_count_after: int,
) -> None:
    if version_after != version_before or upload_count_after != upload_count_before:
        raise AssertionError(
            f"Extensions scope continued uploading after disable: "
            f"version {version_before}->{version_after}, "
            f"uploads {upload_count_before}->{upload_count_after}"
        )


def assert_cross_account_drive_isolation(
    state: p2p._LoopbackMockGoogleState,
    new_email: str,
    forbidden_tokens: tuple[str, ...],
) -> None:
    """Assert `new_email`'s current Drive files AND upload history contain zero forbidden tokens."""
    acct_files = state.account_files(new_email)
    if not acct_files:
        raise AssertionError(
            f"Stage 3 failed: expected {new_email} to upload at least one Drive file after switch"
        )
    p2p._assert_no_cross_account_leak(new_email, acct_files, forbidden_tokens)
    for hist_email, hist_name, hist_ver, hist_raw in state.history_snapshot():
        if hist_email != new_email:
            continue
        p2p._assert_payload_no_leak(
            f"{hist_email} v{hist_ver}", hist_name, hist_raw, forbidden_tokens
        )


# ---------------------------------------------------------------------------
# Profile sync prefs & real browser interaction helpers
# ---------------------------------------------------------------------------


def write_profile_sync_prefs(
    user_data_dir: Path,
    profile_id: str,
    *,
    feature_enabled: bool = True,
    enabled: bool = True,
    tabs: bool = True,
    spaces: bool = True,
    history: bool = True,
    bookmarks: bool = True,
    extensions: bool = False,
) -> None:
    store_path = user_data_dir / "Zan" / "profiles" / f"{profile_id}.json"
    store_path.parent.mkdir(parents=True, exist_ok=True)
    data = json.loads(store_path.read_text(encoding="utf-8")) if store_path.is_file() else {}
    if not isinstance(data, dict):
        data = {}
    prefs = data.get("syncPrefs")
    if not isinstance(prefs, dict):
        prefs = {}
    prefs.update(
        {
            "featureEnabled": feature_enabled,
            "enabled": enabled,
            "tabs": tabs,
            "spaces": spaces,
            "history": history,
            "bookmarks": bookmarks,
            "extensions": extensions,
        }
    )
    data["syncPrefs"] = prefs
    store_path.write_text(json.dumps(data, indent=2), encoding="utf-8")
    # When multi-profile install-wide sync has migrated this UserDataDir,
    # mirror scope/enabled toggles into `Zan/global.json`'s `installSync`.
    global_path = user_data_dir / "Zan" / "global.json"
    if global_path.is_file():
        gdata = json.loads(global_path.read_text(encoding="utf-8"))
        if isinstance(gdata, dict) and isinstance(gdata.get("installSync"), dict):
            gdata["installSync"].update(
                {
                    "featureEnabled": feature_enabled,
                    "enabled": enabled,
                    "hasExplicitScopes": True,
                    "tabs": tabs,
                    "spaces": spaces,
                    "history": history,
                    "bookmarks": bookmarks,
                    "extensions": extensions,
                }
            )
            global_path.write_text(json.dumps(gdata, indent=2), encoding="utf-8")


def _open_url_and_wait_loaded(browser, profiles_gate, url: str, expected_title: str) -> str:
    """Open `url` in a real browser tab via CDP and wait until document + title settle."""
    target_id = browser.cdp("Target.createTarget", url=url)["targetId"]
    session = browser.cdp("Target.attachToTarget", targetId=target_id, flatten=True)["sessionId"]
    try:
        def _loaded():
            reply = browser.cdp(
                "Runtime.evaluate",
                session=session,
                returnByValue=True,
                expression="({state: document.readyState, title: document.title, href: location.href})",
            )
            val = reply.get("result", {}).get("value") or {}
            return (
                val.get("state") == "complete"
                and val.get("title") == expected_title
                and val.get("href") == url
            )

        profiles_gate.until(f"page loaded {url}", _loaded, browser.proc, seconds=30)
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)
    return target_id


def resolve_version_json_path(browser_exe: Path, is_macos: bool | None = None) -> Path:
    """Match C++ `ResolveSyncVersionFilePath(exe_dir, is_macos)` in `zan_sync_policy.h`."""
    mac = (sys.platform == "darwin") if is_macos is None else is_macos
    exe_dir = browser_exe.parent
    if mac and exe_dir.parent.name == "Contents":
        return exe_dir.parent / "Resources" / "zan-version.json"
    return exe_dir / "zan-version.json"


@contextmanager
def staged_loopback_oauth_host(browser_exe: Path):
    """Stage a temporary host copy with loopback OAuth fields in `zan-version.json`.

    Used ONLY for Stage 2/3 loopback sync runs (never Stage 1 default-OFF and never mutates
    the cached engine binary or input bundle). Exercises real `ReadSyncOAuthConfigBlocking`
    so `syncStatus.configured == true` without adding any test-only branch to C++.
    """
    existing_ver = resolve_version_json_path(browser_exe)
    if existing_ver.is_file():
        try:
            existing_data = json.loads(existing_ver.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            existing_data = {}
        if (
            isinstance(existing_data, dict)
            and str(existing_data.get("googleOAuthClientId") or "").strip()
            and str(existing_data.get("googleOAuthClientSecret") or "").strip()
        ):
            yield browser_exe
            return

    is_mac_bundle = (
        browser_exe.parent.name == "MacOS"
        and browser_exe.parent.parent.name == "Contents"
        and browser_exe.parent.parent.parent.suffix == ".app"
    )
    with tempfile.TemporaryDirectory(prefix="zan-sync-oauth-stage-") as td:
        stage_root = Path(td)
        if is_mac_bundle:
            import mac_candidate  # noqa: E402

            src_app = browser_exe.parents[2]
            dst_app = stage_root / src_app.name
            mac_candidate.copy_app(src_app, dst_app)
            staged_exe = dst_app / "Contents" / "MacOS" / browser_exe.name
            ver_path = resolve_version_json_path(staged_exe, is_macos=True)
        else:
            dst_dir = stage_root / browser_exe.parent.name
            shutil.copytree(browser_exe.parent, dst_dir, symlinks=True)
            staged_exe = dst_dir / browser_exe.name
            ver_path = resolve_version_json_path(staged_exe, is_macos=False)

        ver_data: dict[str, Any] = {}
        if ver_path.is_file():
            try:
                loaded = json.loads(ver_path.read_text(encoding="utf-8"))
                if isinstance(loaded, dict):
                    ver_data = loaded
            except (OSError, json.JSONDecodeError):
                ver_data = {}
        ver_data.setdefault("googleOAuthClientId", "loopback-test-client-id")
        ver_data.setdefault("googleOAuthClientSecret", "loopback-test-client-secret")
        ver_path.parent.mkdir(parents=True, exist_ok=True)
        ver_path.write_text(json.dumps(ver_data, indent=2) + "\n", encoding="utf-8")
        print(
            f"[stage2] staged zan-version.json path={ver_path} "
            f"has_client_id={bool(str(ver_data.get('googleOAuthClientId') or '').strip())} "
            f"has_client_secret={bool(str(ver_data.get('googleOAuthClientSecret') or '').strip())}",
            flush=True,
        )
        yield staged_exe


def _open_sync_settings_page(browser, profiles_gate) -> None:
    """Open Settings (without filtering by Profiles) and navigate to the Sync section."""
    from tabs import find_control  # noqa: E402

    def _on_sync_page() -> bool:
        # On Windows UIA maps Switch to Button, so the sidebar nav button "Sync"
        # shares the same label + control_type as the Sync page's toggle. Match
        # page-unique controls across platforms and only check ("Sync", "Switch")
        # on macOS where AXCheckBox is distinct from AXButton.
        return bool(
            find_control(browser.desktop, "Sign Out", "Button")
            or find_control(browser.desktop, "Delete…", "Button")
            or find_control(browser.desktop, "Sign in with Google", "Button")
            or (sys.platform == "darwin" and find_control(browser.desktop, "Sync", "Switch"))
        )

    if not find_control(browser.desktop, "Filter Settings", "Edit"):
        browser.open_settings()
    if find_control(browser.desktop, "Clear", "Button"):
        browser.click("Clear", control_type="Button", invoke=True)
    if _on_sync_page():
        return
    profiles_gate.until(
        "Settings Sync nav button visible",
        lambda: _on_sync_page() or bool(find_control(browser.desktop, "Sync", "Button")),
        browser.proc,
        seconds=20,
    )
    if _on_sync_page():
        return
    browser.click("Sync", control_type="Button", invoke=True)
    profiles_gate.until(
        "Settings Sync page rendered",
        _on_sync_page,
        browser.proc,
        seconds=20,
    )


def _find_sync_toggle_control(browser):
    """Return the Settings -> Sync `Sync` switch control (disambiguating nav button on Windows)."""
    from tabs import find_control  # noqa: E402

    if sys.platform == "darwin":
        matches = find_control(browser.desktop, "Sync", "Switch")
        return matches[0] if len(matches) == 1 else None
    # On Windows, Switch maps to UIA Button so the left nav "Sync" button shares
    # label + control_type with the right-pane "Sync" switch. Require the signed-in /
    # DeviceOff Sync page to be rendered AND at least two "Sync" buttons so a lone
    # left-nav "Sync" button is never mistaken for the right-pane switch.
    if not (
        find_control(browser.desktop, "Sign Out", "Button")
        or find_control(browser.desktop, "Delete…", "Button")
    ):
        return None
    matches = find_control(browser.desktop, "Sync", "Switch")
    if len(matches) < 2:
        return None
    return max(matches, key=lambda el: browser.desktop.row_point(el)[0])


def _click_sync_toggle(browser, profiles_gate) -> None:
    """Invoke the Settings -> Sync `Sync` switch through real native UI."""
    if sys.platform == "darwin":
        browser.click("Sync", control_type="Switch", invoke=True)
        return
    from win_uia import invoke_control  # noqa: E402

    def _resolve():
        ctrl = _find_sync_toggle_control(browser)
        if ctrl is None:
            raise RuntimeError("Settings -> Sync toggle not found")
        return ctrl

    initial = profiles_gate.until(
        "Settings -> Sync toggle visible",
        lambda: _find_sync_toggle_control(browser),
        browser.proc,
        seconds=20,
    )
    invoke_control(_resolve, initial=initial)


def _read_feature_enabled_strict(user_data_dir: Path) -> bool | None:
    """Return persisted `featureEnabled` (installSync when migrated, else per-profile syncPrefs)."""
    global_path = user_data_dir / "Zan" / "global.json"
    if global_path.is_file():
        try:
            gdata = json.loads(global_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            gdata = None
        if isinstance(gdata, dict):
            isync = gdata.get("installSync")
            if isinstance(isync, dict) and (
                bool(isync.get("migrated", False))
                or isinstance(isync.get("featureEnabled"), bool)
            ):
                val = isync.get("featureEnabled")
                return val if isinstance(val, bool) else None
    val = read_profile_store_prefs(user_data_dir, PROFILE_ID).get("featureEnabled")
    return val if isinstance(val, bool) else None


def _set_sync_feature_via_settings_toggle(
    browser,
    profiles_gate,
    user_data_dir: Path,
    *,
    want_enabled: bool,
) -> None:
    """Toggle the real Settings -> Sync `Sync` switch until `syncPrefs.featureEnabled` matches."""
    def _read_bool_tuple() -> tuple[bool] | None:
        val = _read_feature_enabled_strict(user_data_dir)
        return (val,) if val is not None else None

    for attempt in range(2):
        # Do not treat a transient unreadable store (e.g. Windows file lock -> `{}`) as False,
        # and reuse the observed boolean directly without a racy second read.
        (current,) = profiles_gate.until(
            "syncPrefs.featureEnabled readable before toggle",
            _read_bool_tuple,
            browser.proc,
            seconds=15,
        )
        if current is want_enabled:
            return
        _click_sync_toggle(browser, profiles_gate)
        deadline = time.monotonic() + (4.0 if attempt == 0 else 20.0)
        while time.monotonic() < deadline:
            if browser.proc.poll() is not None:
                raise RuntimeError(
                    f"Browser exited while toggling Sync switch to {want_enabled}: {browser.proc.returncode}"
                )
            if _read_feature_enabled_strict(user_data_dir) is want_enabled:
                return
            time.sleep(0.1)
    raise RuntimeError(
        f"Timed out waiting for syncPrefs.featureEnabled to become {want_enabled}"
    )


def trigger_real_sync_now(
    browser,
    profiles_gate,
    user_data_dir: Path,
    *,
    timeout_s: float = 45.0,
    auto_wait_s: float = 6.0,
    accept_in_flight: bool = True,
    expect_predicate: Callable[[], bool] | None = None,
) -> dict[str, Any]:
    """Wait for or trigger a genuine `ZanSyncCoordinator` sync via #1812 Settings -> Sync.

    PR #1812 removed the `Sync Now` button from Settings -> Sync. First check whether
    `ZanSyncCoordinator` has already auto-triggered or completed a sync after `baseline_ms`.
    When `expect_predicate` is supplied and a newly completed sync still does not satisfy
    it (e.g. a prior sync had already snapshotted `outbox.json` before the latest mutation),
    advance `baseline_ms` and wait/toggle again until the mutation is genuinely synced.
    If no automatic sync advances within `auto_wait_s`, cycle the real `Sync` switch
    (off -> on) in Settings -> Sync (refreshing `baseline_ms` immediately before cycling)
    so the coordinator re-activates the session and runs its genuine sync. Never invokes
    `zan-sync` CLI directly.
    """
    from tabs import find_control  # noqa: E402

    init_st = read_status_json(user_data_dir)
    baseline_ms = int(init_st.get("last_sync_ms", 0) or 0)

    if not accept_in_flight and init_st.get("state") == "syncing":
        profiles_gate.until(
            "prior in-flight sync settled before new mutation sync",
            lambda: read_status_json(user_data_dir).get("state") != "syncing",
            browser.proc,
            seconds=timeout_s,
        )
        baseline_ms = int(read_status_json(user_data_dir).get("last_sync_ms", 0) or 0)

    def _sync_advanced() -> dict[str, Any] | None:
        st = read_status_json(user_data_dir)
        cur_ms = int(st.get("last_sync_ms", 0) or 0)
        if st.get("state") == "synced" and cur_ms > baseline_ms:
            return st
        return None

    def _predicate_ok() -> bool:
        return expect_predicate is None or bool(expect_predicate())

    # 1. Give `ZanSyncCoordinator`'s automatic startup/dirty sync a short window to finish.
    overall_deadline = time.monotonic() + timeout_s
    auto_deadline = min(overall_deadline, time.monotonic() + auto_wait_s)
    while time.monotonic() < overall_deadline:
        if browser.proc.poll() is not None:
            raise RuntimeError(
                f"Browser exited while waiting for automatic sync: {browser.proc.returncode}"
            )
        advanced = _sync_advanced()
        if advanced is not None:
            if _predicate_ok():
                return advanced
            # A prior sync (snapshotted before our latest mutation) just finished; advance
            # baseline and give the follow-up dirty sync a short window before toggling UI.
            baseline_ms = int(advanced.get("last_sync_ms", 0) or 0)
            auto_deadline = min(overall_deadline, time.monotonic() + auto_wait_s)
            continue
        cur_state = read_status_json(user_data_dir).get("state")
        if cur_state != "syncing" and time.monotonic() >= auto_deadline:
            break
        time.sleep(0.2)

    # 2. Not yet satisfied: trigger a real coordinator sync via Settings -> Sync `Sync` switch (off -> on).
    _open_sync_settings_page(browser, profiles_gate)
    last_synced: dict[str, Any] | None = None
    try:
        for cycle in range(2):
            advanced = _sync_advanced()
            if advanced is not None:
                last_synced = advanced
                if _predicate_ok():
                    return advanced
                baseline_ms = int(advanced.get("last_sync_ms", 0) or 0)

            def _toggle_or_done():
                adv = _sync_advanced()
                if adv is not None and _predicate_ok():
                    return adv
                return _find_sync_toggle_control(browser)

            ready = profiles_gate.until(
                "Settings -> Sync toggle ready",
                _toggle_or_done,
                browser.proc,
                seconds=25,
            )
            if isinstance(ready, dict):
                return ready

            # Refresh baseline before turning OFF and again after OFF settles (before ON)
            # so no pre-toggle sync can satisfy the post-ON wait.
            baseline_ms = max(
                baseline_ms, int(read_status_json(user_data_dir).get("last_sync_ms", 0) or 0)
            )
            _set_sync_feature_via_settings_toggle(
                browser, profiles_gate, user_data_dir, want_enabled=False
            )
            # Allow the `featureEnabled=false` snapshot to settle in the UI before toggling back on.
            time.sleep(0.35)
            baseline_ms = max(
                baseline_ms, int(read_status_json(user_data_dir).get("last_sync_ms", 0) or 0)
            )
            _set_sync_feature_via_settings_toggle(
                browser, profiles_gate, user_data_dir, want_enabled=True
            )

            last_synced = profiles_gate.until(
                "ZanSyncCoordinator completed sync",
                _sync_advanced,
                browser.proc,
                seconds=timeout_s,
            )
            if _predicate_ok():
                return last_synced
            baseline_ms = int(last_synced.get("last_sync_ms", 0) or 0)
            if cycle == 0:
                time.sleep(0.2)
        if expect_predicate is not None and not _predicate_ok():
            raise RuntimeError(
                f"ZanSyncCoordinator sync completed "
                f"(state={last_synced.get('state') if last_synced else None!r}, "
                f"last_sync_ms={last_synced.get('last_sync_ms') if last_synced else None!r}, "
                f"baseline_ms={baseline_ms}) but expected post-sync predicate remained unsatisfied"
            )
        assert last_synced is not None
        return last_synced
    finally:
        if find_control(browser.desktop, "Filter Settings", "Edit"):
            profiles_gate.close_settings(browser, "Settings closed after Sync toggle")


def verify_other_devices_ui_shows_tab(
    browser,
    profiles_gate,
    expected_tab_title: str,
    *,
    timeout_s: float = 25.0,
) -> None:
    """Verify synced remote tab appears in real browser `Library -> Other Devices` UI."""
    from tabs import find_control  # noqa: E402

    opened_here = False
    if not find_control(browser.desktop, "Search Library", "Edit"):
        browser.click("Library", control_type="Button", invoke=True)
        browser.control("Search Library", control_type="Edit")
        opened_here = True
    try:
        profiles_gate.until(
            "Library -> Other Devices button visible",
            lambda: bool(find_control(browser.desktop, "Other Devices", "Button")),
            browser.proc,
            seconds=timeout_s,
        )
        browser.click("Other Devices", control_type="Button", invoke=True)
        expected_label = f"Open {expected_tab_title}"
        profiles_gate.until(
            f"Library -> Other Devices shows synced tab {expected_label!r}",
            lambda: bool(find_control(browser.desktop, expected_label, "Button")),
            browser.proc,
            seconds=timeout_s,
        )
    finally:
        if opened_here and find_control(browser.desktop, "Search Library", "Edit"):
            browser.click("Library", control_type="Button", invoke=True)
            profiles_gate.until(
                "Library closed after Other Devices check",
                lambda: not find_control(browser.desktop, "Search Library", "Edit"),
                browser.proc,
                seconds=15,
            )


def sign_out_in_settings(
    browser,
    profiles_gate,
    user_data_dir: Path,
    *,
    profile_id: str = PROFILE_ID,
    profile_slug: str = PROFILE_SLUG,
    multi_profile: bool = False,
) -> None:
    """Click genuine `Sign Out` in Settings -> Sync and wait for `signed_out`."""
    from tabs import find_control  # noqa: E402

    def _install_sync_signed_out() -> bool:
        global_path = user_data_dir / "Zan" / "global.json"
        if not global_path.is_file():
            return False
        try:
            gdata = json.loads(global_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return False
        isync = gdata.get("installSync") if isinstance(gdata, dict) else None
        if not isinstance(isync, dict):
            return False
        if bool(isync.get("enabled", True)) or not bool(isync.get("explicitlyDisabled", False)):
            return False
        inst_path = user_data_dir / "sync" / "install_state.json"
        if not inst_path.is_file():
            return False
        try:
            idata = json.loads(inst_path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return False
        return isinstance(idata, dict) and bool(idata.get("signed_out", False))

    _open_sync_settings_page(browser, profiles_gate)
    try:
        profiles_gate.until(
            "Sync idle before Sign Out",
            lambda: read_status_json(user_data_dir, slug=profile_slug).get("state") != "syncing"
            and bool(find_control(browser.desktop, "Sign Out", "Button")),
            browser.proc,
            seconds=25,
        )
        browser.click("Sign Out", control_type="Button", invoke=True)
        use_multi_profile = (
            multi_profile or (user_data_dir / "sync" / "install_state.json").is_file()
        )
        profiles_gate.until(
            "Sign Out settled to signed_out",
            lambda: read_status_json(user_data_dir, slug=profile_slug).get("state") == "signed_out"
            and (
                _install_sync_signed_out()
                if use_multi_profile
                else not bool(read_profile_store_prefs(user_data_dir, profile_id).get("enabled", True))
            ),
            browser.proc,
            seconds=25,
        )
    finally:
        if find_control(browser.desktop, "Filter Settings", "Edit"):
            profiles_gate.close_settings(browser, "Settings closed after Sign Out")


def read_profile_store_prefs(user_data_dir: Path, profile_id: str) -> dict[str, Any]:
    store = p2p.read_profile_store(user_data_dir, profile_id)
    prefs = store.get("syncPrefs")
    return prefs if isinstance(prefs, dict) else {}


def _read_json_if_exists(path: Path) -> dict[str, Any]:
    if not path.is_file():
        return {}
    try:
        parsed = json.loads(path.read_text(encoding="utf-8"))
        return parsed if isinstance(parsed, dict) else {}
    except (OSError, json.JSONDecodeError):
        return {}


def _control_enabled(ctrl) -> bool:
    if sys.platform == "darwin":
        import ApplicationServices as AX  # noqa: PLC0415

        err, val = AX.AXUIElementCopyAttributeValue(ctrl, "AXEnabled", None)
        return False if err != 0 or val is None else bool(val)
    is_en = getattr(ctrl, "is_enabled", None)
    if not callable(is_en):
        raise AssertionError(f"Control lacks is_enabled capability: {ctrl!r}")
    try:
        return bool(is_en())
    except Exception:
        return False


def _stage_account_switch_via_cli(
    helper_bin: Path,
    mock_base_url: str,
    mock_state,
    mock_mod,
    data_dir: Path,
    email: str,
) -> dict[str, Any]:
    """Stage an install-wide account switch against loopback mock Google (aligned with INV8)."""
    keyring_file = data_dir / "sync" / "loopback-keyring-install.json"
    keyring_file.parent.mkdir(parents=True, exist_ok=True)
    orig_email = mock_state.about_email
    try:
        mock_state.about_email = email
        rc, status, out, _, err, _ = mock_mod.do_login(
            str(helper_bin),
            mock_base_url,
            str(data_dir),
            str(keyring_file),
            profile=PROFILE_SLUG,
            state=mock_state,
            extra_args=["--install-dir", str(data_dir), "--stage-switch"],
        )
        if rc != 0 or status != 200:
            raise RuntimeError(
                f"mock staged login failed for {email}: rc={rc} status={status} out={out!r} err={err!r}"
            )
    finally:
        mock_state.about_email = orig_email
    for line in reversed(out.splitlines()):
        line = line.strip()
        if line.startswith("{") and line.endswith("}"):
            return json.loads(line)
    raise AssertionError(f"staged login did not emit JSON summary: out={out!r} err={err!r}")


def _wait_switch_dialog_probe_ready(browser, profiles_gate, tabs_mod, stage: str) -> None:
    """Wait until the switch confirmation dialog is open and its probe has settled."""

    def _ready() -> bool:
        if tabs_mod.find_control(browser.desktop, "Try Again", "Button"):
            raise AssertionError(f"{stage}: switch probe failed (Try Again button visible)")
        btns = tabs_mod.find_control(browser.desktop, "Combine and Sync", "Button")
        if not btns:
            return False
        if not _control_enabled(btns[0]):
            return False
        return bool(tabs_mod.find_control(browser.desktop, "Cancel", "Button"))

    profiles_gate.until(
        f"{stage}: pendingSwitch dialog visible and probe settled",
        _ready,
        browser.proc,
        seconds=35,
    )


# ---------------------------------------------------------------------------
# Real Chromium Bookmarks & History WebUI CDP operations
# ---------------------------------------------------------------------------


def _eval_in_webui_tab(browser, profiles_gate, webui_url: str, js_async_expr: str) -> Any:
    """Open a built-in Chromium WebUI page (`chrome://bookmarks/` etc.) and evaluate async JS."""
    target_id = browser.cdp("Target.createTarget", url=webui_url)["targetId"]
    session = browser.cdp("Target.attachToTarget", targetId=target_id, flatten=True)["sessionId"]
    try:
        profiles_gate.until(
            f"{webui_url} ready",
            lambda: browser.cdp(
                "Runtime.evaluate",
                session=session,
                returnByValue=True,
                expression="document.readyState === 'complete'",
            )
            .get("result", {})
            .get("value")
            is True,
            browser.proc,
            seconds=20,
        )
        reply = browser.cdp(
            "Runtime.evaluate",
            session=session,
            awaitPromise=True,
            returnByValue=True,
            expression=js_async_expr,
        )
        if "exceptionDetails" in reply:
            raise RuntimeError(
                f"CDP evaluation failed on {webui_url}: {reply['exceptionDetails']}"
            )
        return reply.get("result", {}).get("value")
    finally:
        try:
            browser.cdp("Target.detachFromTarget", sessionId=session)
        finally:
            browser.cdp("Target.closeTarget", targetId=target_id)


def cdp_bookmark_create(browser, profiles_gate, title: str, url: str) -> str:
    """Create a real bookmark via Chromium `chrome.bookmarks.create` on `chrome://bookmarks/`."""
    expr = f"""
    (async () => {{
      if (!chrome || !chrome.bookmarks) {{
        throw new Error('chrome.bookmarks API unavailable on chrome://bookmarks/');
      }}
      const node = await new Promise((resolve, reject) => {{
        chrome.bookmarks.create(
          {{ parentId: '1', title: {json.dumps(title)}, url: {json.dumps(url)} }},
          (res) => chrome.runtime.lastError ? reject(new Error(chrome.runtime.lastError.message)) : resolve(res)
        );
      }});
      return node && node.id ? String(node.id) : '';
    }})()
    """
    bm_id = _eval_in_webui_tab(browser, profiles_gate, "chrome://bookmarks/", expr)
    if not bm_id:
        raise AssertionError(f"Failed to create bookmark {title} ({url}) via BookmarkModel")
    return str(bm_id)


def cdp_bookmark_rename_by_url(browser, profiles_gate, url: str, new_title: str) -> str:
    """Rename an existing bookmark by URL via `chrome.bookmarks.search` + `update`."""
    expr = f"""
    (async () => {{
      const matches = await new Promise((resolve, reject) => {{
        chrome.bookmarks.search({{ url: {json.dumps(url)} }},
          (res) => chrome.runtime.lastError ? reject(new Error(chrome.runtime.lastError.message)) : resolve(res));
      }});
      if (!matches || !matches.length) {{
        throw new Error('Bookmark not found for rename: ' + {json.dumps(url)});
      }}
      const target = matches[0];
      await new Promise((resolve, reject) => {{
        chrome.bookmarks.update(target.id, {{ title: {json.dumps(new_title)} }},
          () => chrome.runtime.lastError ? reject(new Error(chrome.runtime.lastError.message)) : resolve(true));
      }});
      return String(target.id);
    }})()
    """
    return str(_eval_in_webui_tab(browser, profiles_gate, "chrome://bookmarks/", expr))


def cdp_bookmark_delete_by_url(browser, profiles_gate, url: str) -> int:
    """Delete all bookmarks matching `url` via `chrome.bookmarks.remove`."""
    expr = f"""
    (async () => {{
      const matches = await new Promise((resolve, reject) => {{
        chrome.bookmarks.search({{ url: {json.dumps(url)} }},
          (res) => chrome.runtime.lastError ? reject(new Error(chrome.runtime.lastError.message)) : resolve(res));
      }});
      let removed = 0;
      for (const m of (matches || [])) {{
        await new Promise((resolve, reject) => {{
          chrome.bookmarks.remove(m.id,
            () => chrome.runtime.lastError ? reject(new Error(chrome.runtime.lastError.message)) : resolve(true));
        }});
        removed += 1;
      }}
      return removed;
    }})()
    """
    count = int(_eval_in_webui_tab(browser, profiles_gate, "chrome://bookmarks/", expr) or 0)
    if count < 1:
        raise AssertionError(f"Expected >=1 bookmark deleted for {url}, got {count}")
    return count


def cdp_history_delete_url(
    browser,
    profiles_gate,
    url: str,
    *,
    history_db: Path | None = None,
) -> None:
    """Delete `url` from real Chromium `HistoryService` via `chrome://history/` Mojo handler."""
    expr = f"""
    (async () => {{
      const targetUrl = {json.dumps(url)};
      const mod = await import('chrome://history/history.js');
      const handler = mod.BrowserProxyImpl.getInstance().handler;
      const before = await handler.queryHistory('', 100, null, null, true, true, []);
      const entries = (before && before.results && before.results.value) || [];
      const matched = entries.filter((e) => e && e.url === targetUrl);
      if (!matched.length) {{
        throw new Error(
          'History entry not found via BrowsingHistoryHandler for ' + targetUrl +
          '; seen=' + JSON.stringify(entries.map((e) => e && e.url))
        );
      }}
      const removalList = matched.flatMap((entry) =>
        Object.entries(entry.allTimestamps || {{}}).map(([u, timestamps]) => ({{
          url: u,
          timestamps: Array.from(timestamps || []),
        }}))
      );
      if (!removalList.length) {{
        throw new Error('Empty removalList for ' + targetUrl + ': ' + JSON.stringify(matched));
      }}
      await handler.removeVisits(removalList);
      const after = await handler.queryHistory('', 100, null, null, true, true, []);
      const afterEntries = (after && after.results && after.results.value) || [];
      const stillPresent = afterEntries.some((e) => e && e.url === targetUrl);
      if (stillPresent) {{
        throw new Error(
          'BrowsingHistoryHandler.removeVisits resolved but entry still present for ' +
          targetUrl + '; removalList=' + JSON.stringify(removalList)
        );
      }}
      return JSON.stringify({{
        removed: removalList,
        remainingCount: afterEntries.length,
      }});
    }})()
    """
    info = _eval_in_webui_tab(browser, profiles_gate, "chrome://history/", expr)
    print(f"[history-delete] {url} -> {info}", flush=True)
    if history_db is not None:
        profiles_gate.until(
            f"History SQLite removed {url}",
            lambda: url not in query_history_urls_from_sqlite(history_db),
            browser.proc,
            seconds=15,
        )


# ---------------------------------------------------------------------------
# Stage 2 & Stage 3: Full two-device 5-scope bidirectional sync + isolation
# ---------------------------------------------------------------------------


def run_stage2_and_stage3(
    browser_exe: Path,
    override: Path | None,
    helper_bin: Path,
    profiles_gate,
    tabs_mod,
) -> dict[str, Any]:
    """Run Stage 2 (5 scopes bidirectional + restart non-resurrection) & Stage 3 (cross-account)."""
    report: dict[str, Any] = {
        "scopes": {},
        "extensions_scope_note": (
            "real_adapter_and_mock_drive_roundtrip=PENDING; "
            "real_chrome_web_store_download=OUT_OF_SCOPE_LOOPBACK"
        ),
    }
    with five_scope_fixture_server() as fx:
        with p2p.mock_google_sync_server() as (mock_base_url, mock_state, mock_mod):
            safe_base = p2p.validate_loopback_base_url(mock_base_url)
            launch_extra = {"extra_args": [f"--zan-sync-loopback-base={safe_base}"]}

            with profiles_gate.scratch("sync-5scope-devA-") as dev_a_dir, profiles_gate.scratch(
                "sync-5scope-devB-"
            ) as dev_b_dir:
                dev_a_id = p2p.sign_in_profile_to_mock_google(
                    str(helper_bin),
                    mock_base_url,
                    mock_state,
                    mock_mod,
                    dev_a_dir,
                    PROFILE_SLUG,
                    ALICE_EMAIL,
                )
                dev_b_id = p2p.sign_in_profile_to_mock_google(
                    str(helper_bin),
                    mock_base_url,
                    mock_state,
                    mock_mod,
                    dev_b_dir,
                    PROFILE_SLUG,
                    ALICE_EMAIL,
                )
                # Default scopes: tabs + spaces + history + bookmarks ON; extensions OFF.
                for ddir in (dev_a_dir, dev_b_dir):
                    write_profile_sync_prefs(
                        ddir,
                        PROFILE_ID,
                        feature_enabled=True,
                        enabled=True,
                        tabs=True,
                        spaces=True,
                        history=True,
                        bookmarks=True,
                        extensions=False,
                    )

                # ---- Round 1 (Device A): populate Scope 1-4 + verify default extensions OFF ----
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Init",
                    **launch_extra,
                ) as br_a:
                    # Scope 1: Open tab
                    _open_url_and_wait_loaded(br_a, profiles_gate, fx["tab_a1"], TAB_TITLE)
                    # Scope 2: Pin tab directly in the implicit Default space (verifies #1731).
                    p2p._pin_tab_in_profile(br_a, profiles_gate, tabs_mod, PIN_TITLE, fx["pin_a1"])
                    profiles_gate.until(
                        "Device A pin persisted on disk",
                        lambda: fx["pin_a1"] in p2p.pinned_urls(p2p.read_profile_store(dev_a_dir, PROFILE_ID)),
                        br_a.proc,
                    )
                    pin_a1_id = next(
                        p["id"]
                        for p in p2p.read_profile_store(dev_a_dir, PROFILE_ID).get("pinnedTabs", [])
                        if isinstance(p, dict) and p.get("url") == fx["pin_a1"]
                    )
                    # Scope 3: History visits (close tabs after recording so Round 3 has a single visit)
                    hist_a1_tid = _open_url_and_wait_loaded(br_a, profiles_gate, fx["hist_a1"], HIST_DEL_TITLE)
                    hist_a2_tid = _open_url_and_wait_loaded(br_a, profiles_gate, fx["hist_a2"], HIST_KEEP_TITLE)
                    profiles_gate.until(
                        "Device A History SQLite recorded both visits",
                        lambda: (
                            fx["hist_a1"] in query_history_urls_from_sqlite(dev_a_dir / PROFILE_ID / "History")
                            and fx["hist_a2"] in query_history_urls_from_sqlite(dev_a_dir / PROFILE_ID / "History")
                        ),
                        br_a.proc,
                        seconds=25,
                    )
                    br_a.cdp("Target.closeTarget", targetId=hist_a1_tid)
                    br_a.cdp("Target.closeTarget", targetId=hist_a2_tid)
                    # Scope 4: Bookmark via real BookmarkModel
                    cdp_bookmark_create(br_a, profiles_gate, BM_TITLE, fx["bm_a1"])
                    profiles_gate.until(
                        "Device A Default/Bookmarks contains SyncBM-A1",
                        lambda: any(
                            b["url"] == fx["bm_a1"] and b["name"] == BM_TITLE
                            for b in collect_bookmarks_from_file(dev_a_dir / PROFILE_ID / "Bookmarks")
                        ),
                        br_a.proc,
                        seconds=20,
                    )
                    bm_a1_guid = next(
                        (
                            b["guid"]
                            for b in collect_bookmarks_from_file(dev_a_dir / PROFILE_ID / "Bookmarks")
                            if b["url"] == fx["bm_a1"] and b["name"] == BM_TITLE and b.get("guid")
                        ),
                        "",
                    )
                    if not bm_a1_guid:
                        raise AssertionError("Scope 4 failed: Device A bookmark SyncBM-A1 missing Chromium guid")

                    def _round1_drive_uploaded() -> bool:
                        af = mock_state.account_files(ALICE_EMAIL)
                        t_doc = find_drive_json_doc(af, f"v1/devices/{dev_a_id}/tabs.json")
                        s_doc = p2p._find_device_spaces_doc(af, dev_a_id)
                        b_doc = find_drive_json_doc(af, f"v1/devices/{dev_a_id}/bookmarks.json")
                        return (
                            bool(
                                t_doc
                                and any(
                                    isinstance(t, dict) and t.get("url") == fx["tab_a1"]
                                    for t in t_doc.get("tabs", [])
                                )
                            )
                            and p2p._has_live_pin_in_spaces_doc(s_doc, pin_a1_id, fx["pin_a1"])
                            and drive_jsonl_contains_url(
                                af,
                                lambda n: n.startswith(f"v1/devices/{dev_a_id}/history/"),
                                fx["hist_a1"],
                            )
                            and drive_jsonl_contains_url(
                                af,
                                lambda n: n.startswith(f"v1/devices/{dev_a_id}/history/"),
                                fx["hist_a2"],
                            )
                            and bool(
                                b_doc
                                and any(
                                    isinstance(b, dict)
                                    and b.get("url") == fx["bm_a1"]
                                    and b.get("title") == BM_TITLE
                                    for b in b_doc.get("bookmarks", [])
                                )
                            )
                        )

                    trigger_real_sync_now(
                        br_a,
                        profiles_gate,
                        dev_a_dir,
                        accept_in_flight=False,
                        expect_predicate=_round1_drive_uploaded,
                    )

                    # Default-scope gate: extensions OFF must not create state file or Drive doc.
                    ext_state_a = dev_a_dir / PROFILE_ID / EXTENSIONS_STATE_FILENAME
                    if ext_state_a.exists():
                        raise AssertionError(
                            f"Default-scope violation: {ext_state_a} must not exist when extensions=false"
                        )
                    if find_drive_file_meta(
                        mock_state.account_files(ALICE_EMAIL),
                        f"v1/devices/{dev_a_id}/extensions.json",
                    ) is not None:
                        raise AssertionError(
                            "Default-scope violation: extensions.json uploaded while extensions=false"
                        )

                    # Verify Device A uploaded all 4 enabled scopes to mock Drive.
                    alice_files = mock_state.account_files(ALICE_EMAIL)
                    tabs_doc = find_drive_json_doc(alice_files, f"v1/devices/{dev_a_id}/tabs.json")
                    if not tabs_doc or not any(
                        isinstance(t, dict) and t.get("url") == fx["tab_a1"]
                        for t in tabs_doc.get("tabs", [])
                    ):
                        raise AssertionError(f"Scope 1 upload missing {fx['tab_a1']}: {tabs_doc}")
                    spaces_doc = p2p._find_device_spaces_doc(alice_files, dev_a_id)
                    if not p2p._has_live_pin_in_spaces_doc(spaces_doc, pin_a1_id, fx["pin_a1"]):
                        raise AssertionError(
                            f"Scope 2 upload missing live pin {pin_a1_id}: spaces_doc={spaces_doc} "
                            f"drive_files={sorted(m.get('name', '') for m in alice_files.values() if isinstance(m, dict))} "
                            f"local_pins={p2p.read_profile_store(dev_a_dir, PROFILE_ID).get('pinnedTabs')}"
                        )
                    if not (
                        drive_jsonl_contains_url(
                            alice_files,
                            lambda n: n.startswith(f"v1/devices/{dev_a_id}/history/"),
                            fx["hist_a1"],
                        )
                        and drive_jsonl_contains_url(
                            alice_files,
                            lambda n: n.startswith(f"v1/devices/{dev_a_id}/history/"),
                            fx["hist_a2"],
                        )
                    ):
                        hist_files = sorted(
                            m.get("name", "")
                            for m in alice_files.values()
                            if isinstance(m, dict) and "/history/" in str(m.get("name", ""))
                        )
                        raise AssertionError(
                            f"Scope 3 upload missing history visits in Drive: hist_files={hist_files} "
                            f"all_files={sorted(m.get('name', '') for m in alice_files.values() if isinstance(m, dict))}"
                        )
                    bm_doc = find_drive_json_doc(alice_files, f"v1/devices/{dev_a_id}/bookmarks.json")
                    if not bm_doc or not any(
                        isinstance(b, dict) and b.get("url") == fx["bm_a1"] and b.get("title") == BM_TITLE
                        for b in bm_doc.get("bookmarks", [])
                    ):
                        raise AssertionError(f"Scope 4 upload missing bookmark {BM_TITLE}: {bm_doc}")
                    br_a.check("Stage 2 Round 1 (Device A uploaded scopes 1-4)")

                # ---- Round 2 (Device B): pull Scopes 1-4, then unpin + rename/delete bookmark ----
                with profiles_gate.launch(
                    browser_exe,
                    dev_b_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device B Pull",
                    **launch_extra,
                ) as br_b:
                    st_b = trigger_real_sync_now(br_b, profiles_gate, dev_b_dir)
                    # Scope 1 (A->B): Device B inbox + Coordinator status + real UI Library -> Other Devices
                    inbox_b = read_inbox_json(dev_b_dir)
                    assert_other_device_tab_in_inbox(
                        inbox_b, fx["tab_a1"], context="Scope 1 A->B Device B inbox.json"
                    )
                    if st_b.get("state") != "synced":
                        raise AssertionError(f"Scope 1 failed: Device B status not synced: {st_b}")
                    verify_other_devices_ui_shows_tab(br_b, profiles_gate, TAB_TITLE)

                    # Scope 2: Device B receives pinned tab, then unpins it
                    profiles_gate.until(
                        "Device B store received pinned tab",
                        lambda: fx["pin_a1"] in p2p.pinned_urls(p2p.read_profile_store(dev_b_dir, PROFILE_ID)),
                        br_b.proc,
                        seconds=20,
                    )
                    tabs_mod.settled_tab_row(br_b, profiles_gate.until, PIN_TITLE, pinned=True)
                    p2p._unpin_tab_in_profile(br_b, profiles_gate, tabs_mod, PIN_TITLE)
                    profiles_gate.until(
                        "Device B unpin tombstone persisted",
                        lambda: fx["pin_a1"] not in p2p.pinned_urls(p2p.read_profile_store(dev_b_dir, PROFILE_ID))
                        and pin_a1_id in p2p.tombstone_ids(p2p.read_profile_store(dev_b_dir, PROFILE_ID)),
                        br_b.proc,
                    )

                    # Scope 3 (A->B): Device B real Chromium History SQLite has both URLs
                    profiles_gate.until(
                        "Device B History SQLite synced both visits",
                        lambda: (
                            fx["hist_a1"] in query_history_urls_from_sqlite(dev_b_dir / PROFILE_ID / "History")
                            and fx["hist_a2"] in query_history_urls_from_sqlite(dev_b_dir / PROFILE_ID / "History")
                        ),
                        br_b.proc,
                        seconds=25,
                    )
                    assert_history_sqlite_state(
                        dev_b_dir / PROFILE_ID / "History",
                        expected_present=(fx["hist_a1"], fx["hist_a2"]),
                        context="Device B initial History sync",
                    )

                    # Scope 1 & 3 (B->A reverse): Device B opens tab_b1 and visits hist_b1
                    _open_url_and_wait_loaded(br_b, profiles_gate, fx["tab_b1"], TAB_B_TITLE)
                    _open_url_and_wait_loaded(br_b, profiles_gate, fx["hist_b1"], HIST_B_TITLE)
                    profiles_gate.until(
                        "Device B History SQLite recorded reverse visit hist_b1",
                        lambda: fx["hist_b1"]
                        in query_history_urls_from_sqlite(dev_b_dir / PROFILE_ID / "History"),
                        br_b.proc,
                        seconds=25,
                    )

                    # Scope 4: Device B Default/Bookmarks has SyncBM-A1 -> rename -> sync -> delete
                    profiles_gate.until(
                        "Device B Default/Bookmarks received SyncBM-A1",
                        lambda: any(
                            b["url"] == fx["bm_a1"] and b["name"] == BM_TITLE
                            for b in collect_bookmarks_from_file(dev_b_dir / PROFILE_ID / "Bookmarks")
                        ),
                        br_b.proc,
                        seconds=25,
                    )
                    cdp_bookmark_rename_by_url(br_b, profiles_gate, fx["bm_a1"], BM_TITLE_RENAMED)
                    profiles_gate.until(
                        "Device B bookmark rename persisted",
                        lambda: any(
                            b["url"] == fx["bm_a1"] and b["name"] == BM_TITLE_RENAMED
                            for b in collect_bookmarks_from_file(dev_b_dir / PROFILE_ID / "Bookmarks")
                        ),
                        br_b.proc,
                        seconds=20,
                    )
                    def _round2_bm_renamed() -> bool:
                        b_doc = find_drive_json_doc(
                            mock_state.account_files(ALICE_EMAIL),
                            f"v1/devices/{dev_b_id}/bookmarks.json",
                        )
                        return bool(
                            b_doc
                            and any(
                                isinstance(b, dict)
                                and b.get("url") == fx["bm_a1"]
                                and b.get("title") == BM_TITLE_RENAMED
                                for b in b_doc.get("bookmarks", [])
                            )
                        )

                    trigger_real_sync_now(
                        br_b,
                        profiles_gate,
                        dev_b_dir,
                        accept_in_flight=False,
                        expect_predicate=_round2_bm_renamed,
                    )
                    bm_doc_b = find_drive_json_doc(
                        mock_state.account_files(ALICE_EMAIL),
                        f"v1/devices/{dev_b_id}/bookmarks.json",
                    )
                    if not bm_doc_b or not any(
                        isinstance(b, dict)
                        and b.get("url") == fx["bm_a1"]
                        and b.get("title") == BM_TITLE_RENAMED
                        for b in bm_doc_b.get("bookmarks", [])
                    ):
                        raise AssertionError(
                            f"Scope 4 rename upload missing {BM_TITLE_RENAMED} on Drive: {bm_doc_b}"
                        )

                    cdp_bookmark_delete_by_url(br_b, profiles_gate, fx["bm_a1"])
                    profiles_gate.until(
                        "Device B bookmark delete persisted",
                        lambda: all(
                            b["url"] != fx["bm_a1"]
                            for b in collect_bookmarks_from_file(dev_b_dir / PROFILE_ID / "Bookmarks")
                        ),
                        br_b.proc,
                        seconds=20,
                    )

                    def _round2_bm_deleted_and_reverse_uploaded() -> bool:
                        af = mock_state.account_files(ALICE_EMAIL)
                        t_doc = find_drive_json_doc(af, f"v1/devices/{dev_b_id}/tabs.json")
                        s_doc = p2p._find_device_spaces_doc(af, dev_b_id)
                        b_doc = find_drive_json_doc(af, f"v1/devices/{dev_b_id}/bookmarks.json")
                        bm_entries = b_doc.get("bookmarks", []) if isinstance(b_doc, dict) else []
                        bm_tombstone_present = any(
                            isinstance(b, dict)
                            and b.get("id") == bm_a1_guid
                            and isinstance(b.get("deleted_at_ms"), (int, float))
                            and not isinstance(b.get("deleted_at_ms"), bool)
                            and b["deleted_at_ms"] > 0
                            for b in bm_entries
                        )
                        bm_live_absent = all(
                            not (
                                isinstance(b, dict)
                                and b.get("url") == fx["bm_a1"]
                                and not b.get("deleted_at_ms")
                            )
                            for b in bm_entries
                        )
                        return (
                            bm_tombstone_present
                            and bm_live_absent
                            and p2p._has_unique_positive_tombstone_in_spaces_doc(s_doc, pin_a1_id)
                            and bool(
                                t_doc
                                and any(
                                    isinstance(t, dict) and t.get("url") == fx["tab_b1"]
                                    for t in t_doc.get("tabs", [])
                                )
                            )
                            and drive_jsonl_contains_url(
                                af,
                                lambda n: n.startswith(f"v1/devices/{dev_b_id}/history/"),
                                fx["hist_b1"],
                            )
                        )

                    trigger_real_sync_now(
                        br_b,
                        profiles_gate,
                        dev_b_dir,
                        accept_in_flight=False,
                        expect_predicate=_round2_bm_deleted_and_reverse_uploaded,
                    )
                    alice_files_b = mock_state.account_files(ALICE_EMAIL)
                    tabs_doc_b = find_drive_json_doc(alice_files_b, f"v1/devices/{dev_b_id}/tabs.json")
                    if not tabs_doc_b or not any(
                        isinstance(t, dict) and t.get("url") == fx["tab_b1"]
                        for t in tabs_doc_b.get("tabs", [])
                    ):
                        raise AssertionError(
                            f"Scope 1 B->A upload missing {fx['tab_b1']}: {tabs_doc_b}"
                        )
                    if not drive_jsonl_contains_url(
                        alice_files_b,
                        lambda n: n.startswith(f"v1/devices/{dev_b_id}/history/"),
                        fx["hist_b1"],
                    ):
                        raise AssertionError(
                            f"Scope 3 B->A upload missing hist_b1 in Drive: "
                            f"files={sorted(m.get('name', '') for m in alice_files_b.values() if isinstance(m, dict))}"
                        )
                    br_b.check("Stage 2 Round 2 (Device B verified & mutated scopes 1-4)")

                # ---- Round 3 (Device A): pull B->A tabs/history + unpin + bookmark delete, delete hist_a1 ----
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Pull & Delete History",
                    **launch_extra,
                ) as br_a:
                    trigger_real_sync_now(br_a, profiles_gate, dev_a_dir)
                    # Scope 1 (B->A reverse): Device A inbox + real UI Library -> Other Devices
                    inbox_a = read_inbox_json(dev_a_dir)
                    assert_other_device_tab_in_inbox(
                        inbox_a, fx["tab_b1"], context="Scope 1 B->A Device A inbox.json"
                    )
                    verify_other_devices_ui_shows_tab(br_a, profiles_gate, TAB_B_TITLE)
                    report["scopes"]["tabs"] = "PASS (A<->B + real UI)"

                    # Scope 3 (B->A reverse): Device A real Chromium History SQLite has hist_b1
                    profiles_gate.until(
                        "Device A History SQLite synced reverse visit hist_b1",
                        lambda: fx["hist_b1"]
                        in query_history_urls_from_sqlite(dev_a_dir / PROFILE_ID / "History"),
                        br_a.proc,
                        seconds=25,
                    )
                    assert_history_sqlite_state(
                        dev_a_dir / PROFILE_ID / "History",
                        expected_present=(fx["hist_a1"], fx["hist_a2"], fx["hist_b1"]),
                        context="Device A reverse B->A History sync",
                    )
                    profiles_gate.until(
                        "Device A removed unpinned tab",
                        lambda: fx["pin_a1"] not in p2p.pinned_urls(p2p.read_profile_store(dev_a_dir, PROFILE_ID)),
                        br_a.proc,
                        seconds=20,
                    )
                    profiles_gate.until(
                        "Device A removed deleted bookmark",
                        lambda: all(
                            b["url"] != fx["bm_a1"]
                            for b in collect_bookmarks_from_file(dev_a_dir / PROFILE_ID / "Bookmarks")
                        ),
                        br_a.proc,
                        seconds=20,
                    )
                    # Scope 3 deletion: delete /sync-hist-a1 via real chrome://history/ Mojo handler
                    cdp_history_delete_url(
                        br_a,
                        profiles_gate,
                        fx["hist_a1"],
                        history_db=dev_a_dir / PROFILE_ID / "History",
                    )
                    hist_state_r3 = dev_a_dir / PROFILE_ID / HISTORY_STATE_FILENAME
                    try:
                        profiles_gate.until(
                            "Device A recorded pending history delete for hist_a1 (or uploaded it)",
                            lambda: (
                                fx["hist_a1"] in read_history_pending_deletes(hist_state_r3)
                                or drive_jsonl_contains_url(
                                    mock_state.account_files(ALICE_EMAIL),
                                    lambda n: n == f"v1/devices/{dev_a_id}/deletes.jsonl",
                                    fx["hist_a1"],
                                )
                            ),
                            br_a.proc,
                            seconds=15,
                        )
                    except Exception as exc:
                        state_raw = (
                            hist_state_r3.read_text(encoding="utf-8", errors="replace")
                            if hist_state_r3.is_file()
                            else None
                        )
                        sql_rows = []
                        hist_db_path = dev_a_dir / PROFILE_ID / "History"
                        if hist_db_path.is_file():
                            with tempfile.TemporaryDirectory(prefix="zan-hist-diag-") as tmpd:
                                dst_db = Path(tmpd) / "History"
                                shutil.copy2(hist_db_path, dst_db)
                                for sfx in ("-wal", "-shm", "-journal"):
                                    sc = hist_db_path.with_name(hist_db_path.name + sfx)
                                    if sc.is_file():
                                        shutil.copy2(sc, Path(tmpd) / ("History" + sfx))
                                conn = sqlite3.connect(str(dst_db))
                                try:
                                    sql_rows = conn.execute(
                                        "SELECT u.url, u.visit_count, u.hidden, COUNT(v.id) "
                                        "FROM urls u LEFT JOIN visits v ON v.url = u.id GROUP BY u.id"
                                    ).fetchall()
                                finally:
                                    conn.close()
                        raise AssertionError(
                            f"{exc}; hist_state={state_raw!r}; sqlite_rows={sql_rows}"
                        ) from exc
                    trigger_real_sync_now(
                        br_a,
                        profiles_gate,
                        dev_a_dir,
                        accept_in_flight=False,
                        expect_predicate=lambda: drive_jsonl_contains_url(
                            mock_state.account_files(ALICE_EMAIL),
                            lambda n: n == f"v1/devices/{dev_a_id}/deletes.jsonl",
                            fx["hist_a1"],
                        ),
                    )
                    alice_files_r3 = mock_state.account_files(ALICE_EMAIL)
                    if not drive_jsonl_contains_url(
                        alice_files_r3,
                        lambda n: n == f"v1/devices/{dev_a_id}/deletes.jsonl",
                        fx["hist_a1"],
                    ):
                        del_meta = find_drive_file_meta(
                            alice_files_r3, f"v1/devices/{dev_a_id}/deletes.jsonl"
                        )
                        raise AssertionError(
                            f"Scope 3 delete failed: Drive deletes.jsonl missing {fx['hist_a1']} "
                            f"(deletes_raw={del_meta.get('content') if del_meta else None!r})"
                        )
                    br_a.check("Stage 2 Round 3 (Device A synced deletes)")

                # Verify Chromium committed the History SQLite deletion on clean shutdown.
                assert_history_sqlite_state(
                    dev_a_dir / PROFILE_ID / "History",
                    expected_present=(fx["hist_a2"],),
                    expected_absent=(fx["hist_a1"],),
                    context="Device A Round 3 History SQLite after delete",
                )

                # ---- Round 4 (Device A restart): verify pin & bookmark do NOT resurrect + Scope 5 ----
                # PR #1812 removed per-scope UI toggles from Settings -> Sync while keeping
                # backend `syncPrefs.extensions` semantics; exercise opt-in/off across clean
                # restarts so `ZanSyncCoordinator` hydrates each persisted scope state genuinely.
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Restart Non-Resurrection",
                    **launch_extra,
                ) as br_a:
                    trigger_real_sync_now(br_a, profiles_gate, dev_a_dir)
                    if fx["pin_a1"] in p2p.pinned_urls(p2p.read_profile_store(dev_a_dir, PROFILE_ID)):
                        raise AssertionError("Scope 2 failed: unpinned tab resurrected on Device A restart")
                    report["scopes"]["spaces_pins"] = "PASS"
                    assert_bookmarks_file_state(
                        dev_a_dir / PROFILE_ID / "Bookmarks",
                        expected_absent_urls=(fx["bm_a1"],),
                        context="Device A restart bookmark non-resurrection",
                    )
                    report["scopes"]["bookmarks"] = "PASS"
                    assert_history_sqlite_state(
                        dev_a_dir / PROFILE_ID / "History",
                        expected_present=(fx["hist_a2"],),
                        expected_absent=(fx["hist_a1"],),
                        context="Device A restart history delete non-resurrection",
                    )
                    br_a.check("Stage 2 Round 4a (Device A restart non-resurrection)")

                # Scope 5: Explicitly enable `extensions` on Device A -> verify legal Drive upload
                write_profile_sync_prefs(
                    dev_a_dir,
                    PROFILE_ID,
                    feature_enabled=True,
                    enabled=True,
                    tabs=True,
                    spaces=True,
                    history=True,
                    bookmarks=True,
                    extensions=True,
                )
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Extensions Opt-In",
                    **launch_extra,
                ) as br_a:
                    trigger_real_sync_now(
                        br_a,
                        profiles_gate,
                        dev_a_dir,
                        expect_predicate=lambda: find_drive_json_doc(
                            mock_state.account_files(ALICE_EMAIL),
                            f"v1/devices/{dev_a_id}/extensions.json",
                        )
                        is not None,
                    )
                    ext_doc_a = find_drive_json_doc(
                        mock_state.account_files(ALICE_EMAIL),
                        f"v1/devices/{dev_a_id}/extensions.json",
                    )
                    validate_extensions_drive_doc(ext_doc_a, require_non_empty=False)
                    br_a.check("Stage 2 Round 4b (Device A Extensions opt-in upload)")

                # Sample Drive version/upload count after clean Round 4b exit (including any
                # shutdown flush) so Round 4c measures strictly post-disable behavior.
                ext_meta_before = find_drive_file_meta(
                    mock_state.account_files(ALICE_EMAIL),
                    f"v1/devices/{dev_a_id}/extensions.json",
                )
                if ext_meta_before is None:
                    raise AssertionError(
                        "Scope 5 failed: Device A extensions.json missing after Round 4b exit"
                    )
                ver_before = int(ext_meta_before["version"])
                uploads_before = sum(
                    1
                    for em, nm, _, _ in mock_state.history_snapshot()
                    if em == ALICE_EMAIL and nm == f"v1/devices/{dev_a_id}/extensions.json"
                )

                # Disable `extensions` on Device A -> assert no further extension uploads
                write_profile_sync_prefs(
                    dev_a_dir,
                    PROFILE_ID,
                    feature_enabled=True,
                    enabled=True,
                    tabs=True,
                    spaces=True,
                    history=True,
                    bookmarks=True,
                    extensions=False,
                )
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Extensions Disabled",
                    **launch_extra,
                ) as br_a:
                    trigger_real_sync_now(br_a, profiles_gate, dev_a_dir)
                    br_a.check("Stage 2 Round 4c (Device A Extensions disabled freeze)")

                ext_meta_after = find_drive_file_meta(
                    mock_state.account_files(ALICE_EMAIL),
                    f"v1/devices/{dev_a_id}/extensions.json",
                )
                if ext_meta_after is None:
                    raise AssertionError(
                        "Scope 5 failed: Device A extensions.json missing after Round 4c exit"
                    )
                ver_after = int(ext_meta_after["version"])
                uploads_after = sum(
                    1
                    for em, nm, _, _ in mock_state.history_snapshot()
                    if em == ALICE_EMAIL and nm == f"v1/devices/{dev_a_id}/extensions.json"
                )
                assert_extensions_frozen_after_disable(
                    ver_before, ver_after, uploads_before, uploads_after
                )

                # Inject deterministic non-empty Web Store extension manifest for Device A
                # (valid CRX IDs per `schema.pion` & `zan_sync_extensions_policy.h`) so Device B
                # genuinely consumes non-empty extension sync data into `inbox.json` and
                # `Default/zan_sync_extensions_state.json`. Real CWS CRX download remains out of
                # scope for loopback runs.
                ext_inject_ms = int(time.time() * 1000)
                injected_ext_doc = {
                    "updated_at_ms": ext_inject_ms,
                    "extensions": [
                        {
                            "id": EXT_LIVE_ID,
                            "enabled": True,
                            "updated_at_ms": ext_inject_ms,
                        },
                        {
                            "id": EXT_TOMBSTONE_ID,
                            "enabled": False,
                            "updated_at_ms": ext_inject_ms,
                            "deleted_at_ms": ext_inject_ms,
                        },
                    ],
                }
                validate_extensions_drive_doc(
                    injected_ext_doc,
                    require_non_empty=True,
                    required_ids=(EXT_LIVE_ID, EXT_TOMBSTONE_ID),
                )
                upsert_drive_json_doc(
                    mock_state,
                    ALICE_EMAIL,
                    f"v1/devices/{dev_a_id}/extensions.json",
                    injected_ext_doc,
                )

                # ---- Round 5 (Device B pull history delete + non-empty Extensions consume) ----
                write_profile_sync_prefs(
                    dev_b_dir,
                    PROFILE_ID,
                    feature_enabled=True,
                    enabled=True,
                    tabs=True,
                    spaces=True,
                    history=True,
                    bookmarks=True,
                    extensions=True,
                )
                with profiles_gate.launch(
                    browser_exe,
                    dev_b_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device B Pull History Delete & Extensions",
                    **launch_extra,
                ) as br_b:
                    trigger_real_sync_now(br_b, profiles_gate, dev_b_dir)
                    inbox_b_ext = read_inbox_json(dev_b_dir)
                    validate_extensions_drive_doc(
                        inbox_b_ext.get("extensions"),
                        require_non_empty=True,
                        required_ids=(EXT_LIVE_ID, EXT_TOMBSTONE_ID),
                    )
                    ext_state_b_path = dev_b_dir / PROFILE_ID / EXTENSIONS_STATE_FILENAME

                    def _ext_state_b_recorded():
                        doc = read_extensions_state_json(ext_state_b_path)
                        if not doc:
                            return False
                        try:
                            validate_extensions_drive_doc(
                                doc,
                                require_non_empty=True,
                                required_ids=(EXT_TOMBSTONE_ID,),
                            )
                            return True
                        except AssertionError:
                            return False

                    profiles_gate.until(
                        "Device B zan_sync_extensions_state.json recorded non-empty remote entry",
                        _ext_state_b_recorded,
                        br_b.proc,
                        seconds=25,
                    )
                    br_b.check("Stage 2 Round 5 (Device B history delete + non-empty extensions consume)")

                # Verify Chromium committed the expired History deletion on clean shutdown.
                assert_history_sqlite_state(
                    dev_b_dir / PROFILE_ID / "History",
                    expected_present=(fx["hist_a2"],),
                    expected_absent=(fx["hist_a1"],),
                    context="Device B Round 5 History SQLite after delete sync",
                )

                ext_b_meta_before = find_drive_file_meta(
                    mock_state.account_files(ALICE_EMAIL),
                    f"v1/devices/{dev_b_id}/extensions.json",
                )
                ver_b_before = int(ext_b_meta_before["version"]) if ext_b_meta_before else 0
                uploads_b_before = sum(
                    1
                    for em, nm, _, _ in mock_state.history_snapshot()
                    if em == ALICE_EMAIL and nm == f"v1/devices/{dev_b_id}/extensions.json"
                )

                with profiles_gate.launch(
                    browser_exe,
                    dev_b_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device B Restart History & Extensions Verify",
                    **launch_extra,
                ) as br_b:
                    def _round6_ext_reexported() -> bool:
                        meta = find_drive_file_meta(
                            mock_state.account_files(ALICE_EMAIL),
                            f"v1/devices/{dev_b_id}/extensions.json",
                        )
                        if meta is None or int(meta["version"]) <= ver_b_before:
                            return False
                        doc = find_drive_json_doc(
                            mock_state.account_files(ALICE_EMAIL),
                            f"v1/devices/{dev_b_id}/extensions.json",
                        )
                        try:
                            validate_extensions_drive_doc(
                                doc,
                                require_non_empty=True,
                                required_ids=(EXT_TOMBSTONE_ID,),
                            )
                            return True
                        except AssertionError:
                            return False

                    trigger_real_sync_now(
                        br_b,
                        profiles_gate,
                        dev_b_dir,
                        expect_predicate=_round6_ext_reexported,
                    )
                    assert_history_sqlite_state(
                        dev_b_dir / PROFILE_ID / "History",
                        expected_present=(fx["hist_a2"], fx["hist_b1"]),
                        expected_absent=(fx["hist_a1"],),
                        context="Device B restart history non-resurrection",
                    )
                    ext_b_meta_after = find_drive_file_meta(
                        mock_state.account_files(ALICE_EMAIL),
                        f"v1/devices/{dev_b_id}/extensions.json",
                    )
                    if ext_b_meta_after is None or int(ext_b_meta_after["version"]) <= ver_b_before:
                        raise AssertionError(
                            f"Scope 5 restart re-export did not advance Device B extensions.json version: "
                            f"before={ver_b_before}, after={ext_b_meta_after.get('version') if ext_b_meta_after else None}"
                        )
                    uploads_b_after = sum(
                        1
                        for em, nm, _, _ in mock_state.history_snapshot()
                        if em == ALICE_EMAIL and nm == f"v1/devices/{dev_b_id}/extensions.json"
                    )
                    if uploads_b_after <= uploads_b_before:
                        raise AssertionError(
                            f"Scope 5 restart re-export did not record a new upload: "
                            f"uploads {uploads_b_before}->{uploads_b_after}"
                        )
                    ext_doc_b = find_drive_json_doc(
                        mock_state.account_files(ALICE_EMAIL),
                        f"v1/devices/{dev_b_id}/extensions.json",
                    )
                    validate_extensions_drive_doc(
                        ext_doc_b,
                        require_non_empty=True,
                        required_ids=(EXT_TOMBSTONE_ID,),
                    )
                    report["scopes"]["history"] = "PASS (A<->B + delete non-resurrection)"
                    report["scopes"]["extensions"] = "PASS (non-empty adapter+mock-Drive)"
                    report["extensions_scope_note"] = (
                        "real_adapter_and_mock_drive_nonempty_roundtrip=PASS; "
                        "real_chrome_web_store_download=OUT_OF_SCOPE_LOOPBACK"
                    )
                    br_b.check("Stage 2 Round 6 (Device B restart history + non-empty extensions verify)")

                # ---- Stage 3: Cross-account restart isolation with Alice offline unsynced delete ----
                offline_base = _unused_loopback_base_url()
                offline_extra = {"extra_args": [f"--zan-sync-loopback-base={offline_base}"]}
                with profiles_gate.launch(
                    browser_exe,
                    dev_a_dir,
                    override,
                    profile_id=PROFILE_ID,
                    title="Device A Offline Delete & Sign Out Alice",
                    **offline_extra,
                ) as br_a:
                    # Wait for ZanSyncCoordinator startup status + adapter owner verification
                    # so `history_adapter_` is attached to `HistoryService` before deleting.
                    from tabs import find_control  # noqa: E402

                    _open_sync_settings_page(br_a, profiles_gate)
                    try:
                        profiles_gate.until(
                            "Device A sync session signed in before offline delete",
                            lambda: bool(find_control(br_a.desktop, "Sign Out", "Button")),
                            br_a.proc,
                            seconds=25,
                        )
                        time.sleep(0.5)
                        # Confirm Alice's Default.json already holds `pin_a1_id` tombstone before
                        # sign-out, and create + delete a standalone Space so `global.json` also
                        # holds a persisted `syncTombstones.spaces` entry (`space_a_del_id`).
                        if pin_a1_id not in p2p.tombstone_ids(
                            p2p.read_profile_store(dev_a_dir, PROFILE_ID)
                        ):
                            raise AssertionError(
                                f"Stage 3 setup failed: expected pin tombstone {pin_a1_id} in Default.json before sign-out"
                            )

                        def _global_space_tombstone_ids(udd: Path) -> set[str]:
                            gp = udd / "Zan" / "global.json"
                            if not gp.is_file():
                                return set()
                            doc = json.loads(gp.read_text(encoding="utf-8"))
                            tombs = (doc.get("syncTombstones") or {}).get("spaces") or []
                            return {
                                str(t.get("id"))
                                for t in tombs
                                if isinstance(t, dict) and t.get("id")
                            }

                        if find_control(br_a.desktop, "Clear", "Button"):
                            br_a.click("Clear", control_type="Button", invoke=True)
                        profiles_gate.until(
                            "Settings Spaces nav button visible",
                            lambda: bool(find_control(br_a.desktop, "Spaces", "Button")),
                            br_a.proc,
                            seconds=20,
                        )
                        br_a.click("Spaces", control_type="Button", invoke=True)
                        profiles_gate.until(
                            "Settings Spaces page rendered",
                            lambda: bool(find_control(br_a.desktop, "New Space Name", "Edit")),
                            br_a.proc,
                            seconds=20,
                        )
                        if len([
                            s for s in profiles_gate.stored_spaces(br_a).values()
                            if s.get("profileId", PROFILE_ID) == PROFILE_ID
                        ]) < 2:
                            br_a.fill("New Space Name", "Stage3KeepSpace")
                            br_a.submit("New Space Name")
                            profiles_gate.until(
                                "Stage 3 keeper space persisted",
                                lambda: any(
                                    item.get("name") == "Stage3KeepSpace"
                                    for item in profiles_gate.stored_spaces(br_a).values()
                                ),
                                br_a.proc,
                                seconds=20,
                            )
                        br_a.fill("New Space Name", "Stage3TempSpace")
                        br_a.submit("New Space Name")
                        space_a_del_id = profiles_gate.until(
                            "Stage 3 temp space persisted",
                            lambda: next(
                                (
                                    key
                                    for key, item in profiles_gate.stored_spaces(br_a).items()
                                    if item.get("name") == "Stage3TempSpace"
                                    and item.get("profileId", PROFILE_ID) == PROFILE_ID
                                ),
                                None,
                            ),
                            br_a.proc,
                            seconds=20,
                        )
                        for label in (
                            "Delete Space Stage3TempSpace",
                            "Confirm Delete Space Stage3TempSpace",
                        ):
                            br_a.click(label, control_type="Button", invoke=True)
                        profiles_gate.until(
                            "Stage 3 deleted space tombstone persisted in global.json",
                            lambda: space_a_del_id in _global_space_tombstone_ids(dev_a_dir),
                            br_a.proc,
                            seconds=20,
                        )
                    finally:
                        if find_control(br_a.desktop, "Filter Settings", "Edit"):
                            profiles_gate.close_settings(
                                br_a, "Settings closed before offline history delete"
                            )
                    # Delete hist_a2 while offline/unsynced so Alice has a persisted pending delete.
                    cdp_history_delete_url(
                        br_a,
                        profiles_gate,
                        fx["hist_a2"],
                        history_db=dev_a_dir / PROFILE_ID / "History",
                    )
                    hist_state_a = dev_a_dir / PROFILE_ID / HISTORY_STATE_FILENAME
                    profiles_gate.until(
                        "Alice offline pending history delete persisted on disk",
                        lambda: fx["hist_a2"] in read_history_pending_deletes(hist_state_a),
                        br_a.proc,
                        seconds=25,
                    )
                    assert_history_pending_delete_persisted(
                        hist_state_a,
                        fx["hist_a2"],
                        context="Stage 3 Alice offline pending delete",
                    )
                    if drive_jsonl_contains_url(
                        mock_state.account_files(ALICE_EMAIL),
                        lambda n: n == f"v1/devices/{dev_a_id}/deletes.jsonl",
                        fx["hist_a2"],
                    ):
                        raise AssertionError(
                            f"Stage 3 setup failed: offline delete {fx['hist_a2']} unexpectedly reached Alice Drive"
                        )
                    sign_out_in_settings(br_a, profiles_gate, dev_a_dir)
                    br_a.check("Stage 3 Device A offline delete persisted & signed out Alice")

                # Verify sign-out itself cleared Alice's local pin & space tombstones
                # before Bob signs in (so sign-out cleanup is not masked by account switch).
                remaining_pin_tombs = p2p.tombstone_ids(
                    p2p.read_profile_store(dev_a_dir, PROFILE_ID)
                )
                if pin_a1_id in remaining_pin_tombs:
                    raise AssertionError(
                        f"Stage 3 sign-out did not clear pin tombstone {pin_a1_id} from Default.json"
                    )
                remaining_space_tombs = _global_space_tombstone_ids(dev_a_dir)
                if space_a_del_id in remaining_space_tombs:
                    raise AssertionError(
                        f"Stage 3 sign-out did not clear space tombstone {space_a_del_id} from global.json"
                    )

                # Multi-profile sync uses the real staged-switch confirmation gate
                # (`--install-dir` + `--stage-switch` + Settings `Combine and Sync`,
                # aligned with `multi_profile_sync_e2e.py` INV8); legacy single-profile
                # hosts without `sync/install_state.json` keep the direct CLI login path.
                use_multi_profile_switch = (dev_a_dir / "sync" / "install_state.json").is_file()
                if use_multi_profile_switch:
                    _stage_account_switch_via_cli(
                        helper_bin,
                        mock_base_url,
                        mock_state,
                        mock_mod,
                        dev_a_dir,
                        BOB_EMAIL,
                    )
                    # Enable all 5 scopes (including extensions) while keeping `enabled=False`
                    # so clicking `Combine and Sync` performs the real enable + commit + sync gate.
                    write_profile_sync_prefs(
                        dev_a_dir,
                        PROFILE_ID,
                        feature_enabled=True,
                        enabled=False,
                        tabs=True,
                        spaces=True,
                        history=True,
                        bookmarks=True,
                        extensions=True,
                    )
                    with profiles_gate.launch(
                        browser_exe,
                        dev_a_dir,
                        override,
                        profile_id=PROFILE_ID,
                        title="Device A Bob Isolation",
                        **launch_extra,
                    ) as br_a:
                        br_a.open_settings()
                        _wait_switch_dialog_probe_ready(
                            br_a, profiles_gate, tabs_mod, "Stage 3 Bob switch"
                        )
                        br_a.click("Combine and Sync", control_type="Button", invoke=True)

                        def _bob_switch_confirmed_and_synced() -> str | None:
                            ist = _read_json_if_exists(dev_a_dir / "sync" / "install_state.json")
                            if ist.get("signed_out") or "staged_switch" in ist:
                                return None
                            if str(ist.get("account_email", "")).lower() != BOB_EMAIL:
                                return None
                            bob_dev = str(ist.get("device_id") or "")
                            if not bob_dev:
                                return None
                            gdata = _read_json_if_exists(dev_a_dir / "Zan" / "global.json")
                            gsync = gdata.get("installSync") if isinstance(gdata, dict) else None
                            if (
                                not isinstance(gsync, dict)
                                or not gsync.get("enabled")
                                or str(gsync.get("accountEmail", "")).lower() != BOB_EMAIL
                            ):
                                return None
                            st = read_status_json(dev_a_dir)
                            if (
                                st.get("state") != "synced"
                                or str(st.get("account_email", "")).lower() != BOB_EMAIL
                                or str(st.get("device_id") or "") != bob_dev
                                or int(st.get("last_sync_ms", 0) or 0) <= 0
                            ):
                                return None
                            if not mock_state.account_files(BOB_EMAIL):
                                return None
                            return bob_dev

                        bob_dev_id = profiles_gate.until(
                            "Stage 3 Bob Combine and Sync committed and synced",
                            _bob_switch_confirmed_and_synced,
                            br_a.proc,
                            seconds=45,
                        )
                        if bob_dev_id == dev_a_id:
                            raise AssertionError(
                                f"Stage 3 failed: Bob reused Alice device_id {dev_a_id!r}"
                            )
                        if find_control(br_a.desktop, "Filter Settings", "Edit"):
                            profiles_gate.close_settings(
                                br_a, "Settings closed after Stage 3 Bob Combine and Sync"
                            )
                        br_a.check("Stage 3 Device A synced as Bob")
                else:
                    bob_dev_id = p2p.sign_in_profile_to_mock_google(
                        str(helper_bin),
                        mock_base_url,
                        mock_state,
                        mock_mod,
                        dev_a_dir,
                        PROFILE_SLUG,
                        BOB_EMAIL,
                    )
                    if bob_dev_id == dev_a_id:
                        raise AssertionError(
                            f"Stage 3 failed: Bob reused Alice device_id {dev_a_id!r}"
                        )
                    write_profile_sync_prefs(
                        dev_a_dir,
                        PROFILE_ID,
                        feature_enabled=True,
                        enabled=True,
                        tabs=True,
                        spaces=True,
                        history=True,
                        bookmarks=True,
                        extensions=True,
                    )
                    with profiles_gate.launch(
                        browser_exe,
                        dev_a_dir,
                        override,
                        profile_id=PROFILE_ID,
                        title="Device A Bob Isolation",
                        **launch_extra,
                    ) as br_a:
                        trigger_real_sync_now(br_a, profiles_gate, dev_a_dir)
                        br_a.check("Stage 3 Device A synced as Bob")

                # Signing out intentionally preserves local Chromium profile data (open tabs &
                # local History SQLite), so when Bob signs into the same local profile those
                # remaining local tabs/visits belong to the local profile. What MUST be wiped
                # on sign-out / account switch (zero leak to Bob's first and subsequent Drive
                # uploads and `inbox.json`) is Alice's history sync state (deleted history +
                # offline pending delete), bookmarks sync state (including id-only guid
                # tombstone), `Default.json` pin tombstone (`pin_a1_id`) + `global.json` space
                # tombstone (`space_a_del_id`, Refs #1735), and Alice's device IDs (`dev_a_id`,
                # `dev_b_id`). Note: Device A disabled `extensions` in Round 4 before non-empty
                # extensions were injected for Device B, so Stage 3 does not claim local Device
                # A extensions-state cleanup coverage (EXT_* tokens remain guarded defensively).
                alice_sync_state_forbidden = (
                    dev_a_id,
                    dev_b_id,
                    pin_a1_id,
                    space_a_del_id,
                    bm_a1_guid,
                    fx["hist_a1"],
                    fx["hist_a2"],
                    fx["bm_a1"],
                    HIST_DEL_TITLE,
                    HIST_KEEP_TITLE,
                    BM_TITLE,
                    BM_TITLE_RENAMED,
                    EXT_LIVE_ID,
                    EXT_TOMBSTONE_ID,
                )
                assert_cross_account_drive_isolation(
                    mock_state, BOB_EMAIL, alice_sync_state_forbidden
                )
                assert_cross_account_inbox_isolation(
                    dev_a_dir, BOB_EMAIL, alice_sync_state_forbidden
                )
                report["cross_account_isolation"] = (
                    "PASS (history incl. offline pending delete + bookmarks guid tombstone + Default.json pin & global.json space tombstones + device_id)"
                )
                print(
                    f"[stage2+3] OK scopes={report['scopes']} "
                    f"extensions_note=({report['extensions_scope_note']}) "
                    f"cross_account_isolation=PASS",
                    flush=True,
                )
    return report


# ---------------------------------------------------------------------------
# Entrypoint
# ---------------------------------------------------------------------------


def run_all(
    exe: str,
    ui: str = "",
    zan_sync_bin: str = "",
    *,
    silence_seconds: float = 12.0,
    report_json: str = "",
) -> dict[str, Any]:
    import profiles as profiles_gate  # noqa: E402
    import tabs as tabs_mod  # noqa: E402

    exe_path = resolve_browser_executable(exe)
    lib_path = Path(ui).resolve(strict=True) if ui else None
    helper_bin, helper_sha = verify_helper_provenance(exe_path, zan_sync_bin or None)

    if sys.platform == "win32":
        import win_candidate  # noqa: E402

        candidate_ctx = win_candidate.candidate
    else:
        import mac_candidate  # noqa: E402

        candidate_ctx = mac_candidate.candidate

    orig_until = profiles_gate.until

    def _until_with_cold_launch_budget(description, observe, proc=None, seconds=15):
        if description == "DevToolsActivePort":
            seconds = max(seconds, 120)
        return orig_until(description, observe, proc, seconds)

    profiles_gate.until = _until_with_cold_launch_budget
    try:
        with candidate_ctx(exe_path, lib_path) as (browser_exe, override):
            run_stage1_default_off_silence(
                browser_exe, override, profiles_gate, hold_seconds=silence_seconds
            )
            with staged_loopback_oauth_host(browser_exe) as sync_browser_exe:
                report = run_stage2_and_stage3(
                    sync_browser_exe, override, helper_bin, profiles_gate, tabs_mod
                )
            report["helper_bin"] = str(helper_bin)
            report["helper_sha256"] = helper_sha
            report_text = json.dumps(report, indent=2, sort_keys=True) + "\n"
            if report_json:
                out_path = Path(report_json)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(report_text, encoding="utf-8")
            print(f"REPORT_JSON: {json.dumps(report, sort_keys=True)}", flush=True)
            print(
                f"PASS sync_five_scopes_e2e helper_sha256={helper_sha[:12]} "
                f"scopes={report['scopes']} cross_account={report['cross_account_isolation']}",
                flush=True,
            )
            return report
    finally:
        profiles_gate.until = orig_until


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, help="Path to Zan executable / Zan.app")
    parser.add_argument("--ui", default="", help="Optional candidate UI library")
    parser.add_argument(
        "--zan-sync-bin",
        default="",
        help="Optional zan-sync binary (verified SHA-256 identical to browser-bundled helper)",
    )
    parser.add_argument(
        "--silence-seconds",
        type=float,
        default=12.0,
        help="Stage 1 default-OFF hold duration in seconds (clamped to 10-15s)",
    )
    parser.add_argument(
        "--report-json",
        default="",
        help="Optional path to write structured per-scope JSON report",
    )
    args = parser.parse_args()
    run_all(
        args.exe,
        args.ui,
        args.zan_sync_bin,
        silence_seconds=args.silence_seconds,
        report_json=args.report_json,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
