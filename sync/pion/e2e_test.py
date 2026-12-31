#!/usr/bin/env python3
"""End-to-end tests for `zan-sync` against a real loopback HTTP mock OAuth2 + Google Drive v3 server."""

import argparse
import base64
import glob
import hashlib
import http.server
import json
import os
import re
import socket
import socketserver
import subprocess
import tempfile
import threading
import time
import urllib.parse
import urllib.request


class MockGoogleState:
    def __init__(self):
        self.lock = threading.Lock()
        # Per-account Drive file stores: email -> {file_id -> {id, name, content, modifiedTime, version}}
        self.files_by_account = {}
        self.next_id = 1
        self.token_to_email = {}  # access_token -> email
        self.refresh_to_email = {}  # refresh_token -> email
        self.token_requests = []
        self.range_requests = []  # (email, file_id, name, range_header)
        self.drive_requests = []  # (method, path)
        self.about_requests = 0
        self.hit_429_count = 0
        self.patch_500_hits = 0
        self.real_500_hits = 0
        self.about_email = "lin@example.com"
        self.about_override_email = None
        self.force_401 = False
        self.force_exchange_redirect = None
        self.force_refresh_redirect = None
        self.redirect_target_hits = 0
        self.auth_events = []
        self.force_429_retry_after = None
        self.force_429_exact_name = None
        self.force_about_429_retry_after = None
        self.force_patch_500_name = None
        self.force_real_500_name = None
        self.fail_after_n_posts = None
        self.post_count = 0
        self.block_post_after = None
        self.kill_gate_hit = threading.Event()
        self.kill_gate_release = threading.Event()
        self.force_refresh_status = None
        self.invalidate_token_after_list = False
        self.tcp_connections = 0
        self.max_chunk_bytes = None
        self.token_expires_in = 3600
        # Avatar SWR test hooks (all default to no-op for backward compatibility)
        self.about_photo_links = {}  # email -> photoLink string (None/absent omits photoLink)
        self.about_queries = []  # recorded query strings on /drive/v3/about
        self.avatar_routes = {}  # path -> {status, content_type, body, etag, location}
        self.avatar_requests = []  # (path, if_none_match)
        self.avatar_request_headers = []  # (path, {lower_name: value})

    def account_files(self, email=None):
        em = email or self.about_email
        return self.files_by_account.setdefault(em, {})

    def add_file(self, name, content_bytes, modified_time="2026-12-27T01:00:00.000Z", file_id=None, version="1", email=None):
        with self.lock:
            store = self.account_files(email)
            fid = file_id or f"file_{self.next_id}"
            self.next_id += 1
            store[fid] = {
                "id": fid,
                "name": name,
                "content": content_bytes,
                "modifiedTime": modified_time,
                "version": version,
            }
            return fid


class ThreadedHTTPServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def make_handler(state: MockGoogleState):
    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def setup(self):
            super().setup()
            with state.lock:
                state.tcp_connections += 1

        def log_message(self, fmt, *args):
            pass

        def _send_json(self, code, payload, extra_headers=None):
            raw = json.dumps(payload).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            self.wfile.write(raw)

        def _auth_email(self):
            auth = self.headers.get("Authorization", "")
            with state.lock:
                if state.force_401 or not auth.startswith("Bearer "):
                    state.auth_events.append(("drive", 401))
                    return None
                em = state.token_to_email.get(auth[len("Bearer "):])
                if em is None:
                    state.auth_events.append(("drive", 401))
                return em

        def _check_rate_limit(self, target_name=None):
            with state.lock:
                ra = state.force_429_retry_after
                exact = state.force_429_exact_name
                if ra is not None and (exact is None or target_name == exact):
                    state.hit_429_count += 1
                    hit = True
                else:
                    hit = False
            if hit:
                self._send_json(
                    429,
                    {"error": {"code": 429, "message": "Rate limit exceeded"}},
                    extra_headers={"Retry-After": str(ra)},
                )
                return True
            return False

        def do_POST(self):
            parsed = urllib.parse.urlparse(self.path)
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length > 0 else b""

            if parsed.path == "/redirect-target":
                with state.lock:
                    state.redirect_target_hits += 1
                self._send_json(200, {"redirected": True})
                return

            if parsed.path == "/oauth2/token":
                params = urllib.parse.parse_qs(body.decode("utf-8"))
                flat = {k: v[0] for k, v in params.items()}
                with state.lock:
                    state.token_requests.append(flat)
                if not flat.get("client_secret"):
                    self._send_json(400, {"error": "invalid_request", "error_description": "client_secret is missing"})
                    return
                grant = flat.get("grant_type")
                if grant == "authorization_code":
                    with state.lock:
                        ex_redir = state.force_exchange_redirect
                    if ex_redir is not None:
                        r_code, r_loc = ex_redir
                        self.send_response(r_code)
                        self.send_header("Location", r_loc)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    if not flat.get("code") or not flat.get("code_verifier"):
                        self._send_json(400, {"error": "invalid_request"})
                        return
                    access = f"acc_{len(state.token_requests)}"
                    refresh = f"ref_{len(state.token_requests)}"
                    with state.lock:
                        em = state.about_email
                        state.token_to_email[access] = em
                        state.refresh_to_email[refresh] = em
                        exp = state.token_expires_in
                    self._send_json(200, {
                        "access_token": access,
                        "refresh_token": refresh,
                        "expires_in": exp,
                        "token_type": "Bearer",
                    })
                    return
                if grant == "refresh_token":
                    with state.lock:
                        redir = state.force_refresh_redirect
                        if redir is not None:
                            state.auth_events.append(("refresh", redir[0]))
                    if redir is not None:
                        r_code, r_loc = redir
                        self.send_response(r_code)
                        self.send_header("Location", r_loc)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    rt = flat.get("refresh_token", "")
                    with state.lock:
                        forced_refresh_st = state.force_refresh_status
                    if forced_refresh_st is not None:
                        self._send_json(forced_refresh_st, {"error": "temporarily_unavailable"})
                        return
                    with state.lock:
                        if state.force_401 or rt not in state.refresh_to_email:
                            self._send_json(401, {"error": "invalid_grant"})
                            return
                        new_access = f"acc_refreshed_{len(state.token_requests)}"
                        state.token_to_email[new_access] = state.refresh_to_email[rt]
                        exp = state.token_expires_in
                    self._send_json(200, {
                        "access_token": new_access,
                        "expires_in": exp,
                        "token_type": "Bearer",
                    })
                    return
                self._send_json(400, {"error": "unsupported_grant_type"})
                return

            if parsed.path == "/upload/drive/v3/files":
                with state.lock:
                    state.drive_requests.append(("POST", self.path))
                if self._check_rate_limit():
                    return
                with state.lock:
                    if state.block_post_after is not None and state.post_count >= state.block_post_after:
                        should_block = True
                        fail_post = False
                    elif state.fail_after_n_posts is not None and state.post_count >= state.fail_after_n_posts:
                        should_block = False
                        fail_post = True
                    else:
                        state.post_count += 1
                        should_block = False
                        fail_post = False
                if should_block:
                    state.kill_gate_hit.set()
                    state.kill_gate_release.wait(timeout=30)
                    self.close_connection = True
                    return
                if fail_post:
                    self._send_json(400, {"error": {"code": 400, "message": "simulated mid-upload interruption"}})
                    return
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401, "message": "Invalid Credentials"}})
                    return
                ctype = self.headers.get("Content-Type", "")
                m = re.search(r"boundary=([^\s;]+)", ctype)
                if not m:
                    self._send_json(400, {"error": "missing boundary"})
                    return
                boundary = ("--" + m.group(1)).encode("utf-8")
                parts = body.split(boundary)
                meta_part = parts[1].split(b"\r\n\r\n", 1)[1].rstrip(b"\r\n")
                data_part = parts[2].split(b"\r\n\r\n", 1)[1]
                if data_part.endswith(b"\r\n"):
                    data_part = data_part[:-2]
                meta = json.loads(meta_part.decode("utf-8"))
                name = meta["name"]
                now_iso = time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())
                fid = state.add_file(name, data_part, modified_time=now_iso, email=email)
                self._send_json(200, {
                    "id": fid,
                    "name": name,
                    "size": str(len(data_part)),
                    "version": "1",
                    "modifiedTime": now_iso,
                })
                return

            self._send_json(404, {"error": "not found"})

        def do_PATCH(self):
            parsed = urllib.parse.urlparse(self.path)
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length) if length > 0 else b""
            if parsed.path.startswith("/upload/drive/v3/files/"):
                fid = parsed.path[len("/upload/drive/v3/files/"):]
                with state.lock:
                    state.drive_requests.append(("PATCH", self.path))
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401, "message": "Invalid Credentials"}})
                    return
                with state.lock:
                    store = state.account_files(email)
                    tname = store[fid]["name"] if fid in store else None
                    fail500 = state.force_patch_500_name
                    fail_real_500 = state.force_real_500_name
                if self._check_rate_limit(tname):
                    return
                if fail_real_500 and tname == fail_real_500:
                    with state.lock:
                        state.real_500_hits += 1
                    self._send_json(500, {"error": {"code": 500, "message": "simulated HTTP 500 server error"}}, extra_headers={"Retry-After": "0"})
                    return
                if fail500 and tname == fail500:
                    with state.lock:
                        state.patch_500_hits += 1
                    self._send_json(403, {"error": {"code": 403, "message": "simulated write failure"}})
                    return
                with state.lock:
                    store = state.account_files(email)
                    if fid not in store:
                        self._send_json(404, {"error": {"code": 404}})
                        return
                    rec = store[fid]
                    rec["content"] = body
                    rec["version"] = str(int(rec["version"]) + 1)
                    rec["modifiedTime"] = time.strftime("%Y-%m-%dT%H:%M:%S.000Z", time.gmtime())
                    out = {
                        "id": fid,
                        "name": rec["name"],
                        "size": str(len(body)),
                        "version": rec["version"],
                        "modifiedTime": rec["modifiedTime"],
                    }
                self._send_json(200, out)
                return
            self._send_json(404, {"error": "not found"})

        def do_GET(self):
            parsed = urllib.parse.urlparse(self.path)
            qs = urllib.parse.parse_qs(parsed.query)

            if parsed.path == "/redirect-target":
                with state.lock:
                    state.redirect_target_hits += 1
                self._send_json(200, {"redirected": True})
                return

            if parsed.path == "/drive/v3/about":
                with state.lock:
                    state.about_requests += 1
                    state.about_queries.append(parsed.query)
                    about_429 = state.force_about_429_retry_after
                if about_429 is not None:
                    self._send_json(
                        429,
                        {"error": {"code": 429, "message": "about rate limited"}},
                        extra_headers={"Retry-After": str(about_429)},
                    )
                    return
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401}})
                    return
                with state.lock:
                    about_em = state.about_override_email or email
                    photo_link = state.about_photo_links.get(about_em)
                user_obj = {"emailAddress": about_em, "displayName": "Lin"}
                if photo_link is not None:
                    user_obj["photoLink"] = photo_link
                self._send_json(200, {"user": user_obj})
                return

            if parsed.path.startswith("/avatar/"):
                inm = self.headers.get("If-None-Match")
                hdr_map = {k.lower(): v for k, v in self.headers.items()}
                with state.lock:
                    state.avatar_requests.append((parsed.path, inm))
                    state.avatar_request_headers.append((parsed.path, hdr_map))
                    route = dict(state.avatar_routes.get(parsed.path, {}))
                if not route:
                    self.send_response(404)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                status = route.get("status", 200)
                etag = route.get("etag")
                if status == 200 and etag and inm and inm == etag:
                    self.send_response(304)
                    self.send_header("ETag", etag)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if status in (301, 302, 303, 307, 308):
                    self.send_response(status)
                    if route.get("location"):
                        self.send_header("Location", route["location"])
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                body = route.get("body", b"")
                self.send_response(status)
                if route.get("content_type"):
                    self.send_header("Content-Type", route["content_type"])
                if etag:
                    self.send_header("ETag", etag)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
                return

            if parsed.path == "/drive/v3/files":
                with state.lock:
                    state.drive_requests.append(("GET", self.path))
                if self._check_rate_limit():
                    return
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401}})
                    return
                q = qs.get("q", [""])[0]
                m_name = re.search(r"name='([^']+)'", q)
                with state.lock:
                    items = []
                    for rec in state.account_files(email).values():
                        if m_name and rec["name"] != m_name.group(1):
                            continue
                        items.append({
                            "id": rec["id"],
                            "name": rec["name"],
                            "size": str(len(rec["content"])),
                            "version": rec["version"],
                            "modifiedTime": rec["modifiedTime"],
                        })
                    if state.invalidate_token_after_list:
                        state.invalidate_token_after_list = False
                        for tok, em in list(state.token_to_email.items()):
                            if em == email:
                                del state.token_to_email[tok]
                items.sort(key=lambda x: (x["name"], x["id"]))
                self._send_json(200, {"files": items})
                return

            if parsed.path.startswith("/drive/v3/files/"):
                fid = parsed.path[len("/drive/v3/files/"):]
                with state.lock:
                    state.drive_requests.append(("GET", self.path))
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401}})
                    return
                with state.lock:
                    rec = state.account_files(email).get(fid)
                    data = rec["content"] if rec else None
                    tname = rec["name"] if rec else None
                    max_chunk = state.max_chunk_bytes
                if self._check_rate_limit(tname):
                    return
                if data is None:
                    self._send_json(404, {"error": {"code": 404}})
                    return
                rng = self.headers.get("Range")
                if rng:
                    with state.lock:
                        state.range_requests.append((email, fid, tname, rng))
                    m = re.match(r"bytes=(\d+)-(\d*)", rng)
                    if not m:
                        self.send_response(416)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else len(data) - 1
                    if start >= len(data):
                        self.send_response(416)
                        self.send_header("Content-Range", f"bytes */{len(data)}")
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    end = min(end, len(data) - 1)
                    if max_chunk is not None and (end - start + 1) > max_chunk:
                        end = start + max_chunk - 1
                    chunk = data[start : end + 1]
                    self.send_response(206)
                    self.send_header("Content-Type", "application/octet-stream")
                    self.send_header("Content-Range", f"bytes {start}-{end}/{len(data)}")
                    self.send_header("Content-Length", str(len(chunk)))
                    self.end_headers()
                    self.wfile.write(chunk)
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)
                return

            self._send_json(404, {"error": "not found"})

        def do_DELETE(self):
            parsed = urllib.parse.urlparse(self.path)
            if parsed.path.startswith("/drive/v3/files/"):
                with state.lock:
                    state.drive_requests.append(("DELETE", self.path))
                if self._check_rate_limit():
                    return
                email = self._auth_email()
                if not email:
                    self._send_json(401, {"error": {"code": 401}})
                    return
                fid = parsed.path[len("/drive/v3/files/"):]
                with state.lock:
                    state.account_files(email).pop(fid, None)
                self.send_response(204)
                self.end_headers()
                return
            self._send_json(404, {"error": "not found"})

    return Handler


def pdir(data_dir, profile="default"):
    return os.path.join(data_dir, "sync", "profiles", profile)


def run_cli(bin_path, args, env=None, timeout=15):
    merged_env = os.environ.copy()
    if env:
        merged_env.update(env)
    return subprocess.run([bin_path] + args, env=merged_env, capture_output=True, text=True, timeout=timeout)


def assert_no_secrets_on_disk(data_dir, profile="default"):
    sdir = pdir(data_dir, profile)
    for fname in ("status.json", "state.json", "inbox.json"):
        p = os.path.join(sdir, fname)
        if os.path.exists(p):
            text = open(p, "r", encoding="utf-8").read()
            for forbidden in ("access_token", "refresh_token", "client_secret", "acc_", "ref_"):
                assert forbidden not in text, f"Found forbidden token {forbidden!r} in {p}: {text}"


