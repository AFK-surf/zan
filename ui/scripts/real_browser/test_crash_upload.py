#!/usr/bin/env python3
"""End-to-end Mock Sentry Crashpad upload & privacy verification.

Usage:
  python3 ui/scripts/real_browser/test_crash_upload.py --self-test
  python3 ui/scripts/real_browser/test_crash_upload.py --binary /path/to/Chromium
"""

from __future__ import annotations

import argparse
import base64
from collections.abc import Callable
from dataclasses import dataclass
from email.parser import BytesParser
from email.policy import default as email_default_policy
import gzip
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

try:
    import crashpad as crashpad_helper
except ImportError:
    crashpad_helper = None


@dataclass
class ReceivedUpload:
    path: str
    content_type: str
    content_encoding: str
    fields: dict[str, str]
    minidump: bytes


def parse_multipart_upload(content_type: str, raw_body: bytes, content_encoding: str) -> tuple[dict[str, str], bytes]:
    body = gzip.decompress(raw_body) if "gzip" in content_encoding.lower() else raw_body
    header = f"Content-Type: {content_type}\r\nMIME-Version: 1.0\r\n\r\n".encode("utf-8")
    msg = BytesParser(policy=email_default_policy).parsebytes(header + body)
    if not msg.is_multipart():
        raise ValueError(f"Expected multipart/form-data body, got {content_type!r}")
    fields: dict[str, str] = {}
    minidump = b""
    for part in msg.iter_parts():
        name = part.get_param("name", header="content-disposition")
        if not name:
            continue
        payload = part.get_payload(decode=True) or b""
        if name == "upload_file_minidump":
            minidump = payload
        else:
            fields[name] = payload.decode("utf-8", errors="replace")
    return fields, minidump


class MockSentryServer:
    def __init__(self) -> None:
        self.uploads: list[ReceivedUpload] = []
        self._lock = threading.Lock()
        self._event = threading.Event()
        outer = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def do_POST(self) -> None:  # noqa: N802
                te = self.headers.get("Transfer-Encoding", "").lower()
                if "chunked" in te:
                    chunks: list[bytes] = []
                    while True:
                        line = self.rfile.readline().strip()
                        if not line:
                            continue
                        size = int(line.split(b";")[0], 16)
                        if size == 0:
                            self.rfile.readline()
                            break
                        chunks.append(self.rfile.read(size))
                        self.rfile.readline()
                    raw = b"".join(chunks)
                else:
                    length = int(self.headers.get("Content-Length", "0"))
                    raw = self.rfile.read(length) if length > 0 else b""
                content_type = self.headers.get("Content-Type", "")
                content_encoding = self.headers.get("Content-Encoding", "")
                try:
                    fields, minidump = parse_multipart_upload(content_type, raw, content_encoding)
                except Exception as exc:  # pragma: no cover
                    self.send_response(400)
                    self.end_headers()
                    self.wfile.write(str(exc).encode("utf-8"))
                    return
                with outer._lock:
                    outer.uploads.append(
                        ReceivedUpload(
                            path=self.path,
                            content_type=content_type,
                            content_encoding=content_encoding,
                            fields=fields,
                            minidump=minidump,
                        )
                    )
                    outer._event.set()
                resp = b'{"id":"00000000000000000000000000000001"}'
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(resp)))
                self.end_headers()
                self.wfile.write(resp)

            def log_message(self, format: str, *args: object) -> None:  # noqa: A002
                return

        self._server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)

    @property
    def url(self) -> str:
        host, port = self._server.server_address
        return f"http://{host}:{port}/api/1/minidump/?sentry_key=test"

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._server.shutdown()
        self._server.server_close()
        self._thread.join(timeout=5)

    def clear(self) -> None:
        with self._lock:
            self.uploads.clear()
            self._event.clear()

    def wait_for_upload(self, timeout: float) -> list[ReceivedUpload]:
        self._event.wait(timeout=timeout)
        with self._lock:
            return list(self.uploads)

    def snapshot(self) -> list[ReceivedUpload]:
        with self._lock:
            return list(self.uploads)


