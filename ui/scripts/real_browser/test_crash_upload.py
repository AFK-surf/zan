#!/usr/bin/env python3
"""End-to-end Mock Sentry Crashpad upload & privacy verification.

Usage:
  python3 ui/scripts/real_browser/test_crash_upload.py --self-test
  python3 ui/scripts/real_browser/test_crash_upload.py --binary /path/to/Chromium
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from email.parser import BytesParser
from email.policy import default as email_default_policy
import gzip
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import os
from pathlib import Path
import shutil
import signal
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
        if crashpad_helper is not None:
            try:
                handler = crashpad_helper.verify_handler(proc.pid, profile)
            except Exception:
                handler = None
        # Wait for the browser to finish startup (DevToolsActivePort written)
        # so Crashpad annotations and command-line crash keys are populated.
        port_file = profile / "DevToolsActivePort"
        deadline = time.monotonic() + 15.0
        while time.monotonic() < deadline and proc.poll() is None:
            if port_file.exists():
                break
            time.sleep(0.1)
        # Give the initial navigation / Crashpad init a brief beat before crashing.
        time.sleep(0.5)
        if proc.poll() is None and proc.pid > 0:
            if hasattr(signal, "SIGABRT"):
                os.kill(proc.pid, signal.SIGABRT)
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
