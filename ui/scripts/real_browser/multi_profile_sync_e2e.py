#!/usr/bin/env python3
"""Multi-profile real-browser 5+1 loopback sync E2E verifier for Zan (PDR-014/016).

Reuses the loopback OAuth2 + Drive v3 mock server from `pin_sync_two_profiles.py`
and real-browser helpers from `sync_five_scopes_e2e.py` to verify 6 product
invariants end-to-end against real Zan/Chromium:

  INV1 (Default OFF zero interference):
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
ALICE_EMAIL = "alice@example.com"
BOB_EMAIL = "bob@example.com"
SECONDARY_BUCKET_RE = re.compile(r"^p_[0-9a-f]{16}$")

MULTI_PROFILE_FEATURE_FLAG = "--enable-features=ZanMultiProfileSync"


@contextmanager
def multi_profile_fixture_server():
    """Serve deterministic local HTML fixtures for INV2–INV6."""
    pages = {
        "/mp-def-1": b"<!doctype html><title>MP Default Primary</title><h1>Default Primary</h1>",
        "/mp-p1-1": b"<!doctype html><title>MP Profile 1 Bucket</title><h1>Profile 1 Bucket</h1>",
        "/mp-p2-foreign": b"<!doctype html><title>MP Profile 2 Foreign</title><h1>Profile 2 Foreign</h1>",
        "/mp-inv5-heal": b"<!doctype html><title>MP INV5 SelfHeal</title><h1>INV5 SelfHeal</h1>",
        "/mp-p1-post-signout": b"<!doctype html><title>MP P1 Post SignOut</title><h1>P1 Post SignOut</h1>",
        "/mp-def-post-signout": b"<!doctype html><title>MP Def Post SignOut</title><h1>Def Post SignOut</h1>",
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
            ALICE_EMAIL,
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
                    doc = _find_bucket_spaces_doc(mock_state.account_files(ALICE_EMAIL), dev_id)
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
            # INV1: Default-OFF zero interference.
            s5.run_stage1_default_off_silence(
                browser_exe, override, profiles_gate, hold_seconds=silence_seconds
            )
            report: dict[str, Any] = {
                "inv1_default_off": {"status": "PASS", "hold_seconds": silence_seconds},
                "helper_bin": str(helper_bin),
                "helper_sha256": helper_sha,
            }

            with s5.staged_loopback_oauth_host(browser_exe) as sync_browser_exe:
                with multi_profile_fixture_server() as fx:
                    with p2p.mock_google_sync_server() as (mock_base_url, mock_state, mock_mod):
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

            report_text = json.dumps(report, indent=2, sort_keys=True) + "\n"
            if report_json:
                out_path = Path(report_json)
                out_path.parent.mkdir(parents=True, exist_ok=True)
                out_path.write_text(report_text, encoding="utf-8")
            print(f"REPORT_JSON: {json.dumps(report, sort_keys=True)}", flush=True)
            inv_summary = (
                "INV1..INV4,INV6 PASS (INV5=SKIPPED_POSIX_ONLY)"
                if sys.platform == "win32"
                else "INV1..INV6 ALL PASS"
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
        help="Optional path to write structured INV1..INV6 JSON report",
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