def verify_positive_upload(upload: ReceivedUpload, forbidden_substrings: list[str]) -> None:
    if upload.minidump[:4] != b"MDMP":
        raise AssertionError(f"Expected MDMP header, got {upload.minidump[:8]!r}")
    release = upload.fields.get("sentry[release]", "")
    if not release.startswith("zan@"):
        raise AssertionError(f"Expected sentry[release] starting with 'zan@', got {release!r}")
    env = upload.fields.get("sentry[environment]", "")
    if not env:
        raise AssertionError("Missing non-empty sentry[environment]")
    ptype = upload.fields.get("ptype", "")
    if ptype != "browser":
        raise AssertionError(f"Expected ptype='browser', got {ptype!r}")
    for forbidden_key in ("url-chunk", "top-origin"):
        if forbidden_key in upload.fields:
            raise AssertionError(f"Forbidden PII crash key present: {forbidden_key}={upload.fields[forbidden_key]!r}")
    for key, val in upload.fields.items():
        for needle in forbidden_substrings:
            if needle and needle in val:
                raise AssertionError(f"Forbidden PII substring {needle!r} leaked in field {key!r}={val!r}")


def _build_env(profile: Path, server_url: str, *, extra_env: dict[str, str] | None = None) -> dict[str, str]:
    if crashpad_helper is not None:
        env = crashpad_helper.environment(profile, disable_crash_upload=False)
    else:
        db = profile.resolve() / "Crashpad"
        db.mkdir(parents=True, exist_ok=True)
        env = {**os.environ, "BREAKPAD_DUMP_LOCATION": str(db)}
        env.pop("ZAN_DISABLE_CRASH_UPLOAD", None)
    env.pop("CHROME_HEADLESS", None)
    env["CHROME_CRASHPAD_SERVER_URL"] = server_url
    if extra_env:
        env.update(extra_env)
    return env


_WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def read_devtools_active_port(port_file: Path) -> tuple[int, str] | None:
    """Parse Chromium's DevToolsActivePort file into (port, ws_path) once fully written."""
    if not port_file.is_file():
        return None
    try:
        raw = port_file.read_text(encoding="utf-8", errors="strict")
    except (OSError, UnicodeDecodeError):
        return None
    lines = raw.splitlines()
    if len(lines) < 2:
        return None
    port_str = lines[0].strip()
    ws_path = lines[1].strip()
    if not (port_str.isascii() and port_str.isdigit()):
        return None
    port = int(port_str)
    if not (1 <= port <= 65535):
        return None
    prefix = "/devtools/browser/"
    if not ws_path.startswith(prefix):
        return None
    browser_id = ws_path[len(prefix) :]
    if not browser_id or "/" in browser_id:
        return None
    if any(ch.isspace() or ord(ch) < 0x20 or ord(ch) == 0x7F for ch in ws_path):
        return None
    return port, ws_path


def _encode_ws_client_text_frame(payload: bytes) -> bytes:
    """Encode a single FIN masked RFC 6455 text frame (client -> server)."""
    length = len(payload)
    if length < 126:
        header = struct.pack("!BB", 0x81, 0x80 | length)
    elif length < 65536:
        header = struct.pack("!BBH", 0x81, 0x80 | 126, length)
    else:
        header = struct.pack("!BBQ", 0x81, 0x80 | 127, length)
    mask = os.urandom(4)
    masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload))
    return header + mask + masked


def _ws_accept_key(ws_key: str) -> str:
    digest = hashlib.sha1((ws_key + _WS_GUID).encode("ascii")).digest()
    return base64.b64encode(digest).decode("ascii")


