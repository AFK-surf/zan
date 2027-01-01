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
  4. Optional loopback `MockGoogleState` sync verification when
     `--with-mock-google` is set (requires an existing `--zan-sync-bin`
     executable): launches Chromium with `--zan-sync-loopback-base` and
     requires genuine browser-exported `outbox.json` files (never fabricates
     outbox payloads), asserting real `pin_id`/`url`/tombstone payloads and
     zero cross-account leakage in `MockGoogleState`.
"""

from contextlib import contextmanager, nullcontext
from http.server import BaseHTTPRequestHandler
import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
from socketserver import ThreadingTCPServer
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request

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


class _LoopbackMockGoogleState:
    """Minimal self-contained two-account OAuth2 + Drive v3 loopback mock."""

    def __init__(self):
        self.lock = threading.Lock()
        self.about_email = "lin@example.com"
        self.accounts = {}
        self.upload_history = []
        self.tokens = {}
        self.codes = {}
        self._seq = 0

    def _acct(self, email: str) -> dict:
        return self.accounts.setdefault(email, {})

    def account_files(self, email: str) -> dict:
        with self.lock:
            return dict(self._acct(email))

    def history_snapshot(self) -> list:
        with self.lock:
            return list(self.upload_history)

    def add_file(self, name: str, content: bytes, email: str = "lin@example.com") -> str:
        with self.lock:
            self._seq += 1
            fid = f"f_{self._seq}"
            raw = bytes(content)
            self._acct(email)[fid] = {
                "id": fid,
                "name": name,
                "content": raw,
                "version": 1,
            }
            self.upload_history.append((email, name, 1, raw))
            return fid

    def patch_file(self, fid: str, content: bytes, email: str):
        with self.lock:
            meta = self._acct(email).get(fid)
            if not meta:
                return None
            raw = bytes(content)
            meta["content"] = raw
            meta["version"] += 1
            self.upload_history.append((email, meta["name"], meta["version"], raw))
            return meta["name"], str(meta["version"])


def _make_mock_google_handler(state: _LoopbackMockGoogleState):
    class Handler(BaseHTTPRequestHandler):
        def _send_json(self, code: int, obj: dict):
            body = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _auth_email(self):
            hdr = self.headers.get("Authorization", "")
            if not hdr.startswith("Bearer "):
                return None
            tok = hdr[len("Bearer "):].strip()
            with state.lock:
                return state.tokens.get(tok)

        def do_GET(self):
            parsed = urllib.parse.urlsplit(self.path)
            if parsed.path == "/drive/v3/about":
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": "unauthorized"})
                    return
                self._send_json(200, {"user": {"emailAddress": email}})
                return
            if parsed.path == "/drive/v3/files":
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": "unauthorized"})
                    return
                qs = urllib.parse.parse_qs(parsed.query)
                q = (qs.get("q") or [""])[0]
                m_name = re.search(r"name='([^']+)'", q)
                with state.lock:
                    files = [
                        {
                            "id": m["id"],
                            "name": m["name"],
                            "size": str(len(m["content"])),
                            "version": str(m["version"]),
                        }
                        for m in state._acct(email).values()
                        if not m_name or m["name"] == m_name.group(1)
                    ]
                self._send_json(200, {"files": files})
                return
            if parsed.path.startswith("/drive/v3/files/"):
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": "unauthorized"})
                    return
                fid = parsed.path.split("/drive/v3/files/", 1)[1]
                qs = urllib.parse.parse_qs(parsed.query)
                with state.lock:
                    meta = state._acct(email).get(fid)
                if not meta:
                    self._send_json(404, {"error": "not_found"})
                    return
                if qs.get("alt") == ["media"]:
                    raw = meta["content"]
                    rng = self.headers.get("Range")
                    if rng:
                        m = re.match(r"bytes=(\d+)-(\d*)", rng.strip())
                        if not m:
                            self.send_response(416)
                            self.send_header("Content-Range", f"bytes */{len(raw)}")
                            self.send_header("Content-Length", "0")
                            self.end_headers()
                            return
                        start = int(m.group(1))
                        end = int(m.group(2)) if m.group(2) else len(raw) - 1
                        if start >= len(raw) or end < start:
                            self.send_response(416)
                            self.send_header("Content-Range", f"bytes */{len(raw)}")
                            self.send_header("Content-Length", "0")
                            self.end_headers()
                            return
                        end = min(end, len(raw) - 1)
                        chunk = raw[start : end + 1]
                        self.send_response(206)
                        self.send_header("Content-Type", "application/octet-stream")
                        self.send_header("Content-Range", f"bytes {start}-{end}/{len(raw)}")
                        self.send_header("Content-Length", str(len(chunk)))
                        self.end_headers()
                        self.wfile.write(chunk)
                        return
                    self.send_response(200)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Length", str(len(raw)))
                    self.end_headers()
                    self.wfile.write(raw)
                    return
                self._send_json(
                    200,
                    {"id": meta["id"], "name": meta["name"], "version": str(meta["version"])},
                )
                return
            self._send_json(404, {"error": "not_found"})

        def _parse_multipart(self, raw: bytes):
            ct = self.headers.get("Content-Type", "")
            boundary = ""
            for part in ct.split(";"):
                part = part.strip()
                if part.startswith("boundary="):
                    boundary = part[len("boundary="):].strip('"')
            if not boundary:
                return {}, raw
            sep = ("--" + boundary).encode("utf-8")
            chunks = raw.split(sep)
            meta = {}
            payload = b""
            for idx, chunk in enumerate(chunks[1:]):
                if chunk.startswith(b"--"):
                    break
                if b"\r\n\r\n" in chunk:
                    _, body = chunk.split(b"\r\n\r\n", 1)
                elif b"\n\n" in chunk:
                    _, body = chunk.split(b"\n\n", 1)
                else:
                    continue
                if body.endswith(b"\r\n"):
                    body = body[:-2]
                elif body.endswith(b"\n"):
                    body = body[:-1]
                if idx == 0:
                    meta = json.loads(body.decode("utf-8"))
                elif idx == 1:
                    payload = body
            return meta, payload

        def do_POST(self):
            parsed = urllib.parse.urlsplit(self.path)
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length) if length > 0 else b""
            if parsed.path == "/oauth2/token":
                form = urllib.parse.parse_qs(raw.decode("utf-8"))
                grant = (form.get("grant_type") or [""])[0]
                with state.lock:
                    if grant == "authorization_code":
                        code = (form.get("code") or [""])[0]
                        verifier = (form.get("code_verifier") or [""])[0]
                        rec = state.codes.pop(code, None)
                        if not rec:
                            self._send_json(400, {"error": "invalid_grant"})
                            return
                        digest = base64.urlsafe_b64encode(
                            hashlib.sha256(verifier.encode("ascii")).digest()
                        ).rstrip(b"=").decode("ascii")
                        if rec["challenge"] and digest != rec["challenge"]:
                            self._send_json(400, {"error": "invalid_grant"})
                            return
                        email = rec["email"]
                    elif grant == "refresh_token":
                        rtok = (form.get("refresh_token") or [""])[0]
                        email = state.tokens.get(rtok)
                        if not email:
                            self._send_json(400, {"error": "invalid_grant"})
                            return
                    else:
                        self._send_json(400, {"error": "unsupported_grant_type"})
                        return
                    state._seq += 1
                    atok = f"atk_{state._seq}"
                    rtok = f"rtk_{state._seq}"
                    state.tokens[atok] = email
                    state.tokens[rtok] = email
                self._send_json(
                    200,
                    {
                        "access_token": atok,
                        "refresh_token": rtok,
                        "expires_in": 3600,
                        "token_type": "Bearer",
                    },
                )
                return
            if parsed.path == "/upload/drive/v3/files":
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": "unauthorized"})
                    return
                meta, payload = self._parse_multipart(raw)
                name = meta.get("name", "unnamed")
                fid = state.add_file(name, payload, email=email)
                self._send_json(200, {"id": fid, "name": name, "version": "1"})
                return
            self._send_json(404, {"error": "not_found"})

        def do_PATCH(self):
            parsed = urllib.parse.urlsplit(self.path)
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length) if length > 0 else b""
            if parsed.path.startswith("/upload/drive/v3/files/"):
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": "unauthorized"})
                    return
                fid = parsed.path.split("/upload/drive/v3/files/", 1)[1]
                qs = urllib.parse.parse_qs(parsed.query)
                if qs.get("uploadType") == ["multipart"]:
                    _, payload = self._parse_multipart(raw)
                else:
                    payload = raw
                patched = state.patch_file(fid, payload, email)
                if not patched:
                    self._send_json(404, {"error": "not_found"})
                    return
                name, ver = patched
                self._send_json(200, {"id": fid, "name": name, "version": ver})
                return
            self._send_json(404, {"error": "not_found"})

        def log_message(self, *args):
            pass

    return Handler


class _LoopbackMockModule:
    @staticmethod
    def do_login(
        bin_path,
        base_url,
        data_dir,
        keyring_file,
        profile="default",
        state=None,
        extra_args=None,
    ):
        env = os.environ.copy()
        env["ZAN_SYNC_GOOGLE_CLIENT_ID"] = "loopback-test-client-id"
        env["ZAN_SYNC_GOOGLE_CLIENT_SECRET"] = "loopback-test-client-secret"
        cmd = [
            str(bin_path),
            "login",
            "--data-dir",
            str(data_dir),
            "--profile",
            str(profile),
            "--auth-url",
            f"{base_url}/oauth2/auth",
            "--token-url",
            f"{base_url}/oauth2/token",
            "--api-base",
            f"{base_url}/drive/v3",
            "--upload-base",
            f"{base_url}/upload/drive/v3",
            "--no-browser",
            "--keyring-file",
            str(keyring_file),
        ]
        if extra_args:
            cmd.extend(str(a) for a in extra_args)
        proc = subprocess.Popen(
            cmd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        auth_url_box = []
        assert proc.stdout is not None

        def _read_auth_line():
            for line in proc.stdout:
                if line.startswith("AUTH_URL="):
                    auth_url_box.append(line[len("AUTH_URL="):].strip())
                    break

        try:
            reader = threading.Thread(target=_read_auth_line, daemon=True)
            reader.start()
            reader.join(timeout=15.0)
            auth_url = auth_url_box[0] if auth_url_box else None
            status = 0
            if auth_url:
                q = urllib.parse.parse_qs(urllib.parse.urlsplit(auth_url).query)
                redirect_uri = (q.get("redirect_uri") or [""])[0]
                st_val = (q.get("state") or [""])[0]
                challenge = (q.get("code_challenge") or [""])[0]
                code = f"code_{st_val}"
                if state is not None:
                    with state.lock:
                        state.codes[code] = {
                            "email": state.about_email,
                            "challenge": challenge,
                        }
                cb = f"{redirect_uri}?code={urllib.parse.quote(code)}&state={urllib.parse.quote(st_val)}"
                with urllib.request.urlopen(cb, timeout=15) as resp:
                    status = resp.status
            else:
                proc.terminate()
            out, err = proc.communicate(timeout=30)
            return proc.returncode, status, out, auth_url, err, ""
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=3)


@contextmanager
def mock_google_sync_server():
    """Self-contained loopback OAuth2 + Drive v3 two-account mock server."""
    state = _LoopbackMockGoogleState()
    with ThreadingTCPServer(("127.0.0.1", 0), _make_mock_google_handler(state)) as server:
        server.daemon_threads = True
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_address[1]}", state, _LoopbackMockModule
        finally:
            server.shutdown()
            thread.join()


def validate_loopback_base_url(raw: str) -> str:
    """Mirror C++/Pion strict numeric loopback validation for test driver."""
    if not raw.startswith("http://"):
        raise ValueError(f"Non-loopback URL rejected: {raw}")
    for ch in raw:
        o = ord(ch)
        if o <= 0x20 or o >= 0x7F or ch in "@?#\\":
            raise ValueError(f"Forbidden char in loopback URL: {raw}")
    rest = raw[len("http://"):]
    if rest.startswith("127.0.0.1:"):
        after = rest[len("127.0.0.1:"):]
    elif rest.startswith("[::1]:"):
        after = rest[len("[::1]:"):]
    else:
        raise ValueError(f"Only numeric loopback host with port allowed: {raw}")
    port_str = after.split("/", 1)[0]
    if not port_str or len(port_str) > 5 or port_str[0] == "0" or not port_str.isdigit():
        raise ValueError(f"Invalid loopback port: {raw}")
    port = int(port_str)
    if port < 1 or port > 65535:
        raise ValueError(f"Loopback port out of range: {raw}")
    return raw.rstrip("/")


def zan_sync_mock_cli_args(
    bin_path: str,
    base_url: str,
    data_dir: Path,
    profile_arg: str,
    keyring_file: Path,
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
        str(keyring_file),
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


def enable_profile_sync_spaces(user_data_dir: Path, profile_id: str) -> None:
    """Enable `syncPrefs` (`featureEnabled`, `enabled`, `spaces`) in profile store."""
    store_path = user_data_dir / "Zan" / "profiles" / f"{profile_id}.json"
    store_path.parent.mkdir(parents=True, exist_ok=True)
    data = json.loads(store_path.read_text(encoding="utf-8")) if store_path.is_file() else {}
    if not isinstance(data, dict):
        data = {}
    prefs = data.get("syncPrefs")
    if not isinstance(prefs, dict):
        prefs = {}
    prefs["featureEnabled"] = True
    prefs["enabled"] = True
    prefs["spaces"] = True
    data["syncPrefs"] = prefs
    store_path.write_text(json.dumps(data, indent=2), encoding="utf-8")


def sign_in_profile_to_mock_google(
    zan_sync_bin: str,
    base_url: str,
    state,
    mod,
    data_dir: Path,
    slug: str,
    email: str,
) -> str:
    """Authenticate `slug` against the loopback MockGoogleState and return device_id."""
    keyring_file = data_dir / "sync" / f"loopback-keyring-{slug}.json"
    keyring_file.parent.mkdir(parents=True, exist_ok=True)
    orig_email = state.about_email
    try:
        state.about_email = email
        rc, status, _, _, err, _ = mod.do_login(
            zan_sync_bin,
            base_url,
            str(data_dir),
            str(keyring_file),
            profile=slug,
            state=state,
        )
        if rc != 0 or status != 200:
            raise RuntimeError(
                f"mock zan-sync login failed for {slug}: rc={rc} status={status} {err}"
            )
    finally:
        state.about_email = orig_email
    status_path = data_dir / "sync" / "profiles" / slug / "status.json"
    st = json.loads(status_path.read_text(encoding="utf-8"))
    dev_id = st.get("device_id", "")
    if not dev_id:
        raise AssertionError(f"Missing device_id after mock login for {slug}: {st}")
    return dev_id


def _find_device_spaces_doc(account_files: dict, device_id: str):
    """Return parsed JSON for exact unique `v1/devices/<device_id>/spaces.json`."""
    target_name = f"v1/devices/{device_id}/spaces.json"
    matches = [
        meta
        for meta in account_files.values()
        if isinstance(meta, dict) and meta.get("name") == target_name
    ]
    if len(matches) > 1:
        raise AssertionError(
            f"Duplicate {target_name} files uploaded ({len(matches)}): {[m.get('id') for m in matches]}"
        )
    if not matches:
        return None
    raw = matches[0].get("content", b"")
    if not raw:
        return None
    try:
        doc = json.loads(raw.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    return doc if isinstance(doc, dict) else None


def _has_live_pin_in_spaces_doc(
    doc, pin_id: str, url: str, *, space_id: str | None = None
) -> bool:
    if not isinstance(doc, dict) or not isinstance(doc.get("pinnedTabs"), list):
        return False
    by_id = [
        p for p in doc["pinnedTabs"] if isinstance(p, dict) and p.get("id") == pin_id
    ]
    if len(by_id) != 1 or by_id[0].get("url") != url or by_id[0].get("deleted_at_ms"):
        return False
    if space_id is not None and by_id[0].get("space_id") != space_id:
        return False
    return True


def _has_unique_positive_tombstone_in_spaces_doc(doc, pin_id: str) -> bool:
    if not isinstance(doc, dict) or not isinstance(doc.get("pinnedTabs"), list):
        return False
    entries = [
        p for p in doc["pinnedTabs"] if isinstance(p, dict) and p.get("id") == pin_id
    ]
    if len(entries) != 1:
        return False
    d_ms = entries[0].get("deleted_at_ms")
    return isinstance(d_ms, (int, float)) and not isinstance(d_ms, bool) and d_ms > 0


def _walk_json_strings(obj):
    if isinstance(obj, str):
        yield obj
    elif isinstance(obj, list):
        for item in obj:
            yield from _walk_json_strings(item)
    elif isinstance(obj, dict):
        for k, v in obj.items():
            if isinstance(k, str):
                yield k
            yield from _walk_json_strings(v)


def _assert_payload_no_leak(label: str, name: str, raw, forbidden_tokens: tuple) -> None:
    text = raw.decode("utf-8", errors="strict") if isinstance(raw, (bytes, bytearray)) else str(raw)
    if name.endswith(".json"):
        try:
            parsed = json.loads(text)
        except json.JSONDecodeError as exc:
            raise AssertionError(f"Invalid JSON payload in {label} {name}: {exc}") from exc
        strings = list(_walk_json_strings(parsed))
    elif name.endswith(".jsonl"):
        strings = []
        for idx, line in enumerate(text.splitlines(), start=1):
            if not line.strip():
                continue
            try:
                parsed = json.loads(line)
            except json.JSONDecodeError as exc:
                raise AssertionError(f"Invalid JSONL line {idx} in {label} {name}: {exc}") from exc
            strings.extend(_walk_json_strings(parsed))
    else:
        strings = [text]
    for s in strings:
        for token in forbidden_tokens:
            if token and token in s:
                raise AssertionError(f"Cross-account leak in {label} {name}: found {token!r}")


def _assert_no_cross_account_leak(
    account_name: str, account_files: dict, forbidden_tokens: tuple
) -> None:
    for fid, meta in account_files.items():
        if not isinstance(meta, dict):
            continue
        _assert_payload_no_leak(
            account_name, str(meta.get("name", fid)), meta.get("content", b""), forbidden_tokens
        )


def verify_mock_google_spaces_isolation(
    state,
    dev_a_id: str,
    dev_b_id: str,
    pin_a_id: str,
    pin_b_id: str,
    url_a: str,
    url_b: str,
) -> tuple:
    """Strictly verify browser-uploaded Drive files on MockGoogleState (no CLI substitute).

    Checks exact `v1/devices/<device_id>/spaces.json` paths, unique positive
    `deleted_at_ms` tombstone for `pin_a_id` in Account A, live `pin_b_id`+`url_b`
    in Account B, zero uploads to `lin@example.com`, and zero cross-account URL
    or pin_id leakage across ALL uploaded files in either account.
    """
    acct_a = state.account_files("a@example.com")
    acct_b = state.account_files("b@example.com")
    files_a = set(acct_a.keys())
    files_b = set(acct_b.keys())
    files_default = set(state.account_files("lin@example.com").keys())
    if not files_a or not files_b:
        raise AssertionError(
            f"Missing Drive uploads: a_files={len(files_a)} b_files={len(files_b)}"
        )
    if files_a & files_b:
        raise AssertionError(f"Cross-account Drive file leak: {files_a & files_b}")
    if files_default:
        raise AssertionError(
            f"Unexpected uploads leaked to default account lin@example.com: {files_default}"
        )

    doc_a = _find_device_spaces_doc(acct_a, dev_a_id)
    doc_b = _find_device_spaces_doc(acct_b, dev_b_id)
    if doc_a is None:
        raise AssertionError(
            f"Account A missing v1/devices/{dev_a_id}/spaces.json: {[m.get('name') for m in acct_a.values()]}"
        )
    if doc_b is None:
        raise AssertionError(
            f"Account B missing v1/devices/{dev_b_id}/spaces.json: {[m.get('name') for m in acct_b.values()]}"
        )
    if not _has_unique_positive_tombstone_in_spaces_doc(doc_a, pin_a_id):
        raise AssertionError(
            f"Account A v1/devices/{dev_a_id}/spaces.json missing unique positive deleted_at_ms for {pin_a_id}: {doc_a}"
        )
    if not _has_live_pin_in_spaces_doc(doc_b, pin_b_id, url_b):
        raise AssertionError(
            f"Account B v1/devices/{dev_b_id}/spaces.json missing live pin {pin_b_id} ({url_b}): {doc_b}"
        )
    _assert_no_cross_account_leak("a@example.com", acct_a, (pin_b_id, url_b))
    _assert_no_cross_account_leak("b@example.com", acct_b, (pin_a_id, url_a))
    for hist_email, hist_name, hist_ver, hist_raw in state.history_snapshot():
        if hist_email not in ("a@example.com", "b@example.com"):
            raise AssertionError(
                f"Historical upload leaked to unexpected account {hist_email} ({hist_name} v{hist_ver})"
            )
        forbidden = (pin_b_id, url_b) if hist_email == "a@example.com" else (pin_a_id, url_a)
        _assert_payload_no_leak(f"{hist_email} v{hist_ver}", hist_name, hist_raw, forbidden)
    print(
        f"[mock_google_sync_roundtrip] OK a_files={len(files_a)} "
        f"b_files={len(files_b)} lin_files={len(files_default)}",
        flush=True,
    )
    return len(files_a), len(files_b)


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
    if with_mock_google:
        if not zan_sync_bin or not Path(zan_sync_bin).is_file():
            raise ValueError(
                "--with-mock-google requires an existing --zan-sync-bin executable"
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
        mock_ctx = mock_google_sync_server() if with_mock_google else nullcontext(None)
        with mock_ctx as mock_info:
            launch_extra = {}
            if mock_info is not None:
                mock_base_url, mock_state, mock_mod = mock_info
                safe_base = validate_loopback_base_url(mock_base_url)
                # This probe signs two profiles in one UserDataDir into two distinct
                # accounts (a@example.com & b@example.com) and asserts both upload,
                # exercising the legacy per-profile mode / emergency kill-switch.
                launch_extra["extra_args"] = [
                    "--disable-features=ZanMultiProfileSync",
                    f"--zan-sync-loopback-base={safe_base}",
                ]
            else:
                mock_base_url = mock_state = mock_mod = None
            with candidate_ctx(exe_path, lib_path) as (browser_exe, override):
                with profiles_gate.scratch("pin-sync-2p-") as data_dir:
                    dev_a_id = ""
                    dev_b_id = ""
                    if with_mock_google:
                        dev_a_id = sign_in_profile_to_mock_google(
                            zan_sync_bin,
                            mock_base_url,
                            mock_state,
                            mock_mod,
                            data_dir,
                            "default",
                            "a@example.com",
                        )
                        enable_profile_sync_spaces(data_dir, PROFILE_A_ID)

                    # Launch 1: create secondary profile + pin url_a in Default.
                    with profiles_gate.launch(
                        browser_exe,
                        data_dir,
                        override,
                        profile_id=PROFILE_A_ID,
                        **launch_extra,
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
                        _pin_tab_in_profile(
                            browser, profiles_gate, tabs_mod, TITLE_A, url_a
                        )
                        profiles_gate.until(
                            "Profile A pin persisted on disk",
                            lambda: url_a
                            in pinned_urls(read_profile_store(data_dir, PROFILE_A_ID)),
                            browser.proc,
                        )
                        pin_a_initial = next(
                            p["id"]
                            for p in read_profile_store(data_dir, PROFILE_A_ID).get(
                                "pinnedTabs", []
                            )
                            if isinstance(p, dict) and p.get("url") == url_a
                        )
                        if with_mock_google:
                            profiles_gate.until(
                                "Profile A browser uploaded spaces.json with live pin",
                                lambda: _has_live_pin_in_spaces_doc(
                                    _find_device_spaces_doc(
                                        mock_state.account_files("a@example.com"),
                                        dev_a_id,
                                    ),
                                    pin_a_initial,
                                    url_a,
                                ),
                                browser.proc,
                            )
                        browser.check("Profile A pinned")

                    names = profiles_gate.names_on_disk(data_dir)
                    profile_b_id = profiles_gate.only_id(names, PROFILE_B_NAME)
                    if not profile_b_id:
                        raise RuntimeError(
                            f"Secondary profile {PROFILE_B_NAME} missing from Local State: {names}"
                        )
                    if with_mock_google:
                        slug_b = profile_b_id.lower().replace(" ", "-")
                        dev_b_id = sign_in_profile_to_mock_google(
                            zan_sync_bin,
                            mock_base_url,
                            mock_state,
                            mock_mod,
                            data_dir,
                            slug_b,
                            "b@example.com",
                        )
                        enable_profile_sync_spaces(data_dir, profile_b_id)

                    # Launch 2: pin url_b in secondary profile + verify isolation.
                    with profiles_gate.launch(
                        browser_exe,
                        data_dir,
                        override,
                        profile_id=profile_b_id,
                        **launch_extra,
                    ) as browser:
                        _pin_tab_in_profile(
                            browser, profiles_gate, tabs_mod, TITLE_B, url_b
                        )
                        profiles_gate.until(
                            "Profile B pin persisted on disk",
                            lambda: url_b
                            in pinned_urls(read_profile_store(data_dir, profile_b_id)),
                            browser.proc,
                        )
                        pin_a_id, pin_b_id = verify_two_profile_pin_isolation(
                            data_dir, PROFILE_A_ID, profile_b_id, url_a, url_b
                        )
                        if pin_a_initial != pin_a_id:
                            raise AssertionError(
                                f"Profile A pin_id drifted across launches: {pin_a_initial} != {pin_a_id}"
                            )
                        if with_mock_google:
                            profiles_gate.until(
                                "Profile B browser uploaded spaces.json with live pin",
                                lambda: _has_live_pin_in_spaces_doc(
                                    _find_device_spaces_doc(
                                        mock_state.account_files("b@example.com"),
                                        dev_b_id,
                                    ),
                                    pin_b_id,
                                    url_b,
                                ),
                                browser.proc,
                            )
                        browser.check("Profile B pinned & isolated")

                    # Launch 3: unpin url_a in Default + verify tombstone & isolation.
                    with profiles_gate.launch(
                        browser_exe,
                        data_dir,
                        override,
                        profile_id=PROFILE_A_ID,
                        **launch_extra,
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
                                in tombstone_ids(
                                    read_profile_store(data_dir, PROFILE_A_ID)
                                )
                            ),
                            browser.proc,
                        )
                        verify_unpin_tombstone_and_isolation(
                            data_dir, PROFILE_A_ID, profile_b_id, pin_a_id, url_a, url_b
                        )
                        if with_mock_google:
                            profiles_gate.until(
                                "Profile A browser uploaded spaces.json tombstone",
                                lambda: _has_unique_positive_tombstone_in_spaces_doc(
                                    _find_device_spaces_doc(
                                        mock_state.account_files("a@example.com"),
                                        dev_a_id,
                                    ),
                                    pin_a_id,
                                ),
                                browser.proc,
                            )
                        browser.check("Profile A unpinned & tombstoned")

                    # Launch 4: clean restart into secondary profile + re-verify persistence.
                    with profiles_gate.launch(
                        browser_exe,
                        data_dir,
                        override,
                        profile_id=profile_b_id,
                        **launch_extra,
                    ) as browser:
                        tabs_mod.settled_tab_row(
                            browser, profiles_gate.until, TITLE_B, pinned=True
                        )
                        verify_unpin_tombstone_and_isolation(
                            data_dir, PROFILE_A_ID, profile_b_id, pin_a_id, url_a, url_b
                        )
                        browser.check("Restart persistence & isolation verified")

                    if with_mock_google:
                        verify_mock_google_spaces_isolation(
                            mock_state,
                            dev_a_id,
                            dev_b_id,
                            pin_a_id,
                            pin_b_id,
                            url_a,
                            url_b,
                        )

                    print(
                        f"PASS pin_sync_two_profiles profile_b={profile_b_id} "
                        f"pin_a={pin_a_id} pin_b={pin_b_id} mock_google={bool(with_mock_google)}",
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
        help="Path to zan-sync binary (required when --with-mock-google is set)",
    )
    args = parser.parse_args()
    run_real_browser_probe(
        args.exe, args.ui, args.with_mock_google, args.zan_sync_bin
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
