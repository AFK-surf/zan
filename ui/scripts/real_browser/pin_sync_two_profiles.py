#!/usr/bin/env python3
"""Two-profile real-browser pinned-tab sync isolation & tombstone probe.

Exercises two independent Zan profiles (Default + SyncProbeB) in an isolated
user-data directory by launching the real Chromium candidate via `profiles.py`,
verifying:
  1. Creating a secondary profile and pinning `url_a` in Default + `url_b` in
     the secondary profile keeps `Zan/profiles/<profile_id>.json` isolated.
  2. Unpinning `url_a` in Default records a tombstone without affecting the
     secondary profile.
  3. Clean restart preserves the secondary profile's pinned tab and keeps
     Default's unpinned tab absent + tombstoned.
  4. Optional loopback `MockGoogleState` sync round-trip when both
     `--with-mock-google` and `--zan-sync-bin` are provided (using `zan-sync`'s
     existing `--auth-url`/`--token-url`/`--api-base`/`--upload-base` CLI
     flags from `sync/pion/e2e_test.py`; `zan_sync_bridge.cc` itself does not
     accept a custom Google API base URL).
"""

from contextlib import contextmanager
from http.server import BaseHTTPRequestHandler
import argparse
import importlib.util
import json
import os
from pathlib import Path
from socketserver import ThreadingTCPServer
import subprocess
import sys
import threading

REAL_BROWSER_DIR = Path(__file__).resolve().parent
REPO_ROOT = REAL_BROWSER_DIR.parents[2]
if str(REAL_BROWSER_DIR) not in sys.path:
    sys.path.insert(0, str(REAL_BROWSER_DIR))

from userdata import read  # noqa: E402

PROFILE_A_ID = "Default"
PROFILE_B_NAME = "SyncProbeB"
TITLE_A = "Profile A Pinned"
TITLE_B = "Profile B Pinned"