def send_cdp_command(
    port: int,
    ws_path: str,
    method: str,
    *,
    host: str = "127.0.0.1",
    timeout: float = 5.0,
    command_id: int = 1,
    tolerate_disconnect_after_send: bool = True,
    connect_fn: Callable[..., socket.socket] = socket.create_connection,
) -> None:
    """Send a single CDP JSON-RPC command over a minimal stdlib RFC 6455 WebSocket."""
    ws_key = base64.b64encode(os.urandom(16)).decode("ascii")
    expected_accept = _ws_accept_key(ws_key)
    request = (
        f"GET {ws_path} HTTP/1.1\r\n"
        f"Host: {host}:{port}\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        f"Sec-WebSocket-Key: {ws_key}\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n"
    ).encode("ascii")

    with connect_fn((host, port), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(request)

        buf = bytearray()
        while b"\r\n\r\n" not in buf:
            chunk = sock.recv(4096)
            if not chunk:
                raise RuntimeError(f"CDP WebSocket handshake closed before headers from {host}:{port}{ws_path}")
            buf.extend(chunk)
            if len(buf) > 65536:
                raise RuntimeError("CDP WebSocket handshake response exceeded 64 KiB")

        header_bytes = bytes(buf[: buf.index(b"\r\n\r\n")])
        header_lines = header_bytes.decode("iso-8859-1").split("\r\n")
        status_parts = header_lines[0].split(None, 2) if header_lines else []
        if len(status_parts) < 2 or status_parts[1] != "101":
            raise RuntimeError(f"CDP WebSocket handshake rejected: {header_lines[0] if header_lines else '<empty>'!r}")
        headers: dict[str, str] = {}
        for line in header_lines[1:]:
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        if headers.get("upgrade", "").lower() != "websocket":
            raise RuntimeError(
                f"CDP WebSocket handshake missing/invalid Upgrade header: {headers.get('upgrade')!r}"
            )
        conn_tokens = {tok.strip().lower() for tok in headers.get("connection", "").split(",") if tok.strip()}
        if "upgrade" not in conn_tokens:
            raise RuntimeError(
                f"CDP WebSocket handshake missing Upgrade in Connection header: {headers.get('connection')!r}"
            )
        if headers.get("sec-websocket-accept") != expected_accept:
            raise RuntimeError(
                "CDP WebSocket handshake Sec-WebSocket-Accept mismatch: "
                f"got {headers.get('sec-websocket-accept')!r}"
            )

        payload = json.dumps({"id": command_id, "method": method}).encode("utf-8")
        sock.sendall(_encode_ws_client_text_frame(payload))

        if tolerate_disconnect_after_send:
            try:
                sock.settimeout(min(timeout, 0.5))
                sock.recv(1024)
            except OSError:
                pass


def trigger_browser_crash(
    proc: object,
    port_file: Path,
    *,
    platform: str = sys.platform,
    kill_fn: Callable[[int, int], None] = os.kill,
    cdp_timeout: float = 5.0,
    connect_fn: Callable[..., socket.socket] = socket.create_connection,
) -> str:
    """Trigger a Crashpad-capturable browser-process crash via CDP Browser.crash.

    On Windows (`win32`), `os.kill(pid, SIGABRT)` maps to `TerminateProcess`, which
    bypasses Crashpad's UnhandledExceptionFilter and produces 0 minidumps. Therefore
    `win32` requires CDP `Browser.crash` and fails loudly if DevToolsActivePort is
    missing or CDP fails. Non-Windows platforms prefer CDP `Browser.crash` and only
    fall back to `SIGABRT` if DevToolsActivePort is missing or CDP fails before send.
    """
    rc = proc.poll()
    if rc is not None:
        raise RuntimeError(f"Browser process exited before crash trigger (exit code {rc})")

    parsed = read_devtools_active_port(port_file)
    if parsed is not None:
        port, ws_path = parsed
        try:
            send_cdp_command(
                port,
                ws_path,
                "Browser.crash",
                timeout=cdp_timeout,
                tolerate_disconnect_after_send=True,
                connect_fn=connect_fn,
            )
            return "cdp"
        except Exception as exc:
            if platform == "win32":
                raise RuntimeError(
                    f"CDP Browser.crash failed on win32 ({port_file}, 127.0.0.1:{port}{ws_path}): {exc}"
                ) from exc
    elif platform == "win32":
        raise RuntimeError(
            f"DevToolsActivePort missing or incomplete on win32 ({port_file}); "
            "refusing to fall back to os.kill(SIGABRT)/TerminateProcess because it bypasses Crashpad"
        )

    rc = proc.poll()
    if rc is not None:
        raise RuntimeError(f"Browser process exited before SIGABRT fallback (exit code {rc})")
    sig = getattr(signal, "SIGABRT", None)
    if sig is None:
        raise RuntimeError("SIGABRT is unavailable for crash fallback")
    if proc.pid <= 0:
        raise RuntimeError(f"Invalid browser pid for SIGABRT fallback: {proc.pid}")
    kill_fn(proc.pid, sig)
    return "sigabrt"


def _run_crash_case(
    binary: Path,
    server: MockSentryServer,
    case_name: str,
    *,
    extra_env: dict[str, str] | None = None,
    extra_args: list[str] | None = None,
    create_opt_out_sentinel: bool = False,
    expect_upload: bool,
    expect_local_dmp: bool,
) -> None:
    server.clear()
    tmp = Path(tempfile.mkdtemp(prefix=f"zan-crash-{case_name}-"))
    try:
        profile = tmp / "u"
        profile.mkdir(parents=True, exist_ok=True)
        crashpad_dir = profile / "Crashpad"
        crashpad_dir.mkdir(parents=True, exist_ok=True)
        if create_opt_out_sentinel:
            (crashpad_dir / "zan_crash_opt_out").write_text("opt-out\n", encoding="utf-8")

        env = _build_env(profile, server.url, extra_env=extra_env)
        cmd = [
            str(binary),
            f"--user-data-dir={profile}",
            "--no-first-run",
            "--zan-no-onboarding",
            "--no-default-browser-check",
            "--disable-background-networking",
            "--disable-zan-shell",
            "--remote-debugging-port=0",
            "--opt=c:\\users\\sample\\file",
            "--enable-features=ZanTestFeat:secret_url/https%3A%2F%2Fsecret.example.com",
            *(extra_args or []),
            "https://secret.example.com/tok=123",
        ]
        proc = subprocess.Popen(
            cmd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        handler = None
        try:
            if crashpad_helper is not None:
                try:
                    handler = crashpad_helper.verify_handler(proc.pid, profile)
                except Exception:
                    handler = None
            # Wait for the browser to finish startup (DevToolsActivePort written with
            # both port and WebSocket path) so Crashpad annotations and command-line
            # crash keys are populated.
            port_file = profile / "DevToolsActivePort"
            deadline = time.monotonic() + 15.0
            while time.monotonic() < deadline and proc.poll() is None:
                if read_devtools_active_port(port_file) is not None:
                    break
                time.sleep(0.1)
            # Give the initial navigation / Crashpad init a brief beat before crashing.
            time.sleep(0.5)
            trigger_browser_crash(proc, port_file)
        except Exception:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=5)
            raise
        try:
            rc = proc.wait(timeout=20)
        except subprocess.TimeoutExpired:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
            raise AssertionError(f"[{case_name}] browser did not crash within 20s")

        if rc == 0:
            raise AssertionError(f"[{case_name}] expected browser crash (non-zero exit), got exit 0")

        if expect_upload:
            uploads = server.wait_for_upload(timeout=15.0)
            if not uploads:
                stderr = (proc.stderr.read() if proc.stderr else b"").decode("utf-8", errors="replace")
                raise AssertionError(f"[{case_name}] expected 1 Mock Sentry upload, got 0. stderr tail:\n{stderr[-800:]}")
            # Find the browser crash upload (if multiple arrived)
            browser_uploads = [u for u in uploads if u.fields.get("ptype") == "browser"]
            target = browser_uploads[0] if browser_uploads else uploads[0]
            verify_positive_upload(
                target,
                ["secret.example.com", "secret_url", "sample", str(profile), str(tmp)],
            )
            print(
                f"PASS [{case_name}]: received {len(uploads)} upload(s), "
                f"encoding={target.content_encoding!r}, minidump={len(target.minidump)}B (MDMP), "
                f"release={target.fields.get('sentry[release]')!r}, "
                f"env={target.fields.get('sentry[environment]')!r}, "
                f"ptype={target.fields.get('ptype')!r}, PII=clean",
                flush=True,
            )
        else:
            if crashpad_helper is not None and handler is not None:
                crashpad_helper.wind_down(handler, profile, seconds=4)
            else:
                time.sleep(3.0)
            uploads = server.snapshot()
            if uploads:
                raise AssertionError(f"[{case_name}] expected 0 uploads, got {len(uploads)}")
            dmps = list(crashpad_dir.rglob("*.dmp"))
            if expect_local_dmp and not dmps:
                raise AssertionError(f"[{case_name}] expected local .dmp in {crashpad_dir}, found none")
            print(
                f"PASS [{case_name}]: received 0 uploads, local_dmps={len(dmps)}",
                flush=True,
            )
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


class _FakeProc:
    def __init__(self, pid: int = 424242, returncode: int | None = None) -> None:
        self.pid = pid
        self._returncode = returncode

    def poll(self) -> int | None:
        return self._returncode


def _recv_exact(conn: socket.socket, count: int) -> bytes:
    out = bytearray()
    while len(out) < count:
        chunk = conn.recv(count - len(out))
        if not chunk:
            raise EOFError(f"Expected {count} bytes, got {len(out)}")
        out.extend(chunk)
    return bytes(out)


def _start_fake_cdp_server(
    expected_path: str,
    *,
    hard_reset_after_frame: bool = False,
    response_headers_override: list[str] | None = None,
    expect_no_frame: bool = False,
) -> tuple[int, dict[str, object], threading.Thread, socket.socket]:
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", 0))
    srv.listen(1)
    srv.settimeout(5.0)
    port = srv.getsockname()[1]
    result: dict[str, object] = {"frame_received": False}

    def serve_one() -> None:
        try:
            conn, _ = srv.accept()
            try:
                conn.settimeout(5.0)
                buf = bytearray()
                while b"\r\n\r\n" not in buf:
                    chunk = conn.recv(4096)
                    if not chunk:
                        raise EOFError("Client closed during HTTP upgrade")
                    buf.extend(chunk)
                head_end = buf.index(b"\r\n\r\n")
                req_lines = bytes(buf[:head_end]).decode("iso-8859-1").split("\r\n")
                result["request_line"] = req_lines[0]
                req_headers: dict[str, str] = {}
                for line in req_lines[1:]:
                    if ":" in line:
                        k, v = line.split(":", 1)
                        req_headers[k.strip().lower()] = v.strip()
                ws_key = req_headers["sec-websocket-key"]
                assert req_lines[0] == f"GET {expected_path} HTTP/1.1", req_lines[0]
                assert req_headers.get("upgrade", "").lower() == "websocket"
                assert req_headers.get("sec-websocket-version") == "13"

                accept = _ws_accept_key(ws_key)
                if response_headers_override is not None:
                    hdr_lines = [line.format(accept=accept) for line in response_headers_override]
                else:
                    hdr_lines = [
                        "Upgrade: websocket",
                        "Connection: Upgrade",
                        f"Sec-WebSocket-Accept: {accept}",
                    ]
                resp = ("HTTP/1.1 101 Switching Protocols\r\n" + "\r\n".join(hdr_lines) + "\r\n\r\n").encode("ascii")
                conn.sendall(resp)

                if expect_no_frame:
                    conn.settimeout(1.0)
                    extra = bytes(buf[head_end + 4 :])
                    if extra:
                        result["frame_received"] = True
                    else:
                        try:
                            trailing = conn.recv(64)
                            result["frame_received"] = bool(trailing)
                        except OSError:
                            result["frame_received"] = False
                    return

                # Decode RFC 6455 masked client text frame.
                extra = bytes(buf[head_end + 4 :])
                stream = bytearray(extra)

                def read_n(n: int) -> bytes:
                    while len(stream) < n:
                        stream.extend(_recv_exact(conn, n - len(stream)))
                    chunk_out = bytes(stream[:n])
                    del stream[:n]
                    return chunk_out

                b0, b1 = read_n(2)
                result["frame_received"] = True
                result["fin"] = bool(b0 & 0x80)
                result["opcode"] = b0 & 0x0F
                masked = bool(b1 & 0x80)
                result["masked"] = masked
                payload_len = b1 & 0x7F
                if payload_len == 126:
                    (payload_len,) = struct.unpack("!H", read_n(2))
                elif payload_len == 127:
                    (payload_len,) = struct.unpack("!Q", read_n(8))
                mask = read_n(4) if masked else b"\x00\x00\x00\x00"
                raw_payload = read_n(payload_len)
                decoded = bytes(b ^ mask[i & 3] for i, b in enumerate(raw_payload))
                result["payload_text"] = decoded.decode("utf-8")
                result["payload_json"] = json.loads(result["payload_text"])

                if hard_reset_after_frame:
                    linger_fmt = "HH" if sys.platform == "win32" else "ii"
                    conn.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack(linger_fmt, 1, 0))
            finally:
                conn.close()
        except Exception as exc:
            result["error"] = exc
        finally:
            srv.close()

    thread = threading.Thread(target=serve_one, daemon=True)
    thread.start()
    return port, result, thread, srv