def reserve_closed_loopback_port():
    """Return (port, hold_sock_or_None) for a loopback TCP port that immediately refuses connections.
    On Linux, a bound non-listening socket immediately returns ECONNREFUSED while preventing port reuse.
    On macOS/BSD, a bound non-listening socket drops SYNs (ConnectTimeout), so fall back to verified-refusing
    privileged non-ephemeral port 1. Fail closed rather than returning a released ephemeral port."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    # Windows Winsock retries loopback SYN for ~2s before raising WSAECONNREFUSED;
    # keep timeout short on POSIX so macOS's silent SYN drop falls back quickly.
    probe_timeout = 3.0 if os.name == "nt" else 0.15
    probe = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    probe.settimeout(probe_timeout)
    try:
        probe.connect(("127.0.0.1", port))
    except ConnectionRefusedError:
        return port, s
    except OSError:
        pass
    finally:
        probe.close()
    s.close()
    probe1 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    probe1.settimeout(probe_timeout)
    try:
        probe1.connect(("127.0.0.1", 1))
    except ConnectionRefusedError:
        return 1, None
    except OSError:
        pass
    finally:
        probe1.close()
    raise RuntimeError("failed to reserve a refusing loopback port for offline tests")


def do_login(bin_path, base_url, data_dir, keyring_dir, profile="default", bad_state=False, token_url=None, before_callback=None):
    env = os.environ.copy()
    env["ZAN_SYNC_GOOGLE_CLIENT_ID"] = "test-client-id"
    env["ZAN_SYNC_GOOGLE_CLIENT_SECRET"] = "test-client-secret"
    proc = subprocess.Popen(
        [
            bin_path, "login",
            "--data-dir", data_dir,
            "--profile", profile,
            "--auth-url", f"{base_url}/oauth2/auth",
            "--token-url", token_url or f"{base_url}/oauth2/token",
            "--api-base", f"{base_url}/drive/v3",
            "--upload-base", f"{base_url}/upload/drive/v3",
            "--no-browser",
            "--keyring-file", keyring_dir,
        ],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
    )
    auth_url = None
    deadline = time.time() + 10
    while time.time() < deadline:
        line = proc.stdout.readline()
        if not line:
            break
        line = line.strip()
        if line.startswith("AUTH_URL="):
            auth_url = line[len("AUTH_URL="):]
            break
    assert auth_url, f"Did not receive AUTH_URL from login (stderr={proc.stderr.read()})"
    if before_callback is not None:
        try:
            before_callback()
        except Exception:
            proc.kill()
            proc.wait(timeout=5)
            raise
    qs = urllib.parse.parse_qs(urllib.parse.urlparse(auth_url).query)
    redirect_uri = qs["redirect_uri"][0]
    code_challenge = qs["code_challenge"][0]
    state_val = "wrong-state" if bad_state else qs["state"][0]
    cb_url = f"{redirect_uri}?code=test-auth-code&state={urllib.parse.quote(state_val)}"
    try:
        with urllib.request.urlopen(cb_url, timeout=5) as resp:
            raw_bytes = resp.read()
            cb_status, cb_body = resp.status, raw_bytes.decode("utf-8")
            cb_ct = resp.headers.get("Content-Type", "")
            cb_cl = resp.headers.get("Content-Length", "")
    except urllib.error.HTTPError as e:
        raw_bytes = e.read()
        cb_status, cb_body = e.code, raw_bytes.decode("utf-8")
        cb_ct = e.headers.get("Content-Type", "")
        cb_cl = e.headers.get("Content-Length", "")
    assert cb_ct == "text/html; charset=utf-8", f"Unexpected Content-Type: {cb_ct!r}"
    assert cb_cl == str(len(raw_bytes)), f"Content-Length mismatch: header={cb_cl!r}, bytes={len(raw_bytes)}"
    out, err = proc.communicate(timeout=10)
    return proc.returncode, cb_status, cb_body, out, err, code_challenge


def run_all_tests(bin_path):
    state = MockGoogleState()
    server = ThreadedHTTPServer(("127.0.0.1", 0), make_handler(state))
    port = server.server_address[1]
    base_url = f"http://127.0.0.1:{port}"
    threading.Thread(target=server.serve_forever, daemon=True).start()

    sync_env = {"ZAN_SYNC_GOOGLE_CLIENT_ID": "test-client-id", "ZAN_SYNC_GOOGLE_CLIENT_SECRET": "test-client-secret"}
    common_sync = [
        "sync", "--once",
        "--token-url", f"{base_url}/oauth2/token",
        "--api-base", f"{base_url}/drive/v3",
        "--upload-base", f"{base_url}/upload/drive/v3",
    ]
    lin_files = state.account_files("lin@example.com")

    try:
        with tempfile.TemporaryDirectory(prefix="zan-sync-e2e-") as tmp:
            # 1) Missing client_secret, invalid profile ids, PKCE S256 check, /about email, read-only status, logout
            dir_no_cfg = os.path.join(tmp, "no_cfg")
            kr_no_cfg = os.path.join(tmp, "kr_no_cfg")
            res = run_cli(
                bin_path,
                ["login", "--data-dir", dir_no_cfg, "--no-browser", "--keyring-file", kr_no_cfg],
                env={"ZAN_SYNC_GOOGLE_CLIENT_ID": "", "ZAN_SYNC_GOOGLE_CLIENT_SECRET": ""},
            )
            assert res.returncode != 0
            assert json.load(open(os.path.join(pdir(dir_no_cfg), "status.json")))["state"] == "error"

            for bad_p in ("../evil", "", "Work", "con", "nul.txt"):
                assert run_cli(bin_path, ["status", "--data-dir", dir_no_cfg, "--profile", bad_p]).returncode != 0

            # Reject --expected-email on non-delete-remote subcommands or with empty/malformed values
            r_bad_sub = run_cli(bin_path, ["status", "--data-dir", dir_no_cfg, "--expected-email", "lin@example.com"])
            assert r_bad_sub.returncode != 0 and "expected-email" in r_bad_sub.stderr, r_bad_sub.stderr
            for bad_em in ("   ", "bad-email", "a@@b"):
                r_bad_em = run_cli(bin_path, ["delete-remote", "--confirm", "--data-dir", dir_no_cfg, "--expected-email", bad_em])
                assert r_bad_em.returncode != 0 and "expected-email" in r_bad_em.stderr, (bad_em, r_bad_em.stderr)

            dir_bad = os.path.join(tmp, "bad_state")
            kr_bad = os.path.join(tmp, "kr_bad")
            rc, cb_status, err_body, _, _, _ = do_login(bin_path, base_url, dir_bad, kr_bad, bad_state=True)
            assert rc != 0 and cb_status == 400
            assert "Sign-in couldn't be completed" in err_body and "@media(prefers-color-scheme:dark)" in err_body

            dir_a = os.path.join(tmp, "dev_a")
            kr_a = os.path.join(tmp, "kr_a")
            rc, cb_status, cb_body, _, err, challenge = do_login(bin_path, base_url, dir_a, kr_a)
            assert rc == 0 and cb_status == 200, f"Login failed: rc={rc}, cb={cb_status}, err={err}"
            assert "You're signed in. You can close this tab." in cb_body and "@media(prefers-color-scheme:dark)" in cb_body
            tok_req = state.token_requests[-1]
            assert tok_req["client_secret"] == "test-client-secret"
            expected_chal = base64.urlsafe_b64encode(hashlib.sha256(tok_req["code_verifier"].encode("ascii")).digest()).rstrip(b"=").decode("ascii")
            assert expected_chal == challenge
            assert state.about_requests >= 1
            assert json.load(open(os.path.join(pdir(dir_a), "status.json")))["account_email"] == "lin@example.com"
            assert_no_secrets_on_disk(dir_a)

            dir_ro = os.path.join(tmp, "ro_status")
            st_res = run_cli(bin_path, ["status", "--data-dir", dir_ro])
            assert st_res.returncode == 0 and json.loads(st_res.stdout)["state"] == "signed_out"
            assert not os.path.exists(os.path.join(pdir(dir_ro), "status.json"))

            dir_lo = os.path.join(tmp, "logout_test")
            kr_lo = os.path.join(tmp, "kr_lo")
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_lo, kr_lo)
            assert rc == 0, err
            lo_res = run_cli(bin_path, ["logout", "--data-dir", dir_lo, "--keyring-file", kr_lo])
            assert lo_res.returncode == 0 and json.loads(lo_res.stdout)["state"] == "signed_out"
            before_drive = len(state.drive_requests)
            after_lo = run_cli(bin_path, common_sync + ["--data-dir", dir_lo, "--keyring-file", kr_lo], env=sync_env)
            assert after_lo.returncode == 0 and json.loads(after_lo.stdout)["state"] == "signed_out"
            assert len(state.drive_requests) == before_drive
            print("[PASS] 1. PKCE S256 login, /about email, read-only status, logout -> 0 Drive calls")

            # 2) A/B two-device sync + LWW unknown preservation + bookmark tombstone
            dir_b = os.path.join(tmp, "dev_b")
            kr_b = os.path.join(tmp, "kr_b")
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_b, kr_b)
            assert rc == 0, err

            outbox_a = {
                "meta": {"schema_version": 1, "device_name": "MacBook", "platform": "macos", "app_version": "0.6.2", "updated_at_ms": 1700000000000},
                "tabs": {"platform": "macos", "updated_at_ms": 1700000000000, "tabs": [{"title": "Zan", "url": "https://zan.bz", "space_id": "sp1", "favicon_url": "https://zan.bz/f.ico", "updated_at_ms": 1700000000000, "pinned": True, "split_hint": "left"}]},
                "history_visits": [
                    {"url": "https://keep.example", "title": "Keep", "visited_at_ms": 1700000001000, "visit_id": "va1"},
                    {"url": "https://del1.example", "title": "Del1", "visited_at_ms": 1700000002000, "visit_id": "va2"},
                ],
                "history_deletes": [{"url": "https://del1.example", "deleted_at_ms": 1700000003000}],
                "spaces": {"updated_at_ms": 1000, "desktop_top": 1, "spaces": [{"id": "sp1", "name": "Work-A", "updated_at_ms": 1000, "desktop_boost": "v1"}]},
                "bookmarks": {"updated_at_ms": 1000, "bookmarks": [{"id": "bm1", "url": "https://zan.bz", "updated_at_ms": 1000}]},
                "extensions": {"updated_at_ms": 1000, "extensions": [{"id": "ext1", "enabled": True, "updated_at_ms": 1000}]},
            }
            json.dump(outbox_a, open(os.path.join(pdir(dir_a), "outbox.json"), "w"))

            outbox_b = {
                "meta": {"schema_version": 1, "device_name": "Windows PC", "platform": "windows", "app_version": "0.6.2", "updated_at_ms": 1700000005000},
                "tabs": {"platform": "windows", "updated_at_ms": 1700000005000, "tabs": [{"title": "Docs", "url": "https://docs.example", "updated_at_ms": 1700000005000}]},
                "spaces": {"updated_at_ms": 2000, "mobile_top": 2, "spaces": [{"id": "sp1", "name": "Work-B", "updated_at_ms": 2000, "win_acrylic": True}]},
                "bookmarks": {"updated_at_ms": 2000, "bookmarks": [{"id": "bm1", "url": "https://zan.bz", "updated_at_ms": 2000, "deleted_at_ms": 2000}]},
                "extensions": {"updated_at_ms": 2000, "extensions": [{"id": "ext1", "enabled": False, "updated_at_ms": 2000}]},
            }
            json.dump(outbox_b, open(os.path.join(pdir(dir_b), "outbox.json"), "w"))

            for d, kr in ((dir_a, kr_a), (dir_b, kr_b), (dir_a, kr_a)):
                r = run_cli(bin_path, common_sync + ["--data-dir", d, "--keyring-file", kr], env=sync_env)
                assert r.returncode == 0, f"Sync failed: {r.stderr}\n{r.stdout}"
                assert_no_secrets_on_disk(d)

            inbox_a = json.load(open(os.path.join(pdir(dir_a), "inbox.json")))
            assert inbox_a["other_devices"][0]["platform"] == "windows"
            sp1 = inbox_a["spaces"]["spaces"][0]
            assert sp1["name"] == "Work-B" and sp1["win_acrylic"] is True and sp1["desktop_boost"] == "v1"
            assert inbox_a["spaces"]["desktop_top"] == 1 and inbox_a["spaces"]["mobile_top"] == 2
            bm1 = inbox_a["bookmarks"]["bookmarks"][0]
            assert bm1["id"] == "bm1" and bm1.get("deleted_at_ms") == 2000
            print("[PASS] 2. A/B sync + same-ID LWW unknown preservation + bookmark tombstone")

            # 3) Append-only byte-prefix preservation, multi-chunk 206, same-visit_id correction on swap/shrink,
            #    and unknown nested path `history/archive/part.jsonl` untouched
            dev_a_id = json.load(open(os.path.join(pdir(dir_a), "state.json")))["device_id"]
            hist_before = [r["content"] for r in lin_files.values() if r["name"].startswith(f"v1/devices/{dev_a_id}/history/")][0]
            dels_before = [r["content"] for r in lin_files.values() if r["name"] == f"v1/devices/{dev_a_id}/deletes.jsonl"][0]

            # Add unknown nested path (including a duplicate!) under dev_a -> must NEVER be deleted or modified
            unk_path = f"v1/devices/{dev_a_id}/history/archive/part.jsonl"
            unk1 = state.add_file(unk_path, b"unknown-1\n", file_id="unk_1", email="lin@example.com")
            unk2 = state.add_file(unk_path, b"unknown-2\n", file_id="unk_2", email="lin@example.com")

            outbox_a_batch2 = {
                "meta": outbox_a["meta"],
                "tabs": outbox_a["tabs"],
                "history_visits": [
                    {"url": "https://early.example", "title": "EarlyInSameHour", "visited_at_ms": 1700000000500, "visit_id": "va3"},
                    {"url": "https://del2.example", "title": "Del2", "visited_at_ms": 1700000004000, "visit_id": "va4"},
                ],
                "history_deletes": [{"url": "https://del2.example", "deleted_at_ms": 1700000005000}],
            }
            json.dump(outbox_a_batch2, open(os.path.join(pdir(dir_a), "outbox.json"), "w"))
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
            assert r.returncode == 0, r.stderr
            hist_after = [r["content"] for r in lin_files.values() if r["name"].startswith(f"v1/devices/{dev_a_id}/history/") and "archive" not in r["name"]][0]
            dels_after = [r["content"] for r in lin_files.values() if r["name"] == f"v1/devices/{dev_a_id}/deletes.jsonl"][0]
            assert hist_after.startswith(hist_before) and len(hist_after) > len(hist_before), "history byte prefix must be preserved"
            assert dels_after.startswith(dels_before) and len(dels_after) > len(dels_before), "deletes byte prefix must be preserved"
            assert unk1 in lin_files and unk2 in lin_files, "Unknown nested history/archive/part.jsonl must never be deleted"

            # Force 40-byte 206 chunks so a single JSONL line spans multiple HTTP 206 responses
            state.range_requests.clear()
            with state.lock:
                state.max_chunk_bytes = 40
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            with state.lock:
                state.max_chunk_bytes = None
            assert r.returncode == 0, f"Chunked 206 sync failed: {r.stderr}"
            assert len(state.range_requests) >= 2
            vids_b = {v["visit_id"] for v in json.load(open(os.path.join(pdir(dir_b), "inbox.json")))["history_visits"]}
            assert vids_b == {"va1", "va3"}, vids_b

            # Same-length file_id swap with corrected title for EXISTING visit_id `va1` -> full rebuild replaces stale title!
            for fid, rec in list(lin_files.items()):
                if rec["name"].startswith(f"v1/devices/{dev_a_id}/history/") and "archive" not in rec["name"]:
                    hname = rec["name"]
                    orig_len = len(rec["content"])
                    del lin_files[fid]
                    base_title = "CorrectedSwap"
                    line_swap = (json.dumps({"url": "https://keep.example", "title": base_title, "visited_at_ms": 1700000001000, "visit_id": "va1"}) + "\n").encode("utf-8")
                    if orig_len > len(line_swap):
                        base_title = base_title + ("X" * (orig_len - len(line_swap)))
                        line_swap = (json.dumps({"url": "https://keep.example", "title": base_title, "visited_at_ms": 1700000001000, "visit_id": "va1"}) + "\n").encode("utf-8")
                    state.add_file(hname, line_swap, file_id="file_hist_same_len_swap", email="lin@example.com")
                    break
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, r.stderr
            va1_after_swap = [v for v in json.load(open(os.path.join(pdir(dir_b), "inbox.json")))["history_visits"] if v["visit_id"] == "va1"][0]
            assert va1_after_swap["title"].startswith("CorrectedSwap"), f"Full rebuild must replace stale va1 title: {va1_after_swap}"

            # Same file_id shortened with corrected title -> full rebuild replaces stale title!
            short_line = (json.dumps({"url": "https://keep.example", "title": "CorrectedShrink", "visited_at_ms": 1700000001000, "visit_id": "va1"}) + "\n").encode("utf-8")
            lin_files["file_hist_same_len_swap"]["content"] = short_line
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, r.stderr
            va1_after_shr = [v for v in json.load(open(os.path.join(pdir(dir_b), "inbox.json")))["history_visits"] if v["visit_id"] == "va1"][0]
            assert va1_after_shr["title"] == "CorrectedShrink", va1_after_shr
            print("[PASS] 3. Prefix preservation, chunked 206, full-rebuild corrected visit_id on swap/shrink, unknown path untouched")

            # 4) Corrupt inbox.json fails closed; cursor timestamp mismatch forces re-read from 0; --enabled-scopes
            inbox_b_path = os.path.join(pdir(dir_b), "inbox.json")
            good_inbox_b = open(inbox_b_path).read()
            for bad_body in ("{}", '{"updated_at_ms":1,"synced_scopes":[],"other_devices":[],"history_visits":null,"history_deletes":[],"spaces":{},"bookmarks":{},"extensions":{}}'):
                open(inbox_b_path, "w").write(bad_body)
                r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
                assert r.returncode != 0 and open(inbox_b_path).read() == bad_body

            stale_inbox = json.loads(good_inbox_b)
            stale_inbox["updated_at_ms"] = 12345
            stale_inbox["history_visits"] = []
            json.dump(stale_inbox, open(inbox_b_path, "w"))
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, r.stderr
            assert any(v["visit_id"] == "va1" for v in json.load(open(inbox_b_path))["history_visits"])

            r = run_cli(bin_path, common_sync + ["--enabled-scopes", "tabs", "--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, r.stderr
            inbox_scoped = json.load(open(inbox_b_path))
            assert inbox_scoped["synced_scopes"] == ["tabs"] and len(inbox_scoped["spaces"]["spaces"]) == 1
            print("[PASS] 4. Strict inbox.json validation, timestamp-mismatch reset, and --enabled-scopes preservation")

            # 5) Version-bound tabs.json, duplicate deletes.jsonl write-failure preservation & merge, non-LF EOF tail
            tabs_name = f"v1/devices/{dev_a_id}/tabs.json"
            tabs_fid = [fid for fid, rec in lin_files.items() if rec["name"] == tabs_name][0]
            lin_files[tabs_fid]["version"] = "999"
            lin_files[tabs_fid]["content"] = b'{"platform":"macos","updated_at_ms":1,"tabs":[]}'
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
            assert r.returncode == 0, r.stderr
            assert json.loads(lin_files[tabs_fid]["content"].decode("utf-8"))["tabs"][0]["url"] == "https://zan.bz"

            # Duplicate deletes.jsonl: if winner PATCH fails, assert failed PATCH hit AND both copies' bytes unchanged!
            dels_name = f"v1/devices/{dev_a_id}/deletes.jsonl"
            dels_win_before = [rec["content"] for rec in lin_files.values() if rec["name"] == dels_name][0]
            unique_del = (json.dumps({"url": "https://shr.example", "deleted_at_ms": 1700000099000}) + "\n").encode("utf-8")
            dup_del_fid = state.add_file(dels_name, unique_del, modified_time="2020-01-01T00:00:00.000Z", file_id="dup_del_old", email="lin@example.com")
            with state.lock:
                state.patch_500_hits = 0
                state.force_patch_500_name = dels_name
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
            with state.lock:
                state.force_patch_500_name = None
            assert r.returncode != 0 and state.patch_500_hits >= 1, "Expected simulated PATCH failure to be hit"
            assert dup_del_fid in lin_files and lin_files[dup_del_fid]["content"] == unique_del
            assert [rec["content"] for fid, rec in lin_files.items() if rec["name"] == dels_name and fid != dup_del_fid][0] == dels_win_before

            # Bad outbox history_deletes:[{}] and non-string visit title:123 must fail BEFORE any Drive mutation
            # (0 POST/PATCH/DELETE calls, both duplicate deletes.jsonl file_ids & bytes untouched)
            dels_win_fid = [fid for fid, rec in lin_files.items() if rec["name"] == dels_name and fid != dup_del_fid][0]
            saved_outbox_a = open(os.path.join(pdir(dir_a), "outbox.json")).read()
            for bad_ob in ({"history_deletes": [{}]}, {"history_visits": [{"url": "https://x.example", "title": 123, "visited_at_ms": 1700000001000, "visit_id": "badt"}]}):
                json.dump(bad_ob, open(os.path.join(pdir(dir_a), "outbox.json"), "w"))
                muts_before = sum(1 for m, _ in state.drive_requests if m in ("POST", "PATCH", "DELETE"))
                r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
                muts_after = sum(1 for m, _ in state.drive_requests if m in ("POST", "PATCH", "DELETE"))
                assert r.returncode != 0 and muts_after == muts_before, f"Bad outbox {bad_ob} must fail with 0 Drive mutations"
                assert dup_del_fid in lin_files and lin_files[dup_del_fid]["content"] == unique_del
                assert dels_win_fid in lin_files and lin_files[dels_win_fid]["content"] == dels_win_before
            open(os.path.join(pdir(dir_a), "outbox.json"), "w").write(saved_outbox_a)

            # Now allow merge to succeed -> unique tombstone merged and obsolete copy deleted
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
            assert r.returncode == 0 and dup_del_fid not in lin_files
            dels_winner = [rec for rec in lin_files.values() if rec["name"] == dels_name][0]
            assert b"https://shr.example" in dels_winner["content"]

            # Non-LF valid tail takes effect; truncated tail fails preserving previous inbox.json
            dels_winner["content"] += json.dumps({"url": "https://nolf.example", "deleted_at_ms": 1700000099500}).encode("utf-8")
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0 and any(d["url"] == "https://nolf.example" for d in json.load(open(inbox_b_path))["history_deletes"])
            saved_inbox_b = open(inbox_b_path).read()
            dels_winner["content"] += b'\n{"url":"https://broken'
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode != 0 and open(inbox_b_path).read() == saved_inbox_b
            dels_winner["content"] = unique_del
            print("[PASS] 5. Version-bound tabs.json, duplicate merge failure preservation & success, non-LF EOF tail")

            # 6) Targeted 429 on dev_a/spaces.json: assert 429 hit, next_retry_ms matches status.json,
            #    fixed-future next_retry_ms blocks BOTH sync AND delete-remote with 0 Drive calls
            lin_files["file_hist_same_len_swap"]["content"] += (json.dumps({"url": "https://staged.example", "title": "Staged", "visited_at_ms": 1700000012000, "visit_id": "va_staged"}) + "\n").encode("utf-8")
            for rec in lin_files.values():
                if rec["name"] == f"v1/devices/{dev_a_id}/spaces.json":
                    rec["version"] = str(int(rec["version"]) + 1)
            prev_state_b = json.load(open(os.path.join(pdir(dir_b), "state.json")))
            prev_inbox_b_raw = open(inbox_b_path).read()
            state.range_requests.clear()
            before_ms = int(time.time() * 1000)
            with state.lock:
                state.hit_429_count = 0
                state.force_429_retry_after = 120
                state.force_429_exact_name = f"v1/devices/{dev_a_id}/spaces.json"
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode != 0 and state.hit_429_count >= 1
            assert any(nm and nm.startswith(f"v1/devices/{dev_a_id}/history/") for _, _, nm, _ in state.range_requests)
            cur_state_b = json.load(open(os.path.join(pdir(dir_b), "state.json")))
            cur_status_b = json.load(open(os.path.join(pdir(dir_b), "status.json")))
            assert cur_state_b["history_cursors"] == prev_state_b["history_cursors"]
            assert cur_state_b["history_cursor_fids"] == prev_state_b["history_cursor_fids"]
            assert cur_state_b["next_retry_ms"] == cur_status_b["next_retry_ms"] > before_ms
            assert open(inbox_b_path).read() == prev_inbox_b_raw

            with state.lock:
                state.force_429_retry_after = None
                state.force_429_exact_name = None
            cur_state_b["next_retry_ms"] = 4102444800000
            json.dump(cur_state_b, open(os.path.join(pdir(dir_b), "state.json"), "w"))
            before_drive = len(state.drive_requests)
            assert run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env).returncode != 0
            assert run_cli(bin_path, ["delete-remote", "--confirm", "--data-dir", dir_b, "--keyring-file", kr_b, "--api-base", f"{base_url}/drive/v3"], env=sync_env).returncode != 0
            assert len(state.drive_requests) == before_drive, "Both sync and delete-remote must make 0 Drive calls during backoff"

            cur_state_b["next_retry_ms"] = 0
            json.dump(cur_state_b, open(os.path.join(pdir(dir_b), "state.json"), "w"))
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0 and any(v["visit_id"] == "va_staged" for v in json.load(open(inbox_b_path))["history_visits"])

            # Remote history bucket deleted by another device -> local sync drops vanished visits & cursor
            vanished_key = lin_files["file_hist_same_len_swap"]["name"]
            del lin_files["file_hist_same_len_swap"]
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, r.stderr
            assert len(json.load(open(inbox_b_path))["history_visits"]) == 0, "Vanished bucket visits must be dropped"
            assert vanished_key not in json.load(open(os.path.join(pdir(dir_b), "state.json")))["history_cursors"]

            # /about returning 429 + Retry-After when keyring token lacks email persists backoff window
            dir_ab429 = os.path.join(tmp, "about_429")
            kr_ab429 = os.path.join(tmp, "kr_ab429")
            with state.lock:
                state.force_about_429_retry_after = 90
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_ab429, kr_ab429)
            assert rc == 0, err  # login /about is best-effort on fresh profile
            t0 = int(time.time() * 1000)
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_ab429, "--keyring-file", kr_ab429], env=sync_env)
            with state.lock:
                state.force_about_429_retry_after = None
            assert r.returncode != 0
            ab_st = json.load(open(os.path.join(pdir(dir_ab429), "state.json")))
            ab_su = json.load(open(os.path.join(pdir(dir_ab429), "status.json")))
            assert ab_st["next_retry_ms"] == ab_su["next_retry_ms"] > t0, (ab_st, ab_su)
            print("[PASS] 6. Targeted 429, vanished-bucket cleanup, /about 429 backoff, and fixed-future gate")

            # 7) Dual-profile login isolation, outbox parking on A->B switch, pending-switch reconciliation,
            #    cross-account delete-remote blocked with 0 DELETE calls, and delete-remote -> re-login -> sync!
            dir_multi = os.path.join(tmp, "multi_profile")
            kr_multi = os.path.join(tmp, "kr_multi")
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_multi, kr_multi, profile="work")
            assert rc == 0, err
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_multi, kr_multi, profile="personal")
            assert rc == 0, err
            # Put A-tagged outbox in `work` BEFORE switching `work` to other@example.com
            json.dump({"tabs": {"platform": "macos", "updated_at_ms": 999, "tabs": [{"title": "A_PRIVATE_MARKER", "url": "https://private-a.example", "updated_at_ms": 999}]}}, open(os.path.join(pdir(dir_multi, "work"), "outbox.json"), "w"))
            work_dev_id = json.load(open(os.path.join(pdir(dir_multi, "work"), "state.json")))["device_id"]

            # Switch `work` to other@example.com -> parks outbox.json, rotates device_id, never uploads A_PRIVATE_MARKER to B!
            with state.lock:
                state.about_email = "other@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_multi, kr_multi, profile="work")
            assert rc == 0, err
            new_work_state = json.load(open(os.path.join(pdir(dir_multi, "work"), "state.json")))
            assert new_work_state["device_id"] != work_dev_id and new_work_state["account_email"] == "other@example.com"
            assert not os.path.exists(os.path.join(pdir(dir_multi, "work"), "outbox.json"))
            assert len(glob.glob(os.path.join(pdir(dir_multi, "work"), "outbox.parked.*.json"))) == 1
            r = run_cli(bin_path, common_sync + ["--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi], env=sync_env)
            assert r.returncode == 0, r.stderr
            other_files = state.account_files("other@example.com")
            assert all(b"A_PRIVATE_MARKER" not in rec["content"] for rec in other_files.values()), "A's outbox must NOT leak to B"

            # Cross-account mismatch on delete-remote: restore lin@example.com state.json while keyring has other@example.com -> 0 DELETE calls!
            state.add_file("v1/devices/other-dev/meta.json", b'{"schema_version":1}', email="other@example.com")
            work_state_saved = open(os.path.join(pdir(dir_multi, "work"), "state.json")).read()
            mismatched = json.loads(work_state_saved)
            mismatched["account_email"] = "lin@example.com"
            json.dump(mismatched, open(os.path.join(pdir(dir_multi, "work"), "state.json"), "w"))
            before_deletes = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            r = run_cli(bin_path, ["delete-remote", "--confirm", "--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi, "--api-base", f"{base_url}/drive/v3"], env=sync_env)
            after_deletes = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            assert r.returncode != 0 and after_deletes == before_deletes and len(other_files) > 0, "Cross-account delete-remote must fail with 0 DELETE calls"
            open(os.path.join(pdir(dir_multi, "work"), "state.json"), "w").write(work_state_saved)

            # Distinct --data-dir sharing same --keyring-file must NOT collide
            dir_iso2 = os.path.join(tmp, "multi_profile_other_dir")
            before_drive = len(state.drive_requests)
            r = run_cli(bin_path, common_sync + ["--profile", "work", "--data-dir", dir_iso2, "--keyring-file", kr_multi], env=sync_env)
            assert r.returncode == 0 and json.loads(r.stdout)["state"] == "signed_out" and len(state.drive_requests) == before_drive

            # Unknown-identity legacy sync data refuses login and MUST NOT send 200 "You're signed in"
            dir_unk = os.path.join(tmp, "unknown_id_legacy")
            kr_unk = os.path.join(tmp, "kr_unk")
            os.makedirs(pdir(dir_unk), exist_ok=True)
            json.dump({"device_id": "legacy-dev", "file_ids": {}, "history_cursors": {}, "history_cursor_fids": {}, "last_sync_ms": 1000, "content_hashes": {}, "next_retry_ms": 0}, open(os.path.join(pdir(dir_unk), "state.json"), "w"))
            rc_unk, cb_status_unk, cb_body_unk, _, _, _ = do_login(bin_path, base_url, dir_unk, kr_unk)
            assert rc_unk != 0 and cb_status_unk != 200, (rc_unk, cb_status_unk)
            assert "You're signed in" not in cb_body_unk and "Sign-in couldn't be completed" in cb_body_unk

            # Reconcile interrupted switch (parks tagged outbox & deletes stale inbox) + uncommitted pending discard
            pending_state = {"device_id": "pending-dev-b", "account_email": "other@example.com", "file_ids": {}, "history_cursors": {}, "history_cursor_fids": {}, "last_sync_ms": 0, "content_hashes": {}, "next_retry_ms": 0}
            json.dump(pending_state, open(os.path.join(pdir(dir_multi, "work"), "state.json.pending"), "w"))
            json.dump({"tabs": {"platform": "macos", "updated_at_ms": 1, "tabs": [{"title": "PENDING_PARK_MARKER", "url": "https://p.example", "updated_at_ms": 1}]}}, open(os.path.join(pdir(dir_multi, "work"), "outbox.json"), "w"))
            open(os.path.join(pdir(dir_multi, "work"), "inbox.json"), "w").write("{}")
            r = run_cli(bin_path, common_sync + ["--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi], env=sync_env)
            assert r.returncode == 0 and json.load(open(os.path.join(pdir(dir_multi, "work"), "state.json")))["device_id"] == "pending-dev-b"
            assert not os.path.exists(os.path.join(pdir(dir_multi, "work"), "outbox.json"))
            assert len(glob.glob(os.path.join(pdir(dir_multi, "work"), "outbox.parked.*.json"))) == 2
            assert all(b"PENDING_PARK_MARKER" not in rec["content"] for rec in other_files.values())

            uncommitted = {"device_id": "aborted-dev-c", "account_email": "third@example.com", "file_ids": {}, "history_cursors": {}, "history_cursor_fids": {}, "last_sync_ms": 0, "content_hashes": {}, "next_retry_ms": 0}
            json.dump(uncommitted, open(os.path.join(pdir(dir_multi, "work"), "state.json.pending"), "w"))
            r = run_cli(bin_path, common_sync + ["--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi], env=sync_env)
            assert r.returncode == 0 and json.load(open(os.path.join(pdir(dir_multi, "work"), "state.json")))["device_id"] == "pending-dev-b"
            assert not os.path.exists(os.path.join(pdir(dir_multi, "work"), "state.json.pending"))

            # Real TOCTOU race for delete-remote --expected-email:
            # 1) state.json is A (lin@example.com) + stale status.json is A synced, state.json.pending points to B (other@example.com),
            #    keyring has B, B has Drive files -> delete-remote --confirm --expected-email LIN@example.com MUST fail with 0 LIST,
            #    0 DELETE, preserve B's files, and update status.json to error (no longer A's synced).
            state.add_file("v1/devices/other-toctou/meta.json", b'{"schema_version":1}', email="other@example.com")
            json.dump({"device_id": "dev-a-old", "account_email": "lin@example.com", "file_ids": {}, "history_cursors": {}, "history_cursor_fids": {}, "last_sync_ms": 0, "content_hashes": {}, "next_retry_ms": 0}, open(os.path.join(pdir(dir_multi, "work"), "state.json"), "w"))
            json.dump({"state": "synced", "message": "Synced", "account_email": "lin@example.com", "last_sync_ms": 1000, "next_retry_ms": 0}, open(os.path.join(pdir(dir_multi, "work"), "status.json"), "w"))
            json.dump({"device_id": "dev-b-pending", "account_email": "other@example.com", "file_ids": {}, "history_cursors": {}, "history_cursor_fids": {}, "last_sync_ms": 0, "content_hashes": {}, "next_retry_ms": 0}, open(os.path.join(pdir(dir_multi, "work"), "state.json.pending"), "w"))
            before_lists = sum(1 for m, p in state.drive_requests if m == "GET" and "/files" in p)
            before_deletes = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            r = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--expected-email", "LIN@example.com", "--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi, "--api-base", f"{base_url}/drive/v3"],
                env=sync_env,
            )
            after_lists = sum(1 for m, p in state.drive_requests if m == "GET" and "/files" in p)
            after_deletes = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            assert r.returncode != 0 and "Account changed" in r.stderr, (r.returncode, r.stderr)
            assert after_lists == before_lists and after_deletes == before_deletes and len(other_files) > 0, "TOCTOU delete-remote must issue 0 LISTs & 0 DELETEs and preserve B's files"
            st_after = json.load(open(os.path.join(pdir(dir_multi, "work"), "status.json")))
            assert st_after["state"] == "error" and st_after["account_email"] == "other@example.com" and "Account changed" in st_after["message"], st_after

            # 2) Local state.account_email matches --expected-email, but live /about returns a different email -> fail closed with 0 LIST, 0 DELETE, status.json = error
            json.dump({"state": "synced", "message": "Synced", "account_email": "other@example.com", "last_sync_ms": 1000, "next_retry_ms": 0}, open(os.path.join(pdir(dir_multi, "work"), "status.json"), "w"))
            with state.lock:
                state.about_override_email = "switched@example.com"
            before_lists2 = sum(1 for m, p in state.drive_requests if m == "GET" and "/files" in p)
            before_deletes2 = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            r = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--expected-email", "other@example.com", "--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi, "--api-base", f"{base_url}/drive/v3"],
                env=sync_env,
            )
            with state.lock:
                state.about_override_email = None
            after_lists2 = sum(1 for m, p in state.drive_requests if m == "GET" and "/files" in p)
            after_deletes2 = sum(1 for m, _ in state.drive_requests if m == "DELETE")
            assert r.returncode != 0 and "Account changed" in r.stderr, (r.returncode, r.stderr)
            assert after_lists2 == before_lists2 and after_deletes2 == before_deletes2 and len(other_files) > 0, "Live /about mismatch must issue 0 LISTs & 0 DELETEs"
            st_after2 = json.load(open(os.path.join(pdir(dir_multi, "work"), "status.json")))
            assert st_after2["state"] == "error" and "Account changed" in st_after2["message"], st_after2

            # Matching --expected-email (other@example.com) deletes B's Drive files cleanly!
            r = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--expected-email", "  OTHER@example.com ", "--profile", "work", "--data-dir", dir_multi, "--keyring-file", kr_multi, "--api-base", f"{base_url}/drive/v3"],
                env=sync_env,
            )
            assert r.returncode == 0 and len(other_files) == 0, (r.returncode, r.stderr, other_files)

            # Verify sibling `personal` profile still belongs to lin@example.com and syncs cleanly after `work` switched
            with state.lock:
                state.about_email = "lin@example.com"
            r = run_cli(bin_path, common_sync + ["--profile", "personal", "--data-dir", dir_multi, "--keyring-file", kr_multi], env=sync_env)
            assert r.returncode == 0, r.stderr
            pers_out = json.loads(r.stdout)
            assert pers_out["state"] == "synced" and pers_out["account_email"] == "lin@example.com", pers_out
            assert json.load(open(os.path.join(pdir(dir_multi, "personal"), "state.json")))["account_email"] == "lin@example.com"

            # Auto-refresh + 401 -> paused_reauth
            with state.lock:
                state.token_to_email.clear()
            before_tok = len(state.token_requests)
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env)
            assert r.returncode == 0 and len(state.token_requests) > before_tok and state.token_requests[-1]["grant_type"] == "refresh_token"
            with state.lock:
                state.force_401 = True
            assert run_cli(bin_path, common_sync + ["--data-dir", dir_a, "--keyring-file", kr_a], env=sync_env).returncode != 0
            assert json.load(open(os.path.join(pdir(dir_a), "status.json")))["state"] == "paused_reauth"
            with state.lock:
                state.force_401 = False

            # Unconditional missing-creds delete-remote failure on fresh dir
            assert run_cli(bin_path, ["delete-remote", "--confirm", "--data-dir", os.path.join(tmp, "fresh_del"), "--keyring-file", os.path.join(tmp, "kr_empty"), "--api-base", f"{base_url}/drive/v3"], env=sync_env).returncode != 0

            # Real delete-remote --confirm removes derived inbox.json, keeps outbox.json + account_email,
            # then: (a) same-account re-login works even if inbox.json deletion had failed; (b) different-account login parks A's outbox.json!
            r = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--data-dir", dir_b, "--keyring-file", kr_b, "--token-url", f"{base_url}/oauth2/token", "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3"],
                env=sync_env,
            )
            assert r.returncode == 0, r.stderr
            assert len(lin_files) == 0
            assert os.path.exists(os.path.join(pdir(dir_b), "outbox.json"))
            assert not os.path.exists(os.path.join(pdir(dir_b), "inbox.json")), "delete-remote must remove derived inbox.json"
            assert json.load(open(os.path.join(pdir(dir_b), "status.json")))["state"] == "signed_out"
            assert json.load(open(os.path.join(pdir(dir_b), "state.json")))["account_email"] == "lin@example.com"

            # (a) Simulate lingering inbox.json after delete-remote -> same account A still re-logs in & syncs cleanly!
            open(os.path.join(pdir(dir_b), "inbox.json"), "w").write("{}")
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_b, kr_b)
            assert rc == 0, f"Same-account re-login with lingering inbox failed: {err}"
            os.remove(os.path.join(pdir(dir_b), "inbox.json"))
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_b, "--keyring-file", kr_b], env=sync_env)
            assert r.returncode == 0, f"Sync after delete-remote + re-login failed: {r.stderr}"

            # (b) After delete-remote, logging in as DIFFERENT account B parks A's retained outbox.json (never leaks to B)
            r = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--data-dir", dir_b, "--keyring-file", kr_b, "--token-url", f"{base_url}/oauth2/token", "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3"],
                env=sync_env,
            )
            assert r.returncode == 0 and os.path.exists(os.path.join(pdir(dir_b), "outbox.json"))
            with state.lock:
                state.about_email = "other@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_b, kr_b)
            assert rc == 0, f"Different-account login after delete-remote failed: {err}"
            assert not os.path.exists(os.path.join(pdir(dir_b), "outbox.json")), "A's outbox must be parked when B logs in after delete-remote"
            assert len(glob.glob(os.path.join(pdir(dir_b), "outbox.parked.*.json"))) == 1

            # (c) Legacy single-profile (no --install-dir): state.json without account_email & no history + unmarked outbox
            # -> delete-remote --confirm must persist account_email=A so subsequent login B parks outbox & never leaks to B
            dir_leg_c = os.path.join(tmp, "legacy_del_c")
            kr_leg_c = os.path.join(tmp, "kr_leg_c")
            with state.lock:
                state.about_email = "lin@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_leg_c, kr_leg_c)
            assert rc == 0, err
            with open(os.path.join(pdir(dir_leg_c), "state.json"), "w") as fh:
                json.dump({"schema_version": 1, "device_id": "leg_c_dev", "last_sync_ms": 0}, fh)
            with open(os.path.join(pdir(dir_leg_c), "outbox.json"), "w") as fh:
                json.dump({"meta": {"schema_version": 1, "device_id": "", "device_name": "LegC", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": 1700007000000}, "spaces": {"updated_at_ms": 1700007000000, "spaces": [{"id": "sp_legacy_del_c", "name": "LegCMustPark", "updated_at_ms": 1700007000000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}}, fh)
            r_lc_del = run_cli(
                bin_path,
                ["delete-remote", "--confirm", "--data-dir", dir_leg_c, "--keyring-file", kr_leg_c, "--token-url", f"{base_url}/oauth2/token", "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3"],
                env=sync_env,
            )
            assert r_lc_del.returncode == 0, r_lc_del.stderr
            assert json.load(open(os.path.join(pdir(dir_leg_c), "state.json"))).get("account_email") == "lin@example.com", "legacy delete-remote must preserve verified account_email"
            with state.lock:
                state.about_email = "other@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_leg_c, kr_leg_c)
            assert rc == 0, err
            assert not os.path.exists(os.path.join(pdir(dir_leg_c), "outbox.json")), "legacy outbox must be parked when B logs in"
            parked_lc = glob.glob(os.path.join(pdir(dir_leg_c), "outbox.parked.*.json"))
            assert len(parked_lc) == 1 and "sp_legacy_del_c" in open(parked_lc[0]).read()
            r_lc_sync = run_cli(bin_path, common_sync + ["--data-dir", dir_leg_c, "--keyring-file", kr_leg_c], env=sync_env)
            assert r_lc_sync.returncode == 0, r_lc_sync.stderr
            with state.lock:
                other_blobs = b"".join(f["content"] for f in state.account_files("other@example.com").values())
            assert b"sp_legacy_del_c" not in other_blobs, "parked legacy outbox must NOT leak to remote B"
            print("[PASS] 7. Dual-profile/outbox parking, 0-DELETE guard, pending recovery, delete-remote + same/other re-login")

            # 8) consecutive_failures lifecycle (increment, backoff/status/offline preservation, paused_reauth,
            #    reset on sync/login/delete-remote) + redacted rolling sync.log + rotation + zero PII/secret leak
            dir_f = os.path.join(tmp, "failures_and_log")
            kr_f = os.path.join(tmp, "kr_f")
            with state.lock:
                state.about_email = "lin@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_f, kr_f)
            assert rc == 0, err
            su_login = json.load(open(os.path.join(pdir(dir_f), "status.json")))
            assert su_login["consecutive_failures"] == 0
            assert su_login["last_error_offline"] is False
            assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 0

            # 1st failure (corrupt inbox.json) -> consecutive_failures == 1, last_error_offline == False
            open(os.path.join(pdir(dir_f), "inbox.json"), "w").write("{}")
            r = run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env)
            assert r.returncode != 0
            assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 1
            su_err1 = json.load(open(os.path.join(pdir(dir_f), "status.json")))
            assert su_err1["consecutive_failures"] == 1
            assert su_err1["last_error_offline"] is False

            # Read-only status preserves consecutive_failures == 1 and does NOT append to sync.log
            log_f = os.path.join(pdir(dir_f), "sync.log")
            log_before_status = open(log_f, "r", encoding="utf-8").read()
            st_ro = run_cli(bin_path, ["status", "--data-dir", dir_f])
            assert st_ro.returncode == 0 and json.loads(st_ro.stdout)["consecutive_failures"] == 1
            assert open(log_f, "r", encoding="utf-8").read() == log_before_status, "read-only status must not write sync.log"

            # Offline connect failure (refusing loopback port -> fetch::ErrorKind::Connect)
            # Keep the reservation socket bound (when supported by OS) until all offline test cases finish.
            os.remove(os.path.join(pdir(dir_f), "inbox.json"))
            closed_port, closed_sock = reserve_closed_loopback_port()
            try:
                r_off = run_cli(
                    bin_path,
                    [
                        "sync", "--once",
                        "--token-url", f"http://127.0.0.1:{closed_port}/oauth2/token",
                        "--api-base", f"http://127.0.0.1:{closed_port}/drive/v3",
                        "--upload-base", f"http://127.0.0.1:{closed_port}/upload/drive/v3",
                        "--data-dir", dir_f, "--keyring-file", kr_f,
                    ],
                    env=sync_env,
                )
                assert r_off.returncode != 0
                assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 1, "offline must not increment consecutive_failures"
                su_off = json.load(open(os.path.join(pdir(dir_f), "status.json")))
                assert su_off["consecutive_failures"] == 1
                assert su_off["last_error_offline"] is True, f"offline failure must set last_error_offline=True, got {su_off}"
                st_off_ro = run_cli(bin_path, ["status", "--data-dir", dir_f])
                assert st_off_ro.returncode == 0 and json.loads(st_off_ro.stdout)["last_error_offline"] is True
                assert "outcome=offline" in open(log_f, "r", encoding="utf-8").read(), "offline must log outcome=offline"

                # Backoff window early-exit preserves consecutive_failures == 1
                st_f_doc = json.load(open(os.path.join(pdir(dir_f), "state.json")))
                st_f_doc["next_retry_ms"] = 4102444800000
                json.dump(st_f_doc, open(os.path.join(pdir(dir_f), "state.json"), "w"))
                assert run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env).returncode != 0
                assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 1
                assert json.load(open(os.path.join(pdir(dir_f), "status.json")))["consecutive_failures"] == 1
                st_f_doc["next_retry_ms"] = 0
                json.dump(st_f_doc, open(os.path.join(pdir(dir_f), "state.json"), "w"))

                # 2nd failure -> consecutive_failures == 2, non-offline error resets last_error_offline -> False
                open(os.path.join(pdir(dir_f), "inbox.json"), "w").write("{}")
                assert run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env).returncode != 0
                assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 2
                su_err2 = json.load(open(os.path.join(pdir(dir_f), "status.json")))
                assert su_err2["consecutive_failures"] == 2
                assert su_err2["last_error_offline"] is False, f"non-offline error must clear last_error_offline, got {su_err2}"
                os.remove(os.path.join(pdir(dir_f), "inbox.json"))

                # 401 PausedReauth preserves state == paused_reauth and consecutive_failures == 2,
                # clears last_error_offline, and emits EXACTLY ONE diagnostic log line with real HTTP status code
                lines_before_401 = len(open(log_f, "r", encoding="utf-8").read().splitlines())
                with state.lock:
                    state.force_401 = True
                assert run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env).returncode != 0
                with state.lock:
                    state.force_401 = False
                su_reauth = json.load(open(os.path.join(pdir(dir_f), "status.json")))
                assert su_reauth["state"] == "paused_reauth" and su_reauth["consecutive_failures"] == 2 and su_reauth["last_error_offline"] is False, su_reauth
                reauth_new_lines = open(log_f, "r", encoding="utf-8").read().splitlines()[lines_before_401:]
                assert len(reauth_new_lines) == 1, f"refresh/401 failure must log exactly 1 line, got: {reauth_new_lines}"
                assert "outcome=reauth http=401" in reauth_new_lines[0] and reauth_new_lines[0].endswith(" failures=2"), reauth_new_lines

                # Offline login token exchange while in paused_reauth must log outcome=offline and preserve paused_reauth
                lines_before_off_reauth = len(open(log_f, "r", encoding="utf-8").read().splitlines())
                rc_off_reauth, _, _, _, _, _ = do_login(
                    bin_path, base_url, dir_f, kr_f,
                    token_url=f"http://127.0.0.1:{closed_port}/oauth2/token",
                )
                assert rc_off_reauth != 0, "offline login token exchange must fail"
                off_reauth_lines = open(log_f, "r", encoding="utf-8").read().splitlines()[lines_before_off_reauth:]
                assert len(off_reauth_lines) == 1, f"expected 1 log line for offline login, got: {off_reauth_lines}"
                assert "cmd=login stage=token_exchange outcome=offline http=0" in off_reauth_lines[0] and off_reauth_lines[0].endswith(" failures=2"), off_reauth_lines
                su_after_off_reauth = json.load(open(os.path.join(pdir(dir_f), "status.json")))
                assert su_after_off_reauth == su_reauth, f"paused_reauth status must remain unchanged, got {su_after_off_reauth}"

                # Legacy inbox.json with LWW entry missing updated_at_ms still loads & self-heals on next sync
                legacy_inbox = {
                    "updated_at_ms": 1,
                    "synced_scopes": ["spaces"],
                    "other_devices": [],
                    "history_visits": [],
                    "history_deletes": [],
                    "spaces": {"updated_at_ms": 1, "spaces": [{"id": "sp-legacy", "name": "Legacy"}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                    "bookmarks": {"updated_at_ms": 1, "bookmarks": []},
                    "extensions": {"updated_at_ms": 1, "extensions": []},
                }
                json.dump(legacy_inbox, open(os.path.join(pdir(dir_f), "inbox.json"), "w"))

                # Successful sync resets consecutive_failures -> 0 and last_error_offline -> False
                r_ok = run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env)
                assert r_ok.returncode == 0, r_ok.stderr
                assert json.load(open(os.path.join(pdir(dir_f), "state.json")))["consecutive_failures"] == 0
                su_ok = json.load(open(os.path.join(pdir(dir_f), "status.json")))
                assert su_ok["consecutive_failures"] == 0
                assert su_ok["last_error_offline"] is False

                # Refresh endpoint 302 redirect: must refuse redirect (0 hits to target), preserve http=302 in sync.log/error,
                # increment consecutive_failures 0 -> 1, and set last_error_offline=False
                dir_r302 = os.path.join(tmp, "refresh_302")
                kr_r302 = os.path.join(tmp, "kr_r302")
                with state.lock:
                    state.token_expires_in = 1
                rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_r302, kr_r302)
                with state.lock:
                    state.token_expires_in = 3600
                    state.redirect_target_hits = 0
                    state.force_refresh_redirect = (302, f"{base_url}/redirect-target")
                assert rc == 0, err
                assert json.load(open(os.path.join(pdir(dir_r302), "state.json")))["consecutive_failures"] == 0
                assert json.load(open(os.path.join(pdir(dir_r302), "status.json")))["consecutive_failures"] == 0
                log_r302 = os.path.join(pdir(dir_r302), "sync.log")
                lines_before_302 = len(open(log_r302, "r", encoding="utf-8").read().splitlines())
                r_302 = run_cli(bin_path, common_sync + ["--data-dir", dir_r302, "--keyring-file", kr_r302], env=sync_env)
                with state.lock:
                    state.force_refresh_redirect = None
                    redir_hits = state.redirect_target_hits
                assert r_302.returncode != 0, "302 on token refresh must fail"
                assert redir_hits == 0, f"refresh 302 must NOT follow redirect, got {redir_hits} hits"
                assert "redirect refused" in r_302.stderr and "302" in r_302.stderr, f"expected 302 redirect error, got: {r_302.stderr}"
                r302_lines = open(log_r302, "r", encoding="utf-8").read().splitlines()[lines_before_302:]
                assert len(r302_lines) == 1 and "cmd=sync stage=token_refresh outcome=error http=302" in r302_lines[0] and r302_lines[0].endswith(" failures=1"), r302_lines
                assert json.load(open(os.path.join(pdir(dir_r302), "state.json")))["consecutive_failures"] == 1
                su_302 = json.load(open(os.path.join(pdir(dir_r302), "status.json")))
                assert su_302["state"] == "error" and su_302["consecutive_failures"] == 1 and su_302["last_error_offline"] is False, su_302

                # Login token exchange 307 redirect: must refuse redirect (0 hits to target), preserve http=307, log 1 error line
                dir_ex307 = os.path.join(tmp, "exchange_307")
                kr_ex307 = os.path.join(tmp, "kr_ex307")
                with state.lock:
                    state.redirect_target_hits = 0
                    state.force_exchange_redirect = (307, f"{base_url}/redirect-target")
                rc_307, _, _, _, err_307, _ = do_login(bin_path, base_url, dir_ex307, kr_ex307)
                with state.lock:
                    state.force_exchange_redirect = None
                    redir_hits_307 = state.redirect_target_hits
                assert rc_307 != 0, "307 on login token exchange must fail"
                assert redir_hits_307 == 0, f"exchange 307 must NOT follow redirect, got {redir_hits_307} hits"
                assert "redirect refused" in err_307 and "307" in err_307, f"expected 307 redirect error, got: {err_307}"
                ex307_lines = open(os.path.join(pdir(dir_ex307), "sync.log"), "r", encoding="utf-8").read().splitlines()
                assert len(ex307_lines) == 1 and "cmd=login stage=token_exchange outcome=error http=307" in ex307_lines[0] and ex307_lines[0].endswith(" failures=0"), ex307_lines
                su_307 = json.load(open(os.path.join(pdir(dir_ex307), "status.json")))
                assert su_307["state"] == "error" and su_307["consecutive_failures"] == 0 and su_307["last_error_offline"] is False, su_307

                # 401-triggered refresh 308 redirect (non-expired token hits Drive 401 -> refresh returns 308):
                # must observe Drive 401 before refresh 308 (refresh triggered once), refuse redirect (0 hits to target),
                # preserve http=308, increment consecutive_failures 0 -> 1 once
                dir_r308 = os.path.join(tmp, "refresh_401_308")
                kr_r308 = os.path.join(tmp, "kr_r308")
                rc_r308_in, _, _, _, err_r308_in, _ = do_login(bin_path, base_url, dir_r308, kr_r308)
                assert rc_r308_in == 0, err_r308_in
                assert json.load(open(os.path.join(pdir(dir_r308), "state.json")))["consecutive_failures"] == 0
                assert json.load(open(os.path.join(pdir(dir_r308), "status.json")))["consecutive_failures"] == 0
                log_r308 = os.path.join(pdir(dir_r308), "sync.log")
                lines_before_308 = len(open(log_r308, "r", encoding="utf-8").read().splitlines())
                with state.lock:
                    state.redirect_target_hits = 0
                    state.auth_events.clear()
                    state.force_401 = True
                    state.force_refresh_redirect = (308, f"{base_url}/redirect-target")
                r_308 = run_cli(bin_path, common_sync + ["--data-dir", dir_r308, "--keyring-file", kr_r308], env=sync_env)
                with state.lock:
                    state.force_401 = False
                    state.force_refresh_redirect = None
                    redir_hits_308 = state.redirect_target_hits
                    events_308 = list(state.auth_events)
                assert r_308.returncode != 0, "308 on 401-triggered refresh must fail"
                assert events_308 == [("drive", 401), ("refresh", 308)], f"expected Drive 401 -> single refresh 308, got: {events_308}"
                assert redir_hits_308 == 0, f"401-triggered refresh 308 must NOT follow redirect, got {redir_hits_308} hits"
                assert "redirect refused" in r_308.stderr and "308" in r_308.stderr, f"expected 308 redirect error, got: {r_308.stderr}"
                r308_lines = open(log_r308, "r", encoding="utf-8").read().splitlines()[lines_before_308:]
                assert len(r308_lines) == 1 and "cmd=sync stage=drive outcome=error http=308" in r308_lines[0] and r308_lines[0].endswith(" failures=1"), r308_lines
                assert json.load(open(os.path.join(pdir(dir_r308), "state.json")))["consecutive_failures"] == 1
                su_308 = json.load(open(os.path.join(pdir(dir_r308), "status.json")))
                assert su_308["state"] == "error" and su_308["consecutive_failures"] == 1 and su_308["last_error_offline"] is False, su_308

                # Offline login token exchange preserves active backoff (next_retry_ms > now),
                # while syncing status (no active backoff) updates to error with last_error_offline=True
                su_backoff = json.load(open(os.path.join(pdir(dir_r308), "status.json")))
                su_backoff["state"] = "error"
                su_backoff["message"] = "Sync paused temporarily"
                su_backoff["next_retry_ms"] = 4102444800000
                su_backoff["last_error_offline"] = False
                json.dump(su_backoff, open(os.path.join(pdir(dir_r308), "status.json"), "w"))
                lines_before_off_bo = len(open(log_r308, "r", encoding="utf-8").read().splitlines())
                rc_off_bo, _, _, _, _, _ = do_login(
                    bin_path, base_url, dir_r308, kr_r308,
                    token_url=f"http://127.0.0.1:{closed_port}/oauth2/token",
                )
                assert rc_off_bo != 0, "offline login under active backoff must fail"
                off_bo_lines = open(log_r308, "r", encoding="utf-8").read().splitlines()[lines_before_off_bo:]
                assert len(off_bo_lines) == 1 and "cmd=login stage=token_exchange outcome=offline http=0" in off_bo_lines[0] and off_bo_lines[0].endswith(" failures=1"), off_bo_lines
                su_after_bo = json.load(open(os.path.join(pdir(dir_r308), "status.json")))
                assert su_after_bo == su_backoff, f"active backoff status must remain unchanged, got {su_after_bo}"

                su_syncing = json.load(open(os.path.join(pdir(dir_r308), "status.json")))
                su_syncing["state"] = "syncing"
                su_syncing["message"] = "Syncing..."
                su_syncing["next_retry_ms"] = 0
                su_syncing["last_error_offline"] = False
                json.dump(su_syncing, open(os.path.join(pdir(dir_r308), "status.json"), "w"))
                lines_before_off_sy = len(open(log_r308, "r", encoding="utf-8").read().splitlines())
                rc_off_sy, _, _, _, _, _ = do_login(
                    bin_path, base_url, dir_r308, kr_r308,
                    token_url=f"http://127.0.0.1:{closed_port}/oauth2/token",
                )
                assert rc_off_sy != 0, "offline login from syncing status must fail"
                off_sy_lines = open(log_r308, "r", encoding="utf-8").read().splitlines()[lines_before_off_sy:]
                assert len(off_sy_lines) == 1 and "cmd=login stage=token_exchange outcome=offline http=0" in off_sy_lines[0] and off_sy_lines[0].endswith(" failures=1"), off_sy_lines
                su_after_sy = json.load(open(os.path.join(pdir(dir_r308), "status.json")))
                assert su_after_sy["state"] == "error" and su_after_sy["last_error_offline"] is True and su_after_sy["consecutive_failures"] == 1 and su_after_sy["next_retry_ms"] == 0, su_after_sy

                # Offline failure followed by logout (signed_out) must reset last_error_offline -> False
                r_off2 = run_cli(
                    bin_path,
                    [
                        "sync", "--once",
                        "--token-url", f"http://127.0.0.1:{closed_port}/oauth2/token",
                        "--api-base", f"http://127.0.0.1:{closed_port}/drive/v3",
                        "--upload-base", f"http://127.0.0.1:{closed_port}/upload/drive/v3",
                        "--data-dir", dir_r302, "--keyring-file", kr_r302,
                    ],
                    env=sync_env,
                )
                assert r_off2.returncode != 0
                assert json.load(open(os.path.join(pdir(dir_r302), "status.json")))["last_error_offline"] is True
                r_lo_off = run_cli(bin_path, ["logout", "--data-dir", dir_r302, "--keyring-file", kr_r302])
                assert r_lo_off.returncode == 0, r_lo_off.stderr
                su_lo_off = json.load(open(os.path.join(pdir(dir_r302), "status.json")))
                assert su_lo_off["state"] == "signed_out" and su_lo_off["last_error_offline"] is False, su_lo_off
            finally:
                if closed_sock is not None:
                    closed_sock.close()

            # Rotation blocked when sync.log.1 is a directory: must not append and must preserve sync.log bytes
            filler_line = "1700000000000 cmd=sync stage=done outcome=ok http=200 count=1 dur_ms=1 failures=0\n"
            oversized_body = filler_line * ((256 * 1024 // len(filler_line)) + 5)
            with open(log_f, "w", encoding="utf-8") as lf:
                lf.write(oversized_body)
            if os.name != "nt":
                os.chmod(log_f, 0o600)
            log_bak = log_f + ".1"
            os.mkdir(log_bak)
            r_dir_bak = run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env)
            assert r_dir_bak.returncode == 0, r_dir_bak.stderr
            assert os.path.isdir(log_bak), "sync.log.1 directory must not be removed"
            assert open(log_f, "r", encoding="utf-8").read() == oversized_body, "sync.log bytes must remain unchanged when rotation fails"
            os.rmdir(log_bak)

            # Rotation test: pre-fill sync.log past 256 KiB -> next sync rotates to sync.log.1 and bounds sync.log
            assert os.path.getsize(log_f) > 256 * 1024
            r_rot = run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env)
            assert r_rot.returncode == 0, r_rot.stderr
            assert os.path.exists(log_bak), "sync.log.1 must be created on rotation"
            assert 0 < os.path.getsize(log_f) < 256 * 1024, "active sync.log must stay bounded after rotation"
            if os.name != "nt":
                assert (os.stat(log_f).st_mode & 0o777) == 0o600, f"expected 0600 mode on sync.log, got {oct(os.stat(log_f).st_mode & 0o777)}"

                # Loose-permission sync.log (0644) must be skipped without appending
                os.chmod(log_f, 0o644)
                loose_before = open(log_f, "r", encoding="utf-8").read()
                r_loose = run_cli(bin_path, common_sync + ["--data-dir", dir_f, "--keyring-file", kr_f], env=sync_env)
                assert r_loose.returncode == 0, r_loose.stderr
                assert open(log_f, "r", encoding="utf-8").read() == loose_before, "loose 0644 sync.log must be skipped"
                os.chmod(log_f, 0o600)

                # Non-regular sync.log (FIFO without reader) must NEVER block or fail sync
                fifo_dir = os.path.join(tmp, "fifo_log")
                kr_fifo = os.path.join(tmp, "kr_fifo")
                os.makedirs(pdir(fifo_dir), exist_ok=True)
                fifo_log = os.path.join(pdir(fifo_dir), "sync.log")
                os.mkfifo(fifo_log)
                r_fifo = run_cli(bin_path, common_sync + ["--data-dir", fifo_dir, "--keyring-file", kr_fifo], env=sync_env, timeout=10)
                assert r_fifo.returncode == 0, f"FIFO sync.log must not hang or fail sync: {r_fifo.stderr}"
                os.remove(fifo_log)

            # Isolated save_state_file failure on same-account re-login (cross-platform: profile dir stays writable
            # so status.json atomic replacement genuinely succeeds while state.json rename fails against a directory)
            dir_ro_fail = os.path.join(tmp, "ro_state_fail")
            kr_ro_fail = os.path.join(tmp, "kr_ro_fail")
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_ro_fail, kr_ro_fail)
            assert rc == 0, err
            state_ro_path = os.path.join(pdir(dir_ro_fail), "state.json")
            status_ro_path = os.path.join(pdir(dir_ro_fail), "status.json")
            st_ro_doc = json.load(open(state_ro_path))
            st_ro_doc["consecutive_failures"] = 2
            json.dump(st_ro_doc, open(state_ro_path, "w"))
            # Pre-fill status.json with non-2 / non-error values to prove status.json is newly written on commit failure
            su_ro_doc = json.load(open(status_ro_path))
            su_ro_doc["state"] = "synced"
            su_ro_doc["consecutive_failures"] = 0
            su_ro_doc["last_error_offline"] = True
            json.dump(su_ro_doc, open(status_ro_path, "w"))
            log_ro = os.path.join(pdir(dir_ro_fail), "sync.log")
            lines_before_relogin = len(open(log_ro, "r", encoding="utf-8").read().splitlines())
            state_ro_saved = state_ro_path + ".saved"

            def block_state_rename():
                os.replace(state_ro_path, state_ro_saved)
                os.mkdir(state_ro_path)

            try:
                rc_relogin, _, _, _, _, _ = do_login(
                    bin_path, base_url, dir_ro_fail, kr_ro_fail,
                    before_callback=block_state_rename,
                )
                assert rc_relogin != 0, "re-login must fail non-zero when save_state_file fails"
                relogin_lines = open(log_ro, "r", encoding="utf-8").read().splitlines()[lines_before_relogin:]
                assert len(relogin_lines) == 1 and "cmd=login stage=commit outcome=error" in relogin_lines[0], relogin_lines
                assert relogin_lines[0].endswith(" failures=2"), f"re-login commit failure must preserve failures=2, got: {relogin_lines[0]}"
                su_ro_after = json.load(open(status_ro_path))
                assert su_ro_after["state"] == "error", f"status.json must be newly written to error, got: {su_ro_after}"
                assert su_ro_after["consecutive_failures"] == 2, f"status.json must be newly written with consecutive_failures=2, got: {su_ro_after}"
                assert su_ro_after["last_error_offline"] is False, su_ro_after
                assert not glob.glob(os.path.join(pdir(dir_ro_fail), "state.json.tmp.*")), "failed atomic write must clean up state.json.tmp.*"
            finally:
                try:
                    if os.path.isdir(state_ro_path):
                        os.rmdir(state_ro_path)
                finally:
                    if os.path.exists(state_ro_saved) and not os.path.isdir(state_ro_path):
                        os.replace(state_ro_saved, state_ro_path)

            if os.name != "nt":
                # save_state_file failure on logout (read-only profile dir with consecutive_failures > 0) must exit non-zero
                os.chmod(pdir(dir_ro_fail), 0o500)
                try:
                    r_lo_fail = run_cli(bin_path, ["logout", "--data-dir", dir_ro_fail, "--keyring-file", kr_ro_fail])
                    assert r_lo_fail.returncode != 0, "logout must fail non-zero when save_state_file fails"
                finally:
                    os.chmod(pdir(dir_ro_fail), 0o700)

            # Validate structured format & zero secret/PII/URL/title leakage across EVERY sync.log* produced in tmp
            log_line_re = re.compile(
                r"^\d+ cmd=[a-z0-9_-]+ stage=[a-z0-9_-]+ outcome=(ok|reauth|rate_limited|offline|error|skipped) http=\d+ count=\d+ dur_ms=\d+ failures=\d+$"
            )
            forbidden_in_logs = (
                "access_token", "refresh_token", "client_secret", "id_token", "test-client-secret",
                "acc_", "ref_", "lin@example.com", "other@example.com", "http://", "https://",
                "A_PRIVATE_MARKER", "PENDING_PARK_MARKER", "Work-A", "Work-B", "CorrectedSwap",
            )
            log_files = glob.glob(os.path.join(tmp, "**", "sync.log*"), recursive=True)
            assert len(log_files) >= 3, f"expected sync.log files to be produced, found {log_files}"
            for lp in log_files:
                content = open(lp, "r", encoding="utf-8").read()
                for bad_tok in forbidden_in_logs:
                    assert bad_tok not in content, f"Forbidden secret/PII {bad_tok!r} leaked into {lp}"
                for ln in content.splitlines():
                    assert log_line_re.match(ln), f"Malformed diagnostic log line in {lp}: {ln!r}"
            print("[PASS] 8. consecutive_failures lifecycle, offline skip, rolling sync.log rotation (0600), and zero secret/PII leak")

            # 9) Multi-bucket (53 hour buckets, 500 visits) first sync:
            #    - 0 own-bucket GETs in Step 3 while still merging another device's bucket
            #    - Mid-upload interruption checkpoints state.json and resumes with 0 duplicate uploads
            #    - External version bump on own bucket still triggers download & merge
            dir_m = os.path.join(tmp, "multi53")
            kr_m = os.path.join(tmp, "kr_m")
            with state.lock:
                state.about_email = "multi53@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_m, kr_m)
            assert rc == 0, err
            dev_m_id = json.load(open(os.path.join(pdir(dir_m), "state.json")))["device_id"]

            # Seed another device's history bucket in the same hour as bucket 0
            base_ts_ms = 1798124400000  # 2026-12-24T15:00:00Z
            other_visits_jsonl = (
                json.dumps({"url": "https://other1.example", "title": "Other 1", "visited_at_ms": base_ts_ms + 1000, "visit_id": "ov1"}) + "\n"
                + json.dumps({"url": "https://other2.example", "title": "Other 2", "visited_at_ms": base_ts_ms + 2000, "visit_id": "ov2"}) + "\n"
            ).encode("utf-8")
            state.add_file(
                "v1/devices/other-dev-53/history/2026-12-24T15.jsonl",
                other_visits_jsonl,
                email="multi53@example.com",
            )

            visits_500 = []
            for i in range(500):
                b_idx = i % 53
                ts = base_ts_ms + b_idx * 3600 * 1000 + (i // 53) * 1000
                visits_500.append({
                    "url": f"https://hist-{b_idx}-{i}.example",
                    "title": f"Visit {i}",
                    "visited_at_ms": ts,
                    "visit_id": f"vm_{i}",
                })
            outbox_53 = {
                "meta": {"schema_version": 1, "device_id": dev_m_id, "device_name": "Multi53", "platform": "linux", "app_version": "0.6.8", "updated_at_ms": base_ts_ms},
                "tabs": {"platform": "linux", "updated_at_ms": base_ts_ms, "tabs": [{"title": "T", "url": "https://zan.bz", "updated_at_ms": base_ts_ms}]},
                "history_visits": visits_500,
                "spaces": {"updated_at_ms": base_ts_ms, "spaces": [{"id": "sp-m", "name": "M", "updated_at_ms": base_ts_ms}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "bookmarks": {"updated_at_ms": base_ts_ms, "bookmarks": [{"id": "bm-m", "title": "B", "url": "https://zan.bz", "updated_at_ms": base_ts_ms}]},
            }
            json.dump(outbox_53, open(os.path.join(pdir(dir_m), "outbox.json"), "w"))

            with state.lock:
                state.drive_requests.clear()
                conns_before_m1 = state.tcp_connections
            r_m1 = run_cli(bin_path, common_sync + ["--data-dir", dir_m, "--keyring-file", kr_m], env=sync_env)
            assert r_m1.returncode == 0, r_m1.stderr
            with state.lock:
                m1_reqs = list(state.drive_requests)
                m1_conns = state.tcp_connections - conns_before_m1
                m_files = state.account_files("multi53@example.com")
                own_hist_fids = {fid for fid, rec in m_files.items() if rec["name"].startswith(f"v1/devices/{dev_m_id}/history/")}
            own_hist_gets = [p for m, p in m1_reqs if m == "GET" and any(f"/files/{fid}" in p for fid in own_hist_fids)]
            assert len(own_hist_gets) == 0, f"Step 3 must not re-GET own freshly uploaded history buckets, got {len(own_hist_gets)} GETs (total Drive reqs={len(m1_reqs)})"
            assert len(m1_reqs) <= 65, f"Expected <=65 Drive requests for 53-bucket first sync, got {len(m1_reqs)}"
            assert m1_conns < len(m1_reqs) // 2, f"Expected HTTP/1.1 keep-alive connection reuse (conns={m1_conns} vs reqs={len(m1_reqs)})"
            inbox_m1 = json.load(open(os.path.join(pdir(dir_m), "inbox.json")))
            vids_m1 = {v["visit_id"] for v in inbox_m1["history_visits"]}
            assert len(inbox_m1["history_visits"]) == 502 and "ov1" in vids_m1 and "ov2" in vids_m1 and "vm_0" in vids_m1 and "vm_499" in vids_m1

            # 9B) Mid-upload interruption at 25 POSTs -> checkpointed state.json -> retry with 0 duplicate uploads
            dir_r = os.path.join(tmp, "resume53")
            kr_r = os.path.join(tmp, "kr_r")
            with state.lock:
                state.about_email = "resume53@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_r, kr_r)
            assert rc == 0, err
            dev_r_id = json.load(open(os.path.join(pdir(dir_r), "state.json")))["device_id"]
            outbox_53_r = dict(outbox_53)
            outbox_53_r["meta"] = dict(outbox_53["meta"], device_id=dev_r_id)
            json.dump(outbox_53_r, open(os.path.join(pdir(dir_r), "outbox.json"), "w"))

            with state.lock:
                state.drive_requests.clear()
                state.post_count = 0
                state.fail_after_n_posts = 25
            r_int = run_cli(bin_path, common_sync + ["--data-dir", dir_r, "--keyring-file", kr_r], env=sync_env)
            with state.lock:
                state.fail_after_n_posts = None
            assert r_int.returncode != 0, "Interrupted sync must exit non-zero"
            st_after_int = json.load(open(os.path.join(pdir(dir_r), "state.json")))
            checkpointed_fids = dict(st_after_int["file_ids"])
            checkpointed_hashes = dict(st_after_int["content_hashes"])
            assert len(checkpointed_fids) >= 20 and len(checkpointed_hashes) >= 20, (
                f"Expected incremental checkpoint in state.json after 25 POSTs, got file_ids={len(checkpointed_fids)} hashes={len(checkpointed_hashes)}"
            )

            # Resume: previously checkpointed buckets must have 0 duplicate POST/PATCH/GET
            with state.lock:
                state.drive_requests.clear()
            r_res = run_cli(bin_path, common_sync + ["--data-dir", dir_r, "--keyring-file", kr_r], env=sync_env)
            assert r_res.returncode == 0, r_res.stderr
            with state.lock:
                res_reqs = list(state.drive_requests)
            res_writes = [(m, p) for m, p in res_reqs if m in ("POST", "PATCH")]
            expected_remaining_writes = 57 - len(checkpointed_hashes)
            assert len(res_writes) == expected_remaining_writes, (
                f"Expected exactly {expected_remaining_writes} remaining writes on resume, got {len(res_writes)} (total reqs={len(res_reqs)})"
            )
            res_gets = [p for m, p in res_reqs if m == "GET" and "alt=media" in p]
            assert len(res_gets) == 0, f"Expected 0 media GETs on exact-cached resume, got {len(res_gets)}"
            inbox_r = json.load(open(os.path.join(pdir(dir_r), "inbox.json")))
            assert len(inbox_r["history_visits"]) == 500 and len({v["visit_id"] for v in inbox_r["history_visits"]}) == 500

            # 9C) External version bump on own bucket invalidates cache and merges new remote visit
            with state.lock:
                r_files = state.account_files("resume53@example.com")
                target_fid = [fid for fid, rec in r_files.items() if rec["name"].startswith(f"v1/devices/{dev_r_id}/history/")][0]
                r_files[target_fid]["content"] += (
                    json.dumps({"url": "https://ext.example", "title": "External", "visited_at_ms": base_ts_ms + 999, "visit_id": "v_ext"}) + "\n"
                ).encode("utf-8")
                r_files[target_fid]["version"] = "99"
            r_ext = run_cli(bin_path, common_sync + ["--data-dir", dir_r, "--keyring-file", kr_r], env=sync_env)
            assert r_ext.returncode == 0, r_ext.stderr
            vids_ext = {v["visit_id"] for v in json.load(open(os.path.join(pdir(dir_r), "inbox.json")))["history_visits"]}
            assert "v_ext" in vids_ext, "External version bump on own bucket must not be skipped"

            # 9D) Deterministic hard kill (SIGKILL / TerminateProcess) mid-upload after 2 checkpoint batches (12 POSTs):
            #     state.json already has >=12 checkpointed entries while last_sync_ms==0 and no inbox.json;
            #     restarting zan-sync resumes with 0 duplicate uploads, 0 duplicate remote names, and 500/500 visits.
            dir_k = os.path.join(tmp, "kill53")
            kr_k = os.path.join(tmp, "kr_k")
            with state.lock:
                state.about_email = "kill53@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_k, kr_k)
            assert rc == 0, err
            dev_k_id = json.load(open(os.path.join(pdir(dir_k), "state.json")))["device_id"]
            outbox_53_k = dict(outbox_53)
            outbox_53_k["meta"] = dict(outbox_53["meta"], device_id=dev_k_id)
            json.dump(outbox_53_k, open(os.path.join(pdir(dir_k), "outbox.json"), "w"))

            with state.lock:
                state.drive_requests.clear()
                state.post_count = 0
                state.block_post_after = 12
                state.kill_gate_hit.clear()
                state.kill_gate_release.clear()
            st_k_path = os.path.join(pdir(dir_k), "state.json")
            init_st_k_size = os.stat(st_k_path).st_size
            merged_k_env = os.environ.copy()
            merged_k_env.update(sync_env)
            proc_k = subprocess.Popen(
                [bin_path] + common_sync + ["--data-dir", dir_k, "--keyring-file", kr_k],
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                env=merged_k_env,
            )
            try:
                if not state.kill_gate_hit.wait(timeout=15):
                    rc_early = proc_k.poll()
                    err_txt = ""
                    if rc_early is not None:
                        _, err_bytes = proc_k.communicate(timeout=5)
                        err_txt = err_bytes.decode("utf-8", errors="replace")
                    raise AssertionError(
                        f"Timed out waiting for 13th POST kill gate (rc={rc_early}, post_count={state.post_count}, stderr={err_txt!r})"
                    )
                # Poll via handle-free os.stat() only (never open() before kill/wait,
                # so Windows FILE_SHARE_DELETE never blocks zan-sync's atomic rename).
                deadline = time.monotonic() + 10.0
                checkpoint_grown = False
                while time.monotonic() < deadline:
                    try:
                        if os.stat(st_k_path).st_size >= init_st_k_size + 1800:
                            checkpoint_grown = True
                            break
                    except OSError:
                        pass
                    time.sleep(0.01)
                proc_k.kill()
                proc_k.wait(timeout=10)
            finally:
                with state.lock:
                    state.block_post_after = None
                state.kill_gate_release.set()
                if proc_k.poll() is None:
                    proc_k.kill()
                    proc_k.wait(timeout=10)
            assert checkpoint_grown, "Expected state.json to grow past 2 checkpoint batches before kill()"
            st_k_disk = json.load(open(st_k_path))
            assert len(st_k_disk["file_ids"]) >= 12 and len(st_k_disk["content_hashes"]) >= 12
            assert st_k_disk["last_sync_ms"] == 0, f"Expected last_sync_ms==0 after mid-upload kill, got {st_k_disk['last_sync_ms']}"
            assert not os.path.exists(os.path.join(pdir(dir_k), "inbox.json")), "inbox.json must not exist after mid-upload kill"

            with state.lock:
                state.drive_requests.clear()
            r_k_res = run_cli(bin_path, common_sync + ["--data-dir", dir_k, "--keyring-file", kr_k], env=sync_env)
            assert r_k_res.returncode == 0, r_k_res.stderr
            with state.lock:
                k_res_reqs = list(state.drive_requests)
                k_files = list(state.account_files("kill53@example.com").values())
            k_res_writes = [(m, p) for m, p in k_res_reqs if m in ("POST", "PATCH")]
            assert len(k_res_writes) == 57 - len(st_k_disk["content_hashes"]), (
                f"Expected {57 - len(st_k_disk['content_hashes'])} remaining writes after kill(), got {len(k_res_writes)}"
            )
            k_names = [rec["name"] for rec in k_files]
            assert len(k_names) == len(set(k_names)), f"Duplicate remote filenames after kill()+resume: {len(k_names)} vs {len(set(k_names))}"
            inbox_k = json.load(open(os.path.join(pdir(dir_k), "inbox.json")))
            assert len(inbox_k["history_visits"]) == 500 and len({v["visit_id"] for v in inbox_k["history_visits"]}) == 500

            # 9E) Concurrent 401 refresh encountering transient HTTP 503 must report `error` (never `paused_reauth`)
            dir_401 = os.path.join(tmp, "conc401")
            kr_401 = os.path.join(tmp, "kr_401")
            with state.lock:
                state.about_email = "conc401@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_401, kr_401)
            assert rc == 0, err
            dev_401_id = json.load(open(os.path.join(pdir(dir_401), "state.json")))["device_id"]
            outbox_401 = dict(outbox_53)
            outbox_401["meta"] = dict(outbox_53["meta"], device_id=dev_401_id)
            json.dump(outbox_401, open(os.path.join(pdir(dir_401), "outbox.json"), "w"))
            with state.lock:
                saved_401_toks = [tok for tok, em in state.token_to_email.items() if em == "conc401@example.com"]
            assert saved_401_toks, "Expected access token for conc401@example.com"
            for _attempt in range(3):
                with state.lock:
                    for tok in saved_401_toks:
                        state.token_to_email[tok] = "conc401@example.com"
                    state.invalidate_token_after_list = True
                    state.force_refresh_status = 503
                r_401 = run_cli(bin_path, common_sync + ["--data-dir", dir_401, "--keyring-file", kr_401], env=sync_env)
                with state.lock:
                    state.force_refresh_status = None
                    state.invalidate_token_after_list = False
                assert r_401.returncode != 0, "Concurrent 401 with 503 refresh must fail"
                st_401 = json.load(open(os.path.join(pdir(dir_401), "status.json")))
                assert st_401["state"] == "error", f"Transient 503 during concurrent 401 refresh must report 'error', got {st_401}"

            print(f"[PASS] 9. 53-bucket first sync (0 own-bucket GETs, HTTP/1.1 keep-alive conns={m1_conns}/{len(m1_reqs)}), kill()+resume (0 dup uploads), and concurrent 401/503 -> error")

            # 10) Avatar SWR persistent cache: login fetch, 304/offline preservation, ETag & photoLink updates,
            #     SSRF/size/content-type/500 resilience, zero PII in logs, and logout/switch/delete-remote cleanup
            dir_av = os.path.join(tmp, "avatar_swr")
            kr_av = os.path.join(tmp, "kr_avatar_swr")
            png_v1 = b"\x89PNG\r\n\x1a\n" + b"\x00\x01avatar-v1-bytes"
            png_v2 = b"\x89PNG\r\n\x1a\n" + b"\x00\x02avatar-v2-updated"
            webp_v3 = b"RIFF\x10\x00\x00\x00WEBPVP8 " + b"avatar-v3-webp"
            sha_v1 = hashlib.sha256(png_v1).hexdigest()
            sha_v2 = hashlib.sha256(png_v2).hexdigest()
            sha_v3 = hashlib.sha256(webp_v3).hexdigest()
            av_url_1 = f"{base_url}/avatar/lin-v1.png"
            av_url_2 = f"{base_url}/avatar/lin-v2.webp"
            av_url_b = f"{base_url}/avatar/other-b.png"
            with state.lock:
                state.about_email = "avatar-a@example.com"
                state.about_photo_links["avatar-a@example.com"] = av_url_1
                state.about_queries.clear()
                state.avatar_requests.clear()
                state.avatar_request_headers.clear()
                state.avatar_routes["/avatar/lin-v1.png"] = {
                    "status": 200, "content_type": "image/png", "body": png_v1, "etag": '"etag-v1"'
                }
                state.avatar_routes["/avatar/lin-v2.webp"] = {
                    "status": 200, "content_type": "image/webp", "body": webp_v3, "etag": '"etag-v3"'
                }
                state.avatar_routes["/avatar/other-b.png"] = {
                    "status": 200, "content_type": "image/png", "body": png_v2, "etag": '"etag-b"'
                }

            # 10A: Login fetches photoLink via /about?fields=user(emailAddress,displayName,photoLink) and caches atomically
            rc, _, _, out_av_login, err_av_login, _ = do_login(bin_path, base_url, dir_av, kr_av)
            assert rc == 0, err_av_login
            with state.lock:
                assert any("photoLink" in q for q in state.about_queries), f"/about must request photoLink, got {state.about_queries}"
            st_av1 = json.loads(out_av_login)
            assert st_av1.get("avatar_file") == "avatar.img" and st_av1.get("avatar_sha256") == sha_v1, st_av1
            av_img_path = os.path.join(pdir(dir_av), "avatar.img")
            av_meta_path = os.path.join(pdir(dir_av), "avatar_meta.json")
            assert open(av_img_path, "rb").read() == png_v1
            meta1 = json.load(open(av_meta_path))
            assert meta1["account_email"] == "avatar-a@example.com" and meta1["etag"] == '"etag-v1"' and meta1["sha256"] == sha_v1
            # Read-only `status` preserves avatar fields
            r_st_av = run_cli(bin_path, ["status", "--data-dir", dir_av], env=sync_env)
            assert r_st_av.returncode == 0
            st_ro = json.loads(r_st_av.stdout)
            assert st_ro.get("avatar_file") == "avatar.img" and st_ro.get("avatar_sha256") == sha_v1

            # 10B: Regular sync with unchanged photoLink sends If-None-Match -> 304 preserves cache intact
            with state.lock:
                state.avatar_requests.clear()
            r_av_304 = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_av_304.returncode == 0, r_av_304.stderr
            with state.lock:
                assert ("/avatar/lin-v1.png", '"etag-v1"') in state.avatar_requests, f"Expected If-None-Match on sync, got {state.avatar_requests}"
            st_304 = json.loads(r_av_304.stdout)
            assert st_304["state"] == "synced" and st_304.get("avatar_file") == "avatar.img" and st_304.get("avatar_sha256") == sha_v1
            assert open(av_img_path, "rb").read() == png_v1

            # 10C: Offline sync preserves cached avatar file and status.json fields
            dead_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            dead_sock.bind(("127.0.0.1", 0))
            dead_port = dead_sock.getsockname()[1]
            dead_sock.close()
            dead_base = f"http://127.0.0.1:{dead_port}"
            r_av_off = run_cli(bin_path, [
                "sync", "--once", "--data-dir", dir_av, "--keyring-file", kr_av,
                "--token-url", f"{dead_base}/oauth2/token",
                "--api-base", f"{dead_base}/drive/v3",
                "--upload-base", f"{dead_base}/upload/drive/v3",
            ], env=sync_env)
            assert r_av_off.returncode != 0
            st_off_av = json.load(open(os.path.join(pdir(dir_av), "status.json")))
            assert st_off_av.get("last_error_offline") is True
            assert st_off_av.get("avatar_file") == "avatar.img" and st_off_av.get("avatar_sha256") == sha_v1, st_off_av
            assert open(av_img_path, "rb").read() == png_v1

            # 10D: ETag & content change on same photoLink -> atomic replacement + updated sha256
            with state.lock:
                state.avatar_routes["/avatar/lin-v1.png"] = {
                    "status": 200, "content_type": "image/png", "body": png_v2, "etag": '"etag-v2"'
                }
            r_av_etag = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_av_etag.returncode == 0, r_av_etag.stderr
            st_v2 = json.loads(r_av_etag.stdout)
            assert st_v2.get("avatar_file") == "avatar.img" and st_v2.get("avatar_sha256") == sha_v2
            assert open(av_img_path, "rb").read() == png_v2
            assert json.load(open(av_meta_path))["etag"] == '"etag-v2"'

            # 10E: photoLink URL change -> unconditional GET + atomic replacement with WebP
            with state.lock:
                state.about_photo_links["avatar-a@example.com"] = av_url_2
                state.avatar_requests.clear()
            r_av_url = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_av_url.returncode == 0, r_av_url.stderr
            with state.lock:
                assert ("/avatar/lin-v2.webp", None) in state.avatar_requests, f"photoLink change must not send stale If-None-Match: {state.avatar_requests}"
            st_v3 = json.loads(r_av_url.stdout)
            assert st_v3.get("avatar_file") == "avatar.img" and st_v3.get("avatar_sha256") == sha_v3
            assert open(av_img_path, "rb").read() == webp_v3

            # 10F: SSRF non-whitelisted URL, redirect to evil host, >512 KiB oversized, non-image, 500, and empty photoLink
            #      must ALL keep existing webp_v3 cache intact and never fail main sync
            oversized_png = b"\x89PNG\r\n\x1a\n" + (b"\x00" * (512 * 1024))
            with state.lock:
                state.avatar_routes["/avatar/redir-evil"] = {"status": 302, "location": "https://evil.example/pwn.png"}
                state.avatar_routes["/avatar/oversized.png"] = {"status": 200, "content_type": "image/png", "body": oversized_png, "etag": '"big"'}
                state.avatar_routes["/avatar/not-img"] = {"status": 200, "content_type": "text/html", "body": b"<html>nope</html>", "etag": '"html"'}
                state.avatar_routes["/avatar/err500"] = {"status": 500, "content_type": "text/plain", "body": b"boom"}
            bad_links = [
                "https://evil.example/avatar.png",
                f"{base_url}/avatar/redir-evil",
                f"{base_url}/avatar/oversized.png",
                f"{base_url}/avatar/not-img",
                f"{base_url}/avatar/err500",
                "",
            ]
            for bad in bad_links:
                with state.lock:
                    state.about_photo_links["avatar-a@example.com"] = bad
                r_bad = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
                assert r_bad.returncode == 0, f"Sync must stay green on bad avatar link {bad!r}: {r_bad.stderr}"
                st_bad = json.loads(r_bad.stdout)
                assert st_bad["state"] == "synced" and st_bad.get("avatar_sha256") == sha_v3, f"Existing cache must be preserved for {bad!r}: {st_bad}"
                assert open(av_img_path, "rb").read() == webp_v3

            # 10G: Corrupt local avatar.img bytes -> sha256 mismatch forces unconditional GET (no If-None-Match)
            #      and self-heals cached avatar; 2-hop valid redirect succeeds; 3-hop redirect is rejected
            #      without requesting the 3rd redirect target
            with state.lock:
                state.about_photo_links["avatar-a@example.com"] = av_url_2
                state.avatar_requests.clear()
            with open(av_img_path, "wb") as fh:
                fh.write(b"RIFF0000WEBPcorrupted-bytes")
            r_heal = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_heal.returncode == 0, r_heal.stderr
            with state.lock:
                assert ("/avatar/lin-v2.webp", None) in state.avatar_requests, f"Corrupted avatar.img must omit If-None-Match: {state.avatar_requests}"
            assert open(av_img_path, "rb").read() == webp_v3

            png_hop = b"\x89PNG\r\n\x1a\n" + b"\x00\x09avatar-2hop-ok"
            sha_hop = hashlib.sha256(png_hop).hexdigest()
            with state.lock:
                state.avatar_routes["/avatar/hop1"] = {"status": 302, "location": f"{base_url}/avatar/hop2"}
                state.avatar_routes["/avatar/hop2"] = {"status": 302, "location": f"{base_url}/avatar/hop-final.png"}
                state.avatar_routes["/avatar/hop-final.png"] = {"status": 200, "content_type": "image/png", "body": png_hop, "etag": '"etag-hop"'}
                state.about_photo_links["avatar-a@example.com"] = f"{base_url}/avatar/hop1"
            r_hop2 = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_hop2.returncode == 0, r_hop2.stderr
            st_hop2 = json.loads(r_hop2.stdout)
            assert st_hop2.get("avatar_sha256") == sha_hop and open(av_img_path, "rb").read() == png_hop

            with state.lock:
                state.avatar_routes["/avatar/hop3-a"] = {"status": 302, "location": f"{base_url}/avatar/hop3-b"}
                state.avatar_routes["/avatar/hop3-b"] = {"status": 302, "location": f"{base_url}/avatar/hop3-c"}
                state.avatar_routes["/avatar/hop3-c"] = {"status": 302, "location": f"{base_url}/avatar/hop3-never.png"}
                state.avatar_routes["/avatar/hop3-never.png"] = {"status": 200, "content_type": "image/png", "body": png_v1, "etag": '"never"'}
                state.about_photo_links["avatar-a@example.com"] = f"{base_url}/avatar/hop3-a"
                state.avatar_requests.clear()
            r_hop3 = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_hop3.returncode == 0, r_hop3.stderr
            st_hop3 = json.loads(r_hop3.stdout)
            assert st_hop3["state"] == "synced" and st_hop3.get("avatar_sha256") == sha_hop, st_hop3
            assert open(av_img_path, "rb").read() == png_hop
            with state.lock:
                assert not any(p == "/avatar/hop3-never.png" for p, _ in state.avatar_requests), f"3rd redirect hop must never be requested: {state.avatar_requests}"

            # Assert ZERO Authorization or Cookie headers on every avatar HTTP request
            with state.lock:
                assert len(state.avatar_request_headers) > 0
                for av_path, hdrs in state.avatar_request_headers:
                    assert "authorization" not in hdrs, f"Avatar request {av_path} leaked Authorization header"
                    assert "cookie" not in hdrs, f"Avatar request {av_path} leaked Cookie header"

            # 10H: Zero PII leak in sync.log (no photoLink, email, or avatar path)
            av_log = open(os.path.join(pdir(dir_av), "sync.log")).read()
            assert "avatar-a@example.com" not in av_log
            assert av_url_1 not in av_log and av_url_2 not in av_log and "evil.example" not in av_log
            assert "avatar.img" not in av_log and dir_av not in av_log

            # 10H: Account switch A -> B (B has no photoLink) wipes A's avatar completely;
            #      then B gets its own avatar, logout wipes it, re-login + delete-remote wipes it
            with state.lock:
                state.about_email = "avatar-b@example.com"
                state.about_photo_links.pop("avatar-b@example.com", None)
            rc_sw, _, _, out_sw, err_sw, _ = do_login(bin_path, base_url, dir_av, kr_av)
            assert rc_sw == 0, err_sw
            st_sw = json.loads(out_sw)
            assert st_sw.get("account_email") == "avatar-b@example.com"
            assert "avatar_file" not in st_sw and "avatar_sha256" not in st_sw, st_sw
            assert not os.path.exists(av_img_path) and not os.path.exists(av_meta_path), "Account switch must delete previous account avatar"

            # B gets its own avatar via sync, then logout clears it
            with state.lock:
                state.about_photo_links["avatar-b@example.com"] = av_url_b
            r_b_sync = run_cli(bin_path, common_sync + ["--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_b_sync.returncode == 0 and json.loads(r_b_sync.stdout).get("avatar_sha256") == sha_v2
            assert os.path.exists(av_img_path) and os.path.exists(av_meta_path)
            r_b_out = run_cli(bin_path, ["logout", "--data-dir", dir_av, "--keyring-file", kr_av], env=sync_env)
            assert r_b_out.returncode == 0, r_b_out.stderr
            st_b_out = json.loads(r_b_out.stdout)
            assert st_b_out["state"] == "signed_out" and "avatar_file" not in st_b_out and "avatar_sha256" not in st_b_out
            assert not os.path.exists(av_img_path) and not os.path.exists(av_meta_path), "logout must delete avatar files"

            # Re-login B (caches avatar) -> delete-remote --confirm must also delete avatar files
            rc_b2, _, _, out_b2, err_b2, _ = do_login(bin_path, base_url, dir_av, kr_av)
            assert rc_b2 == 0 and json.loads(out_b2).get("avatar_sha256") == sha_v2, err_b2
            r_b_del = run_cli(bin_path, [
                "delete-remote", "--confirm", "--data-dir", dir_av, "--keyring-file", kr_av,
                "--token-url", f"{base_url}/oauth2/token",
                "--api-base", f"{base_url}/drive/v3",
                "--upload-base", f"{base_url}/upload/drive/v3",
            ], env=sync_env)
            assert r_b_del.returncode == 0, r_b_del.stderr
            st_b_del = json.loads(r_b_del.stdout)
            assert st_b_del["state"] == "signed_out" and "avatar_file" not in st_b_del and "avatar_sha256" not in st_b_del
            assert not os.path.exists(av_img_path) and not os.path.exists(av_meta_path), "delete-remote must delete avatar files"

            print("[PASS] 10. Avatar SWR cache (login/304/offline/ETag/photoLink/SSRF/oversized/500/zero-PII/switch/logout/delete-remote)")

            # 11) Bookmarks initial pull-before-push (`awaiting_initial_pull`):
            # 11A) Empty cloud first device uploads immediately even with awaiting_initial_pull=True,
            #      and strips awaiting_initial_pull before writing to Drive.
            bm_email_empty = "bm-empty@example.com"
            dir_bm_x = os.path.join(tmp, "bm_empty_x")
            kr_bm_x = os.path.join(tmp, "kr_bm_x")
            with state.lock:
                state.about_email = bm_email_empty
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_bm_x, kr_bm_x)
            assert rc == 0, err
            dev_bm_x = json.load(open(os.path.join(pdir(dir_bm_x), "state.json")))["device_id"]
            outbox_bm_x = {
                "meta": {"schema_version": 1, "device_id": dev_bm_x, "device_name": "DevX", "platform": "macos", "app_version": "0.6.8", "updated_at_ms": 1700001000000},
                "bookmarks": {
                    "updated_at_ms": 1700001000000,
                    "awaiting_initial_pull": True,
                    "bookmarks": [
                        {"id": "x-u1", "title": "Home", "url": "https://home.example/", "parent_id": "bookmark_bar", "order": 0, "updated_at_ms": 1700001000000},
                    ],
                },
            }
            json.dump(outbox_bm_x, open(os.path.join(pdir(dir_bm_x), "outbox.json"), "w"))
            r_bm_x = run_cli(bin_path, common_sync + ["--enabled-scopes", "bookmarks", "--data-dir", dir_bm_x, "--keyring-file", kr_bm_x], env=sync_env)
            assert r_bm_x.returncode == 0, r_bm_x.stderr
            with state.lock:
                x_bm_files = {rec["name"]: rec["content"] for rec in state.account_files(bm_email_empty).values()}
            x_bm_path = f"v1/devices/{dev_bm_x}/bookmarks.json"
            assert x_bm_path in x_bm_files, f"Empty cloud first device must upload bookmarks on round 1: {list(x_bm_files.keys())}"
            x_bm_remote = json.loads(x_bm_files[x_bm_path].decode("utf-8"))
            assert "awaiting_initial_pull" not in x_bm_remote, f"awaiting_initial_pull must be stripped before Drive upload: {x_bm_remote}"
            assert [b["id"] for b in x_bm_remote["bookmarks"]] == ["x-u1"]

            # 11B) Peer already has bookmarks: DevB with awaiting_initial_pull=True skips upload on round 1,
            #      receives peer-only inbox (0 DevB ids), then uploads converged tree cleanly on round 2.
            bm_email_pair = "bm-pair@example.com"
            dir_bm_a = os.path.join(tmp, "bm_pair_a")
            kr_bm_a = os.path.join(tmp, "kr_bm_a")
            dir_bm_b = os.path.join(tmp, "bm_pair_b")
            kr_bm_b = os.path.join(tmp, "kr_bm_b")
            with state.lock:
                state.about_email = bm_email_pair
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_bm_a, kr_bm_a)
            assert rc == 0, err
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_bm_b, kr_bm_b)
            assert rc == 0, err
            dev_bm_a = json.load(open(os.path.join(pdir(dir_bm_a), "state.json")))["device_id"]
            dev_bm_b = json.load(open(os.path.join(pdir(dir_bm_b), "state.json")))["device_id"]

            outbox_bm_a = {
                "meta": {"schema_version": 1, "device_id": dev_bm_a, "device_name": "DevA", "platform": "macos", "app_version": "0.6.8", "updated_at_ms": 1700002000000},
                "bookmarks": {
                    "updated_at_ms": 1700002000000,
                    "bookmarks": [
                        {"id": "a-f1", "title": "Work", "url": None, "parent_id": "bookmark_bar", "order": 0, "updated_at_ms": 1700002000000},
                        {"id": "a-u1", "title": "Spec", "url": "https://spec.example/", "parent_id": "a-f1", "order": 0, "updated_at_ms": 1700002000000},
                    ],
                },
            }
            json.dump(outbox_bm_a, open(os.path.join(pdir(dir_bm_a), "outbox.json"), "w"))
            r_bm_a = run_cli(bin_path, common_sync + ["--enabled-scopes", "bookmarks", "--data-dir", dir_bm_a, "--keyring-file", kr_bm_a], env=sync_env)
            assert r_bm_a.returncode == 0, r_bm_a.stderr

            outbox_bm_b1 = {
                "meta": {"schema_version": 1, "device_id": dev_bm_b, "device_name": "DevB", "platform": "macos", "app_version": "0.6.8", "updated_at_ms": 1700002001000},
                "bookmarks": {
                    "updated_at_ms": 1700002001000,
                    "awaiting_initial_pull": True,
                    "bookmarks": [
                        {"id": "b-f1", "title": "Work", "url": None, "parent_id": "bookmark_bar", "order": 0, "updated_at_ms": 1700002001000},
                        {"id": "b-u1", "title": "Spec", "url": "https://spec.example/", "parent_id": "b-f1", "order": 0, "updated_at_ms": 1700002001000},
                    ],
                },
            }
            json.dump(outbox_bm_b1, open(os.path.join(pdir(dir_bm_b), "outbox.json"), "w"))
            r_bm_b1 = run_cli(bin_path, common_sync + ["--enabled-scopes", "bookmarks", "--data-dir", dir_bm_b, "--keyring-file", kr_bm_b], env=sync_env)
            assert r_bm_b1.returncode == 0, r_bm_b1.stderr
            with state.lock:
                pair_files_1 = {rec["name"]: rec["content"] for rec in state.account_files(bm_email_pair).values()}
            b_bm_path = f"v1/devices/{dev_bm_b}/bookmarks.json"
            assert b_bm_path not in pair_files_1, f"DevB must NOT upload bookmarks.json during awaiting_initial_pull when peer exists: {list(pair_files_1.keys())}"
            inbox_b1 = json.load(open(os.path.join(pdir(dir_bm_b), "inbox.json")))
            assert "awaiting_initial_pull" not in inbox_b1["bookmarks"]
            assert sorted(b["id"] for b in inbox_b1["bookmarks"]["bookmarks"]) == ["a-f1", "a-u1"], (
                f"DevB round-1 inbox must contain only DevA bookmarks, got {inbox_b1['bookmarks']['bookmarks']}"
            )

            # Round 2: DevB converged IDs and drops awaiting_initial_pull -> uploads cleanly to Drive.
            outbox_bm_b2 = {
                "meta": {"schema_version": 1, "device_id": dev_bm_b, "device_name": "DevB", "platform": "macos", "app_version": "0.6.8", "updated_at_ms": 1700002002000},
                "bookmarks": {
                    "updated_at_ms": 1700002002000,
                    "bookmarks": [
                        {"id": "a-f1", "title": "Work", "url": None, "parent_id": "bookmark_bar", "order": 0, "updated_at_ms": 1700002000000},
                        {"id": "a-u1", "title": "Spec", "url": "https://spec.example/", "parent_id": "a-f1", "order": 0, "updated_at_ms": 1700002000000},
                        {"id": "b-extra", "title": "LocalOnly", "url": "https://local.example/", "parent_id": "a-f1", "order": 1, "updated_at_ms": 1700002002000},
                    ],
                },
            }
            json.dump(outbox_bm_b2, open(os.path.join(pdir(dir_bm_b), "outbox.json"), "w"))
            r_bm_b2 = run_cli(bin_path, common_sync + ["--enabled-scopes", "bookmarks", "--data-dir", dir_bm_b, "--keyring-file", kr_bm_b], env=sync_env)
            assert r_bm_b2.returncode == 0, r_bm_b2.stderr
            with state.lock:
                pair_files_2 = {rec["name"]: rec["content"] for rec in state.account_files(bm_email_pair).values()}
            assert b_bm_path in pair_files_2, "DevB must upload bookmarks.json on round 2 after initial pull"
            b_bm_remote = json.loads(pair_files_2[b_bm_path].decode("utf-8"))
            assert "awaiting_initial_pull" not in b_bm_remote, f"Drive bookmarks.json must not contain awaiting_initial_pull: {b_bm_remote}"
            assert sorted(b["id"] for b in b_bm_remote["bookmarks"]) == ["a-f1", "a-u1", "b-extra"]

            print("[PASS] 11. Bookmarks awaiting_initial_pull (empty cloud uploads round 1; peer-present skips round 1 upload, peer-only inbox, clean round 2 upload)")

            # 12) Peer file cache across sync rounds:
            #     Round 2 with unchanged peer files -> 0 peer HTTP GETs;
            #     corrupt blob -> fail-open single-file re-download & self-heal;
            #     peer update -> re-downloads only changed file and merges latest content;
            #     vanished peer file -> orphan cache pruned;
            #     logout / account switch / delete-remote -> peer_cache completely wiped.
            pc_email_a = "peer-cache-a@example.com"
            pc_email_b = "peer-cache-b@example.com"
            dir_pc_a = os.path.join(tmp, "pc_a")
            kr_pc_a = os.path.join(tmp, "kr_pc_a")
            dir_pc_b = os.path.join(tmp, "pc_b")
            kr_pc_b = os.path.join(tmp, "kr_pc_b")
            with state.lock:
                state.about_email = pc_email_a
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_pc_a, kr_pc_a)
            assert rc == 0, err
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_pc_b, kr_pc_b)
            assert rc == 0, err
            dev_pc_a = json.load(open(os.path.join(pdir(dir_pc_a), "state.json")))["device_id"]
            dev_pc_b = json.load(open(os.path.join(pdir(dir_pc_b), "state.json")))["device_id"]

            outbox_pc_a = {
                "meta": {"schema_version": 1, "device_id": dev_pc_a, "device_name": "PeerAlpha", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": 1700003000000},
                "tabs": {"platform": "macos", "updated_at_ms": 1700003000000, "tabs": [{"url": "https://alpha-v1.example/", "title": "Alpha V1", "pinned": False}]},
                "history_deletes": [{"url": "https://deleted-by-alpha.example/", "deleted_at_ms": 1700003000000}],
                "spaces": {"updated_at_ms": 1700003000000, "spaces": [{"id": "sp-alpha", "name": "AlphaSpace", "updated_at_ms": 1700003000000}]},
                "bookmarks": {"updated_at_ms": 1700003000000, "bookmarks": [{"id": "bm-alpha", "title": "AlphaBM", "url": "https://bm.example/", "parent_id": "bookmark_bar", "order": 0, "updated_at_ms": 1700003000000}]},
                "extensions": {"updated_at_ms": 1700003000000, "extensions": [{"id": "ext-alpha", "enabled": True, "updated_at_ms": 1700003000000}]},
            }
            json.dump(outbox_pc_a, open(os.path.join(pdir(dir_pc_a), "outbox.json"), "w"))
            r_pc_a1 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_a, "--keyring-file", kr_pc_a], env=sync_env)
            assert r_pc_a1.returncode == 0, r_pc_a1.stderr

            outbox_pc_b = {
                "meta": {"schema_version": 1, "device_id": dev_pc_b, "device_name": "PeerBeta", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": 1700003000100},
                "tabs": {"platform": "macos", "updated_at_ms": 1700003000100, "tabs": [{"url": "https://beta-v1.example/", "title": "Beta V1", "pinned": False}]},
            }
            json.dump(outbox_pc_b, open(os.path.join(pdir(dir_pc_b), "outbox.json"), "w"))
            r_pc_b1 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_b1.returncode == 0, r_pc_b1.stderr

            with state.lock:
                peer_a_fids = {
                    fid: rec["name"]
                    for fid, rec in state.account_files(pc_email_a).items()
                    if rec["name"].startswith(f"v1/devices/{dev_pc_a}/")
                }
            assert len(peer_a_fids) == 6, f"Expected 6 peer files from DevA, got {peer_a_fids}"

            def peer_get_paths(reqs, fid_map):
                hits = []
                for method, path in reqs:
                    if method == "GET" and path.startswith("/drive/v3/files/"):
                        fid = path[len("/drive/v3/files/"):].split("?", 1)[0]
                        if fid in fid_map:
                            hits.append(fid_map[fid])
                return hits

            # Round 2: remote files unchanged -> 0 peer file HTTP GETs
            with state.lock:
                state.drive_requests.clear()
            r_pc_b2 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_b2.returncode == 0, r_pc_b2.stderr
            with state.lock:
                round2_peer_gets = peer_get_paths(state.drive_requests, peer_a_fids)
            assert len(round2_peer_gets) == 0, f"Round 2 with unchanged peer files must issue 0 peer GETs, got {round2_peer_gets}"
            inbox_b2 = json.load(open(os.path.join(pdir(dir_pc_b), "inbox.json")))
            assert inbox_b2["other_devices"][0]["device_name"] == "PeerAlpha"
            assert inbox_b2["other_devices"][0]["tabs"][0]["url"] == "https://alpha-v1.example/"
            assert [d["url"] for d in inbox_b2["history_deletes"]] == ["https://deleted-by-alpha.example/"]
            assert [s["name"] for s in inbox_b2["spaces"]["spaces"]] == ["AlphaSpace"]
            assert [b["title"] for b in inbox_b2["bookmarks"]["bookmarks"]] == ["AlphaBM"]
            assert [e["id"] for e in inbox_b2["extensions"]["extensions"]] == ["ext-alpha"]

            # Corrupt one cached peer blob -> fail-open re-downloads ONLY that file and self-heals
            pc_cache_dir = os.path.join(pdir(dir_pc_b), "peer_cache")
            pc_index_path = os.path.join(pc_cache_dir, "index.json")
            assert os.path.isfile(pc_index_path), "peer_cache/index.json must exist after sync"
            pc_index = json.load(open(pc_index_path))
            tabs_key = f"v1/devices/{dev_pc_a}/tabs.json"
            assert tabs_key in pc_index["entries"], f"Missing {tabs_key} in peer_cache index: {pc_index}"
            corrupt_blob = os.path.join(pc_cache_dir, pc_index["entries"][tabs_key]["blob"])
            with open(corrupt_blob, "wb") as fh:
                fh.write(b"{corrupt-json")
            with state.lock:
                state.drive_requests.clear()
            r_pc_heal = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_heal.returncode == 0, r_pc_heal.stderr
            with state.lock:
                heal_gets = peer_get_paths(state.drive_requests, peer_a_fids)
            assert heal_gets == [tabs_key], f"Corrupt blob must fail-open and re-download only {tabs_key}, got {heal_gets}"
            # Next round after self-heal is 0 GETs again
            with state.lock:
                state.drive_requests.clear()
            r_pc_after_heal = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_after_heal.returncode == 0, r_pc_after_heal.stderr
            with state.lock:
                after_heal_gets = peer_get_paths(state.drive_requests, peer_a_fids)
            assert len(after_heal_gets) == 0, f"Post-heal sync must hit cache (0 GETs), got {after_heal_gets}"

            # Peer modifies tabs.json -> DevB re-downloads ONLY tabs.json and merges latest content
            outbox_pc_a["tabs"] = {
                "platform": "macos",
                "updated_at_ms": 1700003005000,
                "tabs": [{"url": "https://alpha-v2.example/", "title": "Alpha V2", "pinned": True}],
            }
            json.dump(outbox_pc_a, open(os.path.join(pdir(dir_pc_a), "outbox.json"), "w"))
            r_pc_a2 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_a, "--keyring-file", kr_pc_a], env=sync_env)
            assert r_pc_a2.returncode == 0, r_pc_a2.stderr
            with state.lock:
                state.drive_requests.clear()
            r_pc_b3 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_b3.returncode == 0, r_pc_b3.stderr
            with state.lock:
                update_gets = peer_get_paths(state.drive_requests, peer_a_fids)
            assert update_gets == [tabs_key], f"Peer tabs update must re-download only {tabs_key}, got {update_gets}"
            inbox_b3 = json.load(open(os.path.join(pdir(dir_pc_b), "inbox.json")))
            assert inbox_b3["other_devices"][0]["tabs"][0]["url"] == "https://alpha-v2.example/"

            # Vanished peer file -> orphan cache entry and blob pruned on next sync
            ext_key = f"v1/devices/{dev_pc_a}/extensions.json"
            ext_blob = os.path.join(pc_cache_dir, json.load(open(pc_index_path))["entries"][ext_key]["blob"])
            assert os.path.isfile(ext_blob)
            with state.lock:
                ext_fids = [fid for fid, rec in state.account_files(pc_email_a).items() if rec["name"] == ext_key]
                for fid in ext_fids:
                    del state.account_files(pc_email_a)[fid]
            r_pc_b4 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_b4.returncode == 0, r_pc_b4.stderr
            assert not os.path.exists(ext_blob), "Vanished peer file blob must be pruned from peer_cache"
            assert ext_key not in json.load(open(pc_index_path))["entries"], "Vanished peer file must be pruned from peer_cache index"

            # Cold cache vs partial hit merge-order equivalence on tied (url, deleted_at_ms) deletes with different extra fields
            del_tie_1_key = "v1/devices/peer_tie_1/deletes.jsonl"
            del_tie_2_key = "v1/devices/peer_tie_2/deletes.jsonl"
            tie_line_1 = (json.dumps({"url": "https://tie-order.example/", "deleted_at_ms": 1700003099000, "extra_from": "tie_1"}) + "\n").encode("utf-8")
            tie_line_2 = (json.dumps({"url": "https://tie-order.example/", "deleted_at_ms": 1700003099000, "extra_from": "tie_2"}) + "\n").encode("utf-8")
            state.add_file(del_tie_1_key, tie_line_1, email=pc_email_a)
            state.add_file(del_tie_2_key, tie_line_2, email=pc_email_a)
            r_tie_cold = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_tie_cold.returncode == 0, r_tie_cold.stderr
            cold_deletes = json.load(open(os.path.join(pdir(dir_pc_b), "inbox.json")))["history_deletes"]
            # Corrupt ONLY peer_tie_1's cached blob so peer_tie_2 hits cache while peer_tie_1 re-downloads
            tie_idx = json.load(open(pc_index_path))["entries"]
            with open(os.path.join(pc_cache_dir, tie_idx[del_tie_1_key]["blob"]), "wb") as fh:
                fh.write(b"corrupt")
            r_tie_partial = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_tie_partial.returncode == 0, r_tie_partial.stderr
            partial_deletes = json.load(open(os.path.join(pdir(dir_pc_b), "inbox.json")))["history_deletes"]
            assert partial_deletes == cold_deletes, f"Partial cache hit changed merge order: cold={cold_deletes} partial={partial_deletes}"

            # Secret-bearing remote peer doc must NOT be written into peer_cache/ (even when inbox rejects it)
            secret_peer_key = "v1/devices/peer_secret/tabs.json"
            secret_fid = state.add_file(
                secret_peer_key,
                json.dumps({"platform": "macos", "updated_at_ms": 1700003100000, "tabs": [], "access_token": "SECRET_PEER_BLOB_TOKEN"}).encode("utf-8"),
                email=pc_email_a,
            )
            r_sec = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_sec.returncode != 0, "Sync must refuse secret-bearing remote peer doc"
            for fn in os.listdir(pc_cache_dir):
                fpath = os.path.join(pc_cache_dir, fn)
                if os.path.isfile(fpath):
                    raw_blob = open(fpath, "rb").read()
                    assert b"SECRET_PEER_BLOB_TOKEN" not in raw_blob, f"Secret leaked into peer_cache file {fn}"
            with state.lock:
                del state.account_files(pc_email_a)[secret_fid]

            # Logout wipes peer_cache completely
            r_pc_out = run_cli(bin_path, ["logout", "--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_out.returncode == 0, r_pc_out.stderr
            assert not os.path.exists(pc_cache_dir), "logout must wipe peer_cache directory"

            # Re-login A + sync repopulates peer_cache -> switch account A -> B wipes peer_cache completely
            with state.lock:
                state.about_email = pc_email_a
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_pc_b, kr_pc_b)
            assert rc == 0, err
            r_pc_b5 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_b, "--keyring-file", kr_pc_b], env=sync_env)
            assert r_pc_b5.returncode == 0 and os.path.isdir(pc_cache_dir), r_pc_b5.stderr
            with state.lock:
                state.about_email = pc_email_b
            rc_sw_pc, _, _, _, err_sw_pc, _ = do_login(bin_path, base_url, dir_pc_b, kr_pc_b)
            assert rc_sw_pc == 0, err_sw_pc
            assert not os.path.exists(pc_cache_dir), "Account switch must wipe previous account peer_cache"

            # Fresh dir synced to A -> delete-remote wipes peer_cache completely
            dir_pc_del = os.path.join(tmp, "pc_del")
            kr_pc_del = os.path.join(tmp, "kr_pc_del")
            with state.lock:
                state.about_email = pc_email_a
            rc, _, _, _, err, _ = do_login(bin_path, base_url, dir_pc_del, kr_pc_del)
            assert rc == 0, err
            r_pc_d1 = run_cli(bin_path, common_sync + ["--data-dir", dir_pc_del, "--keyring-file", kr_pc_del], env=sync_env)
            assert r_pc_d1.returncode == 0, r_pc_d1.stderr
            del_cache_dir = os.path.join(pdir(dir_pc_del), "peer_cache")
            assert os.path.isdir(del_cache_dir), "peer_cache must exist before delete-remote"
            r_pc_del = run_cli(bin_path, [
                "delete-remote", "--confirm", "--data-dir", dir_pc_del, "--keyring-file", kr_pc_del,
                "--token-url", f"{base_url}/oauth2/token",
                "--api-base", f"{base_url}/drive/v3",
                "--upload-base", f"{base_url}/upload/drive/v3",
            ], env=sync_env)
            assert r_pc_del.returncode == 0, r_pc_del.stderr
            assert not os.path.exists(del_cache_dir), "delete-remote must wipe peer_cache directory"

            print("[PASS] 12. Peer file cache (0 GETs unchanged, corrupt fail-open self-heal, partial update, orphan prune, logout/switch/delete-remote wipe)")

            # 13. Part 2a installation-level single-account identity, lock, active-token migration & pending_auth:
            # (1) Foreign-paused profile `work` (with B inbox & unmarked outbox) stays paused after ordinary login A (0 uploads);
            #     explicit `--confirm` unpauses ONLY `work` without clearing other paused profiles;
            # (2) Crash after logout writes `signed_out=true` leaving unexpired token -> next sync rejects as signed_out (0 Drive calls) & cleans slot;
            # (3) Legacy default (signed out A, no token) + work (active token B/d2) -> migration inherits B/d2 & pauses default;
            # (4) Install-level `pending_auth` cross-profile recovery + stale generation never rolls back device_id.
            inst_env = os.environ.copy()
            inst_env.update(sync_env)

            def do_inst_login(d_dir, kr_f, profile="default", confirm=False):
                cmd = [
                    bin_path, "login", "--no-browser", "--data-dir", d_dir, "--install-dir", d_dir,
                    "--profile", profile, "--keyring-file", kr_f,
                    "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ] + (["--confirm"] if confirm else [])
                p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=inst_env)
                aline = p.stdout.readline().strip()
                assert aline.startswith("AUTH_URL="), f"expected AUTH_URL, got {aline}"
                qs_ = urllib.parse.parse_qs(urllib.parse.urlparse(aline[len("AUTH_URL="):]).query)
                with urllib.request.urlopen(f"{qs_['redirect_uri'][0]}?code=p2a_code&state={qs_['state'][0]}", timeout=10) as resp_:
                    assert resp_.status == 200
                out_, err_ = p.communicate(timeout=15)
                return p.returncode, out_, err_

            # (1) Seed legacy default(A) + work(B) + side(B); migrate -> default(A) wins, work & side paused
            p2a_dir = os.path.join(tmp, "p2a_inst")
            p2a_kr = os.path.join(tmp, "p2a_kr")
            with state.lock:
                state.about_email = "p2a_a@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, p2a_dir, p2a_kr, profile="default")
            assert rc == 0, err
            with state.lock:
                state.about_email = "p2a_b@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, p2a_dir, p2a_kr, profile="work")
            assert rc == 0, err
            rc, _, _, _, err, _ = do_login(bin_path, base_url, p2a_dir, p2a_kr, profile="side")
            assert rc == 0, err
            # Put B's inbox & unmarked outbox inside `work`
            w_dir = os.path.join(p2a_dir, "sync", "profiles", "work")
            with open(os.path.join(w_dir, "inbox.json"), "w") as fh:
                json.dump({"updated_at_ms": 1700006000000, "synced_scopes": ["spaces"], "other_devices": [], "history_visits": [], "history_deletes": [], "spaces": {"updated_at_ms": 1700006000000, "spaces": [{"id": "sp_b", "name": "BOnly", "updated_at_ms": 1700006000000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}, "bookmarks": {"updated_at_ms": 0, "bookmarks": []}, "extensions": {"updated_at_ms": 0, "extensions": []}}, fh)
            with open(os.path.join(w_dir, "outbox.json"), "w") as fh:
                json.dump({"meta": {"schema_version": 1, "device_id": "", "device_name": "WorkB", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700006000000}, "spaces": {"updated_at_ms": 1700006000000, "spaces": [{"id": "sp_b_leak", "name": "MustNotLeak", "updated_at_ms": 1700006000000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}}, fh)

            # Ordinary login A on `work` (NO --confirm) must NOT unpause `work` and must preserve its B inbox/outbox
            with state.lock:
                state.about_email = "p2a_a@example.com"
            rc_ord, out_ord, err_ord = do_inst_login(p2a_dir, p2a_kr, profile="work", confirm=False)
            assert rc_ord == 0, err_ord
            assert json.loads(out_ord)["state"] == "paused_reauth", f"ordinary login must keep foreign work paused: {out_ord}"
            assert os.path.exists(os.path.join(w_dir, "inbox.json")) and os.path.exists(os.path.join(w_dir, "outbox.json"))
            with state.lock:
                state.drive_requests.clear()
            r_w_sync = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "work", "--keyring-file", p2a_kr], env=sync_env)
            assert r_w_sync.returncode != 0, "paused foreign work must refuse sync"
            with state.lock:
                assert len(state.drive_requests) == 0, f"paused foreign work must make 0 Drive calls, got {state.drive_requests}"

            # Explicit `--confirm` login on `work` unpauses ONLY `work` (parks its outbox) while keeping `side` paused!
            rc_cf, out_cf, err_cf = do_inst_login(p2a_dir, p2a_kr, profile="work", confirm=True)
            assert rc_cf == 0, err_cf
            assert json.loads(out_cf)["state"] == "synced", f"confirmed login must unpause work: {out_cf}"
            assert not os.path.exists(os.path.join(w_dir, "outbox.json")), "confirmed switch must park old B outbox"
            parked_w = [fn for fn in os.listdir(w_dir) if fn.startswith("outbox.parked.")]
            assert len(parked_w) == 1, f"expected 1 parked outbox in work, got {parked_w}"
            with open(os.path.join(w_dir, parked_w[0])) as fh:
                assert "sp_b_leak" in fh.read(), "parked outbox must preserve old B content"
            with open(os.path.join(p2a_dir, "sync", "install_state.json")) as fh:
                ist_after_cf = json.load(fh)
            assert "work" not in ist_after_cf["paused_foreign_dirs"] and "side" in ist_after_cf["paused_foreign_dirs"], f"only work unpaused, side stays paused: {ist_after_cf}"

            # (1b) Legacy state.json WITHOUT account_email + unmarked outbox:
            # First test DIRECT sync BEFORE any login (even with no pause record yet -> 0 uploads, no email backfill);
            # then ordinary login A stays paused; then A->B confirmed switch (pending_auth path) parks outbox & 0 leak to B!
            u_dir = os.path.join(p2a_dir, "sync", "profiles", "legacy_unowned")
            os.makedirs(u_dir, exist_ok=True)
            with open(os.path.join(u_dir, "state.json"), "w") as fh:
                json.dump({"schema_version": 1, "device_id": "old_unowned_dev", "last_sync_ms": 0}, fh)
            with open(os.path.join(u_dir, "outbox.json"), "w") as fh:
                json.dump({"meta": {"schema_version": 1, "device_id": "", "device_name": "OldU", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": 1700006000000}, "spaces": {"updated_at_ms": 1700006000000, "spaces": [{"id": "sp_u_leak", "name": "UnownedMustNotLeak", "updated_at_ms": 1700006000000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}}, fh)
            with state.lock:
                state.drive_requests.clear()
            r_u_direct = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "legacy_unowned", "--keyring-file", p2a_kr], env=sync_env)
            assert r_u_direct.returncode != 0, "unowned legacy profile must refuse direct sync even before login"
            with state.lock:
                assert len(state.drive_requests) == 0, f"unowned direct sync must make 0 Drive calls, got {state.drive_requests}"
            with open(os.path.join(u_dir, "state.json")) as fh:
                assert "account_email" not in json.load(fh), "direct sync must NOT backfill account_email on unowned legacy state"
            rc_u_ord, out_u_ord, err_u_ord = do_inst_login(p2a_dir, p2a_kr, profile="legacy_unowned", confirm=False)
            assert rc_u_ord == 0 and json.loads(out_u_ord)["state"] == "paused_reauth", f"unowned legacy must stay paused: {out_u_ord} {err_u_ord}"
            with open(os.path.join(u_dir, "state.json")) as fh:
                assert "account_email" not in json.load(fh), "ordinary login must NOT backfill account_email on unowned legacy state"
            # Switch installation account A -> B with --confirm on legacy_unowned (exercises commit_pending_auth_locked):
            with state.lock:
                state.about_email = "p2a_b@example.com"
            rc_u_sw, out_u_sw, err_u_sw = do_inst_login(p2a_dir, p2a_kr, profile="legacy_unowned", confirm=True)
            assert rc_u_sw == 0 and json.loads(out_u_sw)["state"] == "synced", f"{out_u_sw} {err_u_sw}"
            parked_u = [fn for fn in os.listdir(u_dir) if fn.startswith("outbox.parked.")]
            assert len(parked_u) == 1 and "sp_u_leak" in open(os.path.join(u_dir, parked_u[0])).read(), f"A->B confirm switch must park unowned outbox: {parked_u}"
            r_u_b_sync = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "legacy_unowned", "--keyring-file", p2a_kr], env=sync_env)
            assert r_u_b_sync.returncode == 0, r_u_b_sync.stderr
            with state.lock:
                b_blobs = b"".join(f["content"] for f in state.account_files("p2a_b@example.com").values())
            assert b"sp_u_leak" not in b_blobs, "unowned outbox marker must NOT leak to remote B after A->B switch"

            # (1c) delete-remote run from an unowned legacy profile must NEVER backfill account_email into its state.json;
            # subsequent ordinary login A + sync must still keep it paused with 0 uploads!
            du_dir = os.path.join(p2a_dir, "sync", "profiles", "legacy_del_unowned")
            os.makedirs(du_dir, exist_ok=True)
            with open(os.path.join(du_dir, "state.json"), "w") as fh:
                json.dump({"schema_version": 1, "device_id": "old_del_dev", "last_sync_ms": 0}, fh)
            with open(os.path.join(du_dir, "outbox.json"), "w") as fh:
                json.dump({"meta": {"schema_version": 1, "device_id": "", "device_name": "OldDU", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": 1700006000000}, "spaces": {"updated_at_ms": 1700006000000, "spaces": [{"id": "sp_du_leak", "name": "DelUnownedMustNotLeak", "updated_at_ms": 1700006000000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}}, fh)
            r_du_del = run_cli(bin_path, [
                "delete-remote", "--confirm", "--data-dir", p2a_dir, "--install-dir", p2a_dir,
                "--profile", "legacy_del_unowned", "--keyring-file", p2a_kr,
                "--token-url", f"{base_url}/oauth2/token", "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
            ], env=inst_env)
            assert r_du_del.returncode == 0, r_du_del.stderr
            with open(os.path.join(du_dir, "state.json")) as fh:
                assert "account_email" not in json.load(fh), "delete-remote must NOT backfill account_email into unowned profile"
            with state.lock:
                state.about_email = "p2a_a@example.com"
            rc_du_l, out_du_l, err_du_l = do_inst_login(p2a_dir, p2a_kr, profile="legacy_del_unowned", confirm=False)
            assert rc_du_l == 0 and json.loads(out_du_l)["state"] == "paused_reauth", f"unowned profile after delete-remote must stay paused: {out_du_l} {err_du_l}"
            with state.lock:
                state.drive_requests.clear()
            r_du_s = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "legacy_del_unowned", "--keyring-file", p2a_kr], env=sync_env)
            assert r_du_s.returncode != 0, "unowned profile after delete-remote + ordinary login must refuse sync"
            with state.lock:
                assert len(state.drive_requests) == 0, f"unowned profile after delete-remote must make 0 Drive calls, got {state.drive_requests}"
            # Re-confirm `default` on A so step (2) can verify purged slot via `default`, while `side` stays paused
            rc_def_cf, _, err_def_cf = do_inst_login(p2a_dir, p2a_kr, profile="default", confirm=True)
            assert rc_def_cf == 0, err_def_cf
            with open(os.path.join(p2a_dir, "sync", "install_state.json")) as fh:
                assert "side" in json.load(fh)["paused_foreign_dirs"]

            # (2) Simulate crash after logout writes signed_out=true leaving unexpired token:
            # paused `side` runs sync FIRST -> must return signed_out (0 Drive calls) AND purge leftover keyring slot.
            ist_path = os.path.join(p2a_dir, "sync", "install_state.json")
            with open(ist_path) as fh:
                ist_doc = json.load(fh)
            assert "side" in ist_doc["paused_foreign_dirs"]
            def kr_dir_files(kdir):
                return sorted(os.path.join(r_, fn_) for r_, _, fns_ in os.walk(kdir) for fn_ in fns_)

            kr_files_before = kr_dir_files(p2a_kr)
            assert len(kr_files_before) > 0, "expected active keyring files before crash test"
            ist_doc["signed_out"] = True
            ist_doc["auth_generation"] = ist_doc.get("auth_generation", 0) + 1
            with open(ist_path, "w") as fh:
                json.dump(ist_doc, fh)
            with state.lock:
                state.drive_requests.clear()
            r_so_side = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "side", "--keyring-file", p2a_kr], env=sync_env)
            assert r_so_side.returncode == 0 and json.loads(r_so_side.stdout)["state"] == "signed_out", f"paused side must observe signed_out first: {r_so_side.stdout} {r_so_side.stderr}"
            with state.lock:
                assert len(state.drive_requests) == 0, f"signed_out=true must make 0 Drive calls even with leftover token: {state.drive_requests}"
            kr_files_after = kr_dir_files(p2a_kr)
            assert len(kr_files_after) < len(kr_files_before), f"paused side sync must purge leftover keyring slot: before={kr_files_before} after={kr_files_after}"
            # Flip signed_out back to false and verify default sync still sees no token (slot truly deleted)
            ist_doc["signed_out"] = False
            with open(ist_path, "w") as fh:
                json.dump(ist_doc, fh)
            r_so_verify = run_cli(bin_path, common_sync + ["--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "default", "--keyring-file", p2a_kr], env=sync_env)
            assert r_so_verify.returncode == 0 and json.loads(r_so_verify.stdout)["state"] == "signed_out", f"purged slot must stay empty: {r_so_verify.stdout} {r_so_verify.stderr}"
            with state.lock:
                assert len(state.drive_requests) == 0, f"purged slot must make 0 Drive calls: {state.drive_requests}"

            # (2b) Two-process barrier: Proc A prints AUTH_URL and waits -> Proc B logs out -> release Proc A callback:
            # stale callback must be rejected and signed_out must remain true.
            rc_re, _, err_re = do_inst_login(p2a_dir, p2a_kr, profile="default", confirm=False)
            assert rc_re == 0, err_re
            cmd_a = [
                bin_path, "login", "--no-browser", "--data-dir", p2a_dir, "--install-dir", p2a_dir,
                "--profile", "default", "--keyring-file", p2a_kr,
                "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
            ]
            proc_a = subprocess.Popen(cmd_a, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=inst_env)
            aline_a = proc_a.stdout.readline().strip()
            assert aline_a.startswith("AUTH_URL="), f"expected AUTH_URL from proc A, got {aline_a}"
            r_b_out = run_cli(bin_path, ["logout", "--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "work", "--keyring-file", p2a_kr], env=inst_env)
            assert r_b_out.returncode == 0, r_b_out.stderr
            qs_a = urllib.parse.parse_qs(urllib.parse.urlparse(aline_a[len("AUTH_URL="):]).query)
            try:
                urllib.request.urlopen(f"{qs_a['redirect_uri'][0]}?code=stale_cb_code&state={qs_a['state'][0]}", timeout=10)
            except urllib.error.HTTPError as he:
                assert he.code == 500, f"expected 500 for stale callback, got {he.code}"
            _, err_a = proc_a.communicate(timeout=15)
            assert proc_a.returncode != 0 and "superseded" in err_a.lower(), f"stale login callback must fail: rc={proc_a.returncode} err={err_a}"
            with open(ist_path) as fh:
                assert json.load(fh)["signed_out"] is True, "stale login callback must not overwrite signed_out=true"
            with open(os.path.join(p2a_dir, "sync", "profiles", "default", "status.json")) as fh:
                assert json.load(fh)["state"] == "signed_out", "default status.json on disk must remain signed_out after stale callback"
            r_st_a = run_cli(bin_path, ["status", "--data-dir", p2a_dir, "--install-dir", p2a_dir, "--profile", "default"], env=inst_env)
            assert r_st_a.returncode == 0 and json.loads(r_st_a.stdout)["state"] == "signed_out"

            # (2c) logout --install-dir without --data-dir must fail with zero files created in CWD
            empty_cwd = os.path.join(tmp, "empty_logout_cwd")
            os.makedirs(empty_cwd, exist_ok=True)
            r_nodata = subprocess.run(
                [bin_path, "logout", "--install-dir", p2a_dir, "--keyring-file", p2a_kr],
                cwd=empty_cwd, capture_output=True, text=True, env=inst_env, timeout=15,
            )
            assert r_nodata.returncode != 0 and "--data-dir" in r_nodata.stderr, f"expected missing --data-dir error: {r_nodata.stderr}"
            assert os.listdir(empty_cwd) == [], f"logout without --data-dir must create zero files in CWD, got {os.listdir(empty_cwd)}"

            # (3) Legacy default(A, signed out -> no token) + work(B, active token) -> migration inherits B/work device_id & pauses default
            p2a_mig = os.path.join(tmp, "p2a_mig")
            p2a_mig_kr = os.path.join(tmp, "p2a_mig_kr")
            with state.lock:
                state.about_email = "mig_old_a@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, p2a_mig, p2a_mig_kr, profile="default")
            assert rc == 0, err
            assert run_cli(bin_path, ["logout", "--data-dir", p2a_mig, "--profile", "default", "--keyring-file", p2a_mig_kr], env=sync_env).returncode == 0
            with state.lock:
                state.about_email = "mig_live_b@example.com"
            rc, _, _, _, err, _ = do_login(bin_path, base_url, p2a_mig, p2a_mig_kr, profile="work")
            assert rc == 0, err
            with open(os.path.join(p2a_mig, "sync", "profiles", "work", "state.json")) as fh:
                work_dev_id = json.load(fh)["device_id"]
            r_mig_def = run_cli(bin_path, common_sync + ["--data-dir", p2a_mig, "--install-dir", p2a_mig, "--profile", "default", "--keyring-file", p2a_mig_kr], env=sync_env)
            assert r_mig_def.returncode != 0, "default(A) must be paused after active work(B) wins migration"
            with open(os.path.join(p2a_mig, "sync", "install_state.json")) as fh:
                mig_ist = json.load(fh)
            assert mig_ist["device_id"] == work_dev_id and mig_ist["account_email"] == "mig_live_b@example.com", f"must inherit active work(B/d2): {mig_ist}"
            assert "default" in mig_ist["paused_foreign_dirs"], f"signed-out default(A) must be paused: {mig_ist}"
            r_mig_work = run_cli(bin_path, common_sync + ["--data-dir", p2a_mig, "--install-dir", p2a_mig, "--profile", "work", "--keyring-file", p2a_mig_kr], env=sync_env)
            assert r_mig_work.returncode == 0 and json.loads(r_mig_work.stdout)["device_id"] == work_dev_id, r_mig_work.stderr

            # (4) Real CLI subprocess CROSS-PROFILE install-level pending_auth recovery:
            # `work` leaves pending_auth in install_state.json, and `default` (different profile!) completes recovery on startup.
            mig_ist_path = os.path.join(p2a_mig, "sync", "install_state.json")
            with open(mig_ist_path) as fh:
                cur_mig_ist = json.load(fh)
            cur_mig_ist["pending_auth"] = {
                "target_email": "mig_live_b@example.com",
                "target_device_id": "recovered_cli_dev_99",
                "expected_generation": cur_mig_ist["auth_generation"],
                "confirm_profile": "work",
            }
            with open(mig_ist_path, "w") as fh:
                json.dump(cur_mig_ist, fh)
            # Run CLI from `default` (which is paused for A, different from `work`): it must still reconcile install pending_auth!
            r_rec_def = run_cli(bin_path, common_sync + ["--data-dir", p2a_mig, "--install-dir", p2a_mig, "--profile", "default", "--keyring-file", p2a_mig_kr], env=sync_env)
            assert r_rec_def.returncode != 0, "default(A) remains paused after recovering work's pending_auth"
            with open(mig_ist_path) as fh:
                rec_ist = json.load(fh)
            assert rec_ist["device_id"] == "recovered_cli_dev_99" and "pending_auth" not in rec_ist and rec_ist["auth_generation"] == cur_mig_ist["auth_generation"] + 1, f"cross-profile CLI recovery failed: {rec_ist}"
            r_rec_w = run_cli(bin_path, common_sync + ["--data-dir", p2a_mig, "--install-dir", p2a_mig, "--profile", "work", "--keyring-file", p2a_mig_kr], env=sync_env)
            assert r_rec_w.returncode == 0 and json.loads(r_rec_w.stdout)["device_id"] == "recovered_cli_dev_99", r_rec_w.stderr

            print("[PASS] 13. Part 2a install-level single-account identity (foreign/unowned pause, signed_out-before-keyring, stale callback barrier, --data-dir guard, active-token migration, CLI pending_auth)")

            # 14. Part 2b: `--bucket` bidirectional binding matrix, remote bucket routing, peer_cache isolation,
            #     monotonic `index.json` publishing, primary normalization on device 2, and content-before-ownership replay.
            p2b_email = "p2b@example.com"
            with state.lock:
                state.about_email = p2b_email

            # (A) Bidirectional binding conflict matrix (0 Drive requests / 0 Drive writes + byte-identical install_state.json)
            b_conf_dir = os.path.join(tmp, "p2b_conflicts")
            b_conf_kr = os.path.join(tmp, "p2b_conflicts_kr")
            rc_bc, _, err_bc = do_inst_login(b_conf_dir, b_conf_kr, profile="default", confirm=False)
            assert rc_bc == 0, err_bc

            def sync_bucket(d_dir, kr_f, profile, bucket, extra_args=None):
                cmd = common_sync + [
                    "--data-dir", d_dir, "--install-dir", d_dir,
                    "--profile", profile, "--bucket", bucket,
                    "--keyring-file", kr_f,
                ] + (extra_args or [])
                return run_cli(bin_path, cmd, env=sync_env)

            b_ist_path = os.path.join(b_conf_dir, "sync", "install_state.json")

            # (A1) Reject `--bucket default`, invalid bucket IDs, and non-sync subcommands with `--bucket` (0 Drive/about calls, 0 local writes)
            ist_snap0 = open(b_ist_path, "rb").read()
            with state.lock:
                state.drive_requests.clear()
                ab_before_a1 = state.about_requests
            for bad_b in ("default", "../evil", "a/b", "Work", "con"):
                r_bad = sync_bucket(b_conf_dir, b_conf_kr, "default", bad_b)
                assert r_bad.returncode != 0, f"expected --bucket {bad_b} to fail"
            for bad_sub in (["status"], ["login", "--no-browser"], ["logout"], ["delete-remote", "--confirm"]):
                r_sub = run_cli(
                    bin_path,
                    bad_sub + ["--data-dir", b_conf_dir, "--install-dir", b_conf_dir, "--profile", "work", "--bucket", "work", "--keyring-file", b_conf_kr],
                    env=sync_env,
                )
                assert r_sub.returncode != 0 and "--bucket" in r_sub.stderr, (bad_sub, r_sub.stderr)
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_a1
            assert open(b_ist_path, "rb").read() == ist_snap0, "invalid/non-sync --bucket must not modify install_state.json"

            # (A2) Bind `default` -> `primary` and `work` -> `work`, then:
            #      - `default` -> `work` rejected (0 Drive/about calls, 0 local edits)
            #      - omitting `--bucket` on bound secondary `work` or unbound `p2` rejected (0 Drive/about calls, 0 dir creation)
            #      - omitting `--bucket` on bound root `default` still succeeds
            #      - different `--data-dir` sharing `--install-dir` rejected (0 Drive/about calls, 0 dir creation)
            assert sync_bucket(b_conf_dir, b_conf_kr, "default", "primary").returncode == 0
            assert sync_bucket(b_conf_dir, b_conf_kr, "work", "work").returncode == 0
            ist_snap2 = open(b_ist_path, "rb").read()
            def_st_snap = open(os.path.join(pdir(b_conf_dir, "default"), "state.json"), "rb").read()
            with state.lock:
                state.drive_requests.clear()
                ab_before_a2 = state.about_requests
            r_same1 = sync_bucket(b_conf_dir, b_conf_kr, "default", "work")
            assert r_same1.returncode != 0 and "conflict" in r_same1.stderr.lower(), r_same1.stderr
            r_omit_w = run_cli(bin_path, common_sync + ["--data-dir", b_conf_dir, "--install-dir", b_conf_dir, "--profile", "work", "--keyring-file", b_conf_kr], env=sync_env)
            assert r_omit_w.returncode != 0 and "conflict" in r_omit_w.stderr.lower(), r_omit_w.stderr
            r_omit_p2 = run_cli(bin_path, common_sync + ["--data-dir", b_conf_dir, "--install-dir", b_conf_dir, "--profile", "p2", "--keyring-file", b_conf_kr], env=sync_env)
            assert r_omit_p2.returncode != 0 and "conflict" in r_omit_p2.stderr.lower(), r_omit_p2.stderr
            other_data_dir = os.path.join(tmp, "p2b_other_data_dir")
            r_diff_dd = run_cli(bin_path, common_sync + ["--data-dir", other_data_dir, "--install-dir", b_conf_dir, "--profile", "work", "--bucket", "work", "--keyring-file", b_conf_kr], env=sync_env)
            assert r_diff_dd.returncode != 0 and "conflict" in r_diff_dd.stderr.lower(), r_diff_dd.stderr
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_a2, f"definite conflicts must make 0 Drive/about calls: {state.drive_requests}"
            assert open(b_ist_path, "rb").read() == ist_snap2
            assert open(os.path.join(pdir(b_conf_dir, "default"), "state.json"), "rb").read() == def_st_snap
            assert not os.path.exists(pdir(b_conf_dir, "p2")), "pre-lock conflict must create 0 dirs/files for p2"
            assert not os.path.exists(other_data_dir), "data_dir conflict must create 0 dirs/files"
            assert run_cli(bin_path, common_sync + ["--data-dir", b_conf_dir, "--install-dir", b_conf_dir, "--profile", "default", "--keyring-file", b_conf_kr], env=sync_env).returncode == 0

            # (A3) `work` -> `side` rejected; empty `p1` -> `side`, then empty `p2` -> `side` rejected with 0 dirs/sync.lock created
            with state.lock:
                state.drive_requests.clear()
                ab_before_a3 = state.about_requests
            r_same2 = sync_bucket(b_conf_dir, b_conf_kr, "work", "side")
            assert r_same2.returncode != 0 and "conflict" in r_same2.stderr.lower(), r_same2.stderr
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_a3
            assert open(b_ist_path, "rb").read() == ist_snap2

            assert sync_bucket(b_conf_dir, b_conf_kr, "p1", "side").returncode == 0
            ist_snap3 = open(b_ist_path, "rb").read()
            with state.lock:
                state.drive_requests.clear()
                ab_before_p2 = state.about_requests
            r_two_dirs = sync_bucket(b_conf_dir, b_conf_kr, "p2", "side")
            assert r_two_dirs.returncode != 0 and "conflict" in r_two_dirs.stderr.lower(), r_two_dirs.stderr
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_p2
            assert open(b_ist_path, "rb").read() == ist_snap3
            assert not os.path.exists(pdir(b_conf_dir, "p2")), "p2 conflict must create 0 dirs and 0 sync.lock"

            # (A3b) Legacy root dir (primary_profile_id unknown) bound to `primary` can normalize to remote `p_main`
            #       when called with `--bucket p_main` (pre-flight defers, Step 1b normalizes!)
            norm_fid = state.add_file(
                "v1/devices/peer_norm/index.json",
                json.dumps({"schema_version": 1, "updated_at_ms": 4000, "primary_profile_id": "p_main", "profiles": [{"id": "p_main", "name": "Main", "updated_at_ms": 4000}], "space_owners": []}).encode("utf-8"),
                email=p2b_email,
            )
            r_norm_def = sync_bucket(b_conf_dir, b_conf_kr, "default", "p_main")
            with state.lock:
                del state.account_files(p2b_email)[norm_fid]
            assert r_norm_def.returncode == 0, f"default bound to primary must normalize to remote p_main: {r_norm_def.stderr}"
            assert json.load(open(b_ist_path))["primary_profile_id"] == "p_main"
            # Reset primary_profile_id to unset for A4 drift test
            ist_for_a4 = json.load(open(b_ist_path))
            ist_for_a4.pop("primary_profile_id", None)
            ist_for_a4["dir_bindings"]["default"] = "primary"
            json.dump(ist_for_a4, open(b_ist_path, "w"))
            ist_snap3 = open(b_ist_path, "rb").read()

            # (A4) Existing secondary binding `work` (`profiles/work/`) must NOT drift to legacy root when a remote
            #      index.json arrives naming `work` as `primary_profile_id`; 0 Drive writes & install_state.json untouched!
            remote_drift_idx = {
                "schema_version": 1, "updated_at_ms": 5000, "primary_profile_id": "work",
                "profiles": [{"id": "work", "name": "Work", "updated_at_ms": 5000}],
                "space_owners": [],
            }
            drift_fid = state.add_file(
                "v1/devices/peer_drift/index.json",
                json.dumps(remote_drift_idx).encode("utf-8"),
                email=p2b_email,
            )
            with state.lock:
                state.drive_requests.clear()
            r_drift = sync_bucket(b_conf_dir, b_conf_kr, "work", "work")
            assert r_drift.returncode != 0 and "conflict" in r_drift.stderr.lower(), r_drift.stderr
            with state.lock:
                drift_writes = [(m, p) for m, p in state.drive_requests if m in ("POST", "PATCH", "DELETE")]
                del state.account_files(p2b_email)[drift_fid]
            assert len(drift_writes) == 0, f"remote-index drift conflict must issue 0 Drive writes: {drift_writes}"
            assert open(b_ist_path, "rb").read() == ist_snap3, "drift conflict must NOT mutate install_state.json"

            # (B) Dual-bucket roundtrip isolation (dev1 & dev2) + Dev2 primary normalization + peer_cache + monotonic index
            p2b_iso_email = "p2b_iso@example.com"
            with state.lock:
                state.about_email = p2b_iso_email
            d1_dir = os.path.join(tmp, "p2b_d1")
            d1_kr = os.path.join(tmp, "p2b_d1_kr")
            d2_dir = os.path.join(tmp, "p2b_d2")
            d2_kr = os.path.join(tmp, "p2b_d2_kr")
            assert do_inst_login(d1_dir, d1_kr, profile="default", confirm=False)[0] == 0
            assert do_inst_login(d2_dir, d2_kr, profile="default", confirm=False)[0] == 0
            d1_id = json.load(open(os.path.join(d1_dir, "sync", "install_state.json")))["device_id"]
            d2_id = json.load(open(os.path.join(d2_dir, "sync", "install_state.json")))["device_id"]

            # Dev1 writes primary (legacy root) + profile_index (primary_profile_id="p_main") and secondary `work` (profiles/work/)
            os.makedirs(pdir(d1_dir, "default"), exist_ok=True)
            os.makedirs(pdir(d1_dir, "work"), exist_ok=True)
            json.dump({
                "meta": {"schema_version": 1, "device_name": "Dev1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009000000},
                "tabs": {"platform": "macos", "updated_at_ms": 1700009000000, "tabs": [{"title": "PrimTab", "url": "https://prim.example/", "updated_at_ms": 1700009000000}]},
                "spaces": {"updated_at_ms": 1000, "spaces": [{"id": "sp_prim", "name": "PrimarySpace", "updated_at_ms": 1000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "bookmarks": {"updated_at_ms": 1000, "bookmarks": [{"id": "bm_prim", "title": "PrimBM", "url": "https://prim.example/", "updated_at_ms": 1000}]},
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 1000, "primary_profile_id": "p_main",
                    "profiles": [
                        {"id": "p_main", "name": "Personal", "order": 0, "updated_at_ms": 1000},
                        {"id": "work", "name": "Work", "order": 1, "updated_at_ms": 1000},
                    ],
                    "space_owners": [{"id": "sp_prim", "profile_id": "p_main", "updated_at_ms": 1000}],
                },
            }, open(os.path.join(pdir(d1_dir, "default"), "outbox.json"), "w"))
            json.dump({
                "account_email": p2b_iso_email,
                "meta": {"schema_version": 1, "device_name": "Dev1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009000100},
                "tabs": {"platform": "macos", "updated_at_ms": 1700009000100, "tabs": [{"title": "WorkTab", "url": "https://work.example/", "updated_at_ms": 1700009000100}]},
                "spaces": {"updated_at_ms": 2000, "spaces": [{"id": "sp_work", "name": "WorkSpace", "updated_at_ms": 2000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "bookmarks": {"updated_at_ms": 2000, "bookmarks": [{"id": "bm_work", "title": "WorkBM", "url": "https://work.example/", "updated_at_ms": 2000}]},
            }, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))

            r_d1_p = sync_bucket(d1_dir, d1_kr, "default", "primary")
            assert r_d1_p.returncode == 0, r_d1_p.stderr
            r_d1_w = sync_bucket(d1_dir, d1_kr, "work", "work")
            assert r_d1_w.returncode == 0, r_d1_w.stderr

            iso_files = state.account_files(p2b_iso_email)
            iso_names = {rec["name"] for rec in iso_files.values()}
            assert f"v1/devices/{d1_id}/spaces.json" in iso_names, f"primary must use legacy root: {iso_names}"
            assert f"v1/devices/{d1_id}/profiles/work/spaces.json" in iso_names, f"secondary must use profiles/work/: {iso_names}"
            assert f"v1/devices/{d1_id}/index.json" in iso_names, f"index.json must live at device root: {iso_names}"

            # Legacy mode (omitting BOTH --install-dir and --bucket) on bucket-managed `work` MUST fail closed on both
            # `login` and `sync`, leaving primary bucket remote content & version completely untouched!
            d1_prim_sp_rec = [r for r in iso_files.values() if r["name"] == f"v1/devices/{d1_id}/spaces.json"][0]
            prim_sp_snap = (d1_prim_sp_rec["content"], d1_prim_sp_rec["version"])
            r_leg_login = run_cli(
                bin_path,
                [
                    "login", "--no-browser", "--data-dir", d1_dir, "--profile", "work", "--keyring-file", d1_kr,
                    "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ],
                env=sync_env,
            )
            assert r_leg_login.returncode != 0 and "managed by bucket" in r_leg_login.stderr.lower(), r_leg_login.stderr
            r_leg_sync = run_cli(bin_path, common_sync + ["--data-dir", d1_dir, "--profile", "work", "--keyring-file", d1_kr], env=sync_env)
            assert r_leg_sync.returncode != 0 and "managed by bucket" in r_leg_sync.stderr.lower(), r_leg_sync.stderr
            assert (d1_prim_sp_rec["content"], d1_prim_sp_rec["version"]) == prim_sp_snap, "legacy mode on work must not touch primary root"

            # Cross-install-dir swap: D1's managed `work` data_dir + logged-in-but-unbound `d2_dir` as --install-dir
            # (both omitting --bucket AND explicit --bucket primary) MUST fail closed with 0 Drive calls & both states unchanged!
            d1_work_st_snap = open(os.path.join(pdir(d1_dir, "work"), "state.json"), "rb").read()
            d2_ist_snap = open(os.path.join(d2_dir, "sync", "install_state.json"), "rb").read()
            with state.lock:
                state.drive_requests.clear()
            r_xinst_omit = run_cli(bin_path, common_sync + ["--data-dir", d1_dir, "--install-dir", d2_dir, "--profile", "work", "--keyring-file", d2_kr], env=sync_env)
            r_xinst_prim = run_cli(bin_path, common_sync + ["--data-dir", d1_dir, "--install-dir", d2_dir, "--profile", "work", "--bucket", "primary", "--keyring-file", d2_kr], env=sync_env)
            assert r_xinst_omit.returncode != 0 and "conflict" in r_xinst_omit.stderr.lower(), r_xinst_omit.stderr
            assert r_xinst_prim.returncode != 0 and "conflict" in r_xinst_prim.stderr.lower(), r_xinst_prim.stderr
            with state.lock:
                assert len(state.drive_requests) == 0, f"cross-install-dir conflict must make 0 Drive calls: {state.drive_requests}"
            assert open(os.path.join(pdir(d1_dir, "work"), "state.json"), "rb").read() == d1_work_st_snap
            assert open(os.path.join(d2_dir, "sync", "install_state.json"), "rb").read() == d2_ist_snap

            # Login on D1/work with non-existent wrong `--install-dir` D3 MUST fail closed BEFORE creating D3!
            d3_missing = os.path.join(tmp, "p2b_d3_nonexistent")
            r_d3_login = run_cli(
                bin_path,
                [
                    "login", "--no-browser", "--data-dir", d1_dir, "--install-dir", d3_missing, "--profile", "work", "--keyring-file", d1_kr,
                    "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ],
                env=sync_env,
            )
            assert r_d3_login.returncode != 0 and "conflict" in r_d3_login.stderr.lower(), r_d3_login.stderr
            assert not os.path.exists(d3_missing), "rejected login on wrong --install-dir must NOT create D3"

            # Dev2 (no own index yet) passes real primary ID `--bucket p_main` AND local outbox with stale
            # primary_profile_id="work" + owner.profile_id="work" (while cloud primary is "p_main" and work bucket has no sp_prim_d2):
            # first round MUST route to legacy root, normalize index.json to "p_main", AND NOT advance sp_prim_d2 -> work!
            os.makedirs(pdir(d2_dir, "default"), exist_ok=True)
            os.makedirs(pdir(d2_dir, "work"), exist_ok=True)
            json.dump({
                "meta": {"schema_version": 1, "device_name": "Dev2", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": 1700009001000},
                "spaces": {"updated_at_ms": 1500, "spaces": [{"id": "sp_prim_d2", "name": "Dev2Prim", "updated_at_ms": 1500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 1500, "primary_profile_id": "work",
                    "profiles": [{"id": "p_main", "name": "Personal", "order": 0, "updated_at_ms": 1500}],
                    "space_owners": [{"id": "sp_prim_d2", "profile_id": "work", "updated_at_ms": 1500}],
                },
            }, open(os.path.join(pdir(d2_dir, "default"), "outbox.json"), "w"))
            json.dump({
                "account_email": p2b_iso_email,
                "meta": {"schema_version": 1, "device_name": "Dev2", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": 1700009001100},
                "spaces": {"updated_at_ms": 2500, "spaces": [{"id": "sp_work_d2", "name": "Dev2Work", "updated_at_ms": 2500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(d2_dir, "work"), "outbox.json"), "w"))

            r_d2_p = sync_bucket(d2_dir, d2_kr, "default", "p_main")
            assert r_d2_p.returncode == 0, r_d2_p.stderr
            r_d2_w = sync_bucket(d2_dir, d2_kr, "work", "work")
            assert r_d2_w.returncode == 0, r_d2_w.stderr

            # Verify Dev2 routed `p_main` to legacy root on round 1, normalized primary_profile_id to `p_main`,
            # and did NOT advance sp_prim_d2 -> work despite stale local doc.primary_profile_id="work"!
            iso_by_name = {rec["name"]: rec for rec in iso_files.values()}
            assert f"v1/devices/{d2_id}/spaces.json" in iso_by_name, "Dev2 first-round real primary must route to legacy root"
            assert f"v1/devices/{d2_id}/profiles/p_main/spaces.json" not in iso_by_name
            assert f"v1/devices/{d2_id}/profiles/work/spaces.json" in iso_by_name
            d2_rem_idx = json.loads(iso_by_name[f"v1/devices/{d2_id}/index.json"]["content"].decode("utf-8"))
            assert d2_rem_idx["primary_profile_id"] == "p_main", f"Dev2 index.json must normalize primary_profile_id: {d2_rem_idx}"
            assert all(so["id"] != "sp_prim_d2" for so in d2_rem_idx["space_owners"]), f"stale local primary_profile_id='work' must not advance sp_prim_d2->work: {d2_rem_idx}"

            # Verify zero cross-bucket leakage in Dev2's disk inbox.json for both primary and work
            d2_prim_in = json.load(open(os.path.join(pdir(d2_dir, "default"), "inbox.json")))
            d2_work_in = json.load(open(os.path.join(pdir(d2_dir, "work"), "inbox.json")))
            assert {s["id"] for s in d2_prim_in["spaces"]["spaces"]} == {"sp_prim", "sp_prim_d2"}, d2_prim_in["spaces"]
            assert [b["id"] for b in d2_prim_in["bookmarks"]["bookmarks"]] == ["bm_prim"], d2_prim_in["bookmarks"]
            assert [t["url"] for d in d2_prim_in["other_devices"] for t in d["tabs"]] == ["https://prim.example/"]
            assert {s["id"] for s in d2_work_in["spaces"]["spaces"]} == {"sp_work", "sp_work_d2"}, d2_work_in["spaces"]
            assert [b["id"] for b in d2_work_in["bookmarks"]["bookmarks"]] == ["bm_work"], d2_work_in["bookmarks"]
            assert [t["url"] for d in d2_work_in["other_devices"] for t in d["tabs"]] == ["https://work.example/"]
            assert d2_prim_in["profile_index"]["primary_profile_id"] == "p_main"

            # Bound root `default` with `--install-dir` but OMITTED `--bucket` must preserve inbox profile_index
            # (p_main + all existing owners) AND publish new valid primary owner sp_prim_omitted -> p_main!
            json.dump({
                "meta": {"schema_version": 1, "device_name": "Dev2", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": 1700009001800},
                "spaces": {"updated_at_ms": 1800, "spaces": [
                    {"id": "sp_prim_d2", "name": "Dev2Prim", "updated_at_ms": 1500},
                    {"id": "sp_prim_omitted", "name": "Dev2PrimOmitted", "updated_at_ms": 1800},
                ], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 1800, "primary_profile_id": "p_main",
                    "profiles": [{"id": "p_main", "name": "Personal", "order": 0, "updated_at_ms": 1500}],
                    "space_owners": [{"id": "sp_prim_omitted", "profile_id": "p_main", "updated_at_ms": 1800}],
                },
            }, open(os.path.join(pdir(d2_dir, "default"), "outbox.json"), "w"))
            r_d2_omit = run_cli(bin_path, common_sync + ["--data-dir", d2_dir, "--install-dir", d2_dir, "--profile", "default", "--keyring-file", d2_kr], env=sync_env)
            assert r_d2_omit.returncode == 0, r_d2_omit.stderr
            d2_omit_in = json.load(open(os.path.join(pdir(d2_dir, "default"), "inbox.json")))
            assert "profile_index" in d2_omit_in and d2_omit_in["profile_index"]["primary_profile_id"] == "p_main", d2_omit_in
            omit_owners = {so["id"]: so["profile_id"] for so in d2_omit_in["profile_index"]["space_owners"]}
            assert omit_owners.get("sp_prim") == "p_main" and omit_owners.get("sp_prim_omitted") == "p_main", omit_owners
            d2_rem_idx2 = json.loads([r["content"] for r in iso_files.values() if r["name"] == f"v1/devices/{d2_id}/index.json"][0].decode("utf-8"))
            assert {so["id"]: so["profile_id"] for so in d2_rem_idx2["space_owners"]}.get("sp_prim_omitted") == "p_main", d2_rem_idx2

            # Warm peer_cache hit on round 2 (0 peer GETs) + second secondary bucket `side` (with its own peer file)
            # actually fetches `side` peer content while NOT evicting `work`'s peer_cache!
            side_peer_path = f"v1/devices/{d1_id}/profiles/side/spaces.json"
            state.add_file(
                side_peer_path,
                json.dumps({"updated_at_ms": 2600, "spaces": [{"id": "sp_side_peer", "name": "SidePeer", "updated_at_ms": 2600}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []}).encode("utf-8"),
                email=p2b_iso_email,
            )
            with state.lock:
                d1_fids = {fid: rec["name"] for fid, rec in iso_files.items() if rec["name"].startswith(f"v1/devices/{d1_id}/")}
                state.drive_requests.clear()
            assert sync_bucket(d2_dir, d2_kr, "default", "p_main").returncode == 0
            assert sync_bucket(d2_dir, d2_kr, "work", "work").returncode == 0
            with state.lock:
                warm_gets = [d1_fids[p[len("/drive/v3/files/"):].split("?", 1)[0]] for m, p in state.drive_requests if m == "GET" and p.startswith("/drive/v3/files/") and p[len("/drive/v3/files/"):].split("?", 1)[0] in d1_fids]
            assert warm_gets == [], f"warm round 2 must issue 0 peer GETs, got {warm_gets}"
            # Sync `side` on Dev2 -> positive check: fetches side_peer_path into side inbox; negative check: work still gets 0 peer GETs!
            with state.lock:
                state.drive_requests.clear()
            assert sync_bucket(d2_dir, d2_kr, "side", "side").returncode == 0
            with state.lock:
                side_gets = [d1_fids[p[len("/drive/v3/files/"):].split("?", 1)[0]] for m, p in state.drive_requests if m == "GET" and p.startswith("/drive/v3/files/") and p[len("/drive/v3/files/"):].split("?", 1)[0] in d1_fids]
            assert side_peer_path in side_gets, f"side sync must fetch its own peer file: {side_gets}"
            assert [s["id"] for s in json.load(open(os.path.join(pdir(d2_dir, "side"), "inbox.json")))["spaces"]["spaces"]] == ["sp_side_peer"]
            with state.lock:
                state.drive_requests.clear()
            assert sync_bucket(d2_dir, d2_kr, "work", "work").returncode == 0
            with state.lock:
                after_side_gets = [d1_fids[p[len("/drive/v3/files/"):].split("?", 1)[0]] for m, p in state.drive_requests if m == "GET" and p.startswith("/drive/v3/files/") and p[len("/drive/v3/files/"):].split("?", 1)[0] in d1_fids]
            assert after_side_gets == [], f"syncing side must not evict work peer_cache, got {after_side_gets}"

            # (C) Content-before-ownership: real HTTP 500 on work/spaces.json + --enabled-scopes tabs + cross-bucket/stale space_owners withheld; replay succeeds
            work_sp_path = f"v1/devices/{d1_id}/profiles/work/spaces.json"
            d1_idx_path = f"v1/devices/{d1_id}/index.json"
            move_outbox = {
                "account_email": p2b_iso_email,
                "meta": {"schema_version": 1, "device_name": "Dev1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009005000},
                "tabs": {"platform": "macos", "updated_at_ms": 1700009005000, "tabs": [{"title": "WorkTab", "url": "https://work.example/", "updated_at_ms": 1700009005000}]},
                "spaces": {"updated_at_ms": 5000, "spaces": [
                    {"id": "sp_work", "name": "WorkSpace", "updated_at_ms": 2000},
                    {"id": "sp_moved", "name": "MovedSpace", "updated_at_ms": 5000},
                ], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 5000, "primary_profile_id": "p_main",
                    "profiles": [{"id": "work", "name": "Work", "order": 1, "updated_at_ms": 2000}],
                    "space_owners": [{"id": "sp_moved", "profile_id": "work", "updated_at_ms": 5000}],
                },
            }
            json.dump(move_outbox, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))

            # (C1) Real HTTP 500 on work/spaces.json -> real_500_hits > 0 AND index.json must NOT publish sp_moved
            with state.lock:
                state.real_500_hits = 0
                state.force_real_500_name = work_sp_path
            r_fail_sp = sync_bucket(d1_dir, d1_kr, "work", "work")
            with state.lock:
                state.force_real_500_name = None
                hits_500 = state.real_500_hits
            assert r_fail_sp.returncode != 0 and hits_500 > 0, f"expected real_500_hits > 0, got rc={r_fail_sp.returncode} hits={hits_500}"
            idx_after_500 = json.loads([r["content"] for r in iso_files.values() if r["name"] == d1_idx_path][0].decode("utf-8"))
            assert all(so["id"] != "sp_moved" for so in idx_after_500["space_owners"]), f"HTTP 500 on spaces.json must not advance space_owners: {idx_after_500}"

            # (C2) `--enabled-scopes tabs` skips spaces.json -> must NOT advance sp_moved ownership in index.json
            r_tabs_only = sync_bucket(d1_dir, d1_kr, "work", "work", extra_args=["--enabled-scopes", "tabs"])
            assert r_tabs_only.returncode == 0, r_tabs_only.stderr
            idx_after_tabs = json.loads([r["content"] for r in iso_files.values() if r["name"] == d1_idx_path][0].decode("utf-8"))
            assert all(so["id"] != "sp_moved" for so in idx_after_tabs["space_owners"]), f"tabs-only sync must not advance space_owners: {idx_after_tabs}"

            # (C2b) Cross-bucket (primary trying to advance sp_moved->work) & stale uploaded space version (< owner ts) must NOT advance sp_moved
            stale_outbox = json.loads(json.dumps(move_outbox))
            stale_outbox["spaces"]["spaces"][1]["updated_at_ms"] = 4999
            json.dump(stale_outbox, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))
            assert sync_bucket(d1_dir, d1_kr, "work", "work").returncode == 0
            idx_after_stale = json.loads([r["content"] for r in iso_files.values() if r["name"] == d1_idx_path][0].decode("utf-8"))
            assert all(so["id"] != "sp_moved" for so in idx_after_stale["space_owners"]), f"stale space version must not advance space_owners: {idx_after_stale}"

            # (C3) Replay with real live sp_moved@5000 -> spaces.json succeeds first, then index.json publishes sp_moved -> work
            json.dump(move_outbox, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))
            r_replay = sync_bucket(d1_dir, d1_kr, "work", "work")
            assert r_replay.returncode == 0, r_replay.stderr
            work_sp_remote = json.loads([r["content"] for r in iso_files.values() if r["name"] == work_sp_path][0].decode("utf-8"))
            assert any(s["id"] == "sp_moved" and s["updated_at_ms"] == 5000 for s in work_sp_remote["spaces"]), f"remote work/spaces.json must contain sp_moved@5000: {work_sp_remote}"
            idx_after_replay = json.loads([r["content"] for r in iso_files.values() if r["name"] == d1_idx_path][0].decode("utf-8"))
            owners_replay = {so["id"]: so for so in idx_after_replay["space_owners"]}
            assert owners_replay.get("sp_moved", {}).get("profile_id") == "work", f"replay must publish sp_moved->work: {idx_after_replay}"
            assert owners_replay.get("sp_prim", {}).get("profile_id") == "p_main", f"existing sp_prim preserved: {idx_after_replay}"

            # (D) Monotonic same-device index.json (with real uploaded live space sp_mono@9000):
            #     newer write first (ts=9000), older write second (ts=4000) NEVER regresses;
            #     duplicate remote own index.json merges ALL copies before deleting obsolete copy;
            #     corrupt duplicate or own index.json fails closed with 0 writes and 0 deletes!
            json.dump({
                "account_email": p2b_iso_email,
                "meta": move_outbox["meta"],
                "spaces": {"updated_at_ms": 9000, "spaces": [
                    {"id": "sp_work", "name": "WorkSpace", "updated_at_ms": 2000},
                    {"id": "sp_moved", "name": "MovedSpace", "updated_at_ms": 5000},
                    {"id": "sp_mono", "name": "MonoSpace", "updated_at_ms": 9000},
                ], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 9000, "primary_profile_id": "p_main",
                    "profiles": [{"id": "work", "name": "Work-V9", "order": 1, "updated_at_ms": 9000}],
                    "space_owners": [{"id": "sp_mono", "profile_id": "work", "updated_at_ms": 9000}],
                },
            }, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))
            assert sync_bucket(d1_dir, d1_kr, "work", "work").returncode == 0

            json.dump({
                "account_email": p2b_iso_email,
                "meta": move_outbox["meta"],
                "profile_index": {
                    "schema_version": 1, "updated_at_ms": 4000, "primary_profile_id": "p_main",
                    "profiles": [{"id": "work", "name": "Work-Stale-V4", "order": 1, "updated_at_ms": 4000}],
                    "space_owners": [{"id": "sp_mono", "profile_id": "p_main", "updated_at_ms": 4000}],
                },
            }, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))
            assert sync_bucket(d1_dir, d1_kr, "work", "work").returncode == 0

            idx_mono = json.loads([r["content"] for r in iso_files.values() if r["name"] == d1_idx_path][0].decode("utf-8"))
            profs_mono = {p["id"]: p for p in idx_mono["profiles"]}
            owners_mono = {so["id"]: so for so in idx_mono["space_owners"]}
            assert profs_mono["work"]["name"] == "Work-V9" and profs_mono["work"]["updated_at_ms"] == 9000, idx_mono
            assert owners_mono["sp_mono"]["profile_id"] == "work" and owners_mono["sp_mono"]["updated_at_ms"] == 9000, idx_mono
            assert owners_mono["sp_moved"]["profile_id"] == "work", idx_mono

            # Duplicate own index.json: older-mtime copy has Work-V9@9000, newer-mtime copy only has Work-V4@4000
            # -> sync MUST merge BOTH (retaining Work-V9@9000 and sp_mono@9000) before deleting obsolete copy!
            dup_newer_fid = state.add_file(
                d1_idx_path,
                json.dumps({
                    "schema_version": 1, "updated_at_ms": 4000, "primary_profile_id": "p_main",
                    "profiles": [{"id": "work", "name": "Work-NewerMtime-V4", "order": 1, "updated_at_ms": 4000}],
                    "space_owners": [],
                }).encode("utf-8"),
                modified_time="2099-01-01T00:00:00.000Z",
                email=p2b_iso_email,
            )
            assert sync_bucket(d1_dir, d1_kr, "work", "work").returncode == 0
            idx_copies_after = [r for r in iso_files.values() if r["name"] == d1_idx_path]
            assert len(idx_copies_after) == 1, f"duplicate own index.json must be deduplicated after merge: {len(idx_copies_after)}"
            idx_dedup = json.loads(idx_copies_after[0]["content"].decode("utf-8"))
            assert {p["id"]: p for p in idx_dedup["profiles"]}["work"]["name"] == "Work-V9", f"duplicate merge must preserve @9000: {idx_dedup}"
            assert {so["id"]: so for so in idx_dedup["space_owners"]}["sp_mono"]["updated_at_ms"] == 9000, idx_dedup

            # Corrupt duplicate copy of own index.json -> fail-closed with 0 writes and 0 deletes (both copies intact)
            corrupt_dup_fid = state.add_file(
                d1_idx_path, b"{corrupt-dup-index", modified_time="2000-01-01T00:00:00.000Z", email=p2b_iso_email,
            )
            with state.lock:
                state.drive_requests.clear()
            r_corrupt_dup = sync_bucket(d1_dir, d1_kr, "work", "work")
            with state.lock:
                corrupt_muts = [(m, p) for m, p in state.drive_requests if m in ("POST", "PATCH", "DELETE")]
            assert r_corrupt_dup.returncode != 0 and len(corrupt_muts) == 0, f"corrupt duplicate index.json must fail closed with 0 writes/deletes: {corrupt_muts}"
            assert corrupt_dup_fid in iso_files and len([r for r in iso_files.values() if r["name"] == d1_idx_path]) == 2

            # (E) delete-remote preserves managed_bucket_id -> subsequent legacy-mode login & sync on `work` still rejected (remote stays empty)
            p2b_del_email = "p2b_del@example.com"
            with state.lock:
                state.about_email = p2b_del_email
            del_dir = os.path.join(tmp, "p2b_del_inst")
            del_kr = os.path.join(tmp, "p2b_del_kr")
            assert do_inst_login(del_dir, del_kr, profile="default", confirm=False)[0] == 0
            assert sync_bucket(del_dir, del_kr, "work", "work").returncode == 0
            r_del_w = run_cli(
                bin_path,
                [
                    "delete-remote", "--confirm", "--data-dir", del_dir, "--install-dir", del_dir,
                    "--profile", "work", "--keyring-file", del_kr,
                    "--token-url", f"{base_url}/oauth2/token", "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ],
                env=sync_env,
            )
            assert r_del_w.returncode == 0, r_del_w.stderr
            assert len(state.account_files(p2b_del_email)) == 0
            assert json.load(open(os.path.join(pdir(del_dir, "work"), "state.json"))).get("managed_bucket_id") == "work"
            # Even when signed_out after delete-remote, unbound new dir `p2` omitting `--bucket` MUST fail pre-lock (0 dir, 0 Drive, 0 /about)
            with state.lock:
                state.drive_requests.clear()
                ab_before_del_p2 = state.about_requests
            r_del_p2_omit = run_cli(bin_path, common_sync + ["--data-dir", del_dir, "--install-dir", del_dir, "--profile", "p2", "--keyring-file", del_kr], env=sync_env)
            assert r_del_p2_omit.returncode != 0 and "conflict" in r_del_p2_omit.stderr.lower(), r_del_p2_omit.stderr
            assert not os.path.exists(pdir(del_dir, "p2")), "signed_out rejected omitted --bucket for p2 must NOT create p2 dir"
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_del_p2, "signed_out rejected omitted --bucket for p2 must make 0 Drive/about calls"
            # Seed recognizable outbox in work so rejected legacy login/sync proves 0 upload to remote
            json.dump({
                "meta": {"schema_version": 1, "device_name": "DelWork", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009500000},
                "spaces": {"updated_at_ms": 9500, "spaces": [{"id": "sp_del_must_not_upload", "name": "MustNotUpload", "updated_at_ms": 9500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(del_dir, "work"), "outbox.json"), "w"))
            r_del_leg_in = run_cli(
                bin_path,
                [
                    "login", "--no-browser", "--data-dir", del_dir, "--profile", "work", "--keyring-file", del_kr,
                    "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ],
                env=sync_env,
            )
            r_del_leg_sync = run_cli(bin_path, common_sync + ["--data-dir", del_dir, "--profile", "work", "--keyring-file", del_kr], env=sync_env)
            assert r_del_leg_in.returncode != 0 and "managed by bucket" in r_del_leg_in.stderr.lower(), r_del_leg_in.stderr
            assert r_del_leg_sync.returncode != 0 and "managed by bucket" in r_del_leg_sync.stderr.lower(), r_del_leg_sync.stderr
            assert len(state.account_files(p2b_del_email)) == 0, "remote must remain empty after rejected legacy login/sync"

            # (F) Remote valid index.json with primary_profile_id == "default":
            #     bind with `--bucket primary`, then omit `--bucket` -> succeeds & preserves profile_index; explicit `--bucket default` still rejected!
            p2b_def_email = "p2b_defprim@example.com"
            with state.lock:
                state.about_email = p2b_def_email
            state.add_file(
                "v1/devices/peer_defprim/index.json",
                json.dumps({
                    "schema_version": 1, "updated_at_ms": 3000, "primary_profile_id": "default",
                    "profiles": [{"id": "default", "name": "Default", "order": 0, "updated_at_ms": 3000}],
                    "space_owners": [{"id": "sp_def_peer", "profile_id": "default", "updated_at_ms": 3000}],
                }).encode("utf-8"),
                email=p2b_def_email,
            )
            defp_dir = os.path.join(tmp, "p2b_defprim_inst")
            defp_kr = os.path.join(tmp, "p2b_defprim_kr")
            assert do_inst_login(defp_dir, defp_kr, profile="default", confirm=False)[0] == 0
            assert sync_bucket(defp_dir, defp_kr, "default", "primary").returncode == 0
            r_defp_omit = run_cli(bin_path, common_sync + ["--data-dir", defp_dir, "--install-dir", defp_dir, "--profile", "default", "--keyring-file", defp_kr], env=sync_env)
            assert r_defp_omit.returncode == 0, r_defp_omit.stderr
            defp_in = json.load(open(os.path.join(pdir(defp_dir, "default"), "inbox.json")))
            assert defp_in["profile_index"]["primary_profile_id"] == "default", defp_in
            assert sync_bucket(defp_dir, defp_kr, "default", "default").returncode != 0, "explicit --bucket default must still be rejected"

            # (G) Account switch A -> B on bucketed installation (default + work + side):
            #     switching on `default` with `--confirm` pauses `work` and `side` (0 uploads before confirm);
            #     `work` `login --confirm` isolates old A outbox, clears old managed_bucket_id, rebinds & syncs under B,
            #     while `side` remains paused!
            sw_a_email = "p2b_sw_a@example.com"
            sw_b_email = "p2b_sw_b@example.com"
            sw_dir = os.path.join(tmp, "p2b_sw_ab")
            sw_kr = os.path.join(tmp, "p2b_sw_ab_kr")
            with state.lock:
                state.about_email = sw_a_email
            assert do_inst_login(sw_dir, sw_kr, profile="default", confirm=False)[0] == 0
            assert sync_bucket(sw_dir, sw_kr, "default", "primary").returncode == 0
            assert sync_bucket(sw_dir, sw_kr, "work", "work").returncode == 0
            assert sync_bucket(sw_dir, sw_kr, "side", "side").returncode == 0
            json.dump({
                "account_email": sw_a_email,
                "meta": {"schema_version": 1, "device_name": "SwA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009600000},
                "spaces": {"updated_at_ms": 9600, "spaces": [{"id": "sp_sw_a_only", "name": "OldAWork", "updated_at_ms": 9600}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(sw_dir, "work"), "outbox.json"), "w"))

            # Switch installation A -> B on `default` with --confirm
            with state.lock:
                state.about_email = sw_b_email
            assert do_inst_login(sw_dir, sw_kr, profile="default", confirm=True)[0] == 0
            assert json.load(open(os.path.join(sw_dir, "sync", "install_state.json"))).get("buckets_enabled") is True
            # Immediately after A -> B switch (before B binds any bucket): brand-new unbound `p2` omitting `--bucket`
            # MUST fail closed with 0 dir creation, 0 Drive calls, and 0 /about calls!
            with state.lock:
                state.drive_requests.clear()
                ab_before_sw_p2 = state.about_requests
            r_sw_p2_omit = run_cli(bin_path, common_sync + ["--data-dir", sw_dir, "--install-dir", sw_dir, "--profile", "p2", "--keyring-file", sw_kr], env=sync_env)
            assert r_sw_p2_omit.returncode != 0 and "conflict" in r_sw_p2_omit.stderr.lower(), r_sw_p2_omit.stderr
            assert not os.path.exists(pdir(sw_dir, "p2")), "rejected omitted --bucket for new dir p2 must NOT create p2 dir"
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_sw_p2, "rejected omitted --bucket for p2 must make 0 Drive/about calls"
            # Explicit `--bucket p2` on brand-new `p2` succeeds and writes ONLY to profiles/p2/ secondary path!
            os.makedirs(pdir(sw_dir, "p2"), exist_ok=True)
            json.dump({
                "account_email": sw_b_email,
                "meta": {"schema_version": 1, "device_name": "SwBP2", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009650000},
                "spaces": {"updated_at_ms": 9650, "spaces": [{"id": "sp_sw_b_p2_only", "name": "NewBP2", "updated_at_ms": 9650}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(sw_dir, "p2"), "outbox.json"), "w"))
            assert sync_bucket(sw_dir, sw_kr, "p2", "p2").returncode == 0
            with state.lock:
                sw_b_p2_hits = [f["name"] for f in state.account_files(sw_b_email).values() if b"sp_sw_b_p2_only" in f["content"] and not f["name"].endswith("/index.json")]
            assert len(sw_b_p2_hits) >= 1 and all("/profiles/p2/" in n for n in sw_b_p2_hits), sw_b_p2_hits
            # Before `work` confirms: sync on `work` refused with 0 Drive calls
            with state.lock:
                state.drive_requests.clear()
            assert sync_bucket(sw_dir, sw_kr, "work", "work").returncode != 0
            with state.lock:
                assert len(state.drive_requests) == 0, "unconfirmed paused work must make 0 Drive calls"
            # Confirm `work` under B -> parks A outbox, transitions managed_bucket_id to pending-rebind "*", unpauses ONLY `work`, keeps `side` paused
            rc_sw_w, out_sw_w, err_sw_w = do_inst_login(sw_dir, sw_kr, profile="work", confirm=True)
            assert rc_sw_w == 0 and json.loads(out_sw_w)["state"] == "synced", f"{out_sw_w} {err_sw_w}"
            assert not os.path.exists(os.path.join(pdir(sw_dir, "work"), "outbox.json"))
            assert not os.path.exists(os.path.join(pdir(sw_dir, "work"), "inbox.json"))
            assert json.load(open(os.path.join(pdir(sw_dir, "work"), "state.json"))).get("managed_bucket_id") == "*"
            parked_sw_w = glob.glob(os.path.join(pdir(sw_dir, "work"), "outbox.parked.*.json"))
            assert len(parked_sw_w) == 1 and "sp_sw_a_only" in open(parked_sw_w[0]).read()
            assert "side" in json.load(open(os.path.join(sw_dir, "sync", "install_state.json")))["paused_foreign_dirs"]
            # Before explicit `--bucket` rebind: legacy mode sync AND install-mode sync omitting `--bucket` MUST both fail with 0 Drive/about calls & no inbox.json!
            with state.lock:
                state.drive_requests.clear()
                ab_before_sw_w = state.about_requests
            r_sw_leg = run_cli(bin_path, common_sync + ["--data-dir", sw_dir, "--profile", "work", "--keyring-file", sw_kr], env=sync_env)
            assert r_sw_leg.returncode != 0 and "conflict" in r_sw_leg.stderr.lower(), r_sw_leg.stderr
            r_sw_omit = run_cli(bin_path, common_sync + ["--data-dir", sw_dir, "--install-dir", sw_dir, "--profile", "work", "--keyring-file", sw_kr], env=sync_env)
            assert r_sw_omit.returncode != 0 and "conflict" in r_sw_omit.stderr.lower(), r_sw_omit.stderr
            with state.lock:
                assert len(state.drive_requests) == 0 and state.about_requests == ab_before_sw_w, "pending-rebind work rejected calls must make 0 Drive/about calls"
            assert not os.path.exists(os.path.join(pdir(sw_dir, "work"), "inbox.json")), "rejected sync must NOT write inbox.json"
            # Seed a recognizable B/work outbox record and rebind with explicit `--bucket work` -> MUST land ONLY in profiles/work/, NEVER in B root!
            json.dump({
                "account_email": sw_b_email,
                "meta": {"schema_version": 1, "device_name": "SwB", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": 1700009700000},
                "spaces": {"updated_at_ms": 9700, "spaces": [{"id": "sp_sw_b_work_only", "name": "NewBWork", "updated_at_ms": 9700}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(sw_dir, "work"), "outbox.json"), "w"))
            assert sync_bucket(sw_dir, sw_kr, "work", "work").returncode == 0
            assert json.load(open(os.path.join(pdir(sw_dir, "work"), "state.json"))).get("managed_bucket_id") == "work"
            assert sync_bucket(sw_dir, sw_kr, "side", "side").returncode != 0
            with state.lock:
                sw_b_files = state.account_files(sw_b_email)
                sw_b_blobs = b"".join(f["content"] for f in sw_b_files.values())
                sw_b_work_hits = [f["name"] for f in sw_b_files.values() if b"sp_sw_b_work_only" in f["content"] and not f["name"].endswith("/index.json")]
            assert b"sp_sw_a_only" not in sw_b_blobs, "A's parked outbox must NOT leak to B"
            assert len(sw_b_work_hits) >= 1 and all("/profiles/work/" in n for n in sw_b_work_hits), sw_b_work_hits

            print("[PASS] 14. Part 2b --bucket bidirectional bindings, remote bucket routing, Dev2 primary normalization, content-before-ownership replay, and monotonic index.json")

            # 15) PDR-015 Today bidirectional open_tabs.json helper wiring (--open-tabs):
            #     default-off zero side effects, 2-device bidirectional open/close + Other Devices filtering,
            #     21-day offline returning device pull-before-push (no resurrection + archive_locally + offline edit),
            #     primary/work bucket isolation, warm peer_cache 0-GET hit & invalidation, and corrupt remote fail-closed.
            ot_email = "pdr015_ot@example.com"
            with state.lock:
                state.about_email = ot_email
            ot_now_ms = int(time.time() * 1000)

            def make_ot_tab(tid, url, title, space_id="sp_main", order=0, ts=None):
                t = ts if ts is not None else ot_now_ms
                return {
                    "id": tid,
                    "url": url,
                    "title": title,
                    "space_id": space_id,
                    "order": order,
                    "last_active_ms": t,
                    "updated_at_ms": t,
                }

            def make_ot_tombstone(tid, ts):
                return {"id": tid, "updated_at_ms": ts, "deleted_at_ms": ts}

            # (15a) Non-sync subcommands reject --open-tabs with 0 Drive calls
            ot_a_dir = os.path.join(tmp, "ot_dev_a")
            ot_a_kr = os.path.join(tmp, "ot_dev_a_kr")
            ot_b_dir = os.path.join(tmp, "ot_dev_b")
            ot_b_kr = os.path.join(tmp, "ot_dev_b_kr")
            assert do_inst_login(ot_a_dir, ot_a_kr, profile="default", confirm=False)[0] == 0
            assert do_inst_login(ot_b_dir, ot_b_kr, profile="default", confirm=False)[0] == 0

            with state.lock:
                state.drive_requests.clear()
            for bad_sub in (["status"], ["logout"], ["delete-remote", "--confirm"]):
                r_bad_ot = run_cli(
                    bin_path,
                    bad_sub + ["--data-dir", ot_a_dir, "--install-dir", ot_a_dir, "--profile", "default", "--keyring-file", ot_a_kr, "--open-tabs"],
                    env=sync_env,
                )
                assert r_bad_ot.returncode != 0 and "--open-tabs" in r_bad_ot.stderr, f"{bad_sub}: {r_bad_ot.stderr}"
            with state.lock:
                assert len(state.drive_requests) == 0, "rejected --open-tabs on non-sync must make 0 Drive calls"

            # (15b) Default OFF (no --open-tabs) & scope-gated (--enabled-scopes tabs without spaces): 0 open_tabs.json reads/writes
            state.add_file(
                "v1/devices/peer_v069/meta.json",
                json.dumps({"schema_version": 1, "device_id": "peer_v069", "device_name": "Old069", "platform": "macos", "app_version": "0.6.9", "updated_at_ms": ot_now_ms - 5000}).encode("utf-8"),
                email=ot_email,
            )
            state.add_file(
                "v1/devices/peer_v069/tabs.json",
                json.dumps({"platform": "macos", "updated_at_ms": ot_now_ms - 5000, "tabs": [{"title": "LegacyTab", "url": "https://legacy.example.com", "updated_at_ms": ot_now_ms - 5000}]}).encode("utf-8"),
                email=ot_email,
            )
            os.makedirs(pdir(ot_a_dir, "default"), exist_ok=True)
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": ot_now_ms - 1000},
                "tabs": {"platform": "macos", "updated_at_ms": ot_now_ms - 1000, "tabs": [{"title": "Alpha", "url": "https://alpha.example.com", "updated_at_ms": ot_now_ms - 1000}]},
                "spaces": {"updated_at_ms": ot_now_ms - 1000, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms - 1000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": ot_now_ms - 1000, "openTabs": [make_ot_tab("t1", "https://alpha.example.com", "Alpha", ts=ot_now_ms - 1000)]},
            }, open(os.path.join(pdir(ot_a_dir, "default"), "outbox.json"), "w"))

            r_ot_off = sync_bucket(ot_a_dir, ot_a_kr, "default", "primary")
            assert r_ot_off.returncode == 0, r_ot_off.stderr
            with state.lock:
                assert not any(f["name"].endswith("open_tabs.json") for f in state.account_files(ot_email).values()), "default sync without --open-tabs must NOT upload open_tabs.json"
            in_a_off = json.load(open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")))
            assert "open_tabs" not in in_a_off and "open_tabs" not in in_a_off["synced_scopes"], in_a_off

            r_ot_nospace = sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs", "--enabled-scopes", "tabs"])
            assert r_ot_nospace.returncode == 0, r_ot_nospace.stderr
            with state.lock:
                assert not any(f["name"].endswith("open_tabs.json") for f in state.account_files(ot_email).values()), "--open-tabs without spaces scope must NOT upload open_tabs.json"

            # (15c) Two-device bidirectional open/close propagation + Other Devices hides open_tabs peers while keeping v0.6.9
            r_a1 = sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_a1.returncode == 0, r_a1.stderr
            dev_a_id = json.load(open(os.path.join(ot_a_dir, "sync", "install_state.json")))["device_id"]
            in_a1 = json.load(open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")))
            assert "open_tabs" in in_a1["synced_scopes"]
            assert [e["id"] for e in in_a1["open_tabs"]["openTabs"]] == ["t1"], in_a1["open_tabs"]

            os.makedirs(pdir(ot_b_dir, "default"), exist_ok=True)
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevB", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": ot_now_ms - 500},
                "tabs": {"platform": "windows", "updated_at_ms": ot_now_ms - 500, "tabs": [{"title": "Beta", "url": "https://beta.example.com", "updated_at_ms": ot_now_ms - 500}]},
                "spaces": {"updated_at_ms": ot_now_ms - 500, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms - 500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": ot_now_ms - 500, "openTabs": [make_ot_tab("t2", "https://beta.example.com", "Beta", order=1, ts=ot_now_ms - 500)]},
            }, open(os.path.join(pdir(ot_b_dir, "default"), "outbox.json"), "w"))

            r_b1 = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_b1.returncode == 0, r_b1.stderr
            dev_b_id = json.load(open(os.path.join(ot_b_dir, "sync", "install_state.json")))["device_id"]
            in_b1 = json.load(open(os.path.join(pdir(ot_b_dir, "default"), "inbox.json")))
            b1_ids = sorted(e["id"] for e in in_b1["open_tabs"]["openTabs"] if "deleted_at_ms" not in e)
            assert b1_ids == ["t1", "t2"], f"DevB must merge T1 from DevA and T2 from local: {in_b1['open_tabs']}"
            other_dev_ids_b1 = [d["device_id"] for d in in_b1["other_devices"]]
            assert "peer_v069" in other_dev_ids_b1 and dev_a_id not in other_dev_ids_b1, f"Other Devices must keep v0.6.9 and hide open_tabs peer DevA: {other_dev_ids_b1}"

            # DevA closes T1 (zero-PII tombstone) and syncs; DevB syncs and receives T1 tombstone without resurrecting T1
            close_ts = ot_now_ms + 100
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": close_ts},
                "spaces": {"updated_at_ms": ot_now_ms - 1000, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms - 1000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": close_ts, "openTabs": [make_ot_tombstone("t1", close_ts), make_ot_tab("t2", "https://beta.example.com", "Beta", order=1, ts=ot_now_ms - 500)]},
            }, open(os.path.join(pdir(ot_a_dir, "default"), "outbox.json"), "w"))
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            assert sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            in_b2 = json.load(open(os.path.join(pdir(ot_b_dir, "default"), "inbox.json")))
            b2_by_id = {e["id"]: e for e in in_b2["open_tabs"]["openTabs"]}
            assert b2_by_id["t1"].get("deleted_at_ms") == close_ts and "url" not in b2_by_id["t1"] and "title" not in b2_by_id["t1"], b2_by_id["t1"]
            assert "deleted_at_ms" not in b2_by_id["t2"], b2_by_id["t2"]
            with state.lock:
                dev_b_ot_file = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/open_tabs.json")
                dev_b_ot_doc = json.loads(dev_b_ot_file["content"].decode("utf-8"))
            dev_b_ot_by_id = {e["id"]: e for e in dev_b_ot_doc["openTabs"]}
            assert dev_b_ot_by_id["t1"].get("deleted_at_ms") == close_ts, "DevB uploaded open_tabs.json must NOT resurrect closed T1"

            # (15d) Warm peer_cache hit (0 GET for unchanged peer open_tabs.json, 0 PATCH for unchanged own) + invalidation
            # First sync DevA once after DevB's update to populate DevA's peer_cache with DevB's latest version
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            with state.lock:
                fid_to_name_ot = {fid: rec["name"] for fid, rec in state.account_files(ot_email).items()}
                state.drive_requests.clear()
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            with state.lock:
                a_warm_gets = peer_get_paths(state.drive_requests, fid_to_name_ot)
                a_warm_writes = [(m, p) for (m, p) in state.drive_requests if m in ("POST", "PATCH")]
            assert f"v1/devices/{dev_b_id}/open_tabs.json" not in a_warm_gets, f"warm peer_cache must skip GET for unchanged peer open_tabs.json: {a_warm_gets}"
            assert len(a_warm_writes) == 0, f"steady-state round must make 0 POST/PATCH writes: {a_warm_writes}"

            # Update peer DevB's open_tabs.json on Drive (bump version) -> DevA cache invalidates and pulls T3
            t3_ts = ot_now_ms + 200
            with state.lock:
                b_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/open_tabs.json")
                b_rec["content"] = json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": t3_ts,
                    "openTabs": [make_ot_tombstone("t1", close_ts), make_ot_tab("t2", "https://beta.example.com", "Beta", order=1, ts=ot_now_ms - 500), make_ot_tab("t3", "https://gamma.example.com", "Gamma", order=2, ts=t3_ts)],
                }).encode("utf-8")
                b_rec["version"] = str(int(b_rec["version"]) + 1)
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            in_a_upd = json.load(open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")))
            assert any(e["id"] == "t3" and "deleted_at_ms" not in e for e in in_a_upd["open_tabs"]["openTabs"]), in_a_upd["open_tabs"]

            # (15e) 21-day offline returning device (pull-before-push, deferred meta.json, per-bucket last_open_tabs_sync_ms,
            #       idempotent retry, and missing-outbox non-wipe):
            #       DevB offline 22 days with remote open_tabs.json STILL containing t_old and stale remote meta.json;
            #       DevA closed t_old long ago (tombstone already pruned) and opened t_fresh_a.
            stale_old_ms = ot_now_ms - 22 * 86400 * 1000
            with state.lock:
                # Set DevA's remote open_tabs.json to ONLY t_fresh_a (t_old tombstone already pruned)
                a_ot_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_a_id}/open_tabs.json")
                a_ot_rec["content"] = json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": ot_now_ms - 1000,
                    "openTabs": [make_ot_tab("t_fresh_a", "https://fresh-a.example.com", "FreshA", ts=ot_now_ms - 1000)],
                }).encode("utf-8")
                a_ot_rec["version"] = str(int(a_ot_rec["version"]) + 1)
                a_meta_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_a_id}/meta.json")
                a_meta_rec["content"] = json.dumps({
                    "schema_version": 1, "device_id": dev_a_id, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0",
                    "updated_at_ms": ot_now_ms - 1000, "open_tabs_bucket_heartbeat_ms": {"": ot_now_ms - 1000},
                }).encode("utf-8")
                a_meta_rec["version"] = str(int(a_meta_rec["version"]) + 1)
                # Set DevB's remote open_tabs.json to stale [t_old] and DevB's remote meta.json to 22 days ago
                b_ot_stale_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/open_tabs.json")
                b_ot_stale_content = json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": stale_old_ms - 500,
                    "openTabs": [make_ot_tab("t_old", "https://old-closed.example.com", "OldClosed", ts=stale_old_ms - 500)],
                }).encode("utf-8")
                b_ot_stale_rec["content"] = b_ot_stale_content
                b_ot_stale_rec["version"] = str(int(b_ot_stale_rec["version"]) + 1)
                b_meta_stale_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/meta.json")
                b_meta_stale_rec["content"] = json.dumps({
                    "schema_version": 1, "device_id": dev_b_id, "device_name": "DevB", "platform": "windows", "app_version": "0.7.0",
                    "updated_at_ms": stale_old_ms, "open_tabs_bucket_heartbeat_ms": {"": stale_old_ms, "profiles/work/": stale_old_ms},
                }).encode("utf-8")
                b_meta_stale_rec["version"] = str(int(b_meta_stale_rec["version"]) + 1)
            # Also seed DevB's stale remote `work` bucket open_tabs.json with `t_work_old`
            state.add_file(
                f"v1/devices/{dev_b_id}/profiles/work/open_tabs.json",
                json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": stale_old_ms - 500,
                    "openTabs": [make_ot_tab("t_work_old", "https://work-old.example.com", "WorkOld", space_id="sp_work", ts=stale_old_ms - 500)],
                }).encode("utf-8"),
                email=ot_email,
            )
            # Backdate DevB's state.json to 22 days ago (per-bucket last_open_tabs_sync_ms + baseline)
            st_b_path = os.path.join(pdir(ot_b_dir, "default"), "state.json")
            st_b = json.load(open(st_b_path))
            st_b["last_sync_ms"] = stale_old_ms
            st_b["last_open_tabs_sync_ms"] = stale_old_ms
            st_b["open_tabs_synced_ts"] = {"t_old": stale_old_ms - 500, "t_inuse": stale_old_ms - 500}
            json.dump(st_b, open(st_b_path, "w"))

            # (15e-1) P1 #3: Missing local open_tabs in outbox during stale return must NOT wipe remote open_tabs.json
            #         AND must NOT refresh meta.json (so DevA still excludes DevB's stale t_old!)
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevB", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": ot_now_ms},
                "spaces": {"updated_at_ms": ot_now_ms, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(ot_b_dir, "default"), "outbox.json"), "w"))
            r_b_no_ot = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_b_no_ot.returncode == 0, r_b_no_ot.stderr
            with state.lock:
                assert b_ot_stale_rec["content"] == b_ot_stale_content, "missing local open_tabs must NOT wipe remote open_tabs.json"
                assert json.loads(b_meta_stale_rec["content"].decode("utf-8"))["updated_at_ms"] == stale_old_ms, "missing local open_tabs during stale return must NOT mark meta.json active"
            assert json.load(open(st_b_path))["last_open_tabs_sync_ms"] == stale_old_ms, "last_open_tabs_sync_ms must stay stale until local open_tabs reconciles"

            # (15e-2) P1 #1: Mid-return failure on DevB's open_tabs.json upload must leave DevB's meta.json stale
            #         so DevA syncing right after does NOT resurrect t_old!
            b_ret_outbox = {
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevB", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": ot_now_ms},
                "spaces": {"updated_at_ms": ot_now_ms, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {
                    "schema_version": 1,
                    "updated_at_ms": stale_old_ms + 50000,
                    "openTabs": [
                        make_ot_tab("t_old", "https://old-closed.example.com", "OldClosed", ts=stale_old_ms - 500),
                        make_ot_tab("t_inuse", "https://inuse-edited.example.com", "InUseEdited", order=1, ts=stale_old_ms + 50000),
                    ],
                },
            }
            json.dump(b_ret_outbox, open(os.path.join(pdir(ot_b_dir, "default"), "outbox.json"), "w"))
            with state.lock:
                state.force_patch_500_name = f"v1/devices/{dev_b_id}/open_tabs.json"
            try:
                r_b_midfail = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"])
                assert r_b_midfail.returncode != 0, "forced open_tabs PATCH failure must fail sync"
            finally:
                with state.lock:
                    state.force_patch_500_name = None
            with state.lock:
                assert json.loads(b_meta_stale_rec["content"].decode("utf-8"))["updated_at_ms"] == stale_old_ms, "failed open_tabs publish must NOT have published fresh meta.json"
            # DevA syncs while DevB's return failed -> DevA must NOT resurrect t_old!
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": ot_now_ms},
                "spaces": {"updated_at_ms": ot_now_ms, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": ot_now_ms - 1000, "openTabs": [make_ot_tab("t_fresh_a", "https://fresh-a.example.com", "FreshA", ts=ot_now_ms - 1000)]},
            }, open(os.path.join(pdir(ot_a_dir, "default"), "outbox.json"), "w"))
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            in_a_mid = json.load(open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")))
            assert [e["id"] for e in in_a_mid["open_tabs"]["openTabs"]] == ["t_fresh_a"], f"DevA must NOT resurrect DevB's stale t_old: {in_a_mid['open_tabs']}"

            # (15e-3) P1 #1 + P1 #2: Running ordinary primary sync WITHOUT --open-tabs at CURRENT time:
            #         first verify corrupt existing remote meta.json (device_name as number) fails closed
            #         without overwriting remote meta.json; then with valid remote meta.json, plain sync
            #         succeeds (ignoring malformed local open_tabs), preserves `open_tabs_bucket_heartbeat_ms`,
            #         does NOT advance `last_open_tabs_sync_ms`, and DevA syncing `work` does NOT resurrect `t_work_old`!
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevB", "platform": "windows", "app_version": "0.7.0", "updated_at_ms": ot_now_ms},
                "spaces": {"updated_at_ms": ot_now_ms, "spaces": [{"id": "sp_main", "name": "Main", "updated_at_ms": ot_now_ms}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 999, "openTabs": "corrupt_ignored_when_off"},
            }, open(os.path.join(pdir(ot_b_dir, "default"), "outbox.json"), "w"))
            with state.lock:
                orig_b_meta_bytes = b_meta_stale_rec["content"]
                bad_b_meta_bytes = json.dumps({
                    "schema_version": 1, "device_id": dev_b_id, "device_name": 12345, "platform": "windows", "app_version": "0.7.0",
                    "updated_at_ms": stale_old_ms, "open_tabs_bucket_heartbeat_ms": {"": stale_old_ms, "profiles/work/": stale_old_ms},
                }).encode("utf-8")
                b_meta_stale_rec["content"] = bad_b_meta_bytes
                b_meta_stale_rec["version"] = str(int(b_meta_stale_rec["version"]) + 1)
            r_b_bad_meta = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary")
            assert r_b_bad_meta.returncode != 0 and "invalid remote" in r_b_bad_meta.stderr.lower(), r_b_bad_meta.stderr
            with state.lock:
                assert b_meta_stale_rec["content"] == bad_b_meta_bytes, "corrupt remote meta.json must NOT be overwritten"
                b_meta_stale_rec["content"] = orig_b_meta_bytes
                b_meta_stale_rec["version"] = str(int(b_meta_stale_rec["version"]) + 1)
            r_b_plain = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary")
            assert r_b_plain.returncode == 0, f"plain sync without --open-tabs must ignore bad open_tabs: {r_b_plain.stderr}"
            st_b_after_plain = json.load(open(st_b_path))
            assert st_b_after_plain["last_sync_ms"] > stale_old_ms and st_b_after_plain["last_open_tabs_sync_ms"] == stale_old_ms, st_b_after_plain
            with state.lock:
                b_meta_after_plain = json.loads(b_meta_stale_rec["content"].decode("utf-8"))
            assert b_meta_after_plain.get("open_tabs_bucket_heartbeat_ms", {}).get("profiles/work/") == stale_old_ms, f"plain primary sync must preserve stale work heartbeat: {b_meta_after_plain}"

            # DevA syncs `work` before DevB reconciles `work` -> must NOT resurrect DevB's stale `t_work_old`!
            os.makedirs(pdir(ot_a_dir, "work"), exist_ok=True)
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": ot_now_ms + 500},
                "spaces": {"updated_at_ms": ot_now_ms + 500, "spaces": [{"id": "sp_work", "name": "Work", "updated_at_ms": ot_now_ms + 500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": ot_now_ms + 500, "openTabs": [make_ot_tab("t_work_only", "https://work.example.com", "WorkTab", space_id="sp_work", ts=ot_now_ms + 500)]},
            }, open(os.path.join(pdir(ot_a_dir, "work"), "outbox.json"), "w"))
            r_work_ot = sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"])
            assert r_work_ot.returncode == 0, r_work_ot.stderr
            in_work_ot = json.load(open(os.path.join(pdir(ot_a_dir, "work"), "inbox.json")))
            assert [e["id"] for e in in_work_ot["open_tabs"]["openTabs"]] == ["t_work_only"], f"DevA work must NOT resurrect DevB's stale t_work_old: {in_work_ot['open_tabs']}"

            # (15e-4) Now DevB runs --open-tabs with its real outbox -> archives t_old locally, pulls t_fresh_a, keeps t_inuse;
            #         AND running a SECOND time with the exact same unconsumed outbox is idempotent (no resurrection, archive preserved)!
            json.dump(b_ret_outbox, open(os.path.join(pdir(ot_b_dir, "default"), "outbox.json"), "w"))
            r_b_ret = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_b_ret.returncode == 0, r_b_ret.stderr
            in_b_ret = json.load(open(os.path.join(pdir(ot_b_dir, "default"), "inbox.json")))
            ret_live_ids = sorted(e["id"] for e in in_b_ret["open_tabs"]["openTabs"] if "deleted_at_ms" not in e)
            ret_arch_ids = [e["id"] for e in in_b_ret.get("open_tabs_archive_locally", [])]
            assert ret_live_ids == ["t_fresh_a", "t_inuse"], f"21d return must pull t_fresh_a, keep offline-edited t_inuse, and exclude t_old: {ret_live_ids}"
            assert ret_arch_ids == ["t_old"], f"21d return must archive unchanged t_old locally: {ret_arch_ids}"
            with state.lock:
                dev_b_ret_file = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/open_tabs.json")
                dev_b_ret_ids = [e["id"] for e in json.loads(dev_b_ret_file["content"].decode("utf-8"))["openTabs"]]
            assert "t_old" not in dev_b_ret_ids and "t_fresh_a" in dev_b_ret_ids and "t_inuse" in dev_b_ret_ids, dev_b_ret_ids

            # Second run with same unconsumed outbox (host hasn't consumed inbox.json yet):
            r_b_ret2 = sync_bucket(ot_b_dir, ot_b_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_b_ret2.returncode == 0, r_b_ret2.stderr
            in_b_ret2 = json.load(open(os.path.join(pdir(ot_b_dir, "default"), "inbox.json")))
            assert [e["id"] for e in in_b_ret2.get("open_tabs_archive_locally", [])] == ["t_old"], "idempotent retry must preserve open_tabs_archive_locally"
            assert all(e["id"] != "t_old" for e in in_b_ret2["open_tabs"]["openTabs"]), "idempotent retry must NOT resurrect t_old"
            with state.lock:
                dev_b_ret2_ids = [e["id"] for e in json.loads(dev_b_ret_file["content"].decode("utf-8"))["openTabs"]]
            assert "t_old" not in dev_b_ret2_ids, "idempotent retry must NOT upload t_old to Drive"

            # (15f) Dual-bucket primary + work isolation: 0 cross-bucket writes, 0 cross-bucket visibility
            with state.lock:
                work_hits = [f["name"] for f in state.account_files(ot_email).values() if b"t_work_only" in f["content"]]
                root_ot_rec = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_a_id}/open_tabs.json")
            assert work_hits == [f"v1/devices/{dev_a_id}/profiles/work/open_tabs.json"], f"work open_tabs must ONLY write to profiles/work/: {work_hits}"
            assert b"t_work_only" not in root_ot_rec["content"], "work open_tabs must NEVER leak into primary root open_tabs.json"
            assert sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"]).returncode == 0
            in_prim_ot = json.load(open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")))
            assert all(e["id"] != "t_work_only" for e in in_prim_ot["open_tabs"]["openTabs"]), "primary inbox must see 0 work Today tabs"

            # (15g) Own duplicate open_tabs.json copies:
            #       (1) newer corrupt copy + older valid copy -> fail-closed with 0 deletes (older valid copy preserved!);
            #       (2) two valid copies with missing local outbox.open_tabs -> strictly 0 writes and 0 deletes;
            #       (3) two valid copies (X & Y) with local outbox containing X -> merges BOTH X & Y, publishes, then deletes obsolete dup!
            work_ot_name = f"v1/devices/{dev_a_id}/profiles/work/open_tabs.json"
            corrupt_dup_fid = state.add_file(work_ot_name, b"{corrupt newer dup", modified_time="2026-12-30T23:59:59.000Z", email=ot_email)
            r_dup_bad = sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"])
            assert r_dup_bad.returncode != 0 and "invalid remote" in r_dup_bad.stderr.lower(), r_dup_bad.stderr
            with state.lock:
                work_dups_after_bad = [fid for fid, f in state.account_files(ot_email).items() if f["name"] == work_ot_name]
            assert len(work_dups_after_bad) == 2, f"corrupt newer dup must NOT delete older valid copy: {work_dups_after_bad}"
            # Replace corrupt dup with a valid second copy containing t_work_dup2 (Y)
            with state.lock:
                state.account_files(ot_email)[corrupt_dup_fid]["content"] = json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": ot_now_ms + 600,
                    "openTabs": [make_ot_tab("t_work_dup2", "https://work2.example.com", "WorkTab2", space_id="sp_work", order=1, ts=ot_now_ms + 600)],
                }).encode("utf-8")
            # Without local outbox.open_tabs: strictly 0 writes (no POST/PATCH/DELETE on work_ot_name) and 0 duplicate deletes
            json.dump({
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": ot_now_ms + 600},
                "spaces": {"updated_at_ms": ot_now_ms + 500, "spaces": [{"id": "sp_work", "name": "Work", "updated_at_ms": ot_now_ms + 500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(ot_a_dir, "work"), "outbox.json"), "w"))
            with state.lock:
                dup_snap_before = {fid: (f["version"], f["content"]) for fid, f in state.account_files(ot_email).items() if f["name"] == work_ot_name}
                state.drive_requests.clear()
            assert sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"]).returncode == 0
            with state.lock:
                dup_snap_after = {fid: (f["version"], f["content"]) for fid, f in state.account_files(ot_email).items() if f["name"] == work_ot_name}
                ot_mut_reqs = [(m, p) for (m, p) in state.drive_requests if m in ("PATCH", "DELETE") and any(fid in p for fid in dup_snap_before)]
            assert dup_snap_after == dup_snap_before and len(dup_snap_after) == 2 and len(ot_mut_reqs) == 0, f"missing local open_tabs must make 0 writes/deletes on own open_tabs: {ot_mut_reqs}"
            # With local outbox.open_tabs containing X (t_work_only): merges BOTH X and Y, publishes, then deletes obsolete dup!
            work_outbox_x_only = {
                "account_email": ot_email,
                "meta": {"schema_version": 1, "device_name": "DevA", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": ot_now_ms + 650},
                "spaces": {"updated_at_ms": ot_now_ms + 500, "spaces": [{"id": "sp_work", "name": "Work", "updated_at_ms": ot_now_ms + 500}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                "open_tabs": {"schema_version": 1, "updated_at_ms": ot_now_ms + 500, "openTabs": [make_ot_tab("t_work_only", "https://work.example.com", "WorkTab", space_id="sp_work", ts=ot_now_ms + 500)]},
            }
            json.dump(work_outbox_x_only, open(os.path.join(pdir(ot_a_dir, "work"), "outbox.json"), "w"))
            r_dup_ok = sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"])
            assert r_dup_ok.returncode == 0, r_dup_ok.stderr
            with state.lock:
                work_dups_after_ok = [f for f in state.account_files(ot_email).values() if f["name"] == work_ot_name]
            assert len(work_dups_after_ok) == 1, f"valid own duplicates must collapse to 1 copy after publish: {len(work_dups_after_ok)}"
            merged_dup_ids = sorted(e["id"] for e in json.loads(work_dups_after_ok[0]["content"].decode("utf-8"))["openTabs"])
            assert merged_dup_ids == ["t_work_dup2", "t_work_only"], merged_dup_ids
            # (15g-1) Unconsumed inbox retry with same X-only outbox (single remote own copy): MUST retain both X and Y!
            assert sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"]).returncode == 0
            with state.lock:
                work_after_retry = [f for f in state.account_files(ot_email).values() if f["name"] == work_ot_name]
            retry_cloud_ids = sorted(e["id"] for e in json.loads(work_after_retry[0]["content"].decode("utf-8"))["openTabs"])
            retry_inbox_ids = sorted(e["id"] for e in json.load(open(os.path.join(pdir(ot_a_dir, "work"), "inbox.json")))["open_tabs"]["openTabs"])
            assert retry_cloud_ids == ["t_work_dup2", "t_work_only"] and retry_inbox_ids == ["t_work_dup2", "t_work_only"], (retry_cloud_ids, retry_inbox_ids)
            # (15g-2) Mid-sync failure on meta.json AFTER dedup publish, then retry with same X-only outbox: MUST retain X, Y, and Z!
            state.add_file(
                work_ot_name,
                json.dumps({
                    "schema_version": 1,
                    "updated_at_ms": ot_now_ms + 700,
                    "openTabs": [make_ot_tab("t_work_dup3", "https://work3.example.com", "WorkTab3", space_id="sp_work", order=2, ts=ot_now_ms + 700)],
                }).encode("utf-8"),
                modified_time="2026-12-30T23:59:58.000Z",
                email=ot_email,
            )
            work_outbox_x_only["meta"]["updated_at_ms"] = ot_now_ms + 750
            json.dump(work_outbox_x_only, open(os.path.join(pdir(ot_a_dir, "work"), "outbox.json"), "w"))
            with state.lock:
                state.force_patch_500_name = f"v1/devices/{dev_a_id}/meta.json"
            try:
                r_meta_fail = sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"])
                assert r_meta_fail.returncode != 0, "forced meta.json PATCH failure must fail sync"
            finally:
                with state.lock:
                    state.force_patch_500_name = None
            assert sync_bucket(ot_a_dir, ot_a_kr, "work", "work", extra_args=["--open-tabs"]).returncode == 0
            with state.lock:
                work_after_meta_retry = [f for f in state.account_files(ot_email).values() if f["name"] == work_ot_name]
            assert len(work_after_meta_retry) == 1
            meta_retry_cloud_ids = sorted(e["id"] for e in json.loads(work_after_meta_retry[0]["content"].decode("utf-8"))["openTabs"])
            meta_retry_inbox_ids = sorted(e["id"] for e in json.load(open(os.path.join(pdir(ot_a_dir, "work"), "inbox.json")))["open_tabs"]["openTabs"])
            assert meta_retry_cloud_ids == ["t_work_dup2", "t_work_dup3", "t_work_only"] and meta_retry_inbox_ids == ["t_work_dup2", "t_work_dup3", "t_work_only"], (meta_retry_cloud_ids, meta_retry_inbox_ids)

            # (15h) Corrupt remote peer open_tabs.json fails closed without wiping previous valid local inbox.json
            prev_inbox_raw = open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")).read()
            with state.lock:
                b_rec2 = next(f for f in state.account_files(ot_email).values() if f["name"] == f"v1/devices/{dev_b_id}/open_tabs.json")
                b_rec2["content"] = b"{corrupt json"
                b_rec2["version"] = str(int(b_rec2["version"]) + 1)
            r_corrupt_ot = sync_bucket(ot_a_dir, ot_a_kr, "default", "primary", extra_args=["--open-tabs"])
            assert r_corrupt_ot.returncode != 0 and "invalid remote" in r_corrupt_ot.stderr.lower(), r_corrupt_ot.stderr
            assert open(os.path.join(pdir(ot_a_dir, "default"), "inbox.json")).read() == prev_inbox_raw, "corrupt remote open_tabs.json must NOT wipe local inbox.json"

            print("[PASS] 15. PDR-015 --open-tabs bidirectional sync, deferred meta.json, per-bucket last_open_tabs_sync_ms + idempotent retry, safe own-dup merge, bucket isolation, peer_cache, and fail-closed corrupt guard")

            # 16) Cross-bucket `move-space` real Drive E2E: Case A (D1 move -> D1 sync work/primary -> D2),
            #     Case B (D1 move -> D2 sync primary -> D1 sync work/primary -> D2 sync work, zero data loss),
            #     last-live-space rejection, and Step 2 crash resume + idempotency.
            mv_email = "mv-e2e@example.com"
            with state.lock:
                state.about_email = mv_email
            d1_dir = os.path.join(tmp, "mv_d1")
            d2_dir = os.path.join(tmp, "mv_d2")
            d1_kr = os.path.join(tmp, "mv_d1.kr")
            d2_kr = os.path.join(tmp, "mv_d2.kr")
            assert do_inst_login(d1_dir, d1_kr, profile="default", confirm=False)[0] == 0
            assert do_inst_login(d2_dir, d2_kr, profile="default", confirm=False)[0] == 0
            d1_id = json.load(open(os.path.join(d1_dir, "sync", "install_state.json")))["device_id"]
            d2_id = json.load(open(os.path.join(d2_dir, "sync", "install_state.json")))["device_id"]
            os.makedirs(pdir(d1_dir, "work"), exist_ok=True)
            os.makedirs(pdir(d2_dir, "work"), exist_ok=True)
            mv_ts = int(time.time() * 1000) - 60000
            mv_idx = {
                "schema_version": 1, "primary_profile_id": "p_main", "updated_at_ms": mv_ts,
                "profiles": [
                    {"id": "p_main", "name": "Main", "order": 0, "updated_at_ms": mv_ts},
                    {"id": "p_work", "name": "Work", "order": 1, "updated_at_ms": mv_ts},
                ],
                "space_owners": [],
            }
            state.add_file(f"v1/devices/{d1_id}/index.json", json.dumps(mv_idx).encode("utf-8"), email=mv_email)
            def mv_run(dd, kr, sub, extra):
                return run_cli(bin_path, [
                    sub, "--data-dir", dd, "--install-dir", dd, "--keyring-file", kr,
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                    "--token-url", f"{base_url}/oauth2/token",
                ] + extra, env=sync_env)
            d1_prim_ob = {
                "account_email": mv_email,
                "meta": {"schema_version": 1, "device_name": "D1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": mv_ts},
                "spaces": {
                    "updated_at_ms": mv_ts,
                    "spaces": [
                        {"id": "sp_keep", "name": "Keep", "updated_at_ms": mv_ts},
                        {"id": "sp_a", "name": "MoveA", "updated_at_ms": mv_ts},
                        {"id": "sp_b", "name": "MoveB", "updated_at_ms": mv_ts},
                    ],
                    "favorites": [{"id": "fav_a", "space_id": "sp_a", "title": "FA", "url": "https://a.example", "updated_at_ms": mv_ts}],
                    "folders": [{"id": "fld_b", "space_id": "sp_b", "title": "FB", "url": "https://b.example", "updated_at_ms": mv_ts}],
                    "pinnedTabs": [{"id": "pt_a", "space_id": "sp_a", "title": "PA", "url": "https://pa.example", "updated_at_ms": mv_ts}],
                    "archivedTabs": [], "boosts": [],
                },
            }
            d1_work_ob = {
                "account_email": mv_email,
                "meta": {"schema_version": 1, "device_name": "D1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": mv_ts},
                "spaces": {
                    "updated_at_ms": mv_ts,
                    "spaces": [{"id": "sp_w0", "name": "Work0", "updated_at_ms": mv_ts}],
                    "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": [],
                },
            }
            json.dump(d1_prim_ob, open(os.path.join(pdir(d1_dir, "default"), "outbox.json"), "w"))
            json.dump(d1_work_ob, open(os.path.join(pdir(d1_dir, "work"), "outbox.json"), "w"))
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0

            # Case A: D1 move-space(sp_a, primary -> p_work), then D1 sync work (old outbox w/o sp_a) & D1 sync primary (old outbox w/ live sp_a)
            r_mva = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_a", "--from-bucket", "primary", "--to-bucket", "p_work", "--expected-email", mv_email])
            assert r_mva.returncode == 0, r_mva.stderr
            mva_out = json.loads(r_mva.stdout)
            assert mva_out["moved"] is True and mva_out["steps_written"] == 3, mva_out
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            # Second consecutive stale-outbox sync on work: keeps sp_a AND does 0 extra Drive writes!
            with state.lock:
                state.drive_requests.clear()
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                muts_2nd = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
            assert len(muts_2nd) == 0, f"second stale-outbox sync must do 0 Drive writes: {muts_2nd}"
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            d1_w_in = json.load(open(os.path.join(pdir(d1_dir, "work"), "inbox.json")))["spaces"]
            d1_p_in = json.load(open(os.path.join(pdir(d1_dir, "default"), "inbox.json")))["spaces"]
            assert any(s["id"] == "sp_a" and not s.get("deleted_at_ms") for s in d1_w_in["spaces"]), d1_w_in
            assert any(c["id"] == "fav_a" and not c.get("deleted_at_ms") for c in d1_w_in["favorites"]), d1_w_in
            assert any(c["id"] == "pt_a" and not c.get("deleted_at_ms") for c in d1_w_in["pinnedTabs"]), d1_w_in
            assert any(s["id"] == "sp_a" and s.get("deleted_at_ms") for s in d1_p_in["spaces"]), d1_p_in
            # Source tombstone must NEVER turn space_owners[sp_a] into a deletion!
            with state.lock:
                idx_after_p = json.loads(next(f for f in state.account_files(mv_email).values() if f["name"] == f"v1/devices/{d1_id}/index.json")["content"].decode("utf-8"))
            assert any(o["id"] == "sp_a" and o.get("profile_id") == "p_work" and not o.get("deleted_at_ms") for o in idx_after_p["space_owners"]), idx_after_p
            # Cold profile (D2 has NO local outbox.json at all) receives moved sp_a on first sync!
            assert not os.path.exists(os.path.join(pdir(d2_dir, "work"), "outbox.json"))
            assert mv_run(d2_dir, d2_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d2_dir, d2_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            d2_w_in = json.load(open(os.path.join(pdir(d2_dir, "work"), "inbox.json")))["spaces"]
            assert any(s["id"] == "sp_a" and not s.get("deleted_at_ms") for s in d2_w_in["spaces"]), d2_w_in

            # Case B: D1 move-space(sp_b) -> D2 sync primary -> D1 sync work (stale outbox) -> D1 sync primary (stale outbox) -> D2 sync work -> ZERO data loss!
            r_mvb = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_b", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_mvb.returncode == 0, r_mvb.stderr
            assert mv_run(d2_dir, d2_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d2_dir, d2_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            for who, dd in (("d1", d1_dir), ("d2", d2_dir)):
                wi = json.load(open(os.path.join(pdir(dd, "work"), "inbox.json")))["spaces"]
                pi = json.load(open(os.path.join(pdir(dd, "default"), "inbox.json")))["spaces"]
                assert any(s["id"] == "sp_b" and not s.get("deleted_at_ms") for s in wi["spaces"]), (who, wi)
                assert any(c["id"] == "fld_b" and not c.get("deleted_at_ms") for c in wi["folders"]), (who, wi)
                assert any(s["id"] == "sp_b" and s.get("deleted_at_ms") for s in pi["spaces"]), (who, pi)

            # Last live space in primary (sp_keep) must be rejected!
            r_last = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_keep", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_last.returncode != 0 and "last live space" in r_last.stderr.lower(), r_last.stderr

            # Reverse move back (sp_a: p_work -> primary) converges cleanly!
            r_rev = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_a", "--from-bucket", "p_work", "--to-bucket", "primary"])
            assert r_rev.returncode == 0, r_rev.stderr
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(d1_dir, d1_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            d1_p_rev = json.load(open(os.path.join(pdir(d1_dir, "default"), "inbox.json")))["spaces"]
            d1_w_rev = json.load(open(os.path.join(pdir(d1_dir, "work"), "inbox.json")))["spaces"]
            assert any(s["id"] == "sp_a" and not s.get("deleted_at_ms") for s in d1_p_rev["spaces"]), d1_p_rev
            assert any(s["id"] == "sp_a" and s.get("deleted_at_ms") for s in d1_w_rev["spaces"]), d1_w_rev

            # Step 2 crash resume (target + owner landed, source still live) -> resumes ONLY Step 3 (1 write), repeat -> 0 writes!
            res_ts = mv_ts + 50000
            with state.lock:
                mv_files = state.account_files(mv_email)
                p_rec = next(f for f in mv_files.values() if f["name"] == f"v1/devices/{d1_id}/spaces.json")
                w_rec = next(f for f in mv_files.values() if f["name"] == f"v1/devices/{d1_id}/profiles/p_work/spaces.json")
                i_rec = next(f for f in mv_files.values() if f["name"] == f"v1/devices/{d1_id}/index.json")
                pd = json.loads(p_rec["content"].decode("utf-8"))
                pd["spaces"].append({"id": "sp_res", "name": "ResumeMe", "updated_at_ms": res_ts - 10})
                p_rec["content"] = json.dumps(pd).encode("utf-8"); p_rec["version"] = str(int(p_rec["version"]) + 1)
                wd = json.loads(w_rec["content"].decode("utf-8"))
                wd["spaces"].append({"id": "sp_res", "name": "ResumeMe", "updated_at_ms": res_ts})
                w_rec["content"] = json.dumps(wd).encode("utf-8"); w_rec["version"] = str(int(w_rec["version"]) + 1)
                id_doc = json.loads(i_rec["content"].decode("utf-8"))
                id_doc["space_owners"].append({"id": "sp_res", "profile_id": "p_work", "updated_at_ms": res_ts})
                i_rec["content"] = json.dumps(id_doc).encode("utf-8"); i_rec["version"] = str(int(i_rec["version"]) + 1)
            r_res1 = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_res", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_res1.returncode == 0, r_res1.stderr
            res1_j = json.loads(r_res1.stdout)
            assert res1_j["resumed_step3"] is True and res1_j["steps_written"] == 1, res1_j
            r_res2 = mv_run(d1_dir, d1_kr, "move-space", ["--space-id", "sp_res", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_res2.returncode == 0, r_res2.stderr
            res2_j = json.loads(r_res2.stdout)
            assert res2_j["already_converged"] is True and res2_j["steps_written"] == 0, res2_j
            print("[PASS] 16. Cross-bucket move-space real Drive E2E (Case A, Case B zero-loss, last-space guard, Step 2 crash resume & idempotency)")

            # 17) Part 2B-3 hardening (P2-A write-ahead & corrupt fail-closed, P2-B exact move_ts & full-path clear,
            #     P2-C source-bucket tombstone-only ack) + #1735 --login-hint & account-switch gate (Cancel 0-write,
            #     Confirm combine without same-name secondary profile auto-merge).
            h_email_a = "p2b3-a@example.com"
            h_email_b = "p2b3-b@example.com"
            with state.lock:
                state.about_email = h_email_a
            h_dir = os.path.join(tmp, "p2b3_h")
            h_kr = os.path.join(tmp, "p2b3_h.kr")
            assert do_inst_login(h_dir, h_kr, profile="default", confirm=False)[0] == 0
            h_id = json.load(open(os.path.join(h_dir, "sync", "install_state.json")))["device_id"]
            os.makedirs(pdir(h_dir, "work"), exist_ok=True)
            h_ts = int(time.time() * 1000) - 90000
            h_idx = {
                "schema_version": 1, "primary_profile_id": "p_main", "updated_at_ms": h_ts,
                "profiles": [
                    {"id": "p_main", "name": "Main", "order": 0, "updated_at_ms": h_ts},
                    {"id": "p_work", "name": "Work", "order": 1, "updated_at_ms": h_ts},
                ],
                "space_owners": [],
            }
            state.add_file(f"v1/devices/{h_id}/index.json", json.dumps(h_idx).encode("utf-8"), email=h_email_a)
            h_prim_ob = {
                "account_email": h_email_a,
                "meta": {"schema_version": 1, "device_name": "H1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": h_ts},
                "spaces": {
                    "updated_at_ms": h_ts,
                    "spaces": [
                        {"id": "sp_h_keep", "name": "Keep", "updated_at_ms": h_ts},
                        {"id": "sp_p2a", "name": "P2A", "updated_at_ms": h_ts},
                        {"id": "sp_p2c", "name": "P2C", "updated_at_ms": h_ts},
                    ],
                    "favorites": [{"id": "fav_p2a", "space_id": "sp_p2a", "title": "FP2A", "url": "https://fav.example", "updated_at_ms": h_ts}],
                    "folders": [{"id": "fld_p2a", "space_id": "sp_p2a", "title": "LP2A", "url": "https://fld.example", "updated_at_ms": h_ts}],
                    "pinnedTabs": [{"id": "pt_p2a", "space_id": "sp_p2a", "title": "PP2A", "url": "https://pt.example", "updated_at_ms": h_ts}],
                    "archivedTabs": [{"id": "at_p2a", "space_id": "sp_p2a", "title": "AP2A", "url": "https://at.example", "updated_at_ms": h_ts}],
                    "boosts": [],
                },
            }
            h_work_ob = {
                "account_email": h_email_a,
                "meta": {"schema_version": 1, "device_name": "H1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": h_ts},
                "spaces": {
                    "updated_at_ms": h_ts,
                    "spaces": [{"id": "sp_h_w0", "name": "Work0", "updated_at_ms": h_ts}],
                    "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": [],
                },
            }
            json.dump(h_prim_ob, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            json.dump(h_work_ob, open(os.path.join(pdir(h_dir, "work"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0

            pm_path = os.path.join(h_dir, "sync", "pending_moves.json")
            # (17a) P2-A: unwritable pending_moves.json aborts move-space with 0 Drive writes
            os.makedirs(pm_path, exist_ok=True)
            with state.lock:
                state.drive_requests.clear()
            r_p2a_unw = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2a", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_p2a_unw.returncode != 0, "unwritable pending_moves.json must abort move-space"
            with state.lock:
                p2a_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
            assert len(p2a_muts) == 0, f"unwritable pending_moves.json must make 0 Drive writes: {p2a_muts}"
            os.rmdir(pm_path)

            # (17b) P2-A: corrupt pending_moves.json fails closed on sync with 0 Drive writes
            open(pm_path, "w").write("{corrupt")
            with state.lock:
                state.drive_requests.clear()
            r_p2a_corrupt = mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"])
            assert r_p2a_corrupt.returncode != 0, "corrupt pending_moves.json must fail closed"
            with state.lock:
                p2a_cmuts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
            assert len(p2a_cmuts) == 0, f"corrupt pending_moves.json must make 0 Drive writes: {p2a_cmuts}"
            os.remove(pm_path)

            # (17c) P2-B: Step 2 crash + bumped source doc updated_at_ms -> Step 3 resume records exact move_ts, NOT doc.updated_at_ms
            step2_ts = h_ts + 20000
            with state.lock:
                hf = state.account_files(h_email_a)
                hp_rec = next(f for f in hf.values() if f["name"] == f"v1/devices/{h_id}/spaces.json")
                hw_rec = next(f for f in hf.values() if f["name"] == f"v1/devices/{h_id}/profiles/p_work/spaces.json")
                hi_rec = next(f for f in hf.values() if f["name"] == f"v1/devices/{h_id}/index.json")
                hpd = json.loads(hp_rec["content"].decode("utf-8"))
                hpd["updated_at_ms"] = step2_ts + 5000
                hpd["spaces"].append({"id": "sp_p2b", "name": "P2B", "updated_at_ms": step2_ts - 10})
                hp_rec["content"] = json.dumps(hpd).encode("utf-8"); hp_rec["version"] = str(int(hp_rec["version"]) + 1)
                hwd = json.loads(hw_rec["content"].decode("utf-8"))
                hwd["spaces"].append({"id": "sp_p2b", "name": "P2B", "updated_at_ms": step2_ts})
                hw_rec["content"] = json.dumps(hwd).encode("utf-8"); hw_rec["version"] = str(int(hw_rec["version"]) + 1)
                hid = json.loads(hi_rec["content"].decode("utf-8"))
                hid["space_owners"].append({"id": "sp_p2b", "profile_id": "p_work", "updated_at_ms": step2_ts})
                hi_rec["content"] = json.dumps(hid).encode("utf-8"); hi_rec["version"] = str(int(hi_rec["version"]) + 1)
            r_p2b_res = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2b", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_p2b_res.returncode == 0, r_p2b_res.stderr
            p2b_out = json.loads(r_p2b_res.stdout)
            assert p2b_out["resumed_step3"] is True and p2b_out["owner_updated_at_ms"] == step2_ts, p2b_out
            pm_after_res = json.load(open(pm_path))
            assert pm_after_res["|sp_p2b"] == step2_ts, pm_after_res
            # Local primary outbox now has tombstone at step2_ts -> sync clears sp_p2b from pending_moves.json!
            h_prim_ob_ack = json.loads(json.dumps(h_prim_ob))
            h_prim_ob_ack["spaces"]["spaces"].append({"id": "sp_p2b", "updated_at_ms": step2_ts, "deleted_at_ms": step2_ts})
            h_prim_ob_ack["spaces"]["updated_at_ms"] = step2_ts
            json.dump(h_prim_ob_ack, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            pm_after_ack = json.load(open(pm_path)) if os.path.exists(pm_path) else {}
            assert "|sp_p2b" not in pm_after_ack, pm_after_ack

            # (17d) P2-C: source-bucket pending move must NEVER ack on a race-window LIVE entry, only on tombstone
            r_p2c = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2c", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_p2c.returncode == 0, r_p2c.stderr
            p2c_ts = json.loads(r_p2c.stdout)["owner_updated_at_ms"]
            h_prim_race = json.loads(json.dumps(h_prim_ob_ack))
            for s in h_prim_race["spaces"]["spaces"]:
                if s["id"] == "sp_p2c":
                    s["updated_at_ms"] = p2c_ts + 100
                    s["name"] = "RaceLiveEdit"
            h_prim_race["spaces"]["updated_at_ms"] = p2c_ts + 100
            json.dump(h_prim_race, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            pm_after_race = json.load(open(pm_path))
            assert pm_after_race.get("|sp_p2c") == p2c_ts, f"live entry must NOT ack source pending move: {pm_after_race}"
            with state.lock:
                hp_after_race = json.loads(next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/spaces.json")["content"].decode("utf-8"))
            sp_p2c_cloud = next(s for s in hp_after_race["spaces"] if s["id"] == "sp_p2c")
            assert sp_p2c_cloud.get("deleted_at_ms", 0) > 0, f"cloud source tombstone must survive race live outbox: {sp_p2c_cloud}"
            # Now write a tombstone for sp_p2c at p2c_ts + 200 -> sync cleanly acks and removes from pending_moves!
            for s in h_prim_race["spaces"]["spaces"]:
                if s["id"] == "sp_p2c":
                    s["updated_at_ms"] = p2c_ts + 200
                    s["deleted_at_ms"] = p2c_ts + 200
            h_prim_race["spaces"]["updated_at_ms"] = p2c_ts + 200
            json.dump(h_prim_race, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            pm_after_tomb = json.load(open(pm_path)) if os.path.exists(pm_path) else {}
            assert "|sp_p2c" not in pm_after_tomb, pm_after_tomb

            # (17g) R4 P1-1: loc.is_none() must NOT ack; 4 child types + legacy no-space_id tombstone survive omit + stale replay;
            #       same-ID x0 across all 4 child types on unmoved sp_h_keep (T+50) survives stale pre-move outbox replay (which had sp_p2a/x0)!
            # Seed sp_p2a with same-ID x0 in all 4 child types before moving sp_p2a
            h_prim_with_x0 = json.loads(json.dumps(h_prim_ob))
            for ck in ("favorites", "folders", "pinnedTabs", "archivedTabs"):
                h_prim_with_x0["spaces"][ck].append({"id": "x0", "space_id": "sp_p2a", "title": f"OldA_{ck}", "url": "https://a.example", "updated_at_ms": h_ts + 5})
            h_prim_with_x0["spaces"]["updated_at_ms"] = h_ts + 5
            json.dump(h_prim_with_x0, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            r_p11 = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2a", "--from-bucket", "primary", "--to-bucket", "p_work"])
            assert r_p11.returncode == 0, r_p11.stderr
            p11_ts = json.loads(r_p11.stdout)["owner_updated_at_ms"]
            # Inject a legacy remote child tombstone without space_id to test backwards compatibility
            with state.lock:
                hp_leg_rec = next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/spaces.json")
                hp_leg_d = json.loads(hp_leg_rec["content"].decode("utf-8"))
                hp_leg_d["favorites"].append({"id": "fav_legacy_nosid", "updated_at_ms": p11_ts, "deleted_at_ms": p11_ts})
                hp_leg_rec["content"] = json.dumps(hp_leg_d).encode("utf-8"); hp_leg_rec["version"] = str(int(hp_leg_rec["version"]) + 1)
            # First sync: outbox temporarily omits sp_p2a, writes same-ID x0 (T+50) on unmoved sp_h_keep across all 4 child types
            h_prim_omit = json.loads(json.dumps(h_prim_race))
            h_prim_omit["spaces"]["spaces"] = [s for s in h_prim_omit["spaces"]["spaces"] if s["id"] != "sp_p2a"]
            for ck in ("favorites", "folders", "pinnedTabs", "archivedTabs"):
                h_prim_omit["spaces"][ck] = [{"id": "x0", "space_id": "sp_h_keep", "title": f"KeepB_{ck}", "url": "https://b.example", "updated_at_ms": p11_ts + 50}]
            h_prim_omit["spaces"]["updated_at_ms"] = p11_ts + 50
            json.dump(h_prim_omit, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            pm_after_omit = json.load(open(pm_path))
            assert pm_after_omit.get("|sp_p2a") == p11_ts, f"loc.is_none() must NOT prematurely ack |sp_p2a: {pm_after_omit}"
            # Next sync: replay pre-move stale outbox containing live sp_p2a + 4 live children + old sp_p2a/x0 ->
            # sp_p2a & its 4 children stay tombstoned, AND unmoved sp_h_keep/x0 (T+50) survives in BOTH cloud & inbox!
            json.dump(h_prim_with_x0, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                hp_after_replay = json.loads(next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/spaces.json")["content"].decode("utf-8"))
            hp_inbox_replay = json.load(open(os.path.join(pdir(h_dir, "default"), "inbox.json")))["spaces"]
            sp_p11_cloud = next(s for s in hp_after_replay["spaces"] if s["id"] == "sp_p2a")
            assert sp_p11_cloud.get("deleted_at_ms", 0) >= p11_ts, f"stale outbox replay must NOT resurrect sp_p2a: {sp_p11_cloud}"
            for ck, cid in (("favorites", "fav_p2a"), ("folders", "fld_p2a"), ("pinnedTabs", "pt_p2a"), ("archivedTabs", "at_p2a")):
                ce = next((x for x in hp_after_replay[ck] if x["id"] == cid), None)
                assert ce is not None and ce.get("deleted_at_ms", 0) >= p11_ts, f"child {ck}/{cid} resurrected on replay: {ce}"
                for label, doc in (("cloud", hp_after_replay), ("inbox", hp_inbox_replay)):
                    x0_e = next((x for x in doc[ck] if x["id"] == "x0"), None)
                    assert x0_e is not None and not x0_e.get("deleted_at_ms") and x0_e.get("space_id") == "sp_h_keep" and x0_e.get("updated_at_ms") == p11_ts + 50, (
                        f"{label} {ck}/x0 must keep unmoved sp_h_keep entry (T+50), got: {x0_e}"
                    )
            assert any(x["id"] == "fav_legacy_nosid" and x.get("deleted_at_ms", 0) >= p11_ts for x in hp_after_replay["favorites"]), "legacy no-space_id tombstone must be preserved"

            # (17h) R4 P1-2: reverse move work->primary failing at Step 1 (HTTP 403) MUST NOT flip primary to LIVE or ack;
            #       target bucket child restore (T+20 del -> T+40 live) stays LIVE and acks;
            #       explicit retry of reverse move succeeds cleanly; non-int/object/duplicate pending_moves fail closed (0 Drive writes).
            with state.lock:
                state.force_patch_500_name = f"v1/devices/{h_id}/spaces.json"
            r_rev_403 = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2a", "--from-bucket", "p_work", "--to-bucket", "primary"])
            with state.lock:
                state.force_patch_500_name = None
            assert r_rev_403.returncode != 0, "reverse move with forced Step 1 403 must fail"
            # Primary writes a live edit at T+1000 and syncs -> cloud primary MUST stay tombstoned & pending_moves entry MUST stay!
            h_prim_rev_live = json.loads(json.dumps(h_prim_race))
            for s in h_prim_rev_live["spaces"]["spaces"]:
                if s["id"] == "sp_p2a":
                    s["updated_at_ms"] = p11_ts + 1000
                    s["name"] = "Reverse403LiveEdit"
            h_prim_rev_live["spaces"]["updated_at_ms"] = p11_ts + 1000
            json.dump(h_prim_rev_live, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            pm_after_rev403 = json.load(open(pm_path))
            assert "|sp_p2a" in pm_after_rev403, f"failed reverse move must NOT ack primary pending entry: {pm_after_rev403}"
            with state.lock:
                hp_after_rev403 = json.loads(next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/spaces.json")["content"].decode("utf-8"))
            assert next(s for s in hp_after_rev403["spaces"] if s["id"] == "sp_p2a").get("deleted_at_ms", 0) > 0, "failed reverse move must NOT flip primary cloud tombstone to live"
            # Target bucket (p_work): remote fav_p2a deleted at T+20, local restores fav_p2a LIVE at T+40 -> stays LIVE and acks p_work!
            with state.lock:
                hw_leg_rec = next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/profiles/p_work/spaces.json")
                hw_leg_d = json.loads(hw_leg_rec["content"].decode("utf-8"))
                hw_leg_d["favorites"] = [x for x in hw_leg_d["favorites"] if x["id"] != "fav_p2a"] + [{"id": "fav_p2a", "space_id": "sp_p2a", "updated_at_ms": p11_ts + 20, "deleted_at_ms": p11_ts + 20}]
                hw_leg_rec["content"] = json.dumps(hw_leg_d).encode("utf-8"); hw_leg_rec["version"] = str(int(hw_leg_rec["version"]) + 1)
            pm_work_ts = pm_after_rev403["profiles/p_work/|sp_p2a"]
            h_work_restore = json.loads(json.dumps(h_work_ob))
            h_work_restore["spaces"]["spaces"].append({"id": "sp_p2a", "name": "P2A", "updated_at_ms": pm_work_ts + 40})
            h_work_restore["spaces"]["favorites"] = [{"id": "fav_p2a", "space_id": "sp_p2a", "title": "RestoredFav", "url": "https://fav.example", "updated_at_ms": pm_work_ts + 40}]
            h_work_restore["spaces"]["updated_at_ms"] = pm_work_ts + 40
            json.dump(h_work_restore, open(os.path.join(pdir(h_dir, "work"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                hw_after_restore = json.loads(next(f for f in state.account_files(h_email_a).values() if f["name"] == f"v1/devices/{h_id}/profiles/p_work/spaces.json")["content"].decode("utf-8"))
            fav_restored = next((x for x in hw_after_restore["favorites"] if x["id"] == "fav_p2a"), None)
            assert fav_restored is not None and not fav_restored.get("deleted_at_ms"), f"target bucket must NOT swallow restored favorite: {fav_restored}"
            pm_after_target_ack = json.load(open(pm_path)) if os.path.exists(pm_path) else {}
            assert "profiles/p_work/|sp_p2a" not in pm_after_target_ack, f"target entry must ack cleanly: {pm_after_target_ack}"
            # Explicit retry of reverse move work->primary now succeeds cleanly!
            r_rev_ok = mv_run(h_dir, h_kr, "move-space", ["--space-id", "sp_p2a", "--from-bucket", "p_work", "--to-bucket", "primary"])
            assert r_rev_ok.returncode == 0, r_rev_ok.stderr

            # (17j) R5 cross-device round-trip move regression (BOTH directions: primary->work->primary & work->primary->work):
            #       D1 moves space out (unacked in D1 pending_moves.json) -> D2 syncs both buckets & moves it back (3 steps) ->
            #       D1 syncs to get live space, edits name + 4 child types at T3, syncs ->
            #       D1 cloud & D1/D2 inbox immediately show T3 name + 4/4 children AND D1 pending_moves.json acks cleanly!
            h2_dir = os.path.join(tmp, "p2b3_h2")
            h2_kr = os.path.join(tmp, "p2b3_h2.kr")
            assert do_inst_login(h2_dir, h2_kr, profile="default", confirm=False)[0] == 0
            os.makedirs(pdir(h2_dir, "work"), exist_ok=True)
            assert mv_run(h2_dir, h2_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(h2_dir, h2_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            for rt_tag, src_prof, src_bkt, dst_bkt, src_pm_pfx, src_cloud_rel, rt_sp in (
                ("p2w2p", "default", "primary", "p_work", "|", f"v1/devices/{h_id}/spaces.json", "sp_p2a"),
                ("w2p2w", "work", "p_work", "primary", "profiles/p_work/|", f"v1/devices/{h_id}/profiles/p_work/spaces.json", "sp_rt_w"),
            ):
                if rt_sp == "sp_rt_w":
                    # Seed sp_rt_w + 4 child types in p_work on D1 (alongside sp_h_w0 so p_work has >=2 live spaces)
                    rt_seed_ts = int(time.time() * 1000) + 2000
                    w_seed = json.loads(json.dumps(h_work_ob))
                    w_seed["spaces"]["spaces"].append({"id": rt_sp, "name": "RtWork", "updated_at_ms": rt_seed_ts})
                    for ck, cid in (("favorites", "rt_fav"), ("folders", "rt_fld"), ("pinnedTabs", "rt_pt"), ("archivedTabs", "rt_at")):
                        w_seed["spaces"][ck] = [{"id": cid, "space_id": rt_sp, "title": f"Init_{ck}", "url": "https://rt.example", "updated_at_ms": rt_seed_ts}]
                    w_seed["spaces"]["updated_at_ms"] = rt_seed_ts
                    json.dump(w_seed, open(os.path.join(pdir(h_dir, "work"), "outbox.json"), "w"))
                    assert mv_run(h_dir, h_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
                # D1 moves rt_sp out (leaving D1 pending_moves unacked)
                r_d1_out = mv_run(h_dir, h_kr, "move-space", ["--space-id", rt_sp, "--from-bucket", src_bkt, "--to-bucket", dst_bkt])
                assert r_d1_out.returncode == 0, f"{rt_tag} D1 move out failed: {r_d1_out.stderr}"
                t1_out = json.loads(r_d1_out.stdout)["owner_updated_at_ms"]
                assert json.load(open(pm_path)).get(f"{src_pm_pfx}{rt_sp}") == t1_out
                # D2 syncs both buckets and moves rt_sp back to src_bkt (3 steps succeed)
                assert mv_run(h2_dir, h2_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
                assert mv_run(h2_dir, h2_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
                r_d2_back = mv_run(h2_dir, h2_kr, "move-space", ["--space-id", rt_sp, "--from-bucket", dst_bkt, "--to-bucket", src_bkt])
                assert r_d2_back.returncode == 0, f"{rt_tag} D2 move back failed: {r_d2_back.stderr}"
                t2_back = json.loads(r_d2_back.stdout)["owner_updated_at_ms"]
                assert t2_back > t1_out
                # D1 syncs src_bkt to receive live rt_sp, then edits name + all 4 child types at T3 > T2 and syncs
                assert mv_run(h_dir, h_kr, "sync", ["--profile", src_prof, "--bucket", src_bkt, "--enabled-scopes", "spaces"]).returncode == 0
                t3_edit = max(int(time.time() * 1000), t2_back) + 500
                d1_in_sp = json.load(open(os.path.join(pdir(h_dir, src_prof), "inbox.json")))["spaces"]
                assert any(s["id"] == rt_sp and not s.get("deleted_at_ms") for s in d1_in_sp["spaces"]), f"{rt_tag} D1 inbox missing returned {rt_sp}"
                d1_edit_ob = {
                    "account_email": h_email_a,
                    "meta": {"schema_version": 1, "device_name": "H1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": t3_edit},
                    "spaces": {
                        "updated_at_ms": t3_edit,
                        "spaces": [
                            {"id": rt_sp, "name": f"Edited_{rt_tag}", "updated_at_ms": t3_edit} if s["id"] == rt_sp else s
                            for s in d1_in_sp["spaces"]
                        ],
                        "favorites": [{"id": f"c_fav_{rt_tag}", "space_id": rt_sp, "title": f"Fav_{rt_tag}", "url": "https://t3.example", "updated_at_ms": t3_edit}],
                        "folders": [{"id": f"c_fld_{rt_tag}", "space_id": rt_sp, "title": f"Fld_{rt_tag}", "url": "https://t3.example", "updated_at_ms": t3_edit}],
                        "pinnedTabs": [{"id": f"c_pt_{rt_tag}", "space_id": rt_sp, "title": f"Pt_{rt_tag}", "url": "https://t3.example", "updated_at_ms": t3_edit}],
                        "archivedTabs": [{"id": f"c_at_{rt_tag}", "space_id": rt_sp, "title": f"At_{rt_tag}", "url": "https://t3.example", "updated_at_ms": t3_edit}],
                        "boosts": [],
                    },
                }
                json.dump(d1_edit_ob, open(os.path.join(pdir(h_dir, src_prof), "outbox.json"), "w"))
                assert mv_run(h_dir, h_kr, "sync", ["--profile", src_prof, "--bucket", src_bkt, "--enabled-scopes", "spaces"]).returncode == 0
                assert mv_run(h2_dir, h2_kr, "sync", ["--profile", src_prof, "--bucket", src_bkt, "--enabled-scopes", "spaces"]).returncode == 0
                with state.lock:
                    d1_cloud_rt = json.loads(next(f for f in state.account_files(h_email_a).values() if f["name"] == src_cloud_rel)["content"].decode("utf-8"))
                d1_in_rt = json.load(open(os.path.join(pdir(h_dir, src_prof), "inbox.json")))["spaces"]
                d2_in_rt = json.load(open(os.path.join(pdir(h2_dir, src_prof), "inbox.json")))["spaces"]
                for lbl, doc in (("D1_cloud", d1_cloud_rt), ("D1_inbox", d1_in_rt), ("D2_inbox", d2_in_rt)):
                    sp_e = next((s for s in doc["spaces"] if s["id"] == rt_sp), None)
                    assert sp_e is not None and not sp_e.get("deleted_at_ms") and sp_e.get("name") == f"Edited_{rt_tag}", f"{rt_tag} {lbl} space mismatch: {sp_e}"
                    for ck, cid in (("favorites", f"c_fav_{rt_tag}"), ("folders", f"c_fld_{rt_tag}"), ("pinnedTabs", f"c_pt_{rt_tag}"), ("archivedTabs", f"c_at_{rt_tag}")):
                        ce = next((x for x in doc[ck] if x["id"] == cid), None)
                        assert ce is not None and not ce.get("deleted_at_ms") and ce.get("updated_at_ms") == t3_edit, f"{rt_tag} {lbl} {ck}/{cid} missing: {ce}"
                pm_after_rt = json.load(open(pm_path)) if os.path.exists(pm_path) else {}
                assert f"{src_pm_pfx}{rt_sp}" not in pm_after_rt, f"{rt_tag} D1 pending_moves must ack after round-trip edit: {pm_after_rt}"
            for bad_label, bad_raw in (
                ("object entry", json.dumps({"|sp_p2a": {"ts": p11_ts, "tombstone": True}})),
                ("non-positive int", json.dumps({"|sp_p2a": 0})),
                ("duplicate key", f'{{"|sp_p2a":{p11_ts},"|sp_p2a":{p11_ts + 1}}}'),
            ):
                open(pm_path, "w").write(bad_raw)
                with state.lock:
                    state.drive_requests.clear()
                r_bad_pm = mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"])
                assert r_bad_pm.returncode != 0, f"{bad_label} must fail closed"
                with state.lock:
                    bad_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
                assert len(bad_muts) == 0, f"{bad_label} must make 0 Drive writes: {bad_muts}"

            # (17i) R2/R3 P1-3: corrupt pending_moves.json fails closed with 0 Drive writes/deletes across ALL paths:
            #       (a) meta-only outbox + duplicate remote meta.json -> 0 DELETE / 0 PATCH;
            #       (b) missing outbox.json + --open-tabs --enabled-scopes spaces,tabs -> 0 PATCH / 0 DELETE.
            open(pm_path, "w").write("{corrupt")
            dup_meta_fid = state.add_file(
                f"v1/devices/{h_id}/meta.json",
                json.dumps({"schema_version": 1, "device_id": h_id, "device_name": "OldDup", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": h_ts - 1000}).encode("utf-8"),
                modified_time="2020-01-01T00:00:00.000Z", email=h_email_a,
            )
            json.dump({
                "account_email": h_email_a,
                "meta": {"schema_version": 1, "device_name": "H1-MetaChanged", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": p11_ts + 999},
            }, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            with state.lock:
                state.drive_requests.clear()
            r_p13a = mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"])
            assert r_p13a.returncode != 0, "corrupt pending_moves.json with meta-only outbox + dup meta must fail closed"
            with state.lock:
                p13a_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
            assert len(p13a_muts) == 0, f"corrupt pending_moves.json must make 0 Drive writes/deletes: {p13a_muts}"
            os.remove(os.path.join(pdir(h_dir, "default"), "outbox.json"))
            with state.lock:
                state.drive_requests.clear()
            r_p13b = mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--open-tabs", "--enabled-scopes", "spaces,tabs"])
            assert r_p13b.returncode != 0, "corrupt pending_moves.json with missing outbox + --open-tabs must fail closed"
            with state.lock:
                p13b_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
                state.account_files(h_email_a).pop(dup_meta_fid, None)
            assert len(p13b_muts) == 0, f"corrupt pending_moves.json with missing outbox must make 0 Drive writes/deletes: {p13b_muts}"
            json.dump({"profiles/p_work/|sp_p2a": p11_ts}, open(pm_path, "w"))

            # (17e) P2-B: logout & delete-remote clear pending_moves.json + #1735 --login-hint in AUTH_URL & error flag name
            r_bad_hint = mv_run(h_dir, h_kr, "login", ["--no-browser", "--profile", "default", "--login-hint", "bad-email"])
            assert r_bad_hint.returncode != 0 and "invalid --login-hint" in r_bad_hint.stderr, r_bad_hint.stderr
            assert os.path.exists(pm_path), "p_work pending move for sp_p2c should still exist before logout"
            assert mv_run(h_dir, h_kr, "logout", ["--profile", "default"]).returncode == 0
            assert not os.path.exists(pm_path), "logout must clear pending_moves.json"
            # Verify --login-hint reaches AUTH_URL
            p_hint = subprocess.Popen([
                bin_path, "login", "--no-browser", "--data-dir", h_dir, "--install-dir", h_dir,
                "--profile", "default", "--keyring-file", h_kr, "--login-hint", h_email_a,
                "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
            ], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=inst_env)
            hint_line = p_hint.stdout.readline().strip()
            assert hint_line.startswith("AUTH_URL=") and "login_hint=p2b3-a%40example.com" in hint_line, hint_line
            qs_h = urllib.parse.parse_qs(urllib.parse.urlparse(hint_line[len("AUTH_URL="):]).query)
            with urllib.request.urlopen(f"{qs_h['redirect_uri'][0]}?code=hint_code&state={qs_h['state'][0]}", timeout=10) as resp_h:
                assert resp_h.status == 200
            _, err_h = p_hint.communicate(timeout=15)
            assert p_hint.returncode == 0, err_h
            # Verify delete-remote --confirm clears pending_moves.json
            json.dump({"|sp_tmp": 1}, open(pm_path, "w"))
            assert mv_run(h_dir, h_kr, "delete-remote", ["--profile", "default", "--confirm"]).returncode == 0
            assert not os.path.exists(pm_path), "delete-remote must clear pending_moves.json"

            # (17f) #1735 account-switch gate: A -> B without --confirm pauses both profiles (Cancel = 0 Drive writes),
            #       then --confirm clears pending_moves and merges cleanly without auto-merging same-name secondary profile!
            assert do_inst_login(h_dir, h_kr, profile="default", confirm=False)[0] == 0
            json.dump({"|sp_sw_clear": 1}, open(pm_path, "w"))
            # Pre-seed remote B with a secondary profile ALSO named "Work" (different id: p_b_work)
            state.add_file(f"v1/devices/remote_b_dev/index.json", json.dumps({
                "schema_version": 1, "primary_profile_id": "p_b_main", "updated_at_ms": h_ts,
                "profiles": [
                    {"id": "p_b_main", "name": "Main", "order": 0, "updated_at_ms": h_ts},
                    {"id": "p_b_work", "name": "Work", "order": 1, "updated_at_ms": h_ts},
                ],
                "space_owners": [],
            }).encode("utf-8"), email=h_email_b)
            state.add_file(f"v1/devices/remote_b_dev/profiles/p_b_work/spaces.json", json.dumps({
                "updated_at_ms": h_ts,
                "spaces": [{"id": "sp_b_remote_work", "name": "RemoteBWork", "updated_at_ms": h_ts}],
                "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": [],
            }).encode("utf-8"), email=h_email_b)
            with state.lock:
                state.about_email = h_email_b
            rc_sw0, out_sw0, err_sw0 = do_inst_login(h_dir, h_kr, profile="default", confirm=False)
            assert rc_sw0 == 0, err_sw0
            assert json.loads(out_sw0)["state"] == "paused_reauth", out_sw0
            # Cancel path: unconfirmed sync on default/work MUST fail with 0 Drive writes to B
            with state.lock:
                state.drive_requests.clear()
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode != 0
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode != 0
            with state.lock:
                b_cancel_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "DELETE")]
            assert len(b_cancel_muts) == 0, f"unconfirmed account switch must make 0 Drive writes: {b_cancel_muts}"
            # Confirm path: login --confirm clears pending_moves.json and lets B sync cleanly without colliding p_b_work
            rc_sw1, out_sw1, err_sw1 = do_inst_login(h_dir, h_kr, profile="default", confirm=True)
            assert rc_sw1 == 0, err_sw1
            assert not os.path.exists(pm_path), "account switch --confirm must clear pending_moves.json"
            rc_sw2, out_sw2, err_sw2 = do_inst_login(h_dir, h_kr, profile="work", confirm=True)
            assert rc_sw2 == 0, err_sw2
            json.dump({
                "account_email": h_email_b,
                "meta": {"schema_version": 1, "device_name": "H1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": h_ts + 30000},
                "spaces": {"updated_at_ms": h_ts + 30000, "spaces": [{"id": "sp_b_local_main", "name": "LocalBMain", "updated_at_ms": h_ts + 30000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(h_dir, "default"), "outbox.json"), "w"))
            json.dump({
                "account_email": h_email_b,
                "meta": {"schema_version": 1, "device_name": "H1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": h_ts + 30000},
                "spaces": {"updated_at_ms": h_ts + 30000, "spaces": [{"id": "sp_b_local_work", "name": "LocalBWork", "updated_at_ms": h_ts + 30000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(h_dir, "work"), "outbox.json"), "w"))
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(h_dir, h_kr, "sync", ["--profile", "work", "--bucket", "p_work", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b_files = state.account_files(h_email_b)
                b_work_local = [f["name"] for f in b_files.values() if b"sp_b_local_work" in f["content"]]
                b_work_remote = [f["name"] for f in b_files.values() if b"sp_b_remote_work" in f["content"]]
            assert any("/profiles/p_work/" in n for n in b_work_local), b_work_local
            assert any("/profiles/p_b_work/" in n for n in b_work_remote) and not any("/profiles/p_work/" in n for n in b_work_remote), b_work_remote
            print("[PASS] 17. Part 2B-3 hardening (P2-A/P2-B/P2-C) + #1735 --login-hint & account-switch gate")

            # 18. Wave E Part 2C-1a: staged account switch (stage -> probe -> cancel/confirm)
            #     + foreign profile combine (probe-profile -> confirm-profile-combine) + fail-closed
            s_dir = os.path.join(tmp, "part2c1a_staged")
            s_kr = os.path.join(tmp, "part2c1a_staged.kr.json")
            os.makedirs(s_dir, exist_ok=True)
            s_email_a = "p2c1a-a@example.com"
            s_email_b = "p2c1a-b@example.com"
            s_ts = int(time.time() * 1000)

            def s_run(subcmd, extra=None):
                args = [
                    bin_path, subcmd, "--data-dir", s_dir, "--install-dir", s_dir,
                    "--keyring-file", s_kr,
                    "--auth-url", f"{base_url}/oauth2/auth",
                    "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3",
                    "--upload-base", f"{base_url}/upload/drive/v3",
                ] + (extra or [])
                return run_cli(bin_path, args[1:], env=inst_env)

            def s_login(profile="default", stage_switch=False, confirm=False):
                cmd = [
                    bin_path, "login", "--no-browser", "--data-dir", s_dir, "--install-dir", s_dir,
                    "--profile", profile, "--keyring-file", s_kr,
                    "--auth-url", f"{base_url}/oauth2/auth", "--token-url", f"{base_url}/oauth2/token",
                    "--api-base", f"{base_url}/drive/v3", "--upload-base", f"{base_url}/upload/drive/v3",
                ]
                if stage_switch:
                    cmd.append("--stage-switch")
                if confirm:
                    cmd.append("--confirm")
                p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, env=inst_env)
                aline = p.stdout.readline().strip()
                assert aline.startswith("AUTH_URL="), f"expected AUTH_URL, got {aline}"
                qs_ = urllib.parse.parse_qs(urllib.parse.urlparse(aline[len("AUTH_URL="):]).query)
                with urllib.request.urlopen(f"{qs_['redirect_uri'][0]}?code=p2c1a_code&state={qs_['state'][0]}", timeout=10) as resp_:
                    assert resp_.status == 200
                out_, err_ = p.communicate(timeout=15)
                return p.returncode, out_, err_

            def s_read_json(path):
                with open(path, encoding="utf-8") as fh:
                    return json.load(fh)

            def s_write_json(path, obj):
                with open(path, "w", encoding="utf-8") as fh:
                    json.dump(obj, fh)

            def s_read_text(path):
                with open(path, encoding="utf-8") as fh:
                    return fh.read()

            def s_kr_entry_files(kdir):
                return [p_ for p_ in kr_dir_files(kdir) if not os.path.basename(p_).startswith(".")]

            def s_kr_snapshot(kdir):
                snap = {}
                for p_ in s_kr_entry_files(kdir):
                    with open(p_, "rb") as fh:
                        snap[p_] = fh.read()
                return snap

            # Scenario 1: A syncs -> login --stage-switch B -> probe-account (empty + has_data/deviceCount)
            #             -> cancel-account-switch -> 0 Drive writes, staged cleared, A's next sync succeeds.
            with state.lock:
                state.about_email = s_email_a
            rc, _, err = s_login(profile="default")
            assert rc == 0, err
            os.makedirs(pdir(s_dir, "default"), exist_ok=True)
            s_write_json(os.path.join(pdir(s_dir, "default"), "outbox.json"), {
                "account_email": s_email_a,
                "meta": {"schema_version": 1, "device_name": "S1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": s_ts},
                "spaces": {"updated_at_ms": s_ts, "spaces": [{"id": "sp_a1", "name": "SpaceA", "updated_at_ms": s_ts}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            })
            assert s_run("sync", ["--profile", "default", "--enabled-scopes", "spaces"]).returncode == 0
            # Also bind secondary profile "side" to A so Scenario 2/3 can test paused foreign profile.
            os.makedirs(pdir(s_dir, "side"), exist_ok=True)
            s_write_json(os.path.join(pdir(s_dir, "side"), "outbox.json"), {
                "account_email": s_email_a,
                "meta": {"schema_version": 1, "device_name": "S1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": s_ts},
                "spaces": {"updated_at_ms": s_ts, "spaces": [{"id": "sp_side_a", "name": "SideA", "updated_at_ms": s_ts}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            })
            assert s_run("sync", ["--profile", "side", "--enabled-scopes", "spaces"]).returncode == 0

            ist_path = os.path.join(s_dir, "sync", "install_state.json")
            ist_before = s_read_json(ist_path)
            st_before = s_read_text(os.path.join(pdir(s_dir, "default"), "status.json"))
            kr_before = s_kr_snapshot(s_kr)
            assert len(kr_before) == 1

            with state.lock:
                state.about_email = s_email_b
                state.drive_requests.clear()
                a_count_before = len(state.account_files(s_email_a))
                b_count_before = len(state.account_files(s_email_b))
            rc_st, out_st, err_st = s_login(profile="default", stage_switch=True)
            assert rc_st == 0, err_st
            st_doc_out = json.loads(out_st)
            assert st_doc_out["stagedSwitch"]["fromEmail"] == s_email_a
            assert st_doc_out["stagedSwitch"]["toEmail"] == s_email_b
            assert st_doc_out["stagedSwitch"]["expectedGeneration"] == ist_before["auth_generation"]
            # Zero-pollution assertions
            ist_staged = s_read_json(ist_path)
            assert ist_staged["auth_generation"] == ist_before["auth_generation"]
            assert ist_staged["account_email"] == s_email_a
            assert s_read_text(os.path.join(pdir(s_dir, "default"), "status.json")) == st_before
            kr_staged = s_kr_snapshot(s_kr)
            for k_, v_ in kr_before.items():
                assert kr_staged.get(k_) == v_, "active keyring slot must be untouched by --stage-switch"
            staged_files = [k_ for k_ in kr_staged.keys() if k_ not in kr_before]
            assert len(staged_files) == 1, f"expected 1 staged keyring file, got {staged_files}"

            # probe-account on empty B
            r_pa0 = s_run("probe-account", ["--profile", "default"])
            assert r_pa0.returncode == 0, r_pa0.stderr
            pa0 = json.loads(r_pa0.stdout)
            assert pa0 == {
                "probe": "empty", "fromEmail": s_email_a, "toEmail": s_email_b,
                "deviceCount": 0, "expectedGeneration": ist_before["auth_generation"],
            }, pa0

            # Seed B with two remote devices (legacy + bucketed) plus staged.target_device_id (must be excluded)
            staged_target_dev = ist_staged["staged_switch"]["target_device_id"]
            state.add_file("v1/devices/dev_b1/spaces.json", b"{}", email=s_email_b)
            state.add_file("v1/devices/dev_b1/meta.json", b"{}", email=s_email_b)
            state.add_file("v1/profiles/side/devices/dev_b2/spaces.json", b"{}", email=s_email_b)
            state.add_file(f"v1/devices/{staged_target_dev}/spaces.json", b"{}", email=s_email_b)
            r_pa1 = s_run("probe-account", ["--profile", "default"])
            assert r_pa1.returncode == 0, r_pa1.stderr
            pa1 = json.loads(r_pa1.stdout)
            assert pa1["probe"] == "has_data" and pa1["deviceCount"] == 2, pa1

            # cancel-account-switch -> 0 Drive writes, staged cleared, A's next sync succeeds
            r_can = s_run("cancel-account-switch", ["--profile", "default"])
            assert r_can.returncode == 0, r_can.stderr
            can_doc = json.loads(r_can.stdout)
            assert can_doc["cancelled"] is True and can_doc["accountEmail"] == s_email_a and can_doc["authGeneration"] == ist_before["auth_generation"], can_doc
            with state.lock:
                stage_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "PUT", "DELETE")]
                assert len(stage_muts) == 0, f"stage/probe/cancel must make 0 Drive writes: {stage_muts}"
                assert len(state.account_files(s_email_a)) == a_count_before
                assert len(state.account_files(s_email_b)) == b_count_before + 4
            assert s_kr_snapshot(s_kr) == kr_before, "cancel must remove staged keyring file and keep active untouched"
            assert "staged_switch" not in s_read_json(ist_path)
            # A's next regular sync succeeds cleanly
            with state.lock:
                state.about_email = s_email_a
            assert s_run("sync", ["--profile", "default", "--enabled-scopes", "spaces"]).returncode == 0

            # Scenario 2 + Scenario 4 fail-closed: stage B -> probe failure preserves staged_switch ->
            # fail-closed guards -> confirm-account-switch -> B active, side paused, default sync succeeds
            with state.lock:
                state.about_email = s_email_b
            rc_st2, _, err_st2 = s_login(profile="default", stage_switch=True)
            assert rc_st2 == 0, err_st2
            # Force 401 on Drive + 500 on token refresh so probe-account fails without clearing staged_switch
            with state.lock:
                state.force_401 = True
                state.force_refresh_status = 500
            r_pa_fail = s_run("probe-account", ["--profile", "default"])
            assert r_pa_fail.returncode != 0
            with state.lock:
                state.force_401 = False
                state.force_refresh_status = None
            assert "staged_switch" in s_read_json(ist_path), "failed probe-account must preserve staged_switch for retry"
            # Retry succeeds
            r_pa_retry = s_run("probe-account", ["--profile", "default"])
            assert r_pa_retry.returncode == 0, r_pa_retry.stderr
            assert json.loads(r_pa_retry.stdout)["probe"] == "has_data"

            # Fail-closed negative checks before confirm + P1-4 wrong --data-dir zero side effects
            assert s_run("confirm-account-switch", ["--profile", "default", "--from-email", s_email_a, "--expected-email", s_email_b]).returncode != 0
            assert s_run("confirm-account-switch", ["--profile", "default", "--confirm", "--from-email", "wrong@example.com", "--expected-email", s_email_b]).returncode != 0
            assert s_run("confirm-account-switch", ["--profile", "default", "--confirm", "--from-email", s_email_a, "--expected-email", "wrong@example.com"]).returncode != 0
            wrong_dd = os.path.join(tmp, "part2c1a_wrong_dd")
            os.makedirs(wrong_dd, exist_ok=True)
            ist_bound = s_read_json(ist_path)
            ist_bound["data_dir"] = os.path.realpath(s_dir)
            s_write_json(ist_path, ist_bound)
            kr_pre_wrong = s_kr_snapshot(s_kr)
            for bad_cmd in (
                ["cancel-account-switch", "--data-dir", wrong_dd, "--install-dir", s_dir, "--profile", "default", "--keyring-file", s_kr],
                ["confirm-account-switch", "--data-dir", wrong_dd, "--install-dir", s_dir, "--profile", "default", "--keyring-file", s_kr, "--confirm", "--from-email", s_email_a, "--expected-email", s_email_b],
                ["confirm-profile-combine", "--data-dir", wrong_dd, "--install-dir", s_dir, "--profile", "side", "--keyring-file", s_kr, "--confirm", "--expected-email", s_email_a],
            ):
                assert run_cli(bin_path, bad_cmd, env=inst_env).returncode != 0
            assert s_kr_snapshot(s_kr) == kr_pre_wrong, "wrong --data-dir must leave keyring untouched"
            assert "staged_switch" in s_read_json(ist_path), "wrong --data-dir must leave staged_switch intact"

            gen_pre_confirm = s_read_json(ist_path)["auth_generation"]
            r_conf = s_run("confirm-account-switch", ["--profile", "default", "--confirm", "--from-email", s_email_a, "--expected-email", s_email_b])
            assert r_conf.returncode == 0, r_conf.stderr
            conf_doc = json.loads(r_conf.stdout)
            assert conf_doc["state"] == "synced" and conf_doc["account_email"] == s_email_b, conf_doc
            ist_after = s_read_json(ist_path)
            assert ist_after["account_email"] == s_email_b
            assert ist_after["auth_generation"] == gen_pre_confirm + 1
            assert "staged_switch" not in ist_after
            assert "side" in ist_after["paused_foreign_dirs"]
            assert len(s_kr_entry_files(s_kr)) == 1, f"confirm must delete staged keyring file: {s_kr_entry_files(s_kr)}"
            # default profile's next regular sync on B succeeds
            s_write_json(os.path.join(pdir(s_dir, "default"), "outbox.json"), {
                "account_email": s_email_b,
                "meta": {"schema_version": 1, "device_name": "S1", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": s_ts + 5000},
                "spaces": {"updated_at_ms": s_ts + 5000, "spaces": [{"id": "sp_b_main", "name": "SpaceB", "updated_at_ms": s_ts + 5000}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            })
            assert s_run("sync", ["--profile", "default", "--enabled-scopes", "spaces"]).returncode == 0

            # Regression: logout B -> login --stage-switch as same account B while "side" is paused on A
            # must sign in directly without rotating device_id (no false stagedSwitch A->B, 0 staged slot, "side" stays paused on A)
            dev_id_b = ist_after["device_id"]
            assert s_run("logout", ["--profile", "default"]).returncode == 0
            ist_out_b = s_read_json(ist_path)
            assert ist_out_b.get("signed_out") is True and ist_out_b.get("account_email") == s_email_b, ist_out_b
            with state.lock:
                state.about_email = s_email_b
            rc_relogin_b, out_relogin_b, err_relogin_b = s_login(profile="default", stage_switch=True)
            assert rc_relogin_b == 0, err_relogin_b
            relogin_b_doc = json.loads(out_relogin_b)
            assert "stagedSwitch" not in relogin_b_doc, f"same-account relogin must not stage switch: {relogin_b_doc}"
            assert relogin_b_doc.get("account_email") == s_email_b, relogin_b_doc
            ist_relogin_b = s_read_json(ist_path)
            assert ist_relogin_b.get("signed_out") is not True and ist_relogin_b.get("account_email") == s_email_b, ist_relogin_b
            assert ist_relogin_b.get("device_id") == dev_id_b, f"same-account relogin must preserve device_id: {ist_relogin_b}"
            assert "staged_switch" not in ist_relogin_b, ist_relogin_b
            assert "side" in ist_relogin_b.get("paused_foreign_dirs", []), ist_relogin_b
            assert len(s_kr_entry_files(s_kr)) == 1, f"same-account relogin must leave 0 staged slot: {s_kr_entry_files(s_kr)}"

            # Scenario 3: paused foreign profile "side" -> probe-profile (false -> true) -> confirm-profile-combine -> sync succeeds
            with state.lock:
                state.drive_requests.clear()
            r_pp0 = s_run("probe-profile", ["--profile", "side", "--profile-name", "Side Project"])
            assert r_pp0.returncode == 0, r_pp0.stderr
            pp0 = json.loads(r_pp0.stdout)
            assert pp0["probe"] == "has_data" and pp0["email"] == s_email_b and pp0["profileId"] == "side" and pp0["hasMatchingProfile"] is False, pp0
            # Seed v1/profiles.json with unsupported schema_version=2 -> probe-profile must fail-closed (no fallback)
            bad_v2_fid = state.add_file("v1/profiles.json", json.dumps({
                "schema_version": 2,
                "profiles": [{"id": "p_side_v2", "name": "Side Project"}],
            }).encode("utf-8"), email=s_email_b)
            assert s_run("probe-profile", ["--profile", "side", "--profile-name", "Side Project"]).returncode != 0
            with state.lock:
                state.account_files(s_email_b).pop(bad_v2_fid, None)
            # Seed v1/profiles.json with matching "  Side  Project " and deleted:true entry
            state.add_file("v1/profiles.json", json.dumps({
                "profiles": [
                    {"id": "p_side_remote", "name": "  Side  Project "},
                    {"id": "p_del_remote", "name": "Deleted Name", "deleted_at_ms": s_ts},
                    {"id": "p_del_flag", "name": "Deleted Flag", "deleted": True},
                ]
            }).encode("utf-8"), email=s_email_b)
            r_pp1 = s_run("probe-profile", ["--profile", "side", "--profile-name", "Side Project"])
            assert r_pp1.returncode == 0, r_pp1.stderr
            pp1 = json.loads(r_pp1.stdout)
            assert pp1["probe"] == "has_data" and pp1["hasMatchingProfile"] is True, pp1
            r_pp_del = s_run("probe-profile", ["--profile", "side", "--profile-name", "Deleted Flag"])
            assert r_pp_del.returncode == 0 and json.loads(r_pp_del.stdout)["hasMatchingProfile"] is False, r_pp_del.stdout
            with state.lock:
                pp_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "PUT", "DELETE")]
            assert len(pp_muts) == 0, f"probe-profile must make 0 Drive writes: {pp_muts}"

            # Scenario 4c: interrupted pending_auth rejects probe-profile & cancel-account-switch,
            #              and crash recovery via sync cleans orphaned :staged-switch keyring slot
            with state.lock:
                state.about_email = s_email_a
            rc_cr, _, err_cr = s_login(profile="default", stage_switch=True)
            assert rc_cr == 0, err_cr
            assert len(s_kr_entry_files(s_kr)) == 2
            ist_cr = s_read_json(ist_path)
            ist_cr["pending_auth"] = {
                "target_email": s_email_b,
                "target_device_id": ist_cr["device_id"],
                "expected_generation": ist_cr["auth_generation"],
                "confirm_profile": "default",
            }
            s_write_json(ist_path, ist_cr)
            assert s_run("probe-profile", ["--profile", "side", "--profile-name", "Side Project"]).returncode != 0
            assert s_run("cancel-account-switch", ["--profile", "default"]).returncode != 0
            assert len(s_kr_entry_files(s_kr)) == 2, "rejected cancel under pending_auth must not delete staged slot"
            # Sync reconciles pending_auth and purges orphaned :staged-switch keyring slot -> 1 slot left
            with state.lock:
                state.about_email = s_email_b
            assert s_run("sync", ["--profile", "default", "--enabled-scopes", "spaces"]).returncode == 0
            assert len(s_kr_entry_files(s_kr)) == 1, f"crash recovery must purge orphaned staged slot: {s_kr_entry_files(s_kr)}"
            assert "staged_switch" not in s_read_json(ist_path) and "pending_auth" not in s_read_json(ist_path)

            # Scenario 4d: local-only `reconcile` converges residual pending_auth with zero Drive/network traffic,
            #              then subsequent regular `sync` succeeds cleanly
            ist_rec = s_read_json(ist_path)
            rec_gen_before = ist_rec["auth_generation"]
            ist_rec["pending_auth"] = {
                "target_email": s_email_b,
                "target_device_id": ist_rec["device_id"],
                "expected_generation": rec_gen_before,
                "confirm_profile": "default",
            }
            s_write_json(ist_path, ist_rec)
            with state.lock:
                drive_before_rec = len(state.drive_requests)
                token_before_rec = len(state.token_requests)
            r_rec = s_run("reconcile", ["--profile", "default"])
            assert r_rec.returncode == 0, r_rec.stderr
            rec_doc = json.loads(r_rec.stdout)
            assert rec_doc.get("reconciled") is True and rec_doc.get("committed") is True, rec_doc
            assert rec_doc.get("confirmProfile") == "default" and rec_doc.get("accountEmail") == s_email_b, rec_doc
            with state.lock:
                assert len(state.drive_requests) == drive_before_rec, "reconcile must make 0 Drive requests"
                assert len(state.token_requests) == token_before_rec, "reconcile must make 0 OAuth token requests"
            ist_after_rec = s_read_json(ist_path)
            assert "pending_auth" not in ist_after_rec, ist_after_rec
            assert ist_after_rec["auth_generation"] == rec_gen_before + 1, ist_after_rec
            assert ist_after_rec["account_email"] == s_email_b, ist_after_rec
            assert s_run("sync", ["--profile", "default", "--enabled-scopes", "spaces"]).returncode == 0
            # Mismatched --data-dir must be rejected by reconcile (check_install_data_dir_match)
            wrong_data_dir = os.path.join(s_dir, "wrong-data-dir")
            os.makedirs(wrong_data_dir, exist_ok=True)
            r_rec_bad = subprocess.run(
                [bin_path, "reconcile", "--data-dir", wrong_data_dir, "--install-dir", s_dir,
                 "--profile", "default", "--keyring-file", s_kr],
                capture_output=True, text=True, timeout=30,
            )
            assert r_rec_bad.returncode != 0, f"reconcile with mismatched --data-dir must fail: {r_rec_bad.stdout}"

            # Fail-closed on confirm-profile-combine
            assert s_run("confirm-profile-combine", ["--profile", "side", "--expected-email", s_email_b]).returncode != 0
            assert s_run("confirm-profile-combine", ["--profile", "side", "--confirm", "--expected-email", s_email_a]).returncode != 0

            # Confirm combine isolates "side", removes it from paused_foreign_dirs, and next regular sync succeeds
            r_comb = s_run("confirm-profile-combine", ["--profile", "side", "--confirm", "--expected-email", s_email_b])
            assert r_comb.returncode == 0, r_comb.stderr
            comb_doc = json.loads(r_comb.stdout)
            assert comb_doc["state"] == "synced" and comb_doc["account_email"] == s_email_b, comb_doc
            assert "side" not in s_read_json(ist_path)["paused_foreign_dirs"]
            assert s_run("sync", ["--profile", "side", "--enabled-scopes", "spaces"]).returncode == 0

            # Scenario 4b: stale generation rejection + logout clears staged_switch & staged keyring slot
            with state.lock:
                state.about_email = s_email_a
            rc_st3, _, err_st3 = s_login(profile="default", stage_switch=True)
            assert rc_st3 == 0, err_st3
            assert len(s_kr_entry_files(s_kr)) == 2
            ist_stale = s_read_json(ist_path)
            ist_stale["auth_generation"] = ist_stale["auth_generation"] + 10
            s_write_json(ist_path, ist_stale)
            assert s_run("probe-account", ["--profile", "default"]).returncode != 0
            assert s_run("confirm-account-switch", ["--profile", "default", "--confirm", "--from-email", s_email_b, "--expected-email", s_email_a]).returncode != 0
            assert s_run("logout", ["--profile", "default"]).returncode == 0
            assert "staged_switch" not in s_read_json(ist_path)
            assert len(s_kr_entry_files(s_kr)) == 0, f"logout must delete both active and staged keyring files: {s_kr_entry_files(s_kr)}"

            # Regression: corrupt secondary profile state.json must NOT block normal login (without --stage-switch)
            side_st_path = os.path.join(pdir(s_dir, "side"), "state.json")
            with open(side_st_path, "w", encoding="utf-8") as fh:
                fh.write("{corrupt-json")
            with state.lock:
                state.about_email = s_email_b
            rc_norm, _, err_norm = s_login(profile="default", stage_switch=False)
            assert rc_norm == 0, f"corrupt side/state.json must not block normal login: {err_norm}"
            print("[PASS] 18. Wave E Part 2C-1a staged switch + probe-account/profile + cancel/confirm/combine E2E")

            # 19) Issue #1872: Multi-profile sync without outbox.profile_index (real Chromium outbox shape)
            #     synthesizes baseline index.json -> steady-state 0 PUTs -> move-space Default <-> Profile 1 round-trip;
            #     single-profile mode (no --install-dir/--bucket) still writes 0 index.json.
            b19_single_email = "b19-single@example.com"
            with state.lock:
                state.about_email = b19_single_email
            sp_dir = os.path.join(tmp, "b19_single")
            sp_kr = os.path.join(tmp, "b19_single.kr")
            assert do_login(bin_path, base_url, sp_dir, sp_kr, profile="default")[0] == 0
            b19_ts = int(time.time() * 1000) - 30000
            json.dump({
                "account_email": b19_single_email,
                "meta": {"schema_version": 1, "device_name": "Single", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": b19_ts},
                "spaces": {"updated_at_ms": b19_ts, "spaces": [{"id": "sp_single", "name": "Single", "updated_at_ms": b19_ts}], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
            }, open(os.path.join(pdir(sp_dir, "default"), "outbox.json"), "w"))
            r_b19_single = run_cli(bin_path, common_sync + ["--data-dir", sp_dir, "--profile", "default", "--keyring-file", sp_kr, "--enabled-scopes", "spaces"], env=sync_env)
            assert r_b19_single.returncode == 0, r_b19_single.stderr
            with state.lock:
                single_names = [f["name"] for f in state.account_files(b19_single_email).values()]
            assert not any(n.endswith("/index.json") for n in single_names), f"single-profile mode must not write index.json: {single_names}"

            b19_email = "b19-multi@example.com"
            with state.lock:
                state.about_email = b19_email
            b19_dir = os.path.join(tmp, "b19_multi")
            b19_kr = os.path.join(tmp, "b19_multi.kr")
            assert do_inst_login(b19_dir, b19_kr, profile="default", confirm=False)[0] == 0
            b19_dev = json.load(open(os.path.join(b19_dir, "sync", "install_state.json")))["device_id"]
            os.makedirs(pdir(b19_dir, "default"), exist_ok=True)
            os.makedirs(pdir(b19_dir, "profile_1"), exist_ok=True)
            b19_def_ob = {
                "account_email": b19_email,
                "meta": {"schema_version": 1, "device_name": "ChromiumHost", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": b19_ts},
                "spaces": {
                    "updated_at_ms": b19_ts,
                    "spaces": [
                        {"id": "sp_def_keep", "name": "DefaultKeep", "updated_at_ms": b19_ts},
                        {"id": "sp_rt", "name": "RoundTrip", "updated_at_ms": b19_ts},
                    ],
                    "favorites": [{"id": "fav_rt", "space_id": "sp_rt", "title": "RTFav", "url": "https://rt.example", "updated_at_ms": b19_ts}],
                    "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": [],
                },
            }
            b19_p1_ob = {
                "account_email": b19_email,
                "meta": {"schema_version": 1, "device_name": "ChromiumHost", "platform": "macos", "app_version": "0.7.0", "updated_at_ms": b19_ts},
                "spaces": {
                    "updated_at_ms": b19_ts + 100,
                    "spaces": [{"id": "sp_p1_keep", "name": "P1Keep", "updated_at_ms": b19_ts + 100}],
                    "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": [],
                },
            }
            json.dump(b19_def_ob, open(os.path.join(pdir(b19_dir, "default"), "outbox.json"), "w"))
            json.dump(b19_p1_ob, open(os.path.join(pdir(b19_dir, "profile_1"), "outbox.json"), "w"))
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "profile_1", "--bucket", "profile_1", "--enabled-scopes", "spaces"]).returncode == 0

            b19_idx_path = f"v1/devices/{b19_dev}/index.json"
            with state.lock:
                b19_idx_rec = next((f for f in state.account_files(b19_email).values() if f["name"] == b19_idx_path), None)
            assert b19_idx_rec is not None, "multi-profile sync without outbox.profile_index must publish index.json"
            b19_idx = json.loads(b19_idx_rec["content"].decode("utf-8"))
            assert b19_idx["primary_profile_id"] == "primary", b19_idx
            assert {p["id"] for p in b19_idx["profiles"]} == {"primary", "profile_1"}, b19_idx
            b19_owners = {o["id"]: o["profile_id"] for o in b19_idx["space_owners"]}
            assert b19_owners == {"sp_def_keep": "primary", "sp_rt": "primary", "sp_p1_keep": "profile_1"}, b19_owners

            # Steady-state second sync on both profiles must hit idx_cached (0 index.json or spaces.json Drive writes)
            b19_idx_fid = b19_idx_rec["id"]
            b19_idx_ver = b19_idx_rec["version"]
            with state.lock:
                state.drive_requests.clear()
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "profile_1", "--bucket", "profile_1", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b19_idx_after_steady = next(f for f in state.account_files(b19_email).values() if f["name"] == b19_idx_path)
                b19_idx_muts = [r for r in state.drive_requests if r[0] in ("POST", "PATCH", "PUT", "DELETE") and b19_idx_fid in r[1]]
            assert len(b19_idx_muts) == 0 and b19_idx_after_steady["version"] == b19_idx_ver, (
                f"steady-state multi-profile sync must issue 0 index.json Drive writes: muts={b19_idx_muts} ver={b19_idx_ver}->{b19_idx_after_steady['version']}"
            )

            # Move sp_rt: primary (Default) -> profile_1
            r_b19_fwd = mv_run(b19_dir, b19_kr, "move-space", ["--space-id", "sp_rt", "--from-bucket", "primary", "--to-bucket", "profile_1", "--expected-email", b19_email])
            assert r_b19_fwd.returncode == 0, r_b19_fwd.stderr
            assert json.loads(r_b19_fwd.stdout)["moved"] is True
            # Stale Default outbox sync must NOT hijack sp_rt back from profile_1
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(b19_dir, b19_kr, "sync", ["--profile", "profile_1", "--bucket", "profile_1", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b19_idx_fwd = json.loads(next(f for f in state.account_files(b19_email).values() if f["name"] == b19_idx_path)["content"].decode("utf-8"))
            assert {o["id"]: o["profile_id"] for o in b19_idx_fwd["space_owners"]}.get("sp_rt") == "profile_1", b19_idx_fwd

            # Move sp_rt back: profile_1 -> primary (Default)
            r_b19_back = mv_run(b19_dir, b19_kr, "move-space", ["--space-id", "sp_rt", "--from-bucket", "profile_1", "--to-bucket", "primary", "--expected-email", b19_email])
            assert r_b19_back.returncode == 0, r_b19_back.stderr
            assert json.loads(r_b19_back.stdout)["moved"] is True
            with state.lock:
                b19_idx_back = json.loads(next(f for f in state.account_files(b19_email).values() if f["name"] == b19_idx_path)["content"].decode("utf-8"))
            assert {o["id"]: o["profile_id"] for o in b19_idx_back["space_owners"]}.get("sp_rt") == "primary", b19_idx_back
            print("[PASS] 19. Issue #1872 baseline index.json synthesis (no outbox.profile_index) + steady-state 0 PUTs + Default <-> Profile 1 move-space round-trip")

            # 20) Issue #1872 Part 2: outbox `local_profile_meta` convergence (multi-device no ping-pong,
            #     explicit local rename propagation, #1873 placeholder upgrade, cold-start remote tombstone
            #     fail-closed, and CJK/Emoji display names).
            b20_email = "b20-lpm@example.com"
            with state.lock:
                state.about_email = b20_email
            b20_a_dir = os.path.join(tmp, "b20_dev_a")
            b20_a_kr = os.path.join(tmp, "b20_dev_a.kr")
            b20_b_dir = os.path.join(tmp, "b20_dev_b")
            b20_b_kr = os.path.join(tmp, "b20_dev_b.kr")
            assert do_inst_login(b20_a_dir, b20_a_kr, profile="default", confirm=False)[0] == 0
            assert do_inst_login(b20_b_dir, b20_b_kr, profile="default", confirm=False)[0] == 0
            b20_a_dev = json.load(open(os.path.join(b20_a_dir, "sync", "install_state.json")))["device_id"]
            b20_b_dev = json.load(open(os.path.join(b20_b_dir, "sync", "install_state.json")))["device_id"]
            os.makedirs(pdir(b20_a_dir, "default"), exist_ok=True)
            os.makedirs(pdir(b20_b_dir, "default"), exist_ok=True)
            b20_ts = int(time.time() * 1000) - 20000

            def write_b20_outbox(ddir, prof, dev_name, lpm_name, lpm_order):
                os.makedirs(pdir(ddir, prof), exist_ok=True)
                json.dump({
                    "account_email": b20_email,
                    "meta": {"schema_version": 1, "device_name": dev_name, "platform": "macos", "app_version": "0.7.0", "updated_at_ms": b20_ts},
                    "local_profile_meta": {"name": lpm_name, "order": lpm_order},
                    "spaces": {"updated_at_ms": b20_ts, "spaces": [], "favorites": [], "folders": [], "pinnedTabs": [], "archivedTabs": [], "boosts": []},
                }, open(os.path.join(pdir(ddir, prof), "outbox.json"), "w"))

            # (A) Device A ("Peng") creates primary; Device B ("Person 1") syncs -> preserves "Peng" with 0 ping-pong across 4 alternating rounds.
            write_b20_outbox(b20_a_dir, "default", "DevA", "Peng", 0)
            write_b20_outbox(b20_b_dir, "default", "DevB", "Person 1", 0)
            assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(b20_b_dir, b20_b_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b20_a_idx_rec = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_a_dev}/index.json")
                b20_b_idx_rec = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_b_dev}/index.json")
                b20_a_ver, b20_b_ver = b20_a_idx_rec["version"], b20_b_idx_rec["version"]
            b20_a_p = json.loads(b20_a_idx_rec["content"].decode("utf-8"))["profiles"][0]
            b20_b_p = json.loads(b20_b_idx_rec["content"].decode("utf-8"))["profiles"][0]
            assert b20_a_p["name"] == "Peng" and b20_b_p["name"] == "Peng" and b20_a_p["updated_at_ms"] == b20_b_p["updated_at_ms"], (b20_a_p, b20_b_p)

            for _ in range(3):
                assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
                assert mv_run(b20_b_dir, b20_b_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b20_a_ver2 = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_a_dev}/index.json")["version"]
                b20_b_ver2 = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_b_dev}/index.json")["version"]
            assert b20_a_ver2 == b20_a_ver and b20_b_ver2 == b20_b_ver, f"multi-device ping-pong detected: A {b20_a_ver}->{b20_a_ver2}, B {b20_b_ver}->{b20_b_ver2}"

            # (B) Device A renames "Peng" -> "Personal" -> single monotonic bump; Device B syncs -> inbox converges on "Personal" with 0 overwrite.
            write_b20_outbox(b20_a_dir, "default", "DevA", "Personal", 0)
            assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            assert mv_run(b20_b_dir, b20_b_kr, "sync", ["--profile", "default", "--bucket", "primary", "--enabled-scopes", "spaces"]).returncode == 0
            b20_b_inbox = json.load(open(os.path.join(pdir(b20_b_dir, "default"), "inbox.json")))
            b20_merged_prim = next(p for p in b20_b_inbox["profile_index"]["profiles"] if p["id"] == "primary")
            assert b20_merged_prim["name"] == "Personal" and b20_merged_prim["updated_at_ms"] > b20_a_p["updated_at_ms"], b20_merged_prim
            with state.lock:
                b20_b_ver3 = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_b_dev}/index.json")["version"]
            assert b20_b_ver3 == b20_b_ver, "Device B must not rewrite its index.json when its own local name did not change"

            # (C) Real #1873 placeholder (name == profile_dir e.g. "profile_1", no order) upgrades once to Unicode/Emoji name, then steady-state 0 writes.
            state.add_file(
                "v1/devices/peer_ph/index.json",
                json.dumps({
                    "schema_version": 1, "updated_at_ms": b20_ts, "primary_profile_id": "primary",
                    "profiles": [{"id": "p_uni", "name": "profile_1", "updated_at_ms": b20_ts}],
                    "space_owners": [],
                }).encode("utf-8"),
                email=b20_email,
            )
            write_b20_outbox(b20_a_dir, "profile_1", "DevA", "工作空间 🚀", 1)
            assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "profile_1", "--bucket", "p_uni", "--enabled-scopes", "spaces"]).returncode == 0
            b20_p1_inbox = json.load(open(os.path.join(pdir(b20_a_dir, "profile_1"), "inbox.json")))
            b20_uni_p = next(p for p in b20_p1_inbox["profile_index"]["profiles"] if p["id"] == "p_uni")
            assert b20_uni_p["name"] == "工作空间 🚀" and b20_uni_p["order"] == 1 and b20_uni_p["updated_at_ms"] > b20_ts, b20_uni_p
            with state.lock:
                b20_a_uni_ver = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_a_dev}/index.json")["version"]
            assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "profile_1", "--bucket", "p_uni", "--enabled-scopes", "spaces"]).returncode == 0
            with state.lock:
                b20_a_uni_ver2 = next(f for f in state.account_files(b20_email).values() if f["name"] == f"v1/devices/{b20_a_dev}/index.json")["version"]
            assert b20_a_uni_ver2 == b20_a_uni_ver, "steady-state after placeholder upgrade must not rewrite index.json"

            # (D) Cold-start AND warm-device (settled primary_profile_id) with local_profile_meta fail closed on remotely tombstoned profile (0 resurrections).
            state.add_file(
                "v1/devices/peer_tomb/index.json",
                json.dumps({
                    "schema_version": 1, "updated_at_ms": b20_ts + 500000, "primary_profile_id": "primary",
                    "profiles": [
                        {"id": "p_dead", "updated_at_ms": b20_ts + 400, "deleted_at_ms": b20_ts + 500},
                        {"id": "p_uni", "updated_at_ms": b20_ts + 499000, "deleted_at_ms": b20_ts + 500000},
                    ],
                    "space_owners": [],
                }).encode("utf-8"),
                email=b20_email,
            )
            # Cold-start Device C
            b20_c_dir = os.path.join(tmp, "b20_dev_c")
            b20_c_kr = os.path.join(tmp, "b20_dev_c.kr")
            assert do_inst_login(b20_c_dir, b20_c_kr, profile="profile_2", confirm=False)[0] == 0
            write_b20_outbox(b20_c_dir, "profile_2", "DevC", "Zombie", 2)
            assert mv_run(b20_c_dir, b20_c_kr, "sync", ["--profile", "profile_2", "--bucket", "p_dead", "--enabled-scopes", "spaces"]).returncode == 0
            b20_c_inbox = json.load(open(os.path.join(pdir(b20_c_dir, "profile_2"), "inbox.json")))
            b20_dead_p = next(p for p in b20_c_inbox["profile_index"]["profiles"] if p["id"] == "p_dead")
            assert b20_dead_p.get("deleted_at_ms", 0) > 0, f"cold-start device must not resurrect tombstoned profile: {b20_dead_p}"
            # Warm Device A (ist.primary_profile_id already settled) attempting rename/reorder on tombstoned p_uni
            write_b20_outbox(b20_a_dir, "profile_1", "DevA", "Resurrected", 9)
            assert mv_run(b20_a_dir, b20_a_kr, "sync", ["--profile", "profile_1", "--bucket", "p_uni", "--enabled-scopes", "spaces"]).returncode == 0
            b20_a_warm_inbox = json.load(open(os.path.join(pdir(b20_a_dir, "profile_1"), "inbox.json")))
            b20_a_uni_after = next(p for p in b20_a_warm_inbox["profile_index"]["profiles"] if p["id"] == "p_uni")
            assert b20_a_uni_after.get("deleted_at_ms", 0) > 0, f"warm device must not resurrect tombstoned profile: {b20_a_uni_after}"
            print("[PASS] 20. Issue #1872 Part 2 local_profile_meta multi-device convergence, rename propagation, placeholder upgrade, unicode round-trip, and cold/warm tombstone fail-closed")

    finally:
        server.shutdown()
        server.server_close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, help="Path to zan-sync binary")
    args = parser.parse_args()
    run_all_tests(args.bin)
    print("ALL E2E TESTS PASSED")


if __name__ == "__main__":
    main()