@contextmanager
def two_profile_fixture_server():
    pages = {
        "/p1-pin": f"<title>{TITLE_A}</title><h1>Profile A</h1>".encode("utf-8"),
        "/p2-pin": f"<title>{TITLE_B}</title><h1>Profile B</h1>".encode("utf-8"),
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
            yield f"{base}/p1-pin", f"{base}/p2-pin"
        finally:
            server.shutdown()
            thread.join()


def _load_e2e_mock_module():
    e2e_path = REPO_ROOT / "sync" / "pion" / "e2e_test.py"
    spec = importlib.util.spec_from_file_location("zan_sync_e2e_mock", e2e_path)
    mod = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(mod)
    return mod


@contextmanager
def mock_google_sync_server():
    """Reuse `sync/pion/e2e_test.py` loopback OAuth2 + Drive v3 mock server."""
    mod = _load_e2e_mock_module()
    state = mod.MockGoogleState()
    server = mod.ThreadedHTTPServer(("127.0.0.1", 0), mod.make_handler(state))
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        yield f"http://127.0.0.1:{server.server_address[1]}", state, mod
    finally:
        server.shutdown()
        server.server_close()
        thread.join()


def zan_sync_mock_cli_args(
    bin_path: str,
    base_url: str,
    data_dir: Path,
    profile_arg: str,
    keyring_dir: Path,
) -> list:
    """Build `zan-sync sync --once` argv using existing e2e CLI flags."""
    return [
        str(bin_path),
        "sync",
        "--once",
        "--data-dir",
        str(data_dir),
        "--profile",
        profile_arg,
        "--token-url",
        f"{base_url}/oauth2/token",
        "--api-base",
        f"{base_url}/drive/v3",
        "--upload-base",
        f"{base_url}/upload/drive/v3",
        "--keyring-file",
        str(keyring_dir),
    ]


def read_profile_store(user_data_dir: Path, profile_id: str) -> dict:
    raw = read(user_data_dir / "Zan" / "profiles" / f"{profile_id}.json")
    return json.loads(raw) if raw else {}


def pinned_urls(store: dict) -> set:
    return {
        item.get("url", "")
        for item in store.get("pinnedTabs", [])
        if isinstance(item, dict) and item.get("url")
    }


def tombstone_ids(store: dict) -> set:
    tombs = store.get("syncTombstones", {}).get("pinnedTabs", [])
    return {
        item.get("id", "")
        for item in tombs
        if isinstance(item, dict) and item.get("id")
    }


def verify_two_profile_pin_isolation(
    user_data_dir: Path,
    profile_a_id: str,
    profile_b_id: str,
    url_a: str,
    url_b: str,
) -> tuple:
    """Assert Profile A has only url_a and Profile B has only url_b."""
    store_a = read_profile_store(user_data_dir, profile_a_id)
    store_b = read_profile_store(user_data_dir, profile_b_id)
    urls_a = pinned_urls(store_a)
    urls_b = pinned_urls(store_b)
    if url_a not in urls_a or url_b in urls_a:
        raise AssertionError(f"Profile A isolation failed: {urls_a}")
    if url_b not in urls_b or url_a in urls_b:
        raise AssertionError(f"Profile B isolation failed: {urls_b}")
    pin_a = next(p for p in store_a["pinnedTabs"] if p.get("url") == url_a)
    pin_b = next(p for p in store_b["pinnedTabs"] if p.get("url") == url_b)
    return pin_a["id"], pin_b["id"]


def verify_unpin_tombstone_and_isolation(
    user_data_dir: Path,
    profile_a_id: str,
    profile_b_id: str,
    pin_a_id: str,
    url_a: str,
    url_b: str,
) -> None:
    """Assert Profile A pin is removed + tombstoned while Profile B is intact."""
    store_a = read_profile_store(user_data_dir, profile_a_id)
    store_b = read_profile_store(user_data_dir, profile_b_id)
    if url_a in pinned_urls(store_a):
        raise AssertionError(f"Profile A pin still present: {store_a}")
    if pin_a_id not in tombstone_ids(store_a):
        raise AssertionError(
            f"Profile A tombstone {pin_a_id} missing: {tombstone_ids(store_a)}"
        )
    if url_b not in pinned_urls(store_b):
        raise AssertionError(f"Profile B pin lost after Profile A unpin: {store_b}")


def _pin_tab_in_profile(browser, profiles_gate, tabs_mod, title: str, url: str) -> None:
    browser.cdp("Target.createTarget", url=url)
    browser.control(title, control_type="TabItem")
    tabs_mod.open_tab_context_menu(browser, profiles_gate.until, title, pinned=False)
    tabs_mod.choose(browser, profiles_gate.until, "Pin Tab")


def _unpin_tab_in_profile(browser, profiles_gate, tabs_mod, title: str) -> None:
    tabs_mod.open_tab_context_menu(browser, profiles_gate.until, title, pinned=True)
    tabs_mod.choose(browser, profiles_gate.until, "Unpin Tab")


def _run_mock_google_sync_roundtrip(
    zan_sync_bin: str, base_url: str, mod, data_dir: Path, profile_b_slug: str
) -> None:
    env = os.environ.copy()
    env["ZAN_SYNC_GOOGLE_CLIENT_ID"] = "test-client-id"
    env["ZAN_SYNC_GOOGLE_CLIENT_SECRET"] = "test-client-secret"
    for slug in ("default", profile_b_slug):
        keyring_dir = data_dir / f"mock-keyring-{slug}"
        keyring_dir.mkdir(parents=True, exist_ok=True)
        rc, status, _, _, err, _ = mod.do_login(
            zan_sync_bin, base_url, str(data_dir), str(keyring_dir), profile=slug
        )
        if rc != 0 or status != 200:
            raise RuntimeError(
                f"mock zan-sync login failed for {slug}: rc={rc} status={status} {err}"
            )
        argv = zan_sync_mock_cli_args(
            zan_sync_bin, base_url, data_dir, slug, keyring_dir
        )
        res = subprocess.run(argv, env=env, capture_output=True, text=True, check=False)
        if res.returncode != 0:
            raise RuntimeError(
                f"mock zan-sync sync --once failed for {slug}: {res.stderr}"
            )


def run_real_browser_probe(
    exe: str,
    ui: str,
    with_mock_google: bool,
    zan_sync_bin: str = "",
    *,
    profiles_gate=None,
    tabs_mod=None,
    candidate_ctx=None,
) -> tuple:
    if with_mock_google and not zan_sync_bin:
        raise ValueError(
            "--with-mock-google requires --zan-sync-bin: zan_sync_bridge.cc uses "
            "hardcoded googleapis.com endpoints, so loopback mock sync invokes "
            "zan-sync with --auth-url/--token-url/--api-base/--upload-base."
        )
    if profiles_gate is None:
        import profiles as profiles_gate  # noqa: E402
    if tabs_mod is None:
        import tabs as tabs_mod  # noqa: E402

    exe_path = Path(exe)
    if exe_path.suffix == ".app":
        exe_path = profiles_gate.mac_executable(exe_path)
    exe_path = exe_path.resolve(strict=True)
    lib_path = Path(ui).resolve(strict=True) if ui else None
    if candidate_ctx is None:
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
        return _run_probe_body(
            exe_path,
            lib_path,
            with_mock_google,
            zan_sync_bin,
            profiles_gate,
            tabs_mod,
            candidate_ctx,
        )
    finally:
        profiles_gate.until = orig_until


def _run_probe_body(
    exe_path: Path,
    lib_path,
    with_mock_google: bool,
    zan_sync_bin: str,
    profiles_gate,
    tabs_mod,
    candidate_ctx,
) -> tuple:
    with two_profile_fixture_server() as (url_a, url_b):
        with candidate_ctx(exe_path, lib_path) as (browser_exe, override):
            with profiles_gate.scratch("pin-sync-2p-") as data_dir:
                # Launch 1: create secondary profile + pin url_a in Default.
                with profiles_gate.launch(
                    browser_exe, data_dir, override, profile_id=PROFILE_A_ID
                ) as browser:
                    browser.settings()
                    browser.fill("New Profile Name", PROFILE_B_NAME)
                    browser.submit("New Profile Name")
                    browser.control(
                        "Rename Profile " + PROFILE_B_NAME, control_type="Button"
                    )
                    profiles_gate.close_settings(
                        browser, "Settings closed after creating secondary profile"
                    )
                    _pin_tab_in_profile(browser, profiles_gate, tabs_mod, TITLE_A, url_a)
                    profiles_gate.until(
                        "Profile A pin persisted on disk",
                        lambda: url_a
                        in pinned_urls(read_profile_store(data_dir, PROFILE_A_ID)),
                        browser.proc,
                    )
                    browser.check("Profile A pinned")

                names = profiles_gate.names_on_disk(data_dir)
                profile_b_id = profiles_gate.only_id(names, PROFILE_B_NAME)
                if not profile_b_id:
                    raise RuntimeError(
                        f"Secondary profile {PROFILE_B_NAME} missing from Local State: {names}"
                    )

                # Launch 2: pin url_b in secondary profile + verify isolation.
                with profiles_gate.launch(
                    browser_exe, data_dir, override, profile_id=profile_b_id
                ) as browser:
                    _pin_tab_in_profile(browser, profiles_gate, tabs_mod, TITLE_B, url_b)
                    profiles_gate.until(
                        "Profile B pin persisted on disk",
                        lambda: url_b
                        in pinned_urls(read_profile_store(data_dir, profile_b_id)),
                        browser.proc,
                    )
                    pin_a_id, pin_b_id = verify_two_profile_pin_isolation(
                        data_dir, PROFILE_A_ID, profile_b_id, url_a, url_b
                    )
                    browser.check("Profile B pinned & isolated")

                # Launch 3: unpin url_a in Default + verify tombstone & isolation.
                with profiles_gate.launch(
                    browser_exe, data_dir, override, profile_id=PROFILE_A_ID
                ) as browser:
                    tabs_mod.settled_tab_row(
                        browser, profiles_gate.until, TITLE_A, pinned=True
                    )
                    _unpin_tab_in_profile(browser, profiles_gate, tabs_mod, TITLE_A)
                    profiles_gate.until(
                        "Profile A unpin tombstone persisted on disk",
                        lambda: (
                            url_a
                            not in pinned_urls(
                                read_profile_store(data_dir, PROFILE_A_ID)
                            )
                            and pin_a_id
                            in tombstone_ids(read_profile_store(data_dir, PROFILE_A_ID))
                        ),
                        browser.proc,
                    )
                    verify_unpin_tombstone_and_isolation(
                        data_dir, PROFILE_A_ID, profile_b_id, pin_a_id, url_a, url_b
                    )
                    browser.check("Profile A unpinned & tombstoned")

                # Launch 4: clean restart into secondary profile + re-verify persistence.
                with profiles_gate.launch(
                    browser_exe, data_dir, override, profile_id=profile_b_id
                ) as browser:
                    tabs_mod.settled_tab_row(
                        browser, profiles_gate.until, TITLE_B, pinned=True
                    )
                    verify_unpin_tombstone_and_isolation(
                        data_dir, PROFILE_A_ID, profile_b_id, pin_a_id, url_a, url_b
                    )
                    browser.check("Restart persistence & isolation verified")

                if with_mock_google:
                    slug_b = profile_b_id.lower().replace(" ", "-")
                    with mock_google_sync_server() as (base_url, _, mod):
                        _run_mock_google_sync_roundtrip(
                            zan_sync_bin, base_url, mod, data_dir, slug_b
                        )

                print(
                    f"PASS pin_sync_two_profiles profile_b={profile_b_id} "
                    f"pin_a={pin_a_id} pin_b={pin_b_id}",
                    flush=True,
                )
                return profile_b_id, pin_a_id, pin_b_id


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, help="Path to Zan executable / .app")
    parser.add_argument("--ui", default="", help="Optional candidate UI library")
    parser.add_argument(
        "--with-mock-google",
        action="store_true",
        help="Run loopback MockGoogleState round-trip (requires --zan-sync-bin)",
    )
    parser.add_argument(
        "--zan-sync-bin",
        default="",
        help="Path to zan-sync binary for --with-mock-google CLI flags",
    )
    args = parser.parse_args()
    run_real_browser_probe(
        args.exe, args.ui, args.with_mock_google, args.zan_sync_bin
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