class _SettimeoutFailsAfterSendSocket:
    """Wrapper around a real socket that raises OSError on post-send settimeout()."""

    def __init__(self, inner: socket.socket) -> None:
        self._inner = inner
        self._settimeout_calls = 0

    def __enter__(self) -> _SettimeoutFailsAfterSendSocket:
        self._inner.__enter__()
        return self

    def __exit__(self, *exc: object) -> None:
        self._inner.__exit__(*exc)

    def settimeout(self, value: float | None) -> None:
        self._settimeout_calls += 1
        if self._settimeout_calls >= 2:
            raise OSError("simulated post-send socket reset on settimeout")
        self._inner.settimeout(value)

    def sendall(self, data: bytes) -> None:
        self._inner.sendall(data)

    def recv(self, bufsize: int) -> bytes:
        return self._inner.recv(bufsize)


def _run_cdp_self_tests() -> None:
    ws_path = "/devtools/browser/test-crash-id"
    tmp = Path(tempfile.mkdtemp(prefix="zan-crash-selftest-"))
    try:
        # 0. DevToolsActivePort parser rejects half-written, non-ASCII, truncated,
        #    empty-id, NUL, and control-char files.
        bad_contents = [
            "9222\n",
            "not-a-port\n/devtools/browser/abc\n",
            "0\n/devtools/browser/abc\n",
            "70000\n/devtools/browser/abc\n",
            "9222²\n/devtools/browser/abc\n",
            "²\n/devtools/browser/abc\n",
            "9222\n/devtools/b\n",
            "9222\n/devtools/browser/\n",
            "9222\n/devtools/browser/abc/extra\n",
            "9222\n/devtools/browser/abc\x00def\n",
            "9222\n/devtools/browser/abc\x07def\n",
        ]
        bad_file = tmp / "DevToolsActivePort.bad"
        for content in bad_contents:
            bad_file.write_text(content, encoding="utf-8")
            assert read_devtools_active_port(bad_file) is None, f"Should reject {content!r}"

        # 1 & 2. RFC 6455 handshake + masked text frame decodes to Browser.crash, and
        #        immediate disconnect / RST after frame (simulating instant crash) succeeds.
        for hard_reset in (False, True):
            port, result, thread, _ = _start_fake_cdp_server(
                ws_path,
                hard_reset_after_frame=hard_reset,
            )
            port_file = tmp / f"DevToolsActivePort-{int(hard_reset)}"
            port_file.write_text(f"{port}\n{ws_path}\n", encoding="utf-8")
            assert read_devtools_active_port(port_file) == (port, ws_path)
            kill_calls: list[tuple[int, int]] = []
            mode = trigger_browser_crash(
                _FakeProc(),
                port_file,
                platform="win32",
                kill_fn=lambda pid, sig: kill_calls.append((pid, sig)),
            )
            thread.join(timeout=5.0)
            assert "error" not in result, f"Fake CDP server error: {result.get('error')!r}"
            assert mode == "cdp", f"Expected 'cdp', got {mode!r}"
            assert not kill_calls, f"Unexpected kill_fn calls: {kill_calls!r}"
            assert result.get("fin") is True
            assert result.get("opcode") == 1
            assert result.get("masked") is True
            assert result.get("payload_json") == {"id": 1, "method": "Browser.crash"}, result

        # 2b. RFC 6455 §4.1 handshake validation rejects missing Upgrade or Connection: close
        #     before sending any WebSocket frame.
        bad_handshakes = [
            ["Connection: Upgrade", "Sec-WebSocket-Accept: {accept}"],
            ["Upgrade: websocket", "Connection: close", "Sec-WebSocket-Accept: {accept}"],
        ]
        for hdrs in bad_handshakes:
            port, result, thread, _ = _start_fake_cdp_server(
                ws_path,
                response_headers_override=hdrs,
                expect_no_frame=True,
            )
            try:
                send_cdp_command(port, ws_path, "Browser.crash", timeout=2.0)
            except RuntimeError:
                pass
            else:
                raise AssertionError(f"Expected RuntimeError for invalid handshake headers {hdrs!r}")
            thread.join(timeout=5.0)
            assert "error" not in result, f"Fake CDP server error: {result.get('error')!r}"
            assert result.get("frame_received") is False, f"Frame sent despite invalid handshake {hdrs!r}"

        # 2c. Post-send settimeout() OSError after sendall() succeeds must not bubble up
        #     or trigger POSIX SIGABRT fallback.
        port, result, thread, _ = _start_fake_cdp_server(ws_path)
        port_file = tmp / "DevToolsActivePort.post-send-err"
        port_file.write_text(f"{port}\n{ws_path}\n", encoding="utf-8")
        post_send_kills: list[tuple[int, int]] = []
        mode = trigger_browser_crash(
            _FakeProc(),
            port_file,
            platform="darwin",
            kill_fn=lambda pid, sig: post_send_kills.append((pid, sig)),
            connect_fn=lambda addr, timeout=5.0: _SettimeoutFailsAfterSendSocket(
                socket.create_connection(addr, timeout=timeout)
            ),
        )
        thread.join(timeout=5.0)
        assert "error" not in result, f"Fake CDP server error: {result.get('error')!r}"
        assert mode == "cdp", f"Expected 'cdp', got {mode!r}"
        assert not post_send_kills, f"Post-send settimeout error must not trigger SIGABRT: {post_send_kills!r}"
        assert result.get("payload_json") == {"id": 1, "method": "Browser.crash"}, result

        # 3. win32 with missing DevToolsActivePort or CDP connection failure fails loudly
        #    and never calls os.kill.
        missing_port_file = tmp / "DevToolsActivePort.missing"
        win_kills: list[tuple[int, int]] = []
        try:
            trigger_browser_crash(
                _FakeProc(),
                missing_port_file,
                platform="win32",
                kill_fn=lambda pid, sig: win_kills.append((pid, sig)),
            )
        except RuntimeError as exc:
            assert "DevToolsActivePort" in str(exc) and "win32" in str(exc)
        else:
            raise AssertionError("Expected RuntimeError on win32 when DevToolsActivePort is missing")
        assert not win_kills, f"win32 must never fall back to os.kill, got {win_kills!r}"

        closed_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        closed_sock.bind(("127.0.0.1", 0))
        closed_port = closed_sock.getsockname()[1]
        closed_sock.close()
        closed_port_file = tmp / "DevToolsActivePort.closed"
        closed_port_file.write_text(f"{closed_port}\n{ws_path}\n", encoding="utf-8")
        try:
            trigger_browser_crash(
                _FakeProc(),
                closed_port_file,
                platform="win32",
                kill_fn=lambda pid, sig: win_kills.append((pid, sig)),
                cdp_timeout=1.0,
            )
        except RuntimeError as exc:
            assert "CDP Browser.crash failed on win32" in str(exc)
        else:
            raise AssertionError("Expected RuntimeError on win32 when CDP connection fails")
        assert not win_kills, f"win32 must never fall back to os.kill on CDP failure, got {win_kills!r}"

        # 4. darwin with missing DevToolsActivePort falls back to os.kill(pid, SIGABRT).
        darwin_kills: list[tuple[int, int]] = []
        mode = trigger_browser_crash(
            _FakeProc(pid=51515),
            missing_port_file,
            platform="darwin",
            kill_fn=lambda pid, sig: darwin_kills.append((pid, sig)),
        )
        assert mode == "sigabrt", f"Expected 'sigabrt', got {mode!r}"
        assert darwin_kills == [(51515, signal.SIGABRT)], darwin_kills

        # 5. Browser exited before crash trigger must raise RuntimeError on both win32 and darwin
        #    and never call os.kill.
        for plat in ("win32", "darwin"):
            early_kills: list[tuple[int, int]] = []
            try:
                trigger_browser_crash(
                    _FakeProc(pid=51515, returncode=1),
                    missing_port_file,
                    platform=plat,
                    kill_fn=lambda pid, sig: early_kills.append((pid, sig)),
                )
            except RuntimeError as exc:
                assert "exit code 1" in str(exc), str(exc)
            else:
                raise AssertionError(f"Expected RuntimeError on {plat} when process already exited")
            assert not early_kills, f"Unexpected kill_fn calls on early exit ({plat}): {early_kills!r}"
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def run_self_test() -> int:
    server = MockSentryServer()
    server.start()
    try:
        boundary = "----ZanCrashBoundary"
        parts = [
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"sentry[release]\"\r\n\r\nzan@0.5.13\r\n",
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"sentry[environment]\"\r\n\r\nrelease\r\n",
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"ptype\"\r\n\r\nbrowser\r\n",
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"upload_file_minidump\"; filename=\"crash.dmp\"\r\n"
            "Content-Type: application/octet-stream\r\n\r\nMDMP\x93\xa7\x00\x00\r\n",
            f"--{boundary}--\r\n",
        ]
        raw = "".join(parts).encode("latin1")
        gz = gzip.compress(raw)
        req = urllib.request.Request(
            server.url,
            data=gz,
            headers={
                "Content-Type": f"multipart/form-data; boundary={boundary}",
                "Content-Encoding": "gzip",
            },
            method="POST",
        )
        with urllib.request.urlopen(req, timeout=5) as resp:
            assert resp.status == 200
        uploads = server.wait_for_upload(timeout=2.0)
        assert len(uploads) == 1
        verify_positive_upload(uploads[0], ["secret.example.com", "/Users/alice"])
        _run_cdp_self_tests()
        print("test_crash_upload --self-test: PASS", flush=True)
        return 0
    finally:
        server.stop()


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Mock Sentry Crashpad E2E test")
    parser.add_argument("--self-test", action="store_true", help="Verify Mock Sentry parser offline")
    parser.add_argument("--binary", type=Path, help="Path to Chromium/Zan browser binary")
    args = parser.parse_args(argv)

    if args.self_test:
        return run_self_test()
    if not args.binary or not args.binary.is_file():
        parser.error("--binary must point to an existing Chromium/Zan executable")

    server = MockSentryServer()
    server.start()
    try:
        # 1. Positive case: upload succeeds with MDMP + Sentry annotations and zero PII
        #    (including lowercase Windows path and feature parameter stripping).
        _run_crash_case(
            args.binary,
            server,
            "positive-upload",
            expect_upload=True,
            expect_local_dmp=False,
        )
        # 2. Negative 1: ZAN_DISABLE_CRASH_UPLOAD=1 blocks upload, keeps local .dmp.
        _run_crash_case(
            args.binary,
            server,
            "neg-zan-disable-env",
            extra_env={"ZAN_DISABLE_CRASH_UPLOAD": "1"},
            expect_upload=False,
            expect_local_dmp=True,
        )
        # 3. Negative 2: CHROME_HEADLESS=1 blocks upload, keeps local .dmp.
        _run_crash_case(
            args.binary,
            server,
            "neg-chrome-headless",
            extra_env={"CHROME_HEADLESS": "1"},
            expect_upload=False,
            expect_local_dmp=True,
        )
        # 4. Negative 3: --disable-crash-reporter blocks upload.
        _run_crash_case(
            args.binary,
            server,
            "neg-disable-switch",
            extra_args=["--disable-crash-reporter"],
            expect_upload=False,
            expect_local_dmp=False,
        )
        # 5. Negative 4: --headless=0 blocks upload (M159 treats any --headless switch as headless).
        _run_crash_case(
            args.binary,
            server,
            "neg-headless-switch",
            extra_args=["--headless=0"],
            expect_upload=False,
            expect_local_dmp=False,
        )
        # 6. Negative 5: <CrashpadDir>/zan_crash_opt_out blocks upload.
        _run_crash_case(
            args.binary,
            server,
            "neg-opt-out-sentinel",
            create_opt_out_sentinel=True,
            expect_upload=False,
            expect_local_dmp=False,
        )
        print("ALL 6 MOCK SENTRY E2E CASES PASSED", flush=True)
        return 0
    finally:
        server.stop()


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
