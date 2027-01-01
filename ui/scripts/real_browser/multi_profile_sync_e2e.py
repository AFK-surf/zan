#!/usr/bin/env python3
"""Multi-profile real-browser loopback sync E2E verifier for Zan (PDR-014/016).

Reuses the loopback OAuth2 + Drive v3 mock server from `pin_sync_two_profiles.py`
and real-browser helpers from `sync_five_scopes_e2e.py` to verify 8 product
invariants end-to-end against real Zan/Chromium:

  INV1 (Zero-interference when unconfigured):
       Fresh UserDataDir without sync flags -> alive=1, 0 zan-sync child
       processes, 0 sync files, 0 .dmp crash dumps.
  INV2 (Legacy single-profile Default auto-migration):
       Pre-seeded legacy Default (alice@example.com + Space/pinned tab, no
       install_state.json) launched with ZanMultiProfileSync -> one-time
       migration writes sync/install_state.json & Zan/global.json and uploads
       to the primary bucket on loopback mock Drive.
  INV3 (Fresh zero-state Profile 1 auto-inheritance & independent bucket):
       With install_state.json already signed into alice@example.com, launching
       zero-state Profile 1 auto-inherits the install account and uploads to a
       distinct secondary bucket (`p_<16hex>`) with strict two-bucket isolation.
  INV4 (Foreign account Profile 2 strict isolation):
       Pre-seeded Profile 2 with bob@example.com -> zero uploads to bob@example.com,
       zero leakage into alice@example.com, no Profile 2 binding, 0 .dmp.
  INV5 (#1839 P2-A startup scan failure backoff self-heal):
       POSIX EACCES (`chmod 000`) on sync/profiles/profile-1/state.json blocks
       startup scan without crashing or creating erroneous bindings; restoring
       `chmod 644` WITHOUT restarting the browser lets the coordinator backoff
       retry self-heal and automatically upload.
  INV6 (Secondary window real UI Sign Out -> browser-wide stop & no resurrection):
       Opening Settings -> Sync in the secondary Profile 1 window (NOT Default)
       and clicking the real UI `Sign Out` button converges BOTH Default and
       Profile 1 status.json to `signed_out` (and marks install_state.json
       `signed_out=true`), stops uploads on local writes in both profiles (0 new
       uploads), and stays signed out across browser restarts with 0 new uploads
       and 0 .dmp.
  INV7 (Part 2C cross-profile Space move & return via real UI):
       Moving `SyncMoveSpace` (with a live pinned tab) from Default to Profile 1
       via Space context menu -> Set Profile -> Confirm updates destination
       bucket `spaces.json`, `index.json` `space_owners`, and tombstones source;
       moving it back to Default restores `primary` ownership monotonically with
       zero data loss and 0 .dmp.
  INV8 (Part 2C staged account switch Cancel / Confirm & paused Profile combine):
       Sign out -> create post-signout tombstone -> stage `bob@example.com` via
       helper `--stage-switch` -> verify 0 uploads on local writes before and
       after real UI `Cancel` -> re-stage -> real UI `Combine and Sync` clears
       the post-signout tombstone, enables `bob@example.com`, uploads Default,
       keeps opened `Profile 1` paused in `paused_foreign_dirs` with 0 cross-
       writes across a full Default anchor sync cycle -> real UI `Start Syncing
       SyncWork` -> `Combine and Sync` unpauses `Profile 1` and writes a new
       independent secondary bucket on `bob@example.com` with 0 .dmp.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
import json
import os
from pathlib import Path
import re
from socketserver import ThreadingTCPServer
import subprocess
import sys
import threading
import time
from typing import Any

REAL_BROWSER_DIR = Path(__file__).resolve().parent
if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

import pin_sync_two_profiles as p2p  # noqa: E402
import sync_five_scopes_e2e as s5  # noqa: E402

DEFAULT_PROFILE_ID = "Default"
DEFAULT_SLUG = "default"
PROFILE_1_NAME = "SyncWork"
PROFILE_2_NAME = "SyncForeign"
MOVE_SPACE_NAME = "SyncMoveSpace"
ALICE_EMAIL = "alice@example.com"
BOB_EMAIL = "bob@example.com"
ALICE_INV5_EMAIL = "alice-inv5@example.com"
ALICE_PART2C_EMAIL = "alice-part2c@example.com"
BOB_PART2C_EMAIL = "bob-part2c@example.com"
SECONDARY_BUCKET_RE = re.compile(r"^p_[0-9a-f]{16}$")

MULTI_PROFILE_FEATURE_FLAG = "--enable-features=ZanMultiProfileSync"


@contextmanager
def multi_profile_fixture_server():
    """Serve deterministic local HTML fixtures for INV2–INV8."""
    pages = {
        "/mp-def-1": b"<!doctype html><title>MP Default Primary</title><h1>Default Primary</h1>",
        "/mp-p1-1": b"<!doctype html><title>MP Profile 1 Bucket</title><h1>Profile 1 Bucket</h1>",
        "/mp-p2-foreign": b"<!doctype html><title>MP Profile 2 Foreign</title><h1>Profile 2 Foreign</h1>",
        "/mp-inv5-heal": b"<!doctype html><title>MP INV5 SelfHeal</title><h1>INV5 SelfHeal</h1>",
        "/mp-p1-post-signout": b"<!doctype html><title>MP P1 Post SignOut</title><h1>P1 Post SignOut</h1>",
        "/mp-def-post-signout": b"<!doctype html><title>MP Def Post SignOut</title><h1>Def Post SignOut</h1>",
        "/mp-inv7-move-pin": b"<!doctype html><title>MP INV7 Move Pin</title><h1>INV7 Move Pin</h1>",
        "/mp-inv7-p1-pin": b"<!doctype html><title>MP INV7 P1 Pin</title><h1>INV7 P1 Pin</h1>",
        "/mp-inv8-def-tomb": b"<!doctype html><title>MP INV8 Def Tomb</title><h1>INV8 Def Tomb</h1>",
        "/mp-inv8-a3-pre": b"<!doctype html><title>MP INV8 A3 PreCancel</title><h1>INV8 A3 PreCancel</h1>",
        "/mp-inv8-a3-post": b"<!doctype html><title>MP INV8 A3 PostCancel</title><h1>INV8 A3 PostCancel</h1>",
        "/mp-inv8-p1-paused": b"<!doctype html><title>MP INV8 P1 Paused</title><h1>INV8 P1 Paused</h1>",
        "/mp-inv8-def-anchor": b"<!doctype html><title>MP INV8 Def Anchor</title><h1>INV8 Def Anchor</h1>",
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
                "def_1": (f"{base}/mp-def-1", "MP Default Primary"),
                "p1_1": (f"{base}/mp-p1-1", "MP Profile 1 Bucket"),
                "p2_foreign": (f"{base}/mp-p2-foreign", "MP Profile 2 Foreign"),
                "inv5_heal": (f"{base}/mp-inv5-heal", "MP INV5 SelfHeal"),
                "p1_post_signout": (f"{base}/mp-p1-post-signout", "MP P1 Post SignOut"),
                "def_post_signout": (f"{base}/mp-def-post-signout", "MP Def Post SignOut"),
                "inv7_move_pin": (f"{base}/mp-inv7-move-pin", "MP INV7 Move Pin"),
                "inv7_p1_pin": (f"{base}/mp-inv7-p1-pin", "MP INV7 P1 Pin"),
                "inv8_def_tomb": (f"{base}/mp-inv8-def-tomb", "MP INV8 Def Tomb"),
                "inv8_a3_pre": (f"{base}/mp-inv8-a3-pre", "MP INV8 A3 PreCancel"),
                "inv8_a3_post": (f"{base}/mp-inv8-a3-post", "MP INV8 A3 PostCancel"),
                "inv8_p1_paused": (f"{base}/mp-inv8-p1-paused", "MP INV8 P1 Paused"),
                "inv8_def_anchor": (f"{base}/mp-inv8-def-anchor", "MP INV8 Def Anchor"),
            }
        finally:
            server.shutdown()
            thread.join()


def _find_profile_id_by_name(names: dict[str, str], display_name: str) -> str:
    matches = [k for k, v in names.items() if k != DEFAULT_PROFILE_ID and v == display_name]
    if len(matches) != 1:
        raise RuntimeError(
            f"Expected unique secondary profile {display_name!r} in Local State, got {names}"
        )
    return matches[0]


def _profile_slug(profile_id: str) -> str:
    return profile_id.lower().replace(" ", "-")


def _read_json_if_exists(path: Path) -> dict[str, Any]:
    if not path.is_file():
        return {}
    try:
        parsed = json.loads(path.read_text(encoding="utf-8"))
        return parsed if isinstance(parsed, dict) else {}
    except (OSError, json.JSONDecodeError):
        return {}


def _read_install_state(user_data_dir: Path) -> dict[str, Any]:
    return _read_json_if_exists(user_data_dir / "sync" / "install_state.json")


def _read_global_install_sync(user_data_dir: Path) -> dict[str, Any]:
    g = _read_json_if_exists(user_data_dir / "Zan" / "global.json")
    isync = g.get("installSync")
    return isync if isinstance(isync, dict) else {}


def _assert_zero_crash_dumps(user_data_dir: Path, stage: str) -> None:
    dumps = s5.scan_sync_artifacts(user_data_dir)["crash_dumps"]
    if dumps:
        raise AssertionError(f"{stage} failed: unexpected crash dumps (.dmp): {dumps}")


def _find_zan_sync_pids(browser_pid: int, user_data_dir: Path) -> list[int]:
    """Cross-platform probe for active `zan-sync` / `zan-sync.exe` processes tied to this run."""
    found = set(s5._find_zan_sync_child_pids(browser_pid, user_data_dir))
    if sys.platform != "win32":
        return sorted(found)

    import psutil  # noqa: E402

    udd_norm = os.path.normcase(str(user_data_dir.resolve()))
    child_pids: set[int] = set()
    try:
        child_pids = {p.pid for p in psutil.Process(browser_pid).children(recursive=True)}
    except psutil.Error:
        pass

    for proc in psutil.process_iter(["pid", "name"]):
        try:
            name = (proc.info.get("name") or "").lower()
            if "zan-sync" not in name and "zan_sync" not in name:
                continue
            if proc.pid in child_pids:
                found.add(proc.pid)
                continue
            cmd_norm = os.path.normcase(" ".join(proc.cmdline()))
            if udd_norm in cmd_norm:
                found.add(proc.pid)
        except (psutil.NoSuchProcess, psutil.AccessDenied, psutil.ZombieProcess):
            continue

    if not found:
        try:
            res = subprocess.run(
                ["tasklist", "/FI", "IMAGENAME eq zan-sync.exe", "/FO", "CSV", "/NH"],
                capture_output=True,
                text=True,
                timeout=5,
                check=False,
            )
            for line in res.stdout.splitlines():
                line = line.strip()
                if not line or line.startswith("INFO:"):
                    continue
                parts = [p.strip().strip('"') for p in line.split(",")]
                if len(parts) >= 2 and parts[0].lower() == "zan-sync.exe" and parts[1].isdigit():
                    pid = int(parts[1])
                    if pid in child_pids:
                        found.add(pid)
        except (OSError, subprocess.SubprocessError):
            pass

    return sorted(found)


def _hold_and_assert_alive(
    browser,
    seconds: float,
    stage: str,
    *,
    forbid_sync_procs_dir: Path | None = None,
) -> None:
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if browser.proc.poll() is not None:
            raise RuntimeError(
                f"{stage}: browser exited early with code {browser.proc.returncode}"
            )
        if forbid_sync_procs_dir is not None:
            pids = _find_zan_sync_pids(browser.proc.pid, forbid_sync_procs_dir)
            if pids:
                raise AssertionError(
                    f"{stage}: unexpected zan-sync child process(es) active: {pids}"
                )
        time.sleep(0.25)
    if forbid_sync_procs_dir is not None:
        print(
            f"[sync-procs] {stage}: verified 0 zan-sync child processes over {seconds:.2f}s hold",
            flush=True,
        )


def _distinct_browser_window_ids(browser) -> set[int]:
    """Return distinct Chromium browser window IDs across all live page targets via CDP."""
    targets = browser.cdp("Target.getTargets")["targetInfos"]
    wids: set[int] = set()
    for target in targets:
        if target.get("type") != "page":
            continue
        try:
            wid = browser.cdp("Browser.getWindowForTarget", targetId=target["targetId"]).get(
                "windowId"
            )
            if isinstance(wid, int):
                wids.add(wid)
        except Exception:
            continue
    return wids


def _unpinned_target_for_windows(
    browser,
    window_ids: set[int],
    pinned_urls: set[str],
) -> str | None:
    """Return a live page `targetId` in `window_ids` whose URL is not currently pinned."""
    targets = browser.cdp("Target.getTargets")["targetInfos"]
    fallback_tid: str | None = None
    for target in targets:
        if target.get("type") != "page":
            continue
        tid = str(target.get("targetId") or "")
        if not tid:
            continue
        try:
            wid = browser.cdp("Browser.getWindowForTarget", targetId=tid).get("windowId")
        except Exception:
            continue
        if wid not in window_ids:
            continue
        if fallback_tid is None:
            fallback_tid = tid
        if str(target.get("url") or "") not in pinned_urls:
            return tid
    return fallback_tid


def _switch_active_profile_window(
    browser,
    profiles_gate,
    tabs_mod,
    target_display_name: str,
    previous_display_name: str,
    *,
    keep_settings_open: bool = False,
) -> None:
    """Switch focus to another profile window via Settings while keeping the previous window alive."""
    if not tabs_mod.find_control(browser.desktop, "Filter Settings", "Edit"):
        browser.settings()
    switch_btn = "Switch to Profile " + target_display_name
    prev_btn = "Switch to Profile " + previous_display_name
    browser.click(switch_btn, control_type="Button")
    profiles_gate.until(
        f"switch action moved focus to {target_display_name}",
        lambda: not tabs_mod.find_control(browser.desktop, switch_btn, "Button"),
        browser.proc,
        seconds=20,
    )
    if not tabs_mod.find_control(browser.desktop, "Filter Settings", "Edit"):
        browser.settings()
    browser.control(prev_btn, control_type="Button")
    if tabs_mod.find_control(browser.desktop, switch_btn, "Button"):
        raise RuntimeError(
            f"Target profile {target_display_name!r} still offers Switch after becoming active"
        )
    if not keep_settings_open:
        profiles_gate.close_settings(
            browser, f"Settings closed after switching to {target_display_name}"
        )


def _create_named_profile_in_settings(browser, profiles_gate, display_name: str) -> None:
    browser.settings()
    browser.fill("New Profile Name", display_name)
    browser.submit("New Profile Name")
    browser.control("Rename Profile " + display_name, control_type="Button")
    profiles_gate.close_settings(
        browser, f"Settings closed after creating profile {display_name}"
    )


def _pin_and_capture_id(
    browser,
    profiles_gate,
    tabs_mod,
    user_data_dir: Path,
    profile_id: str,
    url: str,
    title: str,
    *,
    target_window_ids: set[int] | None = None,
) -> str:
    if target_window_ids:
        existing_pinned = set(p2p.pinned_urls(p2p.read_profile_store(user_data_dir, profile_id)))
        target_id = _unpinned_target_for_windows(browser, target_window_ids, existing_pinned)
        if not target_id:
            raise RuntimeError(
                f"No live page target found in windows {sorted(target_window_ids)} for {profile_id}"
            )
        session = browser.cdp("Target.attachToTarget", targetId=target_id, flatten=True)[
            "sessionId"
        ]
        try:
            browser.cdp("Page.navigate", session=session, url=url)
            browser.control(title, control_type="TabItem")
        finally:
            browser.cdp("Target.detachFromTarget", sessionId=session)
        tabs_mod.open_tab_context_menu(browser, profiles_gate.until, title, pinned=False)
        tabs_mod.choose(browser, profiles_gate.until, "Pin Tab")
    else:
        p2p._pin_tab_in_profile(browser, profiles_gate, tabs_mod, title, url)
    profiles_gate.until(
        f"{profile_id} pin persisted on disk ({title})",
        lambda: url in p2p.pinned_urls(p2p.read_profile_store(user_data_dir, profile_id)),
        browser.proc,
        seconds=20,
    )
    store = p2p.read_profile_store(user_data_dir, profile_id)
    return next(
        p["id"]
        for p in store.get("pinnedTabs", [])
        if isinstance(p, dict) and p.get("url") == url
    )


def _find_bucket_spaces_doc(
    account_files: dict[str, dict],
    device_id: str,
    bucket_id: str | None = None,
) -> dict[str, Any] | None:
    if not bucket_id or bucket_id == "primary":
        target = f"v1/devices/{device_id}/spaces.json"
    else:
        target = f"v1/devices/{device_id}/profiles/{bucket_id}/spaces.json"
    return s5.find_drive_json_doc(account_files, target)


def _find_device_index_doc(
    account_files: dict[str, dict],
    device_id: str,
) -> dict[str, Any] | None:
    return s5.find_drive_json_doc(account_files, f"v1/devices/{device_id}/index.json")


def _has_live_space_in_spaces_doc(doc: dict[str, Any] | None, space_id: str) -> bool:
    if not isinstance(doc, dict) or not isinstance(doc.get("spaces"), list):
        return False
    entries = [s for s in doc["spaces"] if isinstance(s, dict) and s.get("id") == space_id]
    return len(entries) == 1 and not entries[0].get("deleted_at_ms")


def _has_tombstoned_space_in_spaces_doc(doc: dict[str, Any] | None, space_id: str) -> bool:
    if not isinstance(doc, dict) or not isinstance(doc.get("spaces"), list):
        return False
    entries = [s for s in doc["spaces"] if isinstance(s, dict) and s.get("id") == space_id]
    if len(entries) != 1:
        return False
    d_ms = entries[0].get("deleted_at_ms")
    return isinstance(d_ms, (int, float)) and not isinstance(d_ms, bool) and d_ms > 0


def _space_owner_entry(index_doc: dict[str, Any] | None, space_id: str) -> dict[str, Any] | None:
    if not isinstance(index_doc, dict) or not isinstance(index_doc.get("space_owners"), list):
        return None
    matches = [
        o for o in index_doc["space_owners"] if isinstance(o, dict) and o.get("id") == space_id
    ]
    return matches[0] if len(matches) == 1 else None


def _profile_index_entry(
    index_doc: dict[str, Any] | None, bucket_id: str
) -> dict[str, Any] | None:
    if not isinstance(index_doc, dict) or not isinstance(index_doc.get("profiles"), list):
        return None
    matches = [
        p for p in index_doc["profiles"] if isinstance(p, dict) and p.get("id") == bucket_id
    ]
    return matches[0] if len(matches) == 1 else None


def _read_stored_spaces(user_data_dir: Path) -> dict[str, dict[str, Any]]:
    g = _read_json_if_exists(user_data_dir / "Zan" / "global.json")
    if not isinstance(g, dict):
        return {}
    spaces = g.get("spaces")
    if not isinstance(spaces, list):
        return {}
    return {
        str(s["id"]): s
        for s in spaces
        if isinstance(s, dict) and isinstance(s.get("id"), str) and s["id"]
    }


def _create_space_in_settings(
    browser, profiles_gate, name: str, owner_profile_id: str = DEFAULT_PROFILE_ID
) -> str:
    browser.settings("Spaces")
    browser.fill("New Space Name", name)
    browser.submit("New Space Name")
    space_id = profiles_gate.until(
        f"saved space {name} in {owner_profile_id}",
        lambda: next(
            (
                key
                for key, item in _read_stored_spaces(browser.profile).items()
                if item.get("name") == name and item.get("profileId") == owner_profile_id
            ),
            None,
        ),
        browser.proc,
        seconds=20,
    )
    profiles_gate.close_settings(browser, f"Settings closed after creating space {name}")
    return str(space_id)


def _move_space_profile_via_ui(
    browser,
    profiles_gate,
    tabs_mod,
    space_name: str,
    target_profile_name: str,
) -> None:
    """Open Space context menu -> Set Profile -> target profile -> Confirm Set Profile."""
    set_profile_item = f"Set Profile {target_profile_name}"
    confirm_btn = f"Confirm Set Profile {target_profile_name}"
    asked_at = 0.0
    clicked_set = False
    clicked_target = False

    def _step() -> bool:
        nonlocal asked_at, clicked_set, clicked_target
        if tabs_mod.find_control(browser.desktop, confirm_btn, "Button"):
            return True
        target_rows = tabs_mod.find_control(browser.desktop, set_profile_item, "Button")
        if target_rows and not clicked_target:
            browser.desktop.click(target_rows[0])
            clicked_target = True
            return False
        set_rows = tabs_mod.find_control(browser.desktop, "Set Profile", "Button")
        if set_rows and not clicked_set:
            browser.desktop.click(set_rows[0])
            clicked_set = True
            return False
        if not clicked_set and time.monotonic() - asked_at >= 0.4:
            icons = browser.desktop.sidebar_buttons("Space " + space_name)
            if len(icons) == 1:
                browser.desktop.context_menu(icons[0])
                asked_at = time.monotonic()
        return False

    profiles_gate.until(
        f"Set Profile confirmation dialog for {space_name} -> {target_profile_name}",
        _step,
        browser.proc,
        seconds=25,
    )
    browser.click(confirm_btn, control_type="Button", invoke=True)
    profiles_gate.until(
        f"Set Profile confirmation dialog closed for {space_name} -> {target_profile_name}",
        lambda: not tabs_mod.find_control(browser.desktop, confirm_btn, "Button"),
        browser.proc,
        seconds=20,
    )


def _stage_account_switch_via_cli(
    helper_bin: Path,
    mock_base_url: str,
    mock_state,
    mock_mod,
    data_dir: Path,
    email: str,
) -> dict[str, Any]:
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
            profile=DEFAULT_SLUG,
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


def _read_valid_profile_store_or_none(data_dir: Path, profile_id: str) -> dict[str, Any] | None:
    store = p2p.read_profile_store(data_dir, profile_id)
    if not isinstance(store, dict) or not isinstance(store.get("pinnedTabs"), list):
        return None
    return store


def _read_valid_profile_store(
    data_dir: Path, profile_id: str, *, timeout_s: float = 2.0
) -> dict[str, Any]:
    deadline = time.monotonic() + timeout_s
    last: Any = None
    while True:
        store = _read_valid_profile_store_or_none(data_dir, profile_id)
        if store is not None:
            return store
        last = p2p.read_profile_store(data_dir, profile_id)
        if time.monotonic() >= deadline:
            raise AssertionError(
                f"Expected valid profile store for {profile_id!r}, got: {last!r}"
            )
        time.sleep(0.1)


def _account_history_entries(mock_state, email: str) -> list[tuple[str, str, int, bytes]]:
    target = email.lower()
    return [
        entry
        for entry in mock_state.history_snapshot()
        if str(entry[0]).lower() == target
    ]


def _wait_switch_dialog_probe_ready(browser, profiles_gate, tabs_mod, stage: str) -> None:
    """Wait until the switch/combine confirmation dialog is open and its probe finished."""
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


def run_inv7_inv8_part2c(
    sync_browser_exe: Path,
    override: Path | None,
    helper_bin: Path,
    mock_base_url: str,
    mock_state,
    mock_mod,
    fx: dict[str, tuple[str, str]],
    profiles_gate,
    tabs_mod,
    *,
    inv2_first_upload_s: float = 6.0,
) -> dict[str, Any]:
    """Run INV7 (Space cross-profile move + move-back) and INV8 (Sign Out ->
    staged switch cancel 0-upload -> staged switch confirm + auto-enable ->
    paused Profile 1 combine).
    """
    safe_base = p2p.validate_loopback_base_url(mock_base_url)
    mp_extra = {
        "extra_args": [
            MULTI_PROFILE_FEATURE_FLAG,
            f"--zan-sync-loopback-base={safe_base}",
        ]
    }
    report: dict[str, Any] = {}

    with profiles_gate.scratch("mp-sync-part2c-") as data_dir:
        # Bootstrap synced Default + Profile 1 under ALICE_PART2C_EMAIL (isolated from INV2-INV6).
        alice_dev_id = p2p.sign_in_profile_to_mock_google(
            str(helper_bin),
            mock_base_url,
            mock_state,
            mock_mod,
            data_dir,
            DEFAULT_SLUG,
            ALICE_PART2C_EMAIL,
        )
        p2p.enable_profile_sync_spaces(data_dir, DEFAULT_PROFILE_ID)

        url_move, title_move = fx["inv7_move_pin"]
        url_p1, title_p1 = fx["inv7_p1_pin"]
        url_tomb, title_tomb = fx["inv8_def_tomb"]
        url_a3_pre, title_a3_pre = fx["inv8_a3_pre"]
        url_a3_post, title_a3_post = fx["inv8_a3_post"]
        url_p1_paused, title_p1_paused = fx["inv8_p1_paused"]
        url_def_anchor, title_def_anchor = fx["inv8_def_anchor"]
        inv8_hold_s = max(8.0, min(14.0, inv2_first_upload_s * 1.5))

        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV7 Bootstrap Default",
            **mp_extra,
        ) as br_boot:
            _create_named_profile_in_settings(br_boot, profiles_gate, PROFILE_1_NAME)
            # Ensure Default has at least 2 Spaces so Set Profile is enabled on MOVE_SPACE_NAME
            # (UI hides Set Profile on a Profile's last remaining Space).
            _create_space_in_settings(
                br_boot, profiles_gate, "SyncKeepSpace", DEFAULT_PROFILE_ID
            )
            move_space_id = _create_space_in_settings(
                br_boot, profiles_gate, MOVE_SPACE_NAME, DEFAULT_PROFILE_ID
            )
            # Switch to the newly created Space so our test pin lives inside MOVE_SPACE_NAME.
            br_boot.desktop.click(br_boot.control("Space " + MOVE_SPACE_NAME, sidebar=True))
            move_pin_id = _pin_and_capture_id(
                br_boot, profiles_gate, tabs_mod, data_dir, DEFAULT_PROFILE_ID, url_move, title_move
            )

            def _default_synced_with_move_space() -> bool:
                ist = _read_install_state(data_dir)
                if not ist.get("migrated") or ist.get("signed_out"):
                    return False
                doc = _find_bucket_spaces_doc(mock_state.account_files(ALICE_PART2C_EMAIL), alice_dev_id)
                return _has_live_space_in_spaces_doc(
                    doc, move_space_id
                ) and p2p._has_live_pin_in_spaces_doc(
                    doc, move_pin_id, url_move, space_id=move_space_id
                )

            profiles_gate.until(
                "INV7 Default migrated and uploaded test Space + pin to primary bucket",
                _default_synced_with_move_space,
                br_boot.proc,
                seconds=45,
            )
            br_boot.check("INV7 Default bootstrap complete")

        names = profiles_gate.names_on_disk(data_dir)
        default_display_name = names.get(DEFAULT_PROFILE_ID) or DEFAULT_PROFILE_ID
        profile_1_id = _find_profile_id_by_name(names, PROFILE_1_NAME)
        slug_p1 = _profile_slug(profile_1_id)

        # Launch Profile 1 so it auto-inherits ALICE_PART2C_EMAIL and establishes its p_* bucket.
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=profile_1_id,
            title="INV7 Bootstrap Profile 1",
            **mp_extra,
        ) as br_p1_boot:
            # Ensure Profile 1 has its own Space so moving MOVE_SPACE_NAME back to Default
            # leaves Profile 1 with another Space (enabling Set Profile on the return move).
            _create_space_in_settings(
                br_p1_boot, profiles_gate, "SyncWorkKeepSpace", profile_1_id
            )
            p1_pin_id = _pin_and_capture_id(
                br_p1_boot, profiles_gate, tabs_mod, data_dir, profile_1_id, url_p1, title_p1
            )

            def _p1_inherited_and_synced() -> str | None:
                ist = _read_install_state(data_dir)
                bindings = ist.get("dir_bindings")
                if not isinstance(bindings, dict):
                    return None
                bid = str(bindings.get(slug_p1) or "")
                if not SECONDARY_BUCKET_RE.match(bid):
                    return None
                af = mock_state.account_files(ALICE_PART2C_EMAIL)
                doc = _find_bucket_spaces_doc(af, alice_dev_id, bid)
                if not p2p._has_live_pin_in_spaces_doc(doc, p1_pin_id, url_p1):
                    return None
                idx_doc = _find_device_index_doc(af, alice_dev_id)
                if _profile_index_entry(idx_doc, bid) is None:
                    return None
                return bid

            p1_alice_bucket = profiles_gate.until(
                f"INV7 Profile 1 inherited {ALICE_PART2C_EMAIL} and synced secondary bucket",
                _p1_inherited_and_synced,
                br_p1_boot.proc,
                seconds=45,
            )
            p1_idx_entry = _profile_index_entry(
                _find_device_index_doc(mock_state.account_files(ALICE_PART2C_EMAIL), alice_dev_id),
                p1_alice_bucket,
            )
            if not p1_idx_entry or p1_idx_entry.get("name") != PROFILE_1_NAME:
                raise AssertionError(
                    f"INV7 failed: expected cloud index.json profile {p1_alice_bucket!r} "
                    f"name={PROFILE_1_NAME!r} (not placeholder slug {slug_p1!r}), got {p1_idx_entry!r}"
                )
            br_p1_boot.check("INV7 Profile 1 bootstrap complete")

        # ---- INV7 Action 1: Move MOVE_SPACE_NAME from Default -> Profile 1 ----
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV7 Move Space Default -> P1",
            **mp_extra,
        ) as br_mv1:
            _move_space_profile_via_ui(
                br_mv1, profiles_gate, tabs_mod, MOVE_SPACE_NAME, PROFILE_1_NAME
            )

            def _moved_to_p1_on_drive() -> int | None:
                af = mock_state.account_files(ALICE_PART2C_EMAIL)
                dst_doc = _find_bucket_spaces_doc(af, alice_dev_id, p1_alice_bucket)
                src_doc = _find_bucket_spaces_doc(af, alice_dev_id, "primary")
                idx_doc = _find_device_index_doc(af, alice_dev_id)
                owner = _space_owner_entry(idx_doc, move_space_id)
                if not owner or owner.get("profile_id") != p1_alice_bucket or owner.get("deleted_at_ms"):
                    return None
                if not _has_live_space_in_spaces_doc(dst_doc, move_space_id):
                    return None
                if not p2p._has_live_pin_in_spaces_doc(
                    dst_doc, move_pin_id, url_move, space_id=move_space_id
                ):
                    return None
                if p2p._has_live_pin_in_spaces_doc(src_doc, move_pin_id, url_move):
                    return None
                if not _has_tombstoned_space_in_spaces_doc(src_doc, move_space_id):
                    return None
                ts = owner.get("updated_at_ms")
                return int(ts) if isinstance(ts, (int, float)) else 0

            owner_ts_p1 = profiles_gate.until(
                "INV7 Action 1: Space moved to Profile 1 bucket, index.json space_owners updated, source tombstoned",
                _moved_to_p1_on_drive,
                br_mv1.proc,
                seconds=45,
            )
            br_mv1.check("INV7 Action 1 complete")

        # ---- INV7 Action 2: Move MOVE_SPACE_NAME BACK from Profile 1 -> Default ----
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=profile_1_id,
            title="INV7 Move Space P1 -> Default",
            **mp_extra,
        ) as br_mv2:
            _move_space_profile_via_ui(
                br_mv2, profiles_gate, tabs_mod, MOVE_SPACE_NAME, default_display_name
            )

            def _moved_back_to_default_on_drive() -> int | None:
                af = mock_state.account_files(ALICE_PART2C_EMAIL)
                dst_doc = _find_bucket_spaces_doc(af, alice_dev_id, "primary")
                src_doc = _find_bucket_spaces_doc(af, alice_dev_id, p1_alice_bucket)
                idx_doc = _find_device_index_doc(af, alice_dev_id)
                owner = _space_owner_entry(idx_doc, move_space_id)
                primary_id = str((idx_doc or {}).get("primary_profile_id") or "")
                if not primary_id or not owner or owner.get("profile_id") != primary_id or owner.get("deleted_at_ms"):
                    return None
                ts = owner.get("updated_at_ms")
                if not isinstance(ts, (int, float)) or int(ts) <= owner_ts_p1:
                    return None
                if not _has_live_space_in_spaces_doc(dst_doc, move_space_id):
                    return None
                if not p2p._has_live_pin_in_spaces_doc(
                    dst_doc, move_pin_id, url_move, space_id=move_space_id
                ):
                    return None
                if p2p._has_live_pin_in_spaces_doc(src_doc, move_pin_id, url_move):
                    return None
                if not _has_tombstoned_space_in_spaces_doc(src_doc, move_space_id):
                    return None
                return int(ts)

            owner_ts_back = profiles_gate.until(
                "INV7 Action 2: Space moved back to Default primary bucket, index.json space_owners restored, zero data loss",
                _moved_back_to_default_on_drive,
                br_mv2.proc,
                seconds=45,
            )
            br_mv2.check("INV7 Action 2 complete")

        _assert_zero_crash_dumps(data_dir, "INV7")
        report["inv7_space_cross_profile_move_and_return"] = {
            "status": "PASS",
            "space_id": move_space_id,
            "move_pin_id": move_pin_id,
            "p1_bucket_id": p1_alice_bucket,
            "p1_index_name": p1_idx_entry["name"],
            "owner_ts_to_p1": owner_ts_p1,
            "owner_ts_back_to_default": owner_ts_back,
        }
        print(
            f"[INV7] PASS space={move_space_id} moved Default->{p1_alice_bucket} (ts={owner_ts_p1}) "
            f"and back to primary (ts={owner_ts_back}) with zero data loss",
            flush=True,
        )

        # ---- INV8: Sign Out -> Post-Signout Tombstone -> Staged Switch Cancel (0 upload) -> Confirm + Auto-Enable -> Profile Combine ----
        # Step 0: Sign out from ALICE_PART2C_EMAIL in real Settings -> Sync UI, then create a fresh
        # Default pin tombstone AFTER sign-out so INV8 Action 4 proves ClearSyncTombstones (not logout)
        # cleared it.
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV8 Sign Out",
            **mp_extra,
        ) as br_signout:
            s5.sign_out_in_settings(
                br_signout,
                profiles_gate,
                data_dir,
                profile_id=DEFAULT_PROFILE_ID,
                profile_slug=DEFAULT_SLUG,
                multi_profile=True,
            )
            if not bool(_read_install_state(data_dir).get("signed_out", False)):
                raise AssertionError(
                    f"INV8 precondition failed: install_state.json not signed_out: {_read_install_state(data_dir)}"
                )
            tomb_pin_id = _pin_and_capture_id(
                br_signout, profiles_gate, tabs_mod, data_dir, DEFAULT_PROFILE_ID, url_tomb, title_tomb
            )
            p2p._unpin_tab_in_profile(br_signout, profiles_gate, tabs_mod, title_tomb)
            profiles_gate.until(
                f"INV8 post-signout tombstone persisted for {tomb_pin_id}",
                lambda: (
                    (st := _read_valid_profile_store_or_none(data_dir, DEFAULT_PROFILE_ID)) is not None
                    and tomb_pin_id in p2p.tombstone_ids(st)
                ),
                br_signout.proc,
                seconds=20,
            )
            br_signout.check("INV8 sign-out and post-signout tombstone complete")

        if _account_history_entries(mock_state, BOB_PART2C_EMAIL) or mock_state.account_files(BOB_PART2C_EMAIL):
            raise AssertionError(
                f"INV8 Action 3 precondition failed: {BOB_PART2C_EMAIL} already has Drive data"
            )

        # Action 3: Staged switch to BOB_PART2C_EMAIL (helper --stage-switch) -> local pin + calibrated hold
        #           before Cancel (0 uploads while staged) -> open real UI -> pendingSwitch probe settles ->
        #           Cancel -> close Settings -> local pin + calibrated hold with 0 zan-sync procs -> 0 uploads.
        _stage_account_switch_via_cli(
            helper_bin, mock_base_url, mock_state, mock_mod, data_dir, BOB_PART2C_EMAIL
        )
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV8 Action 3 Staged Switch Cancel",
            **mp_extra,
        ) as br_a3:
            _pin_and_capture_id(
                br_a3, profiles_gate, tabs_mod, data_dir, DEFAULT_PROFILE_ID, url_a3_pre, title_a3_pre
            )
            _hold_and_assert_alive(br_a3, inv8_hold_s, "INV8 Action 3 pre-cancel staged hold")
            if _account_history_entries(mock_state, BOB_PART2C_EMAIL) or mock_state.account_files(BOB_PART2C_EMAIL):
                raise AssertionError(
                    f"INV8 Action 3 pre-cancel failed: staged switch uploaded to {BOB_PART2C_EMAIL} before authorization: "
                    f"{[(n, v) for _, n, v, _ in _account_history_entries(mock_state, BOB_PART2C_EMAIL)]}"
                )
            br_a3.open_settings()
            _wait_switch_dialog_probe_ready(br_a3, profiles_gate, tabs_mod, "INV8 Action 3")
            br_a3.click("Cancel", control_type="Button", invoke=True)
            profiles_gate.until(
                "INV8 Action 3: Cancel closed dialog and cleared staged_switch",
                lambda: not tabs_mod.find_control(br_a3.desktop, "Combine and Sync", "Button")
                and "staged_switch" not in _read_install_state(data_dir)
                and bool(_read_install_state(data_dir).get("signed_out", False)),
                br_a3.proc,
                seconds=25,
            )
            profiles_gate.close_settings(br_a3, "INV8 Action 3 close settings after Cancel")
            _pin_and_capture_id(
                br_a3, profiles_gate, tabs_mod, data_dir, DEFAULT_PROFILE_ID, url_a3_post, title_a3_post
            )
            _hold_and_assert_alive(
                br_a3,
                inv8_hold_s,
                "INV8 Action 3 post-cancel hold",
                forbid_sync_procs_dir=data_dir,
            )
            cancel_bob_uploads = len(_account_history_entries(mock_state, BOB_PART2C_EMAIL))
            if cancel_bob_uploads != 0 or mock_state.account_files(BOB_PART2C_EMAIL):
                raise AssertionError(
                    f"INV8 Action 3 failed: Cancel leaked upload(s) to {BOB_PART2C_EMAIL}: "
                    f"{[(n, v) for _, n, v, _ in _account_history_entries(mock_state, BOB_PART2C_EMAIL)]}"
                )
            br_a3.check("INV8 Action 3 complete")
        print(
            f"[INV8-A3] PASS staged switch to bob cancelled with 0 uploads (hold_s={inv8_hold_s:.2f})",
            flush=True,
        )

        # Action 4 & 5: Staged switch to BOB_PART2C_EMAIL -> Combine and Sync -> ClearSyncTombstones + enabled=true
        #               + Default uploads to bob primary -> actually open paused Profile 1 window, pin a tab,
        #               return to Default, pin a positive anchor tab and wait for Default anchor upload to Bob
        #               (proving a full sync cycle ran with 0 paused Profile 1 cross-writes, zero sleep)
        #               -> Settings -> Sync -> Start Syncing SyncWork -> Combine and Sync -> Profile 1 unpaused!
        _stage_account_switch_via_cli(
            helper_bin, mock_base_url, mock_state, mock_mod, data_dir, BOB_PART2C_EMAIL
        )
        a5_hist_watermark = {"count": 0}
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV8 Action 4 Confirm & Action 5 Profile Combine",
            **mp_extra,
        ) as br_inv8:
            default_window_ids = profiles_gate.until(
                "INV8 Default window active via CDP",
                lambda: _distinct_browser_window_ids(br_inv8),
                br_inv8.proc,
                seconds=20,
            )
            br_inv8.open_settings()
            _wait_switch_dialog_probe_ready(br_inv8, profiles_gate, tabs_mod, "INV8 Action 4")

            def _inv8_a4_before_dispatch() -> None:
                bob_hist = _account_history_entries(mock_state, BOB_PART2C_EMAIL)
                if bob_hist or mock_state.account_files(BOB_PART2C_EMAIL):
                    raise AssertionError(
                        f"INV8 Action 4 pre-click failed: premature upload(s) to {BOB_PART2C_EMAIL} before Combine and Sync: "
                        f"{[(n, v) for _, n, v, _ in bob_hist]}"
                    )
                tombs_pre = p2p.tombstone_ids(_read_valid_profile_store(data_dir, DEFAULT_PROFILE_ID))
                if tomb_pin_id not in tombs_pre:
                    raise AssertionError(
                        f"INV8 Action 4 pre-click failed: expected post-signout tombstone {tomb_pin_id!r} "
                        f"in Default store before Combine and Sync, got {sorted(tombs_pre)!r}"
                    )

            br_inv8.click(
                "Combine and Sync",
                control_type="Button",
                invoke=True,
                before_dispatch=_inv8_a4_before_dispatch,
            )

            def _bob_switch_confirmed_and_default_uploaded() -> str | None:
                ist = _read_install_state(data_dir)
                if ist.get("signed_out") or "staged_switch" in ist:
                    return None
                if str(ist.get("account_email", "")).lower() != BOB_PART2C_EMAIL:
                    return None
                gsync = _read_global_install_sync(data_dir)
                if not gsync.get("enabled") or str(gsync.get("accountEmail", "")).lower() != BOB_PART2C_EMAIL:
                    return None
                store = _read_valid_profile_store_or_none(data_dir, DEFAULT_PROFILE_ID)
                if store is None:
                    return None
                if p2p.tombstone_ids(store):
                    return None
                bob_dev = str(ist.get("device_id") or "")
                if not bob_dev:
                    return None
                doc = _find_bucket_spaces_doc(mock_state.account_files(BOB_PART2C_EMAIL), bob_dev, "primary")
                if not _has_live_space_in_spaces_doc(doc, move_space_id):
                    return None
                if not p2p._has_live_pin_in_spaces_doc(
                    doc, move_pin_id, url_move, space_id=move_space_id
                ):
                    return None
                return bob_dev

            bob_dev_id = profiles_gate.until(
                "INV8 Action 4: Combine and Sync cleared tombstones, enabled sync for bob, uploaded Default",
                _bob_switch_confirmed_and_default_uploaded,
                br_inv8.proc,
                seconds=45,
            )

            # Actually open paused Profile 1 window and write a new pin, then return to Default and
            # pin a positive anchor tab until Default uploads it to Bob (proving paused Profile 1 did
            # not upload even when open & mutated across a complete sync cycle, with zero sleep).
            profiles_gate.close_settings(
                br_inv8, "INV8 Action 4 close settings before paused Profile 1 probe"
            )
            _switch_active_profile_window(
                br_inv8,
                profiles_gate,
                tabs_mod,
                PROFILE_1_NAME,
                default_display_name,
                keep_settings_open=False,
            )
            dual_window_ids = profiles_gate.until(
                "INV8 Action 4 both Default and paused Profile 1 windows alive",
                lambda: (
                    wids
                    if len(wids := _distinct_browser_window_ids(br_inv8)) >= 2
                    and default_window_ids.issubset(wids)
                    else None
                ),
                br_inv8.proc,
                seconds=20,
            )
            p1_window_ids = dual_window_ids - default_window_ids
            p1_paused_pin_id = _pin_and_capture_id(
                br_inv8,
                profiles_gate,
                tabs_mod,
                data_dir,
                profile_1_id,
                url_p1_paused,
                title_p1_paused,
                target_window_ids=p1_window_ids,
            )
            _switch_active_profile_window(
                br_inv8,
                profiles_gate,
                tabs_mod,
                default_display_name,
                PROFILE_1_NAME,
                keep_settings_open=False,
            )
            def_anchor_pin_id = _pin_and_capture_id(
                br_inv8,
                profiles_gate,
                tabs_mod,
                data_dir,
                DEFAULT_PROFILE_ID,
                url_def_anchor,
                title_def_anchor,
                target_window_ids=default_window_ids,
            )
            profiles_gate.until(
                "INV8 Action 4 positive anchor: Default anchor pin uploaded to Bob primary bucket",
                lambda: p2p._has_live_pin_in_spaces_doc(
                    _find_bucket_spaces_doc(mock_state.account_files(BOB_PART2C_EMAIL), bob_dev_id, "primary"),
                    def_anchor_pin_id,
                    url_def_anchor,
                ),
                br_inv8.proc,
                seconds=45,
            )

            # Verify full BOB_PART2C_EMAIL upload history has 0 leaked tombstones and 0 paused Profile 1 writes.
            bob_hist_a4 = _account_history_entries(mock_state, BOB_PART2C_EMAIL)
            if not bob_hist_a4:
                raise AssertionError(f"INV8 Action 4 failed: expected upload history for {BOB_PART2C_EMAIL}")
            for hist_email, hist_name, hist_ver, hist_raw in bob_hist_a4:
                p2p._assert_payload_no_leak(
                    f"{hist_email} v{hist_ver}", hist_name, hist_raw, (tomb_pin_id, url_tomb)
                )
                p2p._assert_payload_no_leak(
                    f"{hist_email} v{hist_ver}",
                    hist_name,
                    hist_raw,
                    (p1_pin_id, url_p1, p1_paused_pin_id, url_p1_paused),
                )
                if "/profiles/" in hist_name:
                    raise AssertionError(
                        f"INV8 Action 4 failed: paused Profile 1 wrote secondary bucket to {BOB_PART2C_EMAIL}: {hist_name}"
                    )
            print(
                f"[INV8-A4] PASS Combine and Sync cleared tombstone {tomb_pin_id}, enabled {BOB_PART2C_EMAIL} "
                f"(dev={bob_dev_id}), Default uploaded anchor {def_anchor_pin_id}, opened Profile 1 "
                f"(mutated {p1_paused_pin_id}) stayed paused with 0 cross-writes",
                flush=True,
            )

            # Action 5: Settings -> Sync -> Start Syncing SyncWork -> probe -> Combine and Sync -> Profile 1 unpaused!
            start_sync_p1_btn = "Start Syncing " + PROFILE_1_NAME
            s5._open_sync_settings_page(br_inv8, profiles_gate)
            profiles_gate.until(
                f"INV8 Action 5: {start_sync_p1_btn!r} visible in Not syncing card",
                lambda: bool(tabs_mod.find_control(br_inv8.desktop, start_sync_p1_btn, "Button")),
                br_inv8.proc,
                seconds=25,
            )
            br_inv8.click(start_sync_p1_btn, control_type="Button", invoke=True)
            _wait_switch_dialog_probe_ready(br_inv8, profiles_gate, tabs_mod, "INV8 Action 5")

            def _inv8_a5_before_dispatch() -> None:
                bob_hist = _account_history_entries(mock_state, BOB_PART2C_EMAIL)
                a5_hist_watermark["count"] = len(bob_hist)
                for hist_email, hist_name, hist_ver, hist_raw in bob_hist:
                    if "/profiles/" in hist_name:
                        raise AssertionError(
                            f"INV8 Action 5 pre-click failed: secondary bucket written before Combine and Sync: {hist_name}"
                        )
                    p2p._assert_payload_no_leak(
                        f"{hist_email} v{hist_ver}",
                        hist_name,
                        hist_raw,
                        (p1_pin_id, url_p1, p1_paused_pin_id, url_p1_paused),
                    )
                ist_pre = _read_install_state(data_dir)
                paused_pre = ist_pre.get("paused_foreign_dirs")
                if not isinstance(paused_pre, list) or slug_p1 not in paused_pre:
                    raise AssertionError(
                        f"INV8 Action 5 pre-click failed: expected {slug_p1!r} in paused_foreign_dirs "
                        f"before Combine and Sync, got {paused_pre!r}"
                    )

            br_inv8.click(
                "Combine and Sync",
                control_type="Button",
                invoke=True,
                before_dispatch=_inv8_a5_before_dispatch,
            )

            def _p1_unpaused_after_combine() -> bool:
                ist = _read_install_state(data_dir)
                if str(ist.get("account_email", "")).lower() != BOB_PART2C_EMAIL:
                    return False
                if str(ist.get("device_id") or "") != bob_dev_id:
                    return False
                paused = ist.get("paused_foreign_dirs")
                if isinstance(paused, list) and slug_p1 in paused:
                    return False
                if tabs_mod.find_control(br_inv8.desktop, start_sync_p1_btn, "Button"):
                    return False
                return True

            profiles_gate.until(
                "INV8 Action 5: Profile 1 combine confirmed and unpaused in install_state",
                _p1_unpaused_after_combine,
                br_inv8.proc,
                seconds=35,
            )
            br_inv8.check("INV8 Actions 3-5 UI complete")

        # Launch Profile 1 window so it binds its secondary bucket on BOB_PART2C_EMAIL
        # and uploads its Spaces/pins to that independent secondary bucket.
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=profile_1_id,
            title="INV8 Action 5 Profile 1 Sync to Bob",
            **mp_extra,
        ) as br_p1_bob:
            def _p1_bound_and_uploaded_to_bob() -> str | None:
                ist = _read_install_state(data_dir)
                if str(ist.get("account_email", "")).lower() != BOB_PART2C_EMAIL:
                    return None
                if str(ist.get("device_id") or "") != bob_dev_id:
                    return None
                bindings = ist.get("dir_bindings")
                if not isinstance(bindings, dict):
                    return None
                bid = str(bindings.get(slug_p1) or "")
                if not SECONDARY_BUCKET_RE.match(bid):
                    return None
                p1_doc = _find_bucket_spaces_doc(
                    mock_state.account_files(BOB_PART2C_EMAIL), bob_dev_id, bid
                )
                if not p2p._has_live_pin_in_spaces_doc(p1_doc, p1_pin_id, url_p1):
                    return None
                if not p2p._has_live_pin_in_spaces_doc(p1_doc, p1_paused_pin_id, url_p1_paused):
                    return None
                return bid

            bob_p1_bucket = profiles_gate.until(
                f"INV8 Action 5: Profile 1 bound to secondary bucket and uploaded to {BOB_PART2C_EMAIL}",
                _p1_bound_and_uploaded_to_bob,
                br_p1_bob.proc,
                seconds=45,
            )
            br_p1_bob.check("INV8 Action 5 Profile 1 sync complete")

        # Assert a NEW post-confirm secondary-bucket write landed after Action 5 click,
        # Bob's primary bucket still holds Default's original pin without Profile 1 mixing,
        # and full BOB_PART2C_EMAIL upload history never carried the pre-switch tombstone.
        bob_hist_post = _account_history_entries(mock_state, BOB_PART2C_EMAIL)
        expected_p1_spaces_name = f"v1/devices/{bob_dev_id}/profiles/{bob_p1_bucket}/spaces.json"
        new_p1_writes = [
            raw
            for _, fname, _, raw in bob_hist_post[a5_hist_watermark["count"] :]
            if fname == expected_p1_spaces_name
        ]
        if not any(
            p2p._has_live_pin_in_spaces_doc(json.loads(raw.decode("utf-8")), p1_pin_id, url_p1)
            and p2p._has_live_pin_in_spaces_doc(
                json.loads(raw.decode("utf-8")), p1_paused_pin_id, url_p1_paused
            )
            for raw in new_p1_writes
            if raw
        ):
            raise AssertionError(
                f"INV8 Action 5 failed: no post-confirm write to {expected_p1_spaces_name} "
                f"with live pins {p1_pin_id} & {p1_paused_pin_id} after watermark {a5_hist_watermark['count']}"
            )
        bob_primary_name = f"v1/devices/{bob_dev_id}/spaces.json"
        bob_primary_matches = [
            meta
            for meta in mock_state.account_files(BOB_PART2C_EMAIL).values()
            if meta.get("name") == bob_primary_name
        ]
        if len(bob_primary_matches) != 1:
            raise AssertionError(
                f"INV8 Action 5 failed: expected unique {bob_primary_name}, got {len(bob_primary_matches)}"
            )
        bob_primary_raw = bob_primary_matches[0].get("content", b"")
        bob_primary_doc = json.loads(bob_primary_raw.decode("utf-8"))
        if not p2p._has_live_pin_in_spaces_doc(
            bob_primary_doc, move_pin_id, url_move, space_id=move_space_id
        ):
            raise AssertionError(
                f"INV8 Action 5 failed: Bob primary bucket lost Default pin {move_pin_id} ({url_move})"
            )
        p2p._assert_payload_no_leak(
            f"{BOB_PART2C_EMAIL} primary",
            bob_primary_name,
            bob_primary_raw,
            (p1_pin_id, url_p1, p1_paused_pin_id, url_p1_paused),
        )
        for hist_email, hist_name, hist_ver, hist_raw in bob_hist_post:
            p2p._assert_payload_no_leak(
                f"{hist_email} v{hist_ver}", hist_name, hist_raw, (tomb_pin_id, url_tomb)
            )

        _assert_zero_crash_dumps(data_dir, "INV8")
        report["inv8_staged_switch_and_profile_combine"] = {
            "status": "PASS",
            "staged_login_mode": "cli_stage_switch",
            "cleared_tombstone_pin_id": tomb_pin_id,
            "cancel_bob_uploads": cancel_bob_uploads,
            "hold_seconds": round(inv8_hold_s, 2),
            "bob_device_id": bob_dev_id,
            "bob_p1_bucket_id": bob_p1_bucket,
        }
        print(
            f"[INV8] PASS cancel(0 uploads, hold_s={inv8_hold_s:.2f}) -> "
            f"confirm({BOB_PART2C_EMAIL}, dev={bob_dev_id}, cleared_tomb={tomb_pin_id}) -> "
            f"profile combine(bucket={bob_p1_bucket})",
            flush=True,
        )

    return report


def run_inv2_inv3_inv4_inv6(
    sync_browser_exe: Path,
    override: Path | None,
    helper_bin: Path,
    mock_base_url: str,
    mock_state,
    mock_mod,
    fx: dict[str, tuple[str, str]],
    profiles_gate,
    tabs_mod,
) -> dict[str, Any]:
    """Run INV2 (migration), INV3 (Profile 1 inheritance + bucket isolation),
    INV4 (foreign Profile 2 isolation), and INV6 (secondary-window UI Sign Out).
    """
    safe_base = p2p.validate_loopback_base_url(mock_base_url)
    mp_extra = {
        "extra_args": [
            MULTI_PROFILE_FEATURE_FLAG,
            f"--zan-sync-loopback-base={safe_base}",
        ]
    }
    report: dict[str, Any] = {}

    with profiles_gate.scratch("mp-sync-main-") as data_dir:
        # ---- INV2: Legacy single-profile Default auto-migration ----
        legacy_dev_id = p2p.sign_in_profile_to_mock_google(
            str(helper_bin),
            mock_base_url,
            mock_state,
            mock_mod,
            data_dir,
            DEFAULT_SLUG,
            ALICE_EMAIL,
        )
        p2p.enable_profile_sync_spaces(data_dir, DEFAULT_PROFILE_ID)
        install_state_path = data_dir / "sync" / "install_state.json"
        if install_state_path.exists():
            raise AssertionError(
                f"INV2 precondition failed: {install_state_path} must not exist before migration"
            )

        url_def_1, title_def_1 = fx["def_1"]
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV2 Default Migration",
            **mp_extra,
        ) as br_def:
            inv2_t0 = time.monotonic()
            pin_def_1_id = _pin_and_capture_id(
                br_def, profiles_gate, tabs_mod, data_dir, DEFAULT_PROFILE_ID, url_def_1, title_def_1
            )

            def _inv2_migrated_and_uploaded() -> bool:
                ist = _read_install_state(data_dir)
                if not ist.get("migrated") or ist.get("signed_out"):
                    return False
                if str(ist.get("account_email", "")).lower() != ALICE_EMAIL:
                    return False
                dev_id = str(ist.get("device_id") or "")
                if not dev_id:
                    return False
                if dev_id != legacy_dev_id:
                    raise AssertionError(
                        f"INV2 failed: migrated device_id ({dev_id!r}) != legacy device_id ({legacy_dev_id!r}): {ist}"
                    )
                doc = _find_bucket_spaces_doc(mock_state.account_files(ALICE_EMAIL), dev_id)
                return p2p._has_live_pin_in_spaces_doc(doc, pin_def_1_id, url_def_1)

            profiles_gate.until(
                "INV2 legacy Default migrated to install_state.json and uploaded to primary bucket",
                _inv2_migrated_and_uploaded,
                br_def.proc,
                seconds=45,
            )
            inv2_first_upload_s = round(time.monotonic() - inv2_t0, 2)
            ist_inv2 = _read_install_state(data_dir)
            gsync_inv2 = _read_global_install_sync(data_dir)
            if not gsync_inv2.get("migrated") or not gsync_inv2.get("enabled"):
                raise AssertionError(
                    f"INV2 failed: Zan/global.json installSync not migrated/enabled: {gsync_inv2}"
                )
            if str(gsync_inv2.get("accountEmail", "")).lower() != ALICE_EMAIL:
                raise AssertionError(
                    f"INV2 failed: Zan/global.json accountEmail mismatch: {gsync_inv2}"
                )
            install_dev_id = str(ist_inv2.get("device_id") or "")
            if install_dev_id != legacy_dev_id:
                raise AssertionError(
                    f"INV2 failed: migrated device_id ({install_dev_id!r}) != legacy device_id ({legacy_dev_id!r}): {ist_inv2}"
                )

            # Create secondary profiles in Chromium Local State while Default is open.
            _create_named_profile_in_settings(br_def, profiles_gate, PROFILE_1_NAME)
            _create_named_profile_in_settings(br_def, profiles_gate, PROFILE_2_NAME)
            br_def.check("INV2 complete")

        _assert_zero_crash_dumps(data_dir, "INV2")
        report["inv2_legacy_migration"] = {
            "status": "PASS",
            "device_id": install_dev_id,
            "pin_def_1_id": pin_def_1_id,
            "first_upload_seconds": inv2_first_upload_s,
        }
        print(
            f"[INV2] PASS migrated default -> device_id={install_dev_id} "
            f"first_upload_s={inv2_first_upload_s}",
            flush=True,
        )

        names = profiles_gate.names_on_disk(data_dir)
        profile_1_id = _find_profile_id_by_name(names, PROFILE_1_NAME)
        profile_2_id = _find_profile_id_by_name(names, PROFILE_2_NAME)
        slug_p1 = _profile_slug(profile_1_id)
        slug_p2 = _profile_slug(profile_2_id)

        # ---- INV3: Zero-state Profile 1 auto-inheritance & independent bucket isolation ----
        p1_sync_dir = data_dir / "sync" / "profiles" / slug_p1
        if p1_sync_dir.exists():
            raise AssertionError(
                f"INV3 precondition failed: zero-state {p1_sync_dir} already exists"
            )

        url_p1_1, title_p1_1 = fx["p1_1"]
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=profile_1_id,
            title="INV3 Profile 1 Inherit",
            **mp_extra,
        ) as br_p1:
            pin_p1_1_id = _pin_and_capture_id(
                br_p1, profiles_gate, tabs_mod, data_dir, profile_1_id, url_p1_1, title_p1_1
            )

            def _inv3_inherited_and_bucketed() -> str | None:
                ist = _read_install_state(data_dir)
                bindings = ist.get("dir_bindings")
                if not isinstance(bindings, dict):
                    return None
                bid = str(bindings.get(slug_p1) or "")
                if not SECONDARY_BUCKET_RE.match(bid):
                    return None
                doc = _find_bucket_spaces_doc(
                    mock_state.account_files(ALICE_EMAIL), install_dev_id, bid
                )
                return bid if p2p._has_live_pin_in_spaces_doc(doc, pin_p1_1_id, url_p1_1) else None

            p1_bucket_id = profiles_gate.until(
                "INV3 Profile 1 auto-inherited alice@example.com and uploaded to secondary p_* bucket",
                _inv3_inherited_and_bucketed,
                br_p1.proc,
                seconds=45,
            )
            br_p1.check("INV3 complete")

        # Strict two-bucket isolation assertions on loopback mock Drive.
        alice_files = mock_state.account_files(ALICE_EMAIL)
        primary_doc = _find_bucket_spaces_doc(alice_files, install_dev_id, "primary")
        secondary_doc = _find_bucket_spaces_doc(alice_files, install_dev_id, p1_bucket_id)
        if not p2p._has_live_pin_in_spaces_doc(primary_doc, pin_def_1_id, url_def_1):
            raise AssertionError(f"INV3 failed: primary bucket missing Default pin: {primary_doc}")
        if not p2p._has_live_pin_in_spaces_doc(secondary_doc, pin_p1_1_id, url_p1_1):
            raise AssertionError(f"INV3 failed: secondary bucket {p1_bucket_id} missing P1 pin: {secondary_doc}")
        p2p._assert_payload_no_leak(
            "primary_bucket", "spaces.json", json.dumps(primary_doc), (pin_p1_1_id, url_p1_1)
        )
        p2p._assert_payload_no_leak(
            f"secondary_bucket_{p1_bucket_id}",
            "spaces.json",
            json.dumps(secondary_doc),
            (pin_def_1_id, url_def_1),
        )
        _assert_zero_crash_dumps(data_dir, "INV3")
        report["inv3_secondary_inheritance_and_bucket_isolation"] = {
            "status": "PASS",
            "profile_1_id": profile_1_id,
            "bucket_id": p1_bucket_id,
        }
        print(
            f"[INV3] PASS {profile_1_id} inherited {ALICE_EMAIL} -> bucket={p1_bucket_id}",
            flush=True,
        )

        # ---- INV4: Foreign account Profile 2 strict isolation ----
        # Pre-seed Profile 2 with bob@example.com in legacy profile sync dir (without touching install_state.json).
        p2p.sign_in_profile_to_mock_google(
            str(helper_bin),
            mock_base_url,
            mock_state,
            mock_mod,
            data_dir,
            slug_p2,
            BOB_EMAIL,
        )
        if mock_state.account_files(BOB_EMAIL):
            raise AssertionError("INV4 precondition failed: bob@example.com already has Drive files")

        url_p2, title_p2 = fx["p2_foreign"]
        inv4_hold_s = max(8.0, 2.0 * float(inv2_first_upload_s))
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=profile_2_id,
            title="INV4 Profile 2 Foreign",
            **mp_extra,
        ) as br_p2:
            pin_p2_id = _pin_and_capture_id(
                br_p2, profiles_gate, tabs_mod, data_dir, profile_2_id, url_p2, title_p2
            )
            _hold_and_assert_alive(
                br_p2,
                inv4_hold_s,
                "INV4 foreign profile hold",
                forbid_sync_procs_dir=data_dir,
            )
            br_p2.check("INV4 complete")

        bob_drive_files = len(mock_state.account_files(BOB_EMAIL))
        if bob_drive_files:
            raise AssertionError(
                f"INV4 failed: foreign Profile 2 uploaded to {BOB_EMAIL}: "
                f"{[m.get('name') for m in mock_state.account_files(BOB_EMAIL).values()]}"
            )
        p2p._assert_no_cross_account_leak(
            ALICE_EMAIL, mock_state.account_files(ALICE_EMAIL), (pin_p2_id, url_p2)
        )
        for hist_email, hist_name, hist_ver, hist_raw in mock_state.history_snapshot():
            if hist_email == BOB_EMAIL:
                raise AssertionError(
                    f"INV4 failed: historical upload to {BOB_EMAIL}: {hist_name} v{hist_ver}"
                )
            p2p._assert_payload_no_leak(
                f"{hist_email} v{hist_ver}", hist_name, hist_raw, (pin_p2_id, url_p2)
            )
        ist_inv4 = _read_install_state(data_dir)
        bindings_inv4 = ist_inv4.get("dir_bindings") or {}
        if slug_p2 in bindings_inv4:
            raise AssertionError(
                f"INV4 failed: foreign {slug_p2} must not be bound in install_state.json: {bindings_inv4}"
            )
        _assert_zero_crash_dumps(data_dir, "INV4")
        report["inv4_foreign_profile_isolation"] = {
            "status": "PASS",
            "profile_2_id": profile_2_id,
            "bob_drive_files": bob_drive_files,
            "hold_seconds": round(inv4_hold_s, 2),
        }
        print(
            f"[INV4] PASS foreign {profile_2_id} ({BOB_EMAIL}) strictly isolated "
            f"(hold_s={inv4_hold_s:.2f})",
            flush=True,
        )

        # ---- INV6: Dual-active concurrent windows (Default + Profile 1) -> secondary UI Sign Out ----
        url_p1_post, title_p1_post = fx["p1_post_signout"]
        url_def_post, title_def_post = fx["def_post_signout"]

        # Precondition: Default must currently be signed in (NOT already signed_out) before secondary Sign Out.
        def_status_pre = s5.read_status_json(data_dir, slug=DEFAULT_SLUG)
        if (
            def_status_pre.get("state") == "signed_out"
            or not def_status_pre.get("state")
            or str(def_status_pre.get("account_email", "")).lower() != ALICE_EMAIL
        ):
            raise AssertionError(
                f"INV6 precondition failed: Default status.json must be active/signed-in before Sign Out: {def_status_pre}"
            )
        print(
            f"[INV6] verified pre-signout active state: default_state={def_status_pre.get('state')!r} "
            f"account={def_status_pre.get('account_email')!r}",
            flush=True,
        )

        default_display_name = names.get(DEFAULT_PROFILE_ID) or DEFAULT_PROFILE_ID
        with profiles_gate.launch(
            sync_browser_exe,
            data_dir,
            override,
            profile_id=DEFAULT_PROFILE_ID,
            title="INV6 Dual-Active Sign Out",
            **mp_extra,
        ) as br_dual:
            default_window_ids = profiles_gate.until(
                "INV6 Default window active via CDP",
                lambda: _distinct_browser_window_ids(br_dual),
                br_dual.proc,
                seconds=20,
            )

            # Open secondary Profile 1 window via Settings -> Switch while keeping Default alive.
            _switch_active_profile_window(
                br_dual,
                profiles_gate,
                tabs_mod,
                PROFILE_1_NAME,
                default_display_name,
                keep_settings_open=True,
            )
            dual_window_ids = profiles_gate.until(
                "INV6 both Default and Profile 1 windows simultaneously alive",
                lambda: (
                    wids
                    if len(wids := _distinct_browser_window_ids(br_dual)) >= 2
                    and default_window_ids.issubset(wids)
                    else None
                ),
                br_dual.proc,
                seconds=20,
            )
            p1_window_ids = dual_window_ids - default_window_ids
            print(
                f"[INV6] dual-active concurrent windows live: "
                f"default_windows={sorted(default_window_ids)} "
                f"p1_windows={sorted(p1_window_ids)} active_profile={profile_1_id}",
                flush=True,
            )

            # Click real UI Sign Out in the secondary Profile 1 window while Default window is still live.
            s5.sign_out_in_settings(
                br_dual,
                profiles_gate,
                data_dir,
                profile_id=profile_1_id,
                profile_slug=slug_p1,
                multi_profile=True,
            )

            # Verify BOTH windows remain open AND both Default + Profile 1 converge to signed_out live.
            still_open_wids = _distinct_browser_window_ids(br_dual)
            if len(still_open_wids) < 2 or not default_window_ids.issubset(still_open_wids):
                raise AssertionError(
                    f"INV6 failed: expected both windows still alive after Sign Out, got {sorted(still_open_wids)}"
                )
            profiles_gate.until(
                "INV6 Default and Profile 1 status.json converged to signed_out while both windows alive",
                lambda: (
                    s5.read_status_json(data_dir, slug=DEFAULT_SLUG).get("state") == "signed_out"
                    and s5.read_status_json(data_dir, slug=slug_p1).get("state") == "signed_out"
                    and bool(_read_install_state(data_dir).get("signed_out", False))
                ),
                br_dual.proc,
                seconds=25,
            )
            uploads_after_signout = len(mock_state.history_snapshot())

            # Local write in secondary Profile 1 window after Sign Out -> 0 new uploads & 0 zan-sync procs.
            _pin_and_capture_id(
                br_dual,
                profiles_gate,
                tabs_mod,
                data_dir,
                profile_1_id,
                url_p1_post,
                title_p1_post,
                target_window_ids=p1_window_ids,
            )
            _hold_and_assert_alive(
                br_dual, 6.0, "INV6 Profile 1 dual-window post-signout hold", forbid_sync_procs_dir=data_dir
            )
            if len(mock_state.history_snapshot()) != uploads_after_signout:
                raise AssertionError(
                    f"INV6 failed: Profile 1 uploaded after Sign Out "
                    f"({uploads_after_signout} -> {len(mock_state.history_snapshot())})"
                )

            # Switch back to the STILL-ALIVE Default window and verify local write -> 0 new uploads & 0 procs.
            _switch_active_profile_window(
                br_dual,
                profiles_gate,
                tabs_mod,
                default_display_name,
                PROFILE_1_NAME,
                keep_settings_open=False,
            )
            _pin_and_capture_id(
                br_dual,
                profiles_gate,
                tabs_mod,
                data_dir,
                DEFAULT_PROFILE_ID,
                url_def_post,
                title_def_post,
                target_window_ids=default_window_ids,
            )
            _hold_and_assert_alive(
                br_dual, 6.0, "INV6 Default dual-window post-signout hold", forbid_sync_procs_dir=data_dir
            )
            if len(mock_state.history_snapshot()) != uploads_after_signout:
                raise AssertionError(
                    f"INV6 failed: Default uploaded after concurrent secondary-window Sign Out "
                    f"({uploads_after_signout} -> {len(mock_state.history_snapshot())})"
                )
            def_status_post = s5.read_status_json(data_dir, slug=DEFAULT_SLUG)
            if def_status_post.get("state") != "signed_out":
                raise AssertionError(
                    f"INV6 failed: Default status.json expected state='signed_out', got: {def_status_post}"
                )
            br_dual.check("INV6 dual-active windows signed out & silent")

        # Clean restarts for BOTH Profile 1 and Default -> no resurrection, 0 new uploads, 0 zan-sync procs.
        for label, pid in (("Profile 1 restart", profile_1_id), ("Default restart", DEFAULT_PROFILE_ID)):
            with profiles_gate.launch(
                sync_browser_exe,
                data_dir,
                override,
                profile_id=pid,
                title=f"INV6 {label}",
                **mp_extra,
            ) as br_restart:
                _hold_and_assert_alive(
                    br_restart, 6.0, f"INV6 {label} hold", forbid_sync_procs_dir=data_dir
                )
                if len(mock_state.history_snapshot()) != uploads_after_signout:
                    raise AssertionError(
                        f"INV6 failed: sync resurrected on {label} "
                        f"({uploads_after_signout} -> {len(mock_state.history_snapshot())})"
                    )
                if (
                    s5.read_status_json(data_dir, slug=DEFAULT_SLUG).get("state") != "signed_out"
                    or s5.read_status_json(data_dir, slug=slug_p1).get("state") != "signed_out"
                    or not bool(_read_install_state(data_dir).get("signed_out", False))
                ):
                    raise AssertionError(
                        f"INV6 failed: signed_out state regressed on {label}: "
                        f"default={s5.read_status_json(data_dir, slug=DEFAULT_SLUG)} "
                        f"p1={s5.read_status_json(data_dir, slug=slug_p1)} "
                        f"install={_read_install_state(data_dir)}"
                    )
                br_restart.check(f"INV6 {label} non-resurrection verified")

        _assert_zero_crash_dumps(data_dir, "INV6")
        delta_uploads = len(mock_state.history_snapshot()) - uploads_after_signout
        report["inv6_secondary_signout_and_non_resurrection"] = {
            "status": "PASS",
            "dual_active_concurrent_windows": True,
            "concurrent_window_count": len(dual_window_ids),
            "signout_window_profile": profile_1_id,
            "uploads_after_signout": delta_uploads,
        }
        print(
            f"[INV6] PASS dual-active concurrent windows ({len(dual_window_ids)} windows) "
            f"secondary-window ({profile_1_id}) UI Sign Out stopped all profiles and survived restarts",
            flush=True,
        )

    return report


def run_inv5_scan_eacces_self_heal(
    sync_browser_exe: Path,
    override: Path | None,
    helper_bin: Path,
    mock_base_url: str,
    mock_state,
    mock_mod,
    fx: dict[str, tuple[str, str]],
    profiles_gate,
    tabs_mod,
    *,
    inv2_first_upload_s: float = 4.0,
) -> dict[str, Any]:
    """Run INV5 (#1839 P2-A): POSIX EACCES on sync/profiles/profile-1/state.json
    blocks startup scan without crashing or erroneous bindings; restoring chmod 644
    WITHOUT restarting the browser lets backoff retry self-heal and upload.
    """
    safe_base = p2p.validate_loopback_base_url(mock_base_url)
    mp_extra = {
        "extra_args": [
            MULTI_PROFILE_FEATURE_FLAG,
            f"--zan-sync-loopback-base={safe_base}",
        ]
    }
    url_inv5, title_inv5 = fx["inv5_heal"]
    blocked_hold_s = max(8.0, 2.0 * float(inv2_first_upload_s))

    with profiles_gate.scratch("mp-sync-inv5-") as data_dir:
        dev_inv5_id = p2p.sign_in_profile_to_mock_google(
            str(helper_bin),
            mock_base_url,
            mock_state,
            mock_mod,
            data_dir,
            DEFAULT_SLUG,
            ALICE_INV5_EMAIL,
        )
        p2p.enable_profile_sync_spaces(data_dir, DEFAULT_PROFILE_ID)

        p1_state_path = data_dir / "sync" / "profiles" / "profile-1" / "state.json"
        p1_state_path.parent.mkdir(parents=True, exist_ok=True)
        p1_state_path.write_text("{}\n", encoding="utf-8")
        os.chmod(p1_state_path, 0o000)

        try:
            # Verify chmod 000 actually raises PermissionError (guard against root/ACL bypass).
            try:
                p1_state_path.read_text(encoding="utf-8")
            except PermissionError:
                print(
                    f"[INV5] verified chmod 000 PermissionError probe on {p1_state_path}",
                    flush=True,
                )
            else:
                raise AssertionError(
                    f"INV5 precondition failed: reading {p1_state_path} after chmod 000 did not raise PermissionError"
                )

            inv5_uploads_before = len(mock_state.history_snapshot())
            with profiles_gate.launch(
                sync_browser_exe,
                data_dir,
                override,
                profile_id=DEFAULT_PROFILE_ID,
                title="INV5 Scan EACCES SelfHeal",
                **mp_extra,
            ) as br_inv5:
                pin_inv5_id = _pin_and_capture_id(
                    br_inv5,
                    profiles_gate,
                    tabs_mod,
                    data_dir,
                    DEFAULT_PROFILE_ID,
                    url_inv5,
                    title_inv5,
                )

                # While state.json is chmod 000, hold >= max(8s, 2x INV2 first-upload duration)
                # and verify startup scan is genuinely blocked: 0 server uploads, install_state.json
                # not migrated, no profile-1 binding, and browser stays alive with 0 .dmp.
                _hold_and_assert_alive(br_inv5, blocked_hold_s, "INV5 EACCES blocked hold")
                if len(mock_state.history_snapshot()) != inv5_uploads_before:
                    raise AssertionError(
                        f"INV5 failed: server received upload(s) while profile-1/state.json was chmod 000 "
                        f"({inv5_uploads_before} -> {len(mock_state.history_snapshot())})"
                    )
                ist_blocked_path = data_dir / "sync" / "install_state.json"
                ist_blocked = _read_install_state(data_dir)
                if ist_blocked_path.exists() and ist_blocked.get("migrated") is True:
                    raise AssertionError(
                        f"INV5 failed: install_state.json unexpectedly completed migration during EACCES: {ist_blocked}"
                    )
                if "profile-1" in (ist_blocked.get("dir_bindings") or {}):
                    raise AssertionError(
                        f"INV5 failed: erroneous profile-1 binding during EACCES: {ist_blocked}"
                    )
                print(
                    f"[INV5] verified EACCES blocked state: uploads_delta=0 "
                    f"install_state_exists={ist_blocked_path.exists()} "
                    f"migrated={ist_blocked.get('migrated')!r} "
                    f"bindings={sorted((ist_blocked.get('dir_bindings') or {}).keys())}",
                    flush=True,
                )
                _assert_zero_crash_dumps(data_dir, "INV5 (during EACCES)")

                # Restore permissions WITHOUT restarting the browser -> backoff retry self-heals!
                os.chmod(p1_state_path, 0o644)

                def _inv5_healed_and_uploaded() -> bool:
                    ist = _read_install_state(data_dir)
                    if not ist.get("migrated") or ist.get("signed_out"):
                        return False
                    dev_id = str(ist.get("device_id") or "")
                    if not dev_id:
                        return False
                    if dev_id != dev_inv5_id:
                        raise AssertionError(
                            f"INV5 failed: healed device_id ({dev_id!r}) != expected device_id ({dev_inv5_id!r}): {ist}"
                        )
                    doc = _find_bucket_spaces_doc(mock_state.account_files(ALICE_INV5_EMAIL), dev_id)
                    return p2p._has_live_pin_in_spaces_doc(doc, pin_inv5_id, url_inv5)

                profiles_gate.until(
                    "INV5 coordinator backoff retry self-healed and uploaded without browser restart",
                    _inv5_healed_and_uploaded,
                    br_inv5.proc,
                    seconds=60,
                )
                br_inv5.check("INV5 self-healed without restart")
        finally:
            if p1_state_path.exists():
                os.chmod(p1_state_path, 0o644)

        _assert_zero_crash_dumps(data_dir, "INV5")
        print(
            f"[INV5] PASS EACCES startup scan self-healed without restart "
            f"(blocked_hold_s={blocked_hold_s:.2f}, device_id={dev_inv5_id})",
            flush=True,
        )
        return {
            "status": "PASS",
            "device_id": dev_inv5_id,
            "pin_inv5_id": pin_inv5_id,
            "blocked_hold_seconds": round(blocked_hold_s, 2),
        }


def run_all(
    exe: str,
    ui: str = "",
    zan_sync_bin: str = "",
    *,
    silence_seconds: float = 12.0,
    report_json: str = "",
    only_part2c: bool = False,
) -> dict[str, Any]:
    import profiles as profiles_gate  # noqa: E402
    import tabs as tabs_mod  # noqa: E402

    if sys.platform == "win32":
        import win_candidate  # noqa: E402

        candidate_ctx = win_candidate.candidate
    else:
        import mac_candidate  # noqa: E402

        candidate_ctx = mac_candidate.candidate

    exe_path = s5.resolve_browser_executable(exe)
    lib_path = Path(ui).resolve(strict=True) if ui else None
    helper_bin, helper_sha = s5.verify_helper_provenance(exe_path, zan_sync_bin or None)

    orig_until = profiles_gate.until

    def _until_with_cold_launch_budget(description, observe, proc=None, seconds=15):
        if description == "DevToolsActivePort":
            seconds = max(seconds, 120)
        return orig_until(description, observe, proc, seconds)

    profiles_gate.until = _until_with_cold_launch_budget
    try:
        with candidate_ctx(exe_path, lib_path) as (browser_exe, override):
            report: dict[str, Any] = {
                "helper_bin": str(helper_bin),
                "helper_sha256": helper_sha,
            }
            if not only_part2c:
                # INV1: Default-OFF zero interference.
                s5.run_stage1_default_off_silence(
                    browser_exe, override, profiles_gate, hold_seconds=silence_seconds
                )
                report["inv1_default_off"] = {"status": "PASS", "hold_seconds": silence_seconds}

            with s5.staged_loopback_oauth_host(browser_exe) as sync_browser_exe:
                with multi_profile_fixture_server() as fx:
                    with p2p.mock_google_sync_server() as (mock_base_url, mock_state, mock_mod):
                        if not only_part2c:
                            report.update(
                                run_inv2_inv3_inv4_inv6(
                                    sync_browser_exe,
                                    override,
                                    helper_bin,
                                    mock_base_url,
                                    mock_state,
                                    mock_mod,
                                    fx,
                                    profiles_gate,
                                    tabs_mod,
                                )
                            )
                            if sys.platform == "win32":
                                report["inv5_scan_eacces_self_heal"] = {
                                    "status": "SKIPPED_POSIX_ONLY",
                                    "reason": "INV5 requires POSIX chmod 000 EACCES read-denial on state.json",
                                }
                                print(
                                    "[INV5] SKIPPED_POSIX_ONLY (Windows does not enforce POSIX chmod 000 read-denial)",
                                    flush=True,
                                )
                            else:
                                report["inv5_scan_eacces_self_heal"] = run_inv5_scan_eacces_self_heal(
                                    sync_browser_exe,
                                    override,
                                    helper_bin,
                                    mock_base_url,
                                    mock_state,
                                    mock_mod,
                                    fx,
                                    profiles_gate,
                                    tabs_mod,
                                    inv2_first_upload_s=float(
                                        report["inv2_legacy_migration"]["first_upload_seconds"]
                                    ),
                                )
                        inv2_s = float(
                            report.get("inv2_legacy_migration", {}).get("first_upload_seconds", 6.0)
                        )
                        report.update(
                            run_inv7_inv8_part2c(
                                sync_browser_exe,
                                override,
                                helper_bin,
                                mock_base_url,
                                mock_state,
                                mock_mod,
                                fx,
                                profiles_gate,
                                tabs_mod,
                                inv2_first_upload_s=inv2_s,
                            )
                        )

            report_text = json.dumps(report, indent=2, sort_keys=True) + "\n"
            if report_json:
                out_path = Path(report_json)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(report_text, encoding="utf-8")
            print(f"REPORT_JSON: {json.dumps(report, sort_keys=True)}", flush=True)
            if only_part2c:
                inv_summary = "INV7..INV8 PASS"
            else:
                inv_summary = (
                    "INV1..INV4,INV6..INV8 PASS (INV5=SKIPPED_POSIX_ONLY)"
                    if sys.platform == "win32"
                    else "INV1..INV8 ALL PASS"
                )
            print(
                f"PASS multi_profile_sync_e2e helper_sha256={helper_sha[:12]} "
                f"invariants={inv_summary}",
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
        help="INV1 default-OFF hold duration in seconds (clamped to 10-15s)",
    )
    parser.add_argument(
        "--report-json",
        default="",
        help="Optional path to write structured INV1..INV8 JSON report",
    )
    parser.add_argument(
        "--only-part2c",
        action="store_true",
        help="Run only INV7..INV8 (Part 2C) for fast targeted verification",
    )
    args = parser.parse_args()
    run_all(
        args.exe,
        args.ui,
        args.zan_sync_bin,
        silence_seconds=args.silence_seconds,
        report_json=args.report_json,
        only_part2c=args.only_part2c,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
