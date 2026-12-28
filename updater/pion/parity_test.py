#!/usr/bin/env python3
"""Cross-process and system integration gate for the pure-Pion Zan updater.

Exercises the compiled `updater/pion` binaries (updater, release tool, Windows
launcher, and Setup host) against real OS primitives:
  1. Production Ed25519 envelope verification and live macOS signed workflow.
  2. Streaming file and canonical bundle tree hashes (hardlinks, symlinks, reserved names).
  3. Cross-process POSIX lock interop (`flock` + `F_WRLCK`/`F_GETLK`) with installed updaters.
  4. Real HTTP/CONNECT/SOCKS5 release transport, retries, resumes, redirects, and proxy bypass.
  5. Bundle archive packing/unpacking (`tar.gz`/`zip`), 96 MiB streaming RSS cap, and tamper refusal.
  6. `zdelta-v1` delta build/inspect/apply, changed-base refusal, and shifted-image delta compactness.
  7. `zan-release-tool` CLI, `setup-pack` SFX trailer/signing/damage refusal, and Setup engine transactions.
  8. Windows PE resources/Authenticode, `ZanLauncher.exe`, legacy cleanup, restricted Job relaunch,
     and GUI Setup host pipe/silent/interactive/uninstall flows.
"""
from __future__ import annotations

import argparse
import base64
import gzip
import hashlib
import http.server
import io
import json
import os
import random
import select
import shutil
import socketserver
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.request
import zipfile
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PION_PKG_DIR = ROOT / "updater" / "pion"
LIVE_MANIFEST = "https://zan.bz/r/latest.json"
# Windows CryptoAPI's Cert:\CurrentUser\My store fails under concurrent New-SelfSignedCertificate calls.
_WIN_CERT_LOCK = threading.Lock()


def win_powershell_env() -> dict[str, str]:
    # Windows PowerShell 5.1 cannot autoload its security module with pwsh 7's module paths.
    return {k: v for k, v in os.environ.items() if k.upper() != "PSMODULEPATH"}


def run_concurrently(tasks, workers: int | None = None) -> list:
    """Run independent checks in threads and re-raise the first failure in task order."""
    if not tasks:
        return []
    with ThreadPoolExecutor(max_workers=min(len(tasks), workers or len(tasks))) as pool:
        futures = [pool.submit(task) for task in tasks]
        return [future.result() for future in futures]


def cpu_workers() -> int:
    if hasattr(os, "sched_getaffinity"):
        return max(1, len(os.sched_getaffinity(0)))
    return os.cpu_count() or 1


def run_bin(binary: Path, args: list[str], *, cwd: Path | None = None) -> tuple[int, bytes, bytes]:
    p = subprocess.run([str(binary), *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=str(cwd) if cwd else None)
    return p.returncode, p.stdout, p.stderr


def run_umask(binary: Path, args: list[str]) -> subprocess.CompletedProcess:
    """Run with umask 022, as a desktop session would."""
    return subprocess.run([str(binary), *args], capture_output=True, timeout=30, umask=0o022)


def write_file(p: Path, content: str) -> None:
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(content, encoding="utf-8")


def check_production_envelope(pion_bin: Path, path: Path, tmp: Path) -> int:
    envelope = json.loads(path.read_bytes())
    manifest = json.loads(base64.b64decode(envelope["signed"]))
    revoked_csv = ",".join(manifest.get("revokedKeyIds") or [])
    expected_ok = f"OK|{manifest['version']}|{envelope['sigs'][0]['keyId']}|release|{revoked_csv}\n".encode()
    if path.name == "production-v0.5.4.json":
        assert expected_ok == b"OK|0.5.4|zan-rel-2026-01|release|\n", expected_ok

    def expect(label, args, *, reason: bytes | None = None):
        rc, out, err = run_bin(pion_bin, args)
        if reason is None:
            assert (rc, out, err) == (0, expected_ok, b""), (label, rc, out, err, expected_ok)
        else:
            assert rc == 1 and out == b"" and reason in err, (label, rc, out, err, reason)

    published = int(datetime.fromisoformat(manifest["publishedAt"].replace("Z", "+00:00")).timestamp())
    expired = int(datetime.fromisoformat(manifest["expiresAt"].replace("Z", "+00:00")).timestamp()) + 1
    for label, now, high_ver, high_at, revoked, allow, reason in [
        ("verified", published, "", "", "", "0", None),
        ("expired", expired, "", "", "", "0", b"ERR_MANIFEST_EXPIRED"),
        ("renewal", expired, "", "", "", "1", None),
        ("future", published - 601, "", "", "", "0", b"ERR_INVALID_MANIFEST: future publishedAt"),
        ("rollback-version", published, "999.0.0", "", "", "0", b"ERR_ROLLBACK_REJECTED: version"),
        ("rollback-date", published, "", "2999-01-01T00:00:00Z", "", "0", b"ERR_ROLLBACK_REJECTED: publishedAt"),
        ("revoked-signers", published, "", "", ",".join(s["keyId"] for s in envelope["sigs"]), "0",
         b"manifest signature verification failed"),
    ]:
        args = ["verify-envelope", str(path), str(now), high_ver, high_at, revoked, allow]
        expect(f"{path.name}:{label}", args, reason=reason)

    # Prepending valid JSON whitespace changes the signed bytes, including for
    # decoders that would otherwise see the same fields and values.
    envelope["signed"] = base64.b64encode(b" " + base64.b64decode(envelope["signed"])).decode("ascii")
    tampered = tmp / "modified-signing-bytes.json"
    tampered.write_text(json.dumps(envelope), encoding="utf-8")
    expect(f"{path.name}:modified-payload", ["verify-envelope", str(tampered), str(published), "", "", "", "0"],
           reason=b"manifest signature verification failed")
    return 8


def check_tree_hashes(pion_bin: Path, tmp: Path) -> int:
    root = tmp / "bundle-tree"
    root.mkdir()
    checks = 0
    expected_empty = b"e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855\n"
    expected_darwin = b"14e72322db42dd1c3690cfd186bc8a6841958ef18b7e922a459104ff03d913e7\n"
    expected_win = b"a47563beef4080085833bde971936ead0812042f6fce27fe9d95fccda718f970\n"
    rc, empty_hash, err = run_bin(pion_bin, ["tree-hash", str(root), "darwin-arm64"])
    assert (rc, empty_hash) == (0, expected_empty), (rc, empty_hash, err)
    checks += 1

    (root / "empty").mkdir()
    binary = root / "Contents" / "MacOS" / "Chromium"
    binary.parent.mkdir(parents=True)
    blob = bytes(range(256)) * 4097
    binary.write_bytes(blob)
    binary.chmod(0o755)
    write_file(root / "résumé-🦉.txt", "utf-8 path")
    write_file(root / "Contents-note.txt", "")
    rc, out, err = run_bin(pion_bin, ["hash-file", str(binary)])
    expected_file_hash = f"{hashlib.sha256(blob).hexdigest()} {len(blob)}\n".encode()
    assert (rc, out) == (0, expected_file_hash), (rc, out, err)
    checks += 1

    if os.name != "nt":
        (root / "Contents" / "framework").symlink_to("MacOS/Chromium")
    for plat, expected in [
        ("darwin-arm64", expected_darwin),
        ("win32-x64", expected_win),
        (" WINDOWS-x64 ", expected_win),
    ]:
        rc, out, err = run_bin(pion_bin, ["tree-hash", str(root), plat])
        assert (rc, out) == (0, expected), (plat, rc, out, err)
        checks += 1

    if os.name != "nt":
        alias = tmp / "chromium-external-hardlink"
        os.link(binary, alias)
        assert run_bin(pion_bin, ["tree-hash", str(root), "darwin-arm64"])[0] == 1
        rc, installed_hash, err = run_bin(pion_bin, ["tree-hash-installed", str(root), "darwin-arm64"])
        assert (rc, installed_hash) == (0, expected_darwin), (rc, installed_hash, err)
        checks += 2
        alias.unlink()

        write_file(root / "NUL.txt", "")
        assert run_bin(pion_bin, ["tree-hash", str(root), "darwin-arm64"])[0] == 1
        checks += 1
        (root / "NUL.txt").unlink()

        (root / "root-alias").symlink_to(".")
        assert run_bin(pion_bin, ["tree-hash", str(root), "darwin-arm64"])[0] == 1
        checks += 1
        (root / "root-alias").unlink()

        nested = root / "Contents" / "Frameworks" / "Versions" / "A"
        nested.mkdir(parents=True)
        for label, target in [
            ("deep relative link outside bundle", "../../../../../outside-bundle"),
            ("absolute bundle link", str(tmp / "outside-bundle")),
        ]:
            link = nested / "alias"
            link.symlink_to(target)
            assert run_bin(pion_bin, ["tree-hash", str(root), "darwin-arm64"])[0] == 1, label
            link.unlink()
            checks += 1
    return checks


GO_LOCK_PROTOCOL = r"""
# The Go updater's state lock (lock_{unix,windows}), as installed Go updaters take it. Unix: an
# exclusive flock plus an F_WRLCK record lock, the holder's PID in the file,
# F_GETLK queries. Windows: LockFileEx on the first byte.
import ctypes, os, sys

sub, path = sys.argv[1], sys.argv[2]
os.makedirs(os.path.dirname(path), mode=0o700, exist_ok=True)
if os.name == "nt":
    import msvcrt
    fd = os.open(path, os.O_CREAT | os.O_RDWR, 0o600)
    try:
        msvcrt.locking(fd, msvcrt.LK_NBLCK, 1)
    except OSError:
        print("busy")
        sys.exit(0)
    print({"lock-try": "free", "setup-hold": "ready"}.get(sub, os.getpid()), flush=True)
    if sub != "lock-try":
        sys.stdin.buffer.read()
    sys.exit(0)
import fcntl

class Flock(ctypes.Structure):
    _fields_ = ([("l_start", ctypes.c_int64), ("l_len", ctypes.c_int64), ("l_pid", ctypes.c_int),
                 ("l_type", ctypes.c_short), ("l_whence", ctypes.c_short)] if sys.platform == "darwin" else
                [("l_type", ctypes.c_short), ("l_whence", ctypes.c_short), ("l_start", ctypes.c_int64),
                 ("l_len", ctypes.c_int64), ("l_pid", ctypes.c_int)])

if sub == "lock-owner":
    try:
        fd = os.open(path, os.O_RDONLY)
    except OSError:
        print("unlocked")
        sys.exit(0)
    query = Flock(l_type=fcntl.F_RDLCK)
    found = Flock.from_buffer_copy(fcntl.fcntl(fd, fcntl.F_GETLK, bytes(query)))
    if found.l_type == fcntl.F_UNLCK:
        print("unlocked")
    elif found.l_pid > 0:
        print(found.l_pid)
    else:
        text = open(path).read().strip()
        print(int(text) if text.isdigit() and int(text) > 0 else 0)
    sys.exit(0)
fd = os.open(path, os.O_CREAT | os.O_RDWR, 0o600)
try:
    fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
except BlockingIOError:
    print("busy")
    sys.exit(0)
try:  # Go ignores this result: Darwin's flock already conflicts with it
    fcntl.fcntl(fd, fcntl.F_SETLK, bytes(Flock(l_type=fcntl.F_WRLCK)))
except OSError:
    pass
if sub != "setup-hold":  # zan-setup's staging lock takes no PID
    os.ftruncate(fd, 0)
    os.pwrite(fd, b"%d\n" % os.getpid(), 0)
print({"lock-try": "free", "setup-hold": "ready"}.get(sub, os.getpid()), flush=True)
if sub != "lock-try":
    sys.stdin.buffer.read()
"""


def check_updater_locks(pion_bin: Path, tmp: Path) -> int:
    if os.name == "nt":
        return 0
    # Installed Go updaters take and query locks this way.
    peer_bin = tmp / "go-lock-protocol"
    peer_bin.write_text(f"#!{sys.executable}\n" + GO_LOCK_PROTOCOL, encoding="utf-8")
    peer_bin.chmod(0o755)
    checks = 0
    for holder_bin, observer in [(peer_bin, pion_bin), (pion_bin, peer_bin)]:
        path = str(tmp / f"{holder_bin.name}-relaunch.lock")
        holder = subprocess.Popen(
            [str(holder_bin), "lock-hold", path],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        try:
            if not select.select([holder.stdout], [], [], 10)[0]:
                raise AssertionError(f"{holder_bin.name} did not publish lock readiness")
            if holder.stdout.readline() != f"{holder.pid}\n".encode():
                raise AssertionError(f"{holder_bin.name} did not acquire its lock")
            for action, expected in [("lock-owner", str(holder.pid)), ("lock-try", "busy")]:
                p = subprocess.run([str(observer), action, path], capture_output=True)
                rc, out, err = p.returncode, p.stdout, p.stderr
                if (rc, out) != (0, f"{expected}\n".encode()):
                    raise AssertionError(f"{observer.name} {action}: {rc=} {out=!r} {err=!r}")
                checks += 1
        finally:
            # EOF releases our own fixture cooperatively. No signals are used.
            holder.stdin.close()
            code = holder.wait(timeout=10)
            err = holder.stderr.read()
            holder.stdout.close()
            holder.stderr.close()
            if code != 0:
                raise AssertionError(f"{holder_bin.name} lock fixture failed: {code=} {err=!r}")
        for action, expected in [("lock-owner", "unlocked"), ("lock-try", "free")]:
            p = subprocess.run([str(observer), action, path], capture_output=True)
            rc, out, err = p.returncode, p.stdout, p.stderr
            if (rc, out) != (0, f"{expected}\n".encode()):
                raise AssertionError(f"{observer.name} {action} after release: {rc=} {out=!r} {err=!r}")
            checks += 1
    return checks


@contextmanager
def release_server(respond):
    requests = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append((self.path, self.headers))
            status, headers, body = respond(len(requests) - 1, self.path, self.headers)
            self.send_response(status)
            for name, value in headers:
                self.send_header(name, value)
            self.end_headers()
            try:
                self.wfile.write(body)
            except (BrokenPipeError, ConnectionResetError):
                # Refusing a response before consuming its body closes the socket.
                pass

        do_CONNECT = do_GET

        def log_message(self, _format, *_args):
            pass

    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}", requests
        finally:
            server.shutdown()
            thread.join()


def check_release_transport(pion_bin: Path, tmp: Path) -> int:
    artifact_path = "releases/1.0.0/test.zip"
    payload = b"\x00\xffabcdefgh"
    digest = hashlib.sha256(payload).hexdigest()
    alternate_digest = hashlib.sha256(b"x" * len(payload)).hexdigest()
    partial = (200, [("Content-Length", "10"), ("ETag", '"first"')], payload[:3])
    limit = 2 * 1024 * 1024
    # Each case owns its servers and temp folders. Running them concurrently
    # overlaps the binaries' retry backoff without sharing any fixture.
    cases = []

    def call(args, home):
        # Isolate and inspect temp files for both successful and failed transfers.
        env = dict(os.environ, TMPDIR=str(home), TMP=str(home), TEMP=str(home))
        return subprocess.run([str(pion_bin), *args], capture_output=True, timeout=25, env=env)

    def artifact(*args, **kwargs):
        cases.append(lambda: artifact_case(*args, **kwargs))

    def artifact_case(label, responses, ranges, *, error="", expected_digest=digest, allow_http="1"):
        with tempfile.TemporaryDirectory(dir=tmp) as folder, release_server(
            lambda i, _path, _headers: responses[i] if i < len(responses) else (418, [], b""),
        ) as (url, seen):
            home = Path(folder)
            result = call(["fetch-artifact", url, artifact_path, expected_digest, "10", allow_http], home)
            if error:
                assert (result.returncode, result.stdout, result.stderr.decode()) == (1, b"", error + "\n"), (
                    label, result,
                )
            else:
                assert result.returncode == 0, (label, result)
                path = Path(os.fsdecode(result.stdout.rstrip(b"\n")))
                assert path.parent.resolve() == home.resolve(), (label, path)
                assert path.read_bytes() == payload, (label, path.read_bytes())
                path.unlink()
            assert list(home.iterdir()) == [], (label, list(home.iterdir()))
            offsets = [(headers.get("Range", ""), headers.get("If-Range", "")) for _, headers in seen]
            assert offsets == ranges, (label, offsets)
            assert all(path == "/" + artifact_path for path, _ in seen), (label, seen)
            assert all(h.get("Accept-Encoding") == "identity" for _, h in seen), (label, seen)
        return 1

    ok = (200, [("Content-Length", "10")], payload)
    suffix = (206, [("Content-Range", "bytes 3-9/10")], payload[3:])
    resume = ("bytes=3-", '"first"')
    initial = ("", "")
    artifact("binary body", [ok], [initial])
    artifact("strong ETag resume", [partial, suffix], [initial, resume])
    artifact(
        "weak ETag omitted from If-Range",
        [(200, [("Content-Length", "10"), ("ETag", 'W/"weak"')], payload[:3]), suffix],
        [initial, ("bytes=3-", "")],
    )
    artifact("ETag change restarts file and digest", [
        (200, [("Content-Length", "10"), ("ETag", '"first"')], b"old"),
        (200, [("Content-Length", "10"), ("ETag", '"second"')], payload),
    ], [initial, resume])
    for label, headers in (
        ("range shifted", [("Content-Range", "bytes 2-9/10")]),
        ("range wrong total", [("Content-Range", "bytes 3-9/11")]),
        ("range repeated", [("Content-Range", "bytes 3-9/10")] * 2),
        ("range absent", []),
    ):
        artifact(label, [partial, (206, headers, payload[3:])], [initial, resume],
                 error=f"invalid Content-Range for {artifact_path}")
    artifact("HTTP 416 terminal", [partial, (416, [], b"")], [initial, resume],
             error=f"GET {artifact_path}: HTTP 416")
    artifact("unexpected 206", [suffix], [initial], error=f"GET {artifact_path}: HTTP 206")
    artifact("429 and 503 share budget", [(429, [], b""), (503, [], b""), ok], [initial] * 3)
    artifact("body and status failures share budget", [partial, (429, [], b""), (503, [], b"")],
             [initial, resume, resume], error=f"GET {artifact_path}: HTTP 503")
    artifact("overflow declared", [(200, [("Content-Length", "11")], payload + b"!")], [initial],
             error=f"download size mismatch for {artifact_path}: got 11 want 10")
    artifact("overflow streamed", [(200, [], payload + b"!")], [initial],
             error=f"download size mismatch for {artifact_path}: got 11 want 10")
    artifact("wrong signed digest", [ok], [initial], expected_digest=alternate_digest,
             error=f"download sha256 mismatch for {artifact_path}: got {digest} want {alternate_digest}")
    artifact("production base requires HTTPS", [], [], allow_http="0", error="refusing non-HTTPS base URL")

    def latest(*args, **kwargs):
        cases.append(lambda: latest_case(*args, **kwargs))

    def latest_case(label, respond, paths, *, payload=b"envelope", error="", fallback=False):
        with release_server(respond) as (url, seen):
            bases = [url + "/missing", url + "/good///"] if fallback else [url]
            result = call(["fetch-latest", "1", *bases], tmp)
            if error:
                assert (result.returncode, result.stdout, result.stderr.decode()) == (1, b"", error + "\n"), (
                    label, result,
                )
            else:
                chosen = (url + "/good") if fallback else url
                expected = chosen.encode() + b"\n" + payload
                assert (result.returncode, result.stdout) == (0, expected), (label, result.stderr)
            assert [path for path, _ in seen] == paths, (label, seen)
            assert all(h.get("Cache-Control") == "no-cache" and not h.get("Range") for _, h in seen), (
                label, seen,
            )
        return 1

    envelope = (200, [], b"envelope")
    latest("manifest retry", lambda i, _path, _headers: [(429, [], b""), (500, [], b""), envelope][i],
           ["/latest.json"] * 3)
    latest("manifest failover pins selected base", lambda _i, path, _headers: (
        envelope if path == "/good/latest.json" else (404, [], b"")),
        ["/missing/latest.json", "/good/latest.json"], fallback=True)
    latest("accepted 2 MiB manifest", lambda *_: (200, [], b"x" * limit), ["/latest.json"], payload=b"x" * limit)
    latest("oversized streaming manifest", lambda *_: (200, [], b"x" * (limit + 1)), ["/latest.json"],
           error="latest.json exceeds maximum allowed size")
    compressed = gzip.compress(b"envelope")
    latest("gzip manifest", lambda *_: (200, [("Content-Encoding", "gzip")], compressed), ["/latest.json"])
    compressed_large = gzip.compress(b"x" * (limit + 1))
    latest("gzip manifest decompressed cap", lambda *_: (200, [("Content-Encoding", "gzip")], compressed_large),
           ["/latest.json"], error="latest.json exceeds maximum allowed size")
    overlong_gzip = [("Content-Encoding", "gzip"), ("Content-Length", str(limit + 1))]

    def overlong_gzip_case():
        with release_server(lambda *_: (200, overlong_gzip, b"")) as (url, seen):
            result = call(["fetch-latest", "1", url], tmp)
            assert (result.returncode, result.stdout, result.stderr) == (
                1, b"", b"latest.json exceeds maximum allowed size\n",
            ), result
            assert [path for path, _ in seen] == ["/latest.json"], seen
        return 1

    cases.append(overlong_gzip_case)
    latest("redirect two hops", lambda i, *_: (
        (302, [("Location", f"/hop-{i}")], b"") if i < 2 else envelope),
        ["/latest.json", "/hop-0", "/hop-1"])
    latest("redirect third hop refused", lambda i, *_: (307, [("Location", f"/hop-{i}")], b""),
           ["/latest.json", "/hop-0", "/hop-1"], error="GET latest.json: redirect refused")

    def cross_host_case():
        with release_server(lambda *_: envelope) as (other, cross_origin_requests):
            checks = latest_case("cross-host redirect refused",
                                 lambda *_: (302, [("Location", other + "/never-reached")], b""),
                                 ["/latest.json"], error="GET latest.json: redirect refused")
            assert cross_origin_requests == [], cross_origin_requests
        return checks

    cases.append(cross_host_case)
    return sum(run_concurrently(cases, 16))


def check_release_proxy(pion_bin: Path) -> int:
    # An HTTP CONNECT error exercises the proxy route without consulting DNS
    # or contacting the synthetic release origin.
    failure = (502, [], b"private proxy diagnostics")
    with release_server(lambda *_: failure) as (proxy, seen):
        env = {k: v for k, v in os.environ.items() if not k.lower().endswith("_proxy")}
        env.pop("REQUEST_METHOD", None)
        authenticated_proxy = proxy.replace("://", "://user:secret@", 1)
        for proxy_url in (proxy, authenticated_proxy):
            env["HTTPS_PROXY"] = proxy_url
            seen.clear()
            p = subprocess.run(
                [str(pion_bin), "fetch-latest", "0", "https://zan-updates.invalid"],
                capture_output=True, timeout=25, env=env,
            )
            assert (p.returncode, p.stdout, p.stderr) == (
                1, b"", b"GET latest.json: proxy connection failed\n",
            ), p
            assert [target for target, _ in seen] == ["zan-updates.invalid:443"] * 3, seen
            auth = "Basic " + base64.b64encode(b"user:secret").decode() if proxy_url == authenticated_proxy else None
            assert all(headers.get("Proxy-Authorization") == auth for _, headers in seen), seen

        # Loopback origins bypass HTTP_PROXY. Verify that the direct route is used.
        seen.clear()
        env["HTTP_PROXY"] = proxy
        with release_server(lambda *_: (200, [], b"envelope")) as (loopback, direct):
            p = subprocess.run(
                [str(pion_bin), "fetch-latest", "1", loopback],
                capture_output=True, timeout=25, env=env,
            )
            assert (p.returncode, p.stdout) == (0, loopback.encode() + b"\nenvelope"), p
            assert [target for target, _ in direct] == ["/latest.json"], direct
            assert seen == [], seen
    return 3 + check_socks_route(pion_bin, env)


def check_socks_route(pion_bin: Path, env: dict[str, str]) -> int:
    targets = []

    class SocksFixture(socketserver.StreamRequestHandler):
        def handle(self):
            self.connection.settimeout(8)
            version, count = self.rfile.read(2)
            assert version == 5 and 0 in self.rfile.read(count)
            self.wfile.write(b"\x05\x00")
            assert self.rfile.read(4) == b"\x05\x01\x00\x03"
            length = self.rfile.read(1)[0]
            host = self.rfile.read(length)
            port = int.from_bytes(self.rfile.read(2), "big")
            self.wfile.write(b"\x05\x00\x00\x01\x7f\x00\x00\x01\x00\x00")
            request = self.rfile.readline()
            targets.append((host, port, request.rstrip(b"\r\n")))
            while self.rfile.readline() not in (b"\r\n", b""):
                pass
            self.wfile.write(b"HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\nenvelope")

    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), SocksFixture) as server:
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
        thread.start()
        try:
            env = dict(env, HTTP_PROXY=f"socks5h://127.0.0.1:{server.server_address[1]}")
            base = "http://zan-updates.invalid"
            p = subprocess.run(
                [str(pion_bin), "fetch-latest", "1", base], capture_output=True, timeout=25, env=env,
            )
            assert (p.returncode, p.stdout) == (0, base.encode() + b"\nenvelope"), p
        finally:
            server.shutdown()
            thread.join()
    expected = (b"zan-updates.invalid", 80, b"GET /latest.json HTTP/1.1")
    assert targets == [expected], targets
    return 1


def check_updater_commands(pion_bin: Path, tmp: Path) -> int:
    profile = tmp / "command-profile"
    updates = profile / "updates"
    updates.mkdir(parents=True)
    user_data = ["--user-data-dir", str(profile)]
    code, out, err = run_bin(pion_bin, ["status", *user_data])
    assert (code, json.loads(out), err) == (0, {"state": "idle"}, b""), (code, out, err)
    assert run_bin(pion_bin, ["apply", *user_data]) == (2, b"", b"")
    status = {
        "state": "staged_app", "currentVersion": "0.5.3", "bundleVersion": "0.5.3",
        "availableVersion": "0.5.4", "layer": "delta", "downloadedBytes": 37,
        "fullArchiveBytes": 163, "checkedAt": "2026-12-17T06:00:00Z", "message": "Update ready",
    }
    (updates / "status.json").write_text(json.dumps(status), encoding="utf-8")
    code, out, err = run_bin(pion_bin, ["status", *user_data])
    assert code == 0 and not err and json.loads(out) == status, (code, out, err)

    # A fresh state file exits before checking the bundle or sleeping.
    (updates / "state.json").write_text(json.dumps({
        "lastCheckAt": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "deviceBucket": 0,
    }), encoding="utf-8")
    result = subprocess.run(
        [str(pion_bin), "check", *user_data, "--startup-delay", "30s", "--bundle-dir", str(profile / "missing")],
        capture_output=True, timeout=5,
    )
    assert (result.returncode, result.stdout, result.stderr) == (0, b"", b""), result
    assert run_bin(pion_bin, ["watch", *user_data]) == (0, b"", b"")
    return 5 + (check_windows_commands(pion_bin, tmp) if os.name == "nt" else 0)


def check_windows_relaunch(binary: Path, target: Path, profile: Path) -> None:
    import socket

    # Isolate the test wrapper in a Job whose default limits forbid breakaway.
    # The real updater must still start the target and let it run after close.
    wrapper = """
import ctypes, subprocess, sys
from ctypes import wintypes
k = ctypes.WinDLL("kernel32", use_last_error=True)
k.CreateJobObjectW.restype = wintypes.HANDLE
k.GetCurrentProcess.restype = wintypes.HANDLE
k.AssignProcessToJobObject.argtypes = (wintypes.HANDLE, wintypes.HANDLE)
job = k.CreateJobObjectW(None, None)
if not job or not k.AssignProcessToJobObject(job, k.GetCurrentProcess()):
    raise ctypes.WinError(ctypes.get_last_error())
sys.exit(subprocess.call(sys.argv[1:]))
"""
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(10)
        address = "127.0.0.1:" + str(listener.getsockname()[1])
        subprocess.run([sys.executable, "-c", wrapper, str(binary), "relaunch", "--target", str(target),
                        "--user-data-dir", str(profile)], env={**os.environ, "ZAN_TEST_ADDR": address},
                       check=True, timeout=15)
        conn, _ = listener.accept()
        with conn:
            conn.settimeout(5)
            with conn.makefile("rb") as stream:
                assert json.loads(stream.readline()) == ["--user-data-dir=" + str(profile)]


def check_machine_delta_pair(pion_bin: Path, tmp: Path) -> int:
    base, target = tmp / "machine-old", tmp / "machine-new"
    for folder, version in ((base, "0.5.4"), (target, "0.5.5")):
        folder.mkdir()
        (folder / "zan-version.json").write_text(json.dumps({"version": version}), encoding="utf-8")
        for name in ("chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "zan.ico"):
            (folder / name).write_bytes((name + version).encode())
    patch = tmp / "Zan-Delta-pion.zdelta"
    rc, sha, err = run_bin(pion_bin, ["build-delta", str(base), str(target), "win32-x64",
                                      "0.5.4", "0.5.5", str(patch)])
    assert rc == 0 and len(sha.strip()) == 64, (rc, err)
    dest = tmp / "Application-pion"
    cmd = ["apply-delta", str(base), str(patch), str(dest), sha.strip().decode()]
    rc, out, err = run_bin(pion_bin, cmd)
    assert rc == 0 and out.strip() == sha.strip(), (rc, err)
    assert all((dest / f.name).read_bytes() == f.read_bytes() for f in target.iterdir())
    browser = base / "chrome.exe"
    original = browser.read_bytes()
    browser.write_bytes(b"changed base")
    rejected = tmp / "rejected-pion"
    try:
        rc, _, _ = run_bin(pion_bin, [*cmd[:3], str(rejected), cmd[-1]])
        assert rc != 0 and not rejected.exists(), rc
    finally:
        browser.write_bytes(original)
    print("Windows machine delta build/apply and changed-base rejection passed")
    return 2


def check_setup_core(pion_bin: Path, tmp: Path) -> int:
    root = tmp / "setup-ownership"
    root.mkdir()
    marker = root / ".zan-installed"
    stage = ".staging-app-live"
    strict = {"format": "zan-manifest-v1", "version": "1", "appDir": "app-1",
              "ownedAppDirs": ["app-2", "app-2", "../app-3", "app-CON"],
              "ownedStagingDirs": [stage, ".staging-app-absent", ".staging-app-../bad"]}
    args = ["setup-owned", str(root)]

    def expect_owned(*, strict_flag: bool = False, apps: list[str] | None = None,
                     staging: list[str] | None = None, active: str = "") -> None:
        actual = json.loads(subprocess.check_output([str(pion_bin), *args]))
        assert actual.get("strict", False) == strict_flag, actual
        assert sorted(actual.get("apps", [])) == sorted(apps or []), actual
        assert sorted(actual.get("staging", [])) == sorted(staging or []), actual
        assert actual.get("active", "") == active, actual
        assert not (root / ".staging-app-absent.lock").exists()

    expect_owned()
    (root / "current.json").write_text('{"appDir":"app-99"}', encoding="utf-8")
    assert run_bin(pion_bin, args)[0] == 1
    marker.write_text(json.dumps(strict), encoding="utf-8")
    expect_owned(strict_flag=True, apps=["app-1", "app-2"], staging=[stage, ".staging-app-absent"])
    # Cross-process staging lock interop.
    hold = [sys.executable, "-c", GO_LOCK_PROTOCOL, "setup-hold"]
    with subprocess.Popen([*hold, root / (stage + ".lock")], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as holder:
        try:
            assert holder.stdout.readline().strip() == b"ready"
            expect_owned(strict_flag=True, apps=["app-1", "app-2"], staging=[stage, ".staging-app-absent"], active=stage)
            marker.write_text(json.dumps(dict(strict, ownedStagingDirs=[])), encoding="utf-8")
            expect_owned(strict_flag=True, apps=["app-1", "app-2"], staging=[], active="")
            marker.write_text("zan=1\r\n", encoding="utf-8")
            expect_owned(strict_flag=False, apps=["app-1"], staging=[], active=stage)
        finally:
            holder.stdin.close()
            assert holder.wait(timeout=10) == 0
    expect_owned(strict_flag=False, apps=["app-1"], staging=[], active="")
    print("Setup ownership and live cross-process staging lock checks passed")
    return 7


def check_setup_engine(pion_tool: Path, tmp: Path) -> int:
    # Only the test binary has a host that can install outside PF64. Do not
    # expose the temporary registry or ACL hooks as production command flags.
    work = tmp / "engine"
    package = work / "pion"
    shutil.copytree(PION_PKG_DIR, package)
    src = package / "src"
    helpers = (src / "setup_engine_test.pion").read_text(encoding="utf-8").split('\ntest "', 1)[0]
    (src / "setup_fixture.pion").write_text(helpers + r"""
fn fixture_cli(w : World, args : Array[String]) -> Result[Unit, String] {
  if args[1] == "setup-pipe" {
    let pipe = setup_pipe(w, true)
    setup_emit(pipe, SetupEvent::Progress(5, "ready", "begin"))?
    for i in 0..<500 {
      if pipe.cancelled() { return setup_emit(pipe, SetupEvent::Error("cancelled")) }
      sleep_ms(w, 10)
    }
    return Err("CANCEL timed out")
  }
  if args[1] == "setup-ui" {
    let file = fs_result(fs_ops::open_ro(args[2]))?
    let result = setup_extract_ui(w, file, path_dir(args[3]))
    let _ = file.close()
    let path = result?
    let copied = fs::copy_file_exclusive(w, path, args[3])
    let _ = fs::remove_all(w, path_dir(path))
    let _ = io_result(copied)?
    return Ok(())
  }
  let engine = setup_fixture(w, path_join(args[3], "Zan"), args[4] == "machine", args[5], [])
  if engine.machine && args[5] != "uninstall" {
    // The Windows transaction only retires backups in a protected machine tree.
    if os::is_windows() {
      win_result(win_ops::ensure_admin_only_dir(engine.root))?
    } else {
      let _ = io_result(fs::create_dir_all(w, engine.root))?
    }
    let _ = setup_machine_owned(w, engine.root)?
    return setup_install(w, engine, args[2], None)
  }
  setup_fixture_run(w, engine, args[2], args[5] == "uninstall")
}
""", encoding="utf-8")
    main = src / "main.pion"
    main.write_text(main.read_text(encoding="utf-8").split("pub fn main(", 1)[0] + r"""
pub fn main(w : World) -> Int {
  match fixture_cli(w, world_args(w)) {
    Ok(_) => 0
    Err(e) => { let _ = os::stderr_write_str(w, e + "\n"); 1 }
  }
}
""", encoding="utf-8")
    binary = work / ("fixture.exe" if os.name == "nt" else "fixture")
    subprocess.check_call([os.environ.get("PIONC", "pionc"), "build", "--locked", str(package), "-o", str(binary)])
    payload = work / "payload"
    (payload / "locales").mkdir(parents=True)
    (payload / "zan-version.json").write_text('{"version":"1.0.0"}', encoding="utf-8")
    stub, ui, own = work / "stub.exe", work / "ui", work / "own.exe"
    stub.write_bytes(fake_pe())
    ui.write_bytes(b"embedded UI")
    own.write_bytes(fake_sign(fake_pe(1024)))
    if os.name == "nt":
        # Reuse the genuine Windows PE and signed uninstaller from the pack checks.
        shutil.copyfile(tmp / "sfx-win" / "zan-setup.exe", stub)
        shutil.copyfile(tmp / "sfx-win" / "Uninstall.exe", own)
    packages = []
    payload_files = ("chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "zan.ico", "locales/en.pak")
    payload_hashes: dict[str, dict[str, str]] = {}
    for label in ("unsigned", "signed"):
        exe = work / (label + ".exe")
        hashes = {"zan-version.json": hashlib.sha256(b'{"version":"1.0.0"}').hexdigest()}
        for name in payload_files:
            content = (name + label).encode()
            (payload / name).write_bytes(content)
            hashes[name] = hashlib.sha256(content).hexdigest()
        payload_hashes[label] = hashes
        subprocess.check_call(
            [str(pion_tool), "setup-pack", "--stub", str(stub), "--ui", str(ui),
             "--src", str(payload), "--version", "1.0.0", "--out", str(exe),
             *(["--uninstaller", str(own)] if packages else [])],
            stdout=subprocess.DEVNULL,
        )
        if packages:
            if os.name == "nt":
                with _WIN_CERT_LOCK:
                    subprocess.check_call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                           "-File", tmp / "sfx-win" / "sign.ps1", exe], env=win_powershell_env())
            else:
                exe.write_bytes(fake_sign(exe.read_bytes()))
        out = work / f"{label}-ui"
        subprocess.check_call([str(binary), "setup-ui", str(exe), str(out)])
        assert out.read_bytes() == ui.read_bytes()
        packages.append(exe)

    def snapshot(root):
        files = {}
        for path in root.rglob("*"):
            if not path.is_file():
                continue
            data = path.read_bytes()
            if path.name == "current.json" or (path.name == ".zan-installed" and data.startswith(b"{")):
                data = json.loads(data)
                for key in ("ownedRootFiles", "ownedAppDirs"):
                    if key in data:
                        data[key].sort()
            files[path.relative_to(root).as_posix()] = data
        roles = {stub.read_bytes(): "stub", own.read_bytes(): "own"}
        return {name: roles.get(data) or hashlib.sha256(data).hexdigest() if isinstance(data, bytes) else data
                for name, data in files.items()}

    # No inherited console or preloaded CANCEL. The parent waits for the first
    # complete line before releasing the worker on the same two pipes as the UI.
    with subprocess.Popen([binary, "setup-pipe"], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as proc:
        with ThreadPoolExecutor(1) as reader:
            first = reader.submit(proc.stdout.readline)
            try:
                assert first.result(timeout=10) == b"PROGRESS\t5\tready\tbegin\n"
            finally:
                proc.stdin.write(b"CAN")
                proc.stdin.flush()
        out, _ = proc.communicate(b"CEL\r\n", timeout=10)
        assert proc.returncode == 0 and out == b"ERROR\tcancelled\n", (proc.returncode, out)
    checks = 3
    for scope in ("machine", "user"):
        previous = None
        pf = work / scope
        pf.mkdir(exist_ok=True)
        app_dir = "Application" if scope == "machine" else "app-1.0.0"
        for step, mode in enumerate(("install", "cancel", "fail", "install", "uninstall")):
            pkg_idx = int(step > 0)
            result = subprocess.run(
                [str(binary), "setup-engine", str(packages[pkg_idx]), str(pf), scope, mode],
                capture_output=True, timeout=60,
            )
            state = snapshot(pf / "Zan")
            assert result.returncode == int(mode in ("cancel", "fail")), (scope, mode, result.returncode, result.stderr)
            if mode in ("cancel", "fail"):
                assert state == previous, (scope, mode, "partial replacement")
            elif mode == "install":
                assert state["Uninstall.exe"] == ("own" if step else "stub"), state["Uninstall.exe"]
                expected_hashes = payload_hashes["signed" if pkg_idx else "unsigned"]
                expected_keys = {
                    ".zan-installed", "Uninstall.exe", "ZanLauncher.exe", "zan.ico",
                    *(f"{app_dir}/{rel}" for rel in expected_hashes),
                }
                if scope == "machine":
                    expected_keys.add("zan-updater.exe")
                else:
                    expected_keys.update({"current.json", ".install.lock"})
                assert set(state) == expected_keys, (scope, mode, set(state) ^ expected_keys)
                for rel, digest in expected_hashes.items():
                    key = f"{app_dir}/{rel}"
                    assert state.get(key) == digest, (scope, mode, key, state.get(key), digest)
                if scope == "machine":
                    marker_text = (pf / "Zan" / ".zan-installed").read_text(encoding="utf-8")
                    assert "zan=1.0.0\n" in marker_text and "layout=machine-application-v1\n" in marker_text, marker_text
                else:
                    assert state["current.json"] == {"version": "1.0.0", "appDir": "app-1.0.0"}, state["current.json"]
                    marker = state[".zan-installed"]
                    assert marker["format"] == "zan-manifest-v1" and marker["version"] == "1.0.0" and marker["appDir"] == "app-1.0.0", marker
                    assert "app-1.0.0" in marker["ownedAppDirs"] and "Uninstall.exe" in marker["ownedRootFiles"], marker
            else:
                assert set(state) == {"Uninstall.exe"}, (scope, list(state))
            previous = state
            checks += 1
    print("Setup UI, signed and unsigned install, cancellation, rollback and uninstall checks passed")
    return checks


RELAUNCH_TARGET_C = r"""
#include <winsock2.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>
/* The relaunch target: sends its arguments to %ZAN_TEST_ADDR% as one JSON array. */
int wmain(int argc, wchar_t **argv) {
  static char addr[64], out[1 << 16], arg[1 << 15];
  if (!GetEnvironmentVariableA("ZAN_TEST_ADDR", addr, sizeof addr)) return 2;
  char *colon = strrchr(addr, ':');
  if (!colon) return 2;
  *colon = 0;
  WSADATA wsa;
  if (WSAStartup(MAKEWORD(2, 2), &wsa)) return 2;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  struct sockaddr_in to = {0};
  to.sin_family = AF_INET;
  to.sin_port = htons((u_short)atoi(colon + 1));
  to.sin_addr.s_addr = inet_addr(addr);
  if (s == INVALID_SOCKET || connect(s, (struct sockaddr *)&to, sizeof to)) return 1;
  size_t n = 0;
  out[n++] = '[';
  for (int i = 1; i < argc; i++) {
    int len = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, arg, sizeof arg, NULL, NULL) - 1;
    if (i > 1) out[n++] = ',';
    out[n++] = '"';
    for (int j = 0; j < len && n < sizeof out - 8; j++) {
      if (arg[j] == '"' || arg[j] == '\\') out[n++] = '\\';
      out[n++] = arg[j];
    }
    out[n++] = '"';
  }
  out[n++] = ']';
  out[n++] = '\n';
  send(s, out, (int)n, 0);
  closesocket(s);
  return 0;
}
"""


def check_windows_commands(pion_bin: Path, tmp: Path) -> int:
    target = tmp / "Zan Launcher.exe"
    source = tmp / "relaunch_target.c"
    source.write_text(RELAUNCH_TARGET_C, encoding="utf-8")
    subprocess.check_call([shutil.which("clang") or "clang", "-O1", "-D_CRT_SECURE_NO_WARNINGS",
                           "-D_WINSOCK_DEPRECATED_NO_WARNINGS", str(source), "-lws2_32", "-o", str(target)])
    profile = tmp / ("Windows profile " + pion_bin.stem)
    (profile / "updates").mkdir(parents=True)
    data = ["--user-data-dir", str(profile)]
    check_windows_relaunch(pion_bin, target, profile)
    root = profile / "Zan"
    root.mkdir()
    pending = profile / "updates/pending.json"
    pending.write_text(json.dumps({"installPath": str(root), "method": "full"}))
    assert run_bin(pion_bin, ["apply", *data, "--install-root", str(root)]) == (0, b"", b"")
    assert run_bin(pion_bin, ["apply", *data, "--install-root", str(profile)])[0] == 1
    assert run_bin(pion_bin, ["machine-apply"])[0] == 2
    assert run_bin(pion_bin, ["machine-apply", "--envelope", str(pending)])[0] == 2
    args = ["machine-apply", "--envelope", str(pending), "--installer", str(target)]
    rc, _, err = run_bin(pion_bin, args)
    assert rc == 1 and b"PF64 root updater" in err, (rc, err)
    assert run_bin(pion_bin, [*args, "--delta", str(target)])[0] == 2
    rc, _, err = run_bin(pion_bin, [*args[:3], "--delta", str(target)])
    assert rc == 1 and b"PF64 root updater" in err, (rc, err)
    pending.write_text(json.dumps({"installPath": str(root), "method": "installer"}))
    assert run_bin(pion_bin, ["watch", *data, "--install-root", str(root)]) == (0, b"", b"")
    rc, _, err = run_bin(pion_bin, ["apply", *data])
    assert rc == 1 and b"another installation" in err, (rc, err)
    assert pending.exists() and target.exists()
    # A live parent must time out without ever starting the target.
    rc, _, err = run_bin(pion_bin, ["relaunch", *data, "--target", str(pion_bin),
                                    "--wait-pid", str(os.getpid()), "--timeout", "1ms"])
    assert rc == 1 and b"timed out waiting" in err, (rc, err)
    print("Windows relaunch in restricted Job, machine-apply argument, PF64 and delta guards passed")
    return 12 + check_machine_delta_pair(pion_bin, tmp) + check_setup_core(pion_bin, tmp)


def check_mac_signed_workflow(pion_bin: Path, live: Path, tmp: Path) -> int:
    if sys.platform != "darwin" or os.uname().machine != "arm64":
        return 0
    manifest = json.loads(base64.b64decode(json.loads(live.read_bytes())["signed"]))
    release = manifest["version"]
    artifact = manifest["platforms"]["darwin-arm64"]
    delta = next((d for d in artifact.get("deltas", []) if 0 < d["size"] < artifact["archive"]["size"] * 4 // 5), None)
    assert delta is not None, "production workflow fixture requires an eligible delta"

    root = tmp / "live-command-workflow"
    installed = root / "Zan.app"
    profile = root / "profile"
    staged = profile / "updates/staged"
    orphan = staged / ".zan-release-orphan" / "Zan.app"
    backup = root / ".Zan.app.backup-obsolete" / "Zan.app"
    version = installed / "Contents/Resources/zan-version.json"
    write_file(version, json.dumps({
        "version": delta["fromVersion"], "engineVersion": "parity-fixture", "platform": "darwin-arm64",
    }))
    write_file(orphan / "old", "abandoned stage")
    write_file(backup / "old", "previous backup")
    pending_file = profile / "updates/pending.json"
    status_file = profile / "updates/status.json"
    first_mount = root / "AppTranslocation/first/d/Zan.app"
    next_mount = root / "AppTranslocation/next/d/Zan.app"

    user_data = ["--user-data-dir", str(profile)]
    check = [str(pion_bin), "check", *user_data, "--force", "--bundle-dir", str(installed), "--install-root", ""]
    browser = subprocess.Popen(
        [sys.executable, "-c", "import sys; sys.stdin.buffer.read()"],
        stdin=subprocess.PIPE,
    )
    watcher = None
    try:
        watcher = subprocess.Popen(
            [*check, "--running-bundle-dir", str(first_mount), "--watch-pid", str(browser.pid)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        deadline = time.monotonic() + 180
        pending = None
        while time.monotonic() < deadline and watcher.poll() is None:
            if pending_file.exists() and json.loads(status_file.read_bytes())["state"] == "staged_app":
                rc, out, err = run_bin(pion_bin, ["lock-try", str(profile / "updates/check.lock")])
                if (rc, out, err) == (0, b"free\n", b""):
                    pending = json.loads(pending_file.read_bytes())
                    break
            time.sleep(0.15)
        assert pending is not None and watcher.poll() is None, "check lock must be free while watching"
        assert pending["method"] == "full", pending
        assert pending["version"] == release and pending["runningBundlePath"] == str(first_mount), pending
        assert not orphan.parent.exists() and not backup.parent.exists()
        for mount, expected in ((str(next_mount), str(next_mount)), ("", "")):
            result = subprocess.run([*check, "--running-bundle-dir", mount], capture_output=True, timeout=30)
            assert result.returncode == 0, (result.returncode, result.stderr)
            reused = json.loads(pending_file.read_bytes())
            assert reused["stagedPath"] == pending["stagedPath"], reused
            assert reused.get("runningBundlePath", "") == expected, reused
    finally:
        browser.stdin.close()
        assert browser.wait(timeout=10) == 0
        if watcher is not None:
            _, err = watcher.communicate(timeout=120)
            assert watcher.returncode == 0, err

    status = json.loads(status_file.read_bytes())
    assert status["state"] == "up_to_date" and status["currentVersion"] == release, status
    assert json.loads(version.read_bytes())["version"] == release
    assert not pending_file.exists() and not Path(pending["stagedPath"]).parent.exists()
    print(f"UPDATER_SIGNED_WORKFLOW_PASS from={delta['fromVersion']} to={release} full_bytes={pending['downloadedBytes']}")
    return 4


def check_bundle_archives(pion_bin: Path, tmp: Path) -> int:
    def check_format(format_name: str, platform: str) -> int:
        name = "Zan.app" if format_name == "tar.gz" else "Zan"
        source = tmp / ("source-" + format_name) / name
        (source / "bin").mkdir(parents=True)
        (source / "bin" / "tool").write_bytes(b"test\x00\xff")
        (source / "bin" / "tool").chmod(0o755)
        (source / "empty").mkdir()
        (source / "zero").write_bytes(b"")
        (source / "blob").write_bytes(b"\x00" * (8 * 1024 * 1024))
        (source / "assets").mkdir()
        (source / "assets" / ("x" * 140)).write_text("portable long name", encoding="utf-8")
        if format_name == "tar.gz":
            (source / "tool-link").symlink_to("bin/tool")

        archive = tmp / f"from-pion.{format_name}"
        rc, out, err = run_bin(pion_bin, ["pack-archive", format_name, str(source), str(archive)])
        assert (rc, out) == (0, b""), (format_name, err)
        result = tmp / f"pion-extract-{format_name}"
        extracted = run_umask(pion_bin, ["extract-archive", format_name, str(archive), str(result)])
        assert (extracted.returncode, extracted.stdout) == (0, b""), (format_name, extracted.stderr)
        assert (result / "empty").is_dir(), format_name
        assert (result / "zero").read_bytes() == b"", format_name
        mode = (result / "bin" / "tool").stat().st_mode & 0o777
        assert mode == 0o755, (format_name, oct(mode))
        if format_name == "tar.gz":
            assert os.readlink(result / "tool-link") == "bin/tool"
        rc_ref, ref, ref_err = run_bin(pion_bin, ["tree-hash", str(source), platform])
        rc_hash, actual, actual_err = run_bin(pion_bin, ["tree-hash", str(result), platform])
        assert (rc_ref, rc_hash) == (0, 0) and actual == ref, (ref_err, actual_err, ref, actual)

        # Pion archives are deterministic and readable by the Python standard library.
        again = tmp / f"from-pion-again.{format_name}"
        assert run_bin(pion_bin, ["pack-archive", format_name, str(source), str(again)]) == (0, b"", b"")
        assert again.read_bytes() == archive.read_bytes(), format_name
        if format_name == "zip":
            with zipfile.ZipFile(again) as zf:
                assert zf.testzip() is None
                names = zf.namelist()
        else:
            with tarfile.open(again, "r:gz") as tf:
                names = [m.name + ("/" if m.isdir() else "") for m in tf.getmembers()]
        assert names[0] == name + "/" and names[1:] == sorted(names[1:]), names
        kept = again.read_bytes()
        assert run_bin(pion_bin, ["pack-archive", format_name, str(source), str(again)])[0] == 1
        assert again.read_bytes() == kept, "an existing output file is left unchanged"
        return 2

    formats = (("tar.gz", "darwin-arm64"), ("zip", "win32-x64"))
    checks = sum(run_concurrently(
        [lambda f=fmt, p=plat: check_format(f, p) for fmt, plat in formats],
        workers=min(len(formats), cpu_workers()),
    ))

    # Windows archives carry no links; the writer refuses rather than dropping one.
    linked = tmp / "linked-zip" / "Zan"
    linked.mkdir(parents=True)
    (linked / "index").write_bytes(b"x")
    (linked / "alias").symlink_to("index")
    refused = tmp / "linked.zip"
    rc, _, err = run_bin(pion_bin, ["pack-archive", "zip", str(linked), str(refused)])
    assert rc == 1 and b"cannot contain links" in err and not refused.exists(), (rc, err)
    checks += 1
    checks += check_pack_streaming(pion_bin, tmp)

    def bad_archive(path, format_name, reason=None):
        nonlocal checks
        dest = tmp / (path.name + "-extract")
        rc, out, stderr = run_bin(pion_bin, ["extract-archive", format_name, str(path), str(dest)])
        assert (rc, out) == (1, b""), (path.name, rc, out, stderr)
        if reason is not None:
            assert reason in stderr, (path.name, stderr)
        assert not dest.exists() and not list(tmp.glob(".zan-unpack-*")), (path.name, stderr)
        checks += 1

    link = zipfile.ZipInfo("Zan/link")
    link.create_system = 3
    link.external_attr = 0o120777 << 16
    for tag, entries in (
        ("traversal", [("Zan/../outside", b"isolated fixture")]),
        ("link", [(link, "file")]),
        ("collision", [("Zan/FILE", b"first"), ("Zan/file", b"second")]),
        ("checksum", [("Zan/file", b"original content")]),
    ):
        path = tmp / f"{tag}.zip"
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_STORED) as archive:
            for name, data in entries:
                archive.writestr(name, data)
        if tag == "checksum":
            path.write_bytes(path.read_bytes().replace(b"original content", b"modified content", 1))
        bad_archive(path, "zip")
        assert not (tmp / "outside").exists()

    def bad_tar(tag, entries, **expect):
        path = tmp / f"{tag}.tar.gz"
        with tarfile.open(path, "w:gz") as archive:
            for name, kind, value in entries:
                info = tarfile.TarInfo("Zan.app/" + name)
                info.type = kind
                if kind == tarfile.REGTYPE:
                    info.size = len(value)
                    archive.addfile(info, io.BytesIO(value))
                else:
                    info.linkname = value
                    archive.addfile(info)
        bad_archive(path, "tar.gz", **expect)

    bad_tar("outside-link", [("deep/link", tarfile.SYMTYPE, "../../outside")])
    bad_tar("linked-parent", [("payload", tarfile.DIRTYPE, ""), ("alias", tarfile.SYMTYPE, "payload"),
                              ("alias/child", tarfile.REGTYPE, b"new")])
    for tag, kind, target in (("hard-link", tarfile.LNKTYPE, "Zan.app/payload"), ("fifo", tarfile.FIFOTYPE, "")):
        bad_tar(tag, [("payload", tarfile.REGTYPE, b"data"), (tag, kind, target)], reason=b"disallowed tar entry type")

    oversized = tmp / "oversized-entry.tar.gz"
    header = tarfile.TarInfo("Zan.app/payload")
    header.size = (2 << 30) + 1
    # The entry-size limit must reject the header before requesting a payload.
    oversized.write_bytes(gzip.compress(header.tobuf(format=tarfile.USTAR_FORMAT)))
    bad_archive(oversized, "tar.gz", reason=b"exceeds max")

    special_mode = tmp / "special-mode.tar.gz"
    with tarfile.open(special_mode, "w:gz") as archive:
        tool = tarfile.TarInfo("Zan.app/tool")
        tool.size = 4
        tool.mode = 0o6755
        archive.addfile(tool, io.BytesIO(b"tool"))
    dest = tmp / "special-mode-extract"
    result = run_umask(pion_bin, ["extract-archive", "tar.gz", str(special_mode), str(dest)])
    assert result.returncode == 0 and result.stdout == b"", result
    mode = (dest / "tool").stat().st_mode & 0o7777
    assert mode == 0o755, oct(mode)
    checks += 1

    for fmt, missing in (("zip", 8), ("tar.gz", 6)):
        cut = tmp / f"truncated.{fmt}"
        cut.write_bytes((tmp / f"from-pion.{fmt}").read_bytes()[:-missing])
        bad_archive(cut, fmt)

    bad_gzip = tmp / "crc.tar.gz"
    broken = bytearray((tmp / "from-pion.tar.gz").read_bytes())
    broken[-8] ^= 1
    bad_gzip.write_bytes(broken)
    bad_archive(bad_gzip, "tar.gz")
    return checks


def check_pack_streaming(pion_bin: Path, tmp: Path) -> int:
    """A large file is streamed: peak memory stays far below its size."""
    size = 96 << 20
    probe = (
        "import resource, subprocess, sys\n"
        "code = subprocess.run(sys.argv[1:]).returncode\n"
        "print(code, resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)\n"
    )

    def run_one(format_name: str, platform: str) -> str:
        source = tmp / f"large-{format_name}" / "Zan"
        (source / "bin").mkdir(parents=True)
        with open(source / "bin" / "payload", "wb") as payload:
            payload.write(random.Random(51).randbytes(1 << 20))
            payload.truncate(size)
        archive = tmp / f"large.{format_name}"
        run = subprocess.run([sys.executable, "-c", probe, str(pion_bin), "pack-archive", format_name,
                              str(source), str(archive)], capture_output=True, timeout=600)
        code, peak = map(int, run.stdout.split())
        peak_bytes = peak if sys.platform == "darwin" else peak * 1024
        assert code == 0 and peak_bytes < size // 2, (format_name, code, peak_bytes, run.stderr)
        result = tmp / f"large-extract-{format_name}"
        rc, out, err = run_bin(pion_bin, ["extract-archive", format_name, str(archive), str(result)])
        assert (rc, out) == (0, b""), (format_name, err)
        hashes = [run_bin(pion_bin, ["tree-hash", str(root), platform]) for root in (source, result)]
        assert hashes[0][0] == 0 and hashes[0] == hashes[1], (format_name, hashes)
        shutil.rmtree(source.parent)
        shutil.rmtree(result)
        archive.unlink()
        return f"PACK_STREAM_PEAK format={format_name} input_bytes={size} peak_rss_bytes={peak_bytes}"

    formats = (("tar.gz", "darwin-arm64"), ("zip", "win32-x64"))
    for line in run_concurrently(
        [lambda f=fmt, p=plat: run_one(f, p) for fmt, plat in formats],
        workers=min(len(formats), cpu_workers()),
    ):
        print(line, flush=True)
    return 2


def check_release_tool(pion_tool: Path, tmp: Path) -> int:
    """Exercise the `zan-release-tool` CLI subcommands end to end."""
    root = tmp / "release-tool"
    root.mkdir()
    checks = 0

    def call(args, env=None):
        return subprocess.run(
            [str(pion_tool), *args], capture_output=True, timeout=300,
            env=None if env is None else {**os.environ, **env},
        )

    # Usage errors exit 2; command errors exit 1 with distinct reasons.
    for args, code, reason in (
        ([], 2, b"usage"),
        (["no-such"], 2, b"no-such"),
        (["tree-hash", "--bogus"], 2, b"--bogus"),
        (["tree-hash"], 1, b"--dir is required"),
        (["delta", "--old-dir", "a"], 1, b"all flags"),
        (["extract-archive", "--archive", "a.rar", "--out-dir", str(root / "x")], 1, b"unsupported archive format"),
    ):
        result = call(args)
        assert result.returncode == code and not result.stdout and reason in result.stderr.lower(), (args, result, reason)
        checks += 1

    # Keys are 64-byte Ed25519 keys whose public half is printed.
    key_path = root / "keys" / "release.key"
    result = call(["keygen", "--out-priv", str(key_path), "--key-id", "zan-rel-test"])
    assert result.returncode == 0, result
    printed = json.loads(result.stdout)
    private = base64.b64decode(key_path.read_text())
    assert sorted(printed) == ["keyId", "privPath", "publicKey"] and printed["keyId"] == "zan-rel-test"
    assert len(private) == 64 and base64.b64decode(printed["publicKey"]) == private[32:]
    assert key_path.stat().st_mode & 0o777 == 0o600
    checks += 1

    # Signing is deterministic: the same manifest and key give identical envelopes.
    manifest = {
        "version": "0.5.5", "engineVersion": "0.5.5-m160", "minBinaryVersion": "0.5.0",
        "publishedAt": "2026-12-16T12:00:00Z", "expiresAt": "2027-01-15T12:00:00Z", "rolloutPercent": 0,
        "platforms": {"darwin-arm64": {
            "installer": {"url": "releases/0.5.5/Zan.dmg", "sha256": "a" * 64, "size": 3},
            "archive": {"url": "releases/0.5.5/Zan.tar.gz", "sha256": "b" * 64, "size": 2},
            "treeSha256": "c" * 64,
        }},
    }
    fixed = root / "fixed.json"
    fixed.write_text(json.dumps(manifest), encoding="utf-8")
    loose = root / "loose.json"
    loose.write_text(json.dumps({k: v for k, v in manifest.items()
                                 if k not in ("publishedAt", "expiresAt", "rolloutPercent")}), encoding="utf-8")
    outputs = []
    for idx in (0, 1):
        out = root / f"signed-{idx}" / "latest.json"
        result = call(["build-manifest", "--in", str(fixed), "--out", str(out), "--priv-key-file", str(key_path)])
        assert (result.returncode, result.stdout) == (0, b""), result
        outputs.append(out.read_bytes())
    assert outputs[0] == outputs[1], outputs
    checks += 1

    secret = base64.b64encode(private[:32]).decode()
    out_env = root / "env-signed.json"
    result = call(["build-manifest", "--in", str(loose), "--out", str(out_env), "--ttl-days", "3"],
                  env={"ZAN_UPDATE_SIGNING_KEY": secret})
    assert result.returncode == 0, result
    payload = json.loads(base64.b64decode(json.loads(out_env.read_text())["signed"]))
    published = datetime.fromisoformat(payload.pop("publishedAt").replace("Z", "+00:00"))
    expires = datetime.fromisoformat(payload.pop("expiresAt").replace("Z", "+00:00"))
    assert (expires - published).total_seconds() == 3 * 86400, payload
    assert payload["rolloutPercent"] == 100 and payload["channel"] == "stable" and payload["schemaVersion"] == 1
    checks += 1

    live = root / "signed-0" / "latest.json"
    for extra, code, reason in (
        ([], 1, b"refusing to publish version 0.5.5 <= current live version 0.5.5"),
        (["--allow-same-version"], 0, None),
    ):
        res = call(["build-manifest", "--in", str(fixed), "--out", str(root / "again.json"),
                    "--priv-key-file", str(key_path), "--prev-envelope", str(live), *extra])
        assert res.returncode == code and (reason is None or reason in res.stderr), (extra, res)
        checks += 1
    bad_key = root / "short.key"
    bad_key.write_text(base64.b64encode(b"k" * 31).decode(), encoding="utf-8")
    bad_key_res = call(["build-manifest", "--in", str(fixed), "--out", str(root / "bad.json"), "--priv-key-file", str(bad_key)])
    assert bad_key_res.returncode == 1 and b"invalid Ed25519 private key length" in bad_key_res.stderr, bad_key_res
    checks += 1

    # Verification prints the signed manifest bytes of a production envelope.
    snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
    verified = call(["verify-envelope", "--in", str(snapshot), "--allow-expired"])
    assert verified.returncode == 0 and json.loads(verified.stdout)["version"] == "0.5.4", verified
    tampered = root / "tampered.json"
    envelope = json.loads(snapshot.read_text())
    envelope["sigs"][0]["sig"] = base64.b64encode(b"\0" * 64).decode()
    tampered.write_text(json.dumps(envelope), encoding="utf-8")
    tampered_res = call(["verify-envelope", "--in", str(tampered), "--allow-expired"])
    assert tampered_res.returncode == 1 and b"manifest signature verification failed" in tampered_res.stderr, tampered_res
    untrusted_res = call(["verify-envelope", "--in", str(live)])
    assert untrusted_res.returncode == 1 and b"manifest signature verification failed" in untrusted_res.stderr, untrusted_res
    checks += 2

    old = root / "old" / "Zan.app"
    new = root / "new" / "Zan.app"
    for base in (old, new):
        (base / "bin").mkdir(parents=True)
    previous = random.Random(17).randbytes(256 * 1024)
    (old / "bin" / "core").write_bytes(previous)
    (new / "bin" / "core").write_bytes(previous[:100000] + b"changed" + previous[100000:])
    (old / "same").write_bytes(b"same bytes")
    (new / "same").write_bytes(b"same bytes")
    (new / "added").write_bytes(b"added")
    (new / "link").symlink_to("same")
    patch = root / "deltas" / "pion.zdelta"
    result = call(["delta", "--old-dir", str(old), "--new-dir", str(new), "--platform", "darwin-arm64",
                   "--from-version", "0.5.4", "--to-version", "0.5.5", "--out", str(patch)])
    assert result.returncode == 0, result
    stats = json.loads(result.stdout)
    assert list(stats) == ["DeltaSHA256", "DeltaSize", "FromTreeSHA", "ToTreeSHA", "CopiedFiles",
                           "PatchedFiles", "AddedFiles", "CopiedBytes", "PatchedBytes", "AddedBytes"], stats
    assert stats["DeltaSHA256"] == hashlib.sha256(patch.read_bytes()).hexdigest()
    assert stats["DeltaSize"] == patch.stat().st_size
    assert stats["PatchedFiles"] == 1 and stats["AddedFiles"] == 1 and stats["CopiedFiles"] == 1, stats
    target = stats["ToTreeSHA"]
    # Engine sync keeps a `.sha256` marker in the base; scripts pre-create the output.
    marked = root / "old-marked" / "Zan.app"
    shutil.copytree(old, marked, symlinks=True)
    (marked / ".sha256").write_text(stats["FromTreeSHA"] + "\n", encoding="utf-8")
    apply = ["apply-delta", "--old-dir", str(marked), "--delta", str(patch)]
    for pinned in (True, False):
        if pinned:
            out = root / "applied" / "pinned"
            out.mkdir(parents=True)
        else:
            out = root / "applied" / "nested" / "unpinned" / "out"
        args = [*apply, "--out-dir", str(out)]
        result = call(args + (["--expected-tree-sha256", target] if pinned else []))
        printed = json.loads(result.stdout) if result.returncode == 0 else {}
        assert sorted(printed) == ["elapsedSec", "toTreeSha256"] and printed["toTreeSha256"] == target, (pinned, result)
    wrong = call([*apply, "--out-dir", str(root / "applied" / "wrong"), "--expected-tree-sha256", "0" * 64])
    assert wrong.returncode == 1 and b"does not match signed tree digest" in wrong.stderr, wrong
    checks += 1

    # Archive extraction and tree hashes agree for both bundle formats.
    for name, platform, suffix in (("Zan.app", "darwin-arm64", ".tar.gz"), ("Zan", "win32-x64", ".zip")):
        archive = root / f"bundle{suffix}"
        if suffix == ".zip":
            with zipfile.ZipFile(archive, "w") as out:
                out.writestr("Zan/bin/core", previous)
                out.writestr("Zan/same", b"same bytes")
            extracted = root / "extract-nested" / f"out{suffix}"
        else:
            with tarfile.open(archive, "w:gz") as out:
                out.add(new, arcname=name)
            extracted = root / f"extract{suffix}"
            extracted.mkdir()
        result = call(["extract-archive", "--archive", str(archive), "--out-dir", str(extracted)])
        assert (result.returncode, result.stdout) == (0, b""), result
        tree_res = call(["tree-hash", "--platform", platform, "--dir", str(extracted)])
        assert tree_res.returncode == 0 and len(tree_res.stdout.strip()) == 64, tree_res
        if suffix == ".tar.gz":
            assert tree_res.stdout.strip().decode() == target, (tree_res.stdout, target)
        checks += 1
    return checks


def fake_pe(size: int = 4096, checksum: int = 0) -> bytearray:
    """A minimal PE32+ image header: enough for the stub and signature checks."""
    image = bytearray(size)
    image[0:2] = b"MZ"
    image[0x3C:0x40] = (0x80).to_bytes(4, "little")
    image[0x80:0x84] = b"PE\0\0"
    image[0x80 + 20:0x80 + 22] = (240).to_bytes(2, "little")  # SizeOfOptionalHeader
    image[0x98:0x9A] = (0x20B).to_bytes(2, "little")
    image[0x98 + 64:0x98 + 68] = checksum.to_bytes(4, "little")
    image[0x98 + 108:0x98 + 112] = (16).to_bytes(4, "little")  # NumberOfRvaAndSizes
    return image


def fake_sign(data: bytes) -> bytes:
    """Append a well-formed certificate table as a signer would and point the header at it."""
    signed = bytearray(data) + b"\0" * ((8 - len(data) % 8) % 8)
    table = (24).to_bytes(4, "little") + (0x200).to_bytes(2, "little") + (2).to_bytes(2, "little") + b"x" * 16
    entry = 0x98 + 112 + 4 * 8
    signed[entry:entry + 4] = len(signed).to_bytes(4, "little")
    signed[entry + 4:entry + 8] = len(table).to_bytes(4, "little")
    return bytes(signed + table)


def pe_cert_size(data: bytes) -> int:
    """Size of a PE image's certificate table (data directory 4), 0 when it carries none."""
    pe = int.from_bytes(data[0x3C:0x40], "little")
    opt = pe + 24
    entry = opt + (112 if data[opt:opt + 2] == b"\x0b\x02" else 96) + 4 * 8
    return int.from_bytes(data[entry + 4:entry + 8], "little")


def sfx_trailer(path: Path) -> dict:
    data = path.read_bytes()
    entry = 0x98 + 112 + 4 * 8
    cert = int.from_bytes(data[entry:entry + 4], "little") if data[:2] == b"MZ" else 0
    end = len(data) if cert == 0 else cert - next(p for p in range(8) if data[cert - p - 144:cert - p - 136] == b"ZANSFX02")
    raw = data[end - 144:end]
    num = lambda at: int.from_bytes(raw[at:at + 8], "little")
    return {"version": raw[8:40].rstrip(b"\0").decode(), "ui_offset": num(40), "ui_size": num(48),
            "payload_offset": num(88), "payload_size": num(96), "uncompressed": num(104)}


def check_setup_pack(pion_bin: Path, pion_tool: Path, tmp: Path) -> int:
    """Exercise `zan-release-tool setup-pack` packing, verification, extraction, and tamper refusal."""
    root = tmp / "setup-pack"
    src = root / "src"
    (src / "Application" / "locales").mkdir(parents=True)
    (src / "Application" / "chrome.exe").write_bytes(random.Random(3).randbytes(12000))
    (src / "Application" / "locales" / "en-US.pak").write_bytes(b"strings" * 1000)
    (src / "Application" / "empty.bin").write_bytes(b"")
    # Compresses well, so the declared size exceeds the installer's own size.
    (src / "Application" / "resources.pak").write_bytes(b"\0" * 2_000_000)
    (src / "ZanLauncher.exe").write_bytes(bytes(fake_pe()))
    stub = root / "stub.exe"
    stub.write_bytes(bytes(fake_pe(8192)))
    ui = root / "ui.exe"
    ui.write_bytes(random.Random(4).randbytes(6000) + b"ui" * 20000)
    signed_uninstaller = root / "Uninstall.exe"
    signed_uninstaller.write_bytes(fake_sign(bytes(fake_pe())))
    checks = 0

    def pion_run(args):
        return subprocess.run([str(pion_tool), "setup-pack", *args], capture_output=True, timeout=300)

    packed = {}
    for kind, extra in (("plain", []), ("own", ["--uninstaller", str(signed_uninstaller)])):
        out = root / f"pion-{kind}" / "Zan-Setup.exe"
        result = pion_run(["--stub", str(stub), "--ui", str(ui), "--src", str(src), "--version", "0.5.6", "--out", str(out), *extra])
        assert result.returncode == 0 and result.stdout.startswith(f"Packed {out} (version=0.5.6, ui=".encode()), (kind, result)
        packed[kind] = out
        trailer = sfx_trailer(out)
        assert trailer["version"] == "0.5.6" and trailer["ui_offset"] == len(stub.read_bytes()), (kind, trailer)
        assert trailer["uncompressed"] > 2_000_000 and trailer["payload_size"] < trailer["uncompressed"], (kind, trailer)
        assert out.read_bytes()[:len(stub.read_bytes())] == stub.read_bytes()
        checks += 1

    # Verify and extract the unsigned installer.
    installer = packed["plain"]
    verified = pion_run(["--verify", str(installer), "--version", "0.5.6"])
    assert verified.returncode == 0 and b"signed=false, Uninstall.exe=the stub, cut out at install time" in verified.stdout, verified
    pion_out = root / "pion-extract"
    assert run_bin(pion_bin, ["sfx-extract", str(installer), str(pion_out)]) == (0, b"", b"")
    hashes = [run_bin(pion_bin, ["tree-hash", str(root_dir), "win32-x64"]) for root_dir in (src, pion_out)]
    assert hashes[0][0] == 0 and hashes[0] == hashes[1], hashes
    checks += 2

    # Signing: a signed installer must carry its own signed Uninstall.exe.
    for kind, ok in (("own", True), ("plain", False)):
        signed = root / f"signed-{kind}.exe"
        signed.write_bytes(fake_sign(packed[kind].read_bytes()))
        res = pion_run(["--verify", str(signed), "--require-signature"])
        assert (res.returncode == 0) == ok, (kind, res)
        if ok:
            assert b"signed=true, Uninstall.exe=the payload's own signed file" in res.stdout, res
        checks += 1

    # Refuse damaged or mismatched installers.
    base = packed["plain"].read_bytes()
    cases = {
        "version": (base, ["--version", "0.5.7"]),
        "unsigned-required": (base, ["--require-signature"]),
        "payload-byte": (base[:-200] + bytes([base[-200] ^ 1]) + base[-199:], []),
        "trailer-cut": (base[:-1], []),
        "stub-checksum": (base[:0xD8] + (0x1234).to_bytes(4, "little") + base[0xDC:], []),
        "gap-after-trailer": (fake_sign(base + b"\1"), []),
        "version-zero": (base[:-131] + b"\0EVIL" + base[-126:], []),
    }
    for name, (data, extra) in cases.items():
        bad = root / f"bad-{name}.exe"
        bad.write_bytes(data)
        res = pion_run(["--verify", str(bad), *extra])
        assert res.returncode != 0, (name, res)
        checks += 1
    signed_stub = root / "signed-stub.exe"
    signed_stub.write_bytes(fake_sign(stub.read_bytes()))
    collide = root / "collide"
    shutil.copytree(src, collide)
    (collide / "uninstall.exe").write_bytes(b"x")
    for name, args in (("signed stub", ["--stub", str(signed_stub), "--src", str(src)]),
                       ("bad version", ["--stub", str(stub), "--src", str(src), "--version", "../x"]),
                       ("second uninstaller", ["--stub", str(stub), "--src", str(collide), "--uninstaller", str(signed_uninstaller)])):
        if "--version" not in args:
            args = [*args, "--version", "0.5.6"]
        res = pion_run([*args, "--out", str(root / "refused-pion.exe")])
        assert res.returncode != 0 and not (root / "refused-pion.exe").exists(), (name, res)
        checks += 1
    return checks


FAKE_PROCESS_C = r"""
#include <windows.h>
#include <stdlib.h>
/* Appends "<own file name>|<raw command line>" to %ZAN_FAKE_LOG%, then sleeps
   %ZAN_FAKE_SLEEP_MS% and exits with %ZAN_FAKE_EXIT%. */
int main(void) {
  static wchar_t log[32768], self[32768], value[64];
  DWORD n = GetEnvironmentVariableW(L"ZAN_FAKE_LOG", log, 32768);
  if (n > 0 && n < 32768) {
    HANDLE h = CreateFileW(log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
      GetModuleFileNameW(NULL, self, 32768);
      wchar_t *base = wcsrchr(self, L'\\');
      base = base ? base + 1 : self;
      size_t len = wcslen(base) + wcslen(GetCommandLineW()) + 3;
      wchar_t *line = (wchar_t *)calloc(len, sizeof(wchar_t));
      wcscpy(line, base); wcscat(line, L"|"); wcscat(line, GetCommandLineW()); wcscat(line, L"\n");
      int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, NULL, 0, NULL, NULL);
      char *utf8 = (char *)malloc(bytes);
      WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, bytes, NULL, NULL);
      DWORD written;
      WriteFile(h, utf8, (DWORD)(bytes - 1), &written, NULL);
      CloseHandle(h);
    }
  }
  if (GetEnvironmentVariableW(L"ZAN_FAKE_SLEEP_MS", value, 64)) Sleep((DWORD)_wtoi(value));
  if (GetEnvironmentVariableW(L"ZAN_FAKE_EXIT", value, 64)) return _wtoi(value);
  return 0;
}
"""


def build_fake_process(tmp: Path) -> Path:
    source = tmp / "fake_process.c"
    source.write_text(FAKE_PROCESS_C, encoding="utf-8")
    out = tmp / "fake_process.exe"
    subprocess.check_call([shutil.which("clang") or "clang", "-O1", "-D_CRT_SECURE_NO_WARNINGS", str(source), "-o", str(out)])
    return out


def pe_subsystem(path: Path) -> int:
    data = path.read_bytes()
    pe = int.from_bytes(data[0x3C:0x40], "little")
    return int.from_bytes(data[pe + 24 + 68:pe + 24 + 70], "little")


def pe_resources(data: bytes) -> dict[int, list[bytes]]:
    """Every resource of a PE image by type ID: type, name and language levels."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[pe:pe + 4] == b"PE\0\0", "not a PE image"
    count, optional = struct.unpack_from("<H", data, pe + 6)[0], struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    rva, size = struct.unpack_from("<II", data, opt + (112 if struct.unpack_from("<H", data, opt)[0] == 0x20B else 96) + 16)
    assert rva and size, "no resource directory"

    def offset(address: int) -> int:
        for i in range(count):
            virtual, va, raw_size, raw = struct.unpack_from("<IIII", data, opt + optional + 40 * i + 8)
            if va <= address < va + max(virtual, raw_size):
                return raw + address - va
        raise AssertionError(f"RVA {address:#x} is outside every section")

    base = offset(rva)

    def entries(at: int):
        named, ids = struct.unpack_from("<HH", data, base + at + 12)
        for i in range(named + ids):
            yield struct.unpack_from("<II", data, base + at + 16 + 8 * i)

    found: dict[int, list[bytes]] = {}
    for kind, names in entries(0):
        for _, languages in entries(names & 0x7FFFFFFF):
            for _, leaf in entries(languages & 0x7FFFFFFF):
                address, length = struct.unpack_from("<II", data, base + leaf)
                found.setdefault(kind, []).append(data[offset(address):offset(address) + length])
    return found


def pe_identity(path: Path) -> dict:
    """The icon images, binary versions and VERSIONINFO strings Explorer shows."""
    res = pe_resources(path.read_bytes())
    assert len(res.get(14, [])) == 1 and len(res.get(16, [])) == 1, (path.name, sorted(res))
    version = res[16][0]
    fixed = version.index(struct.pack("<I", 0xFEEF04BD))
    strings = {}
    for key in ("CompanyName", "FileDescription", "FileVersion", "InternalName", "LegalCopyright",
                "OriginalFilename", "ProductName", "ProductVersion"):
        at = version.index((key + "\0").encode("utf-16-le")) + 2 * (len(key) + 1)
        at += (4 - at % 4) % 4
        end = at
        while version[end:end + 2] != b"\0\0":
            end += 2
        strings[key] = version[at:end].decode("utf-16-le")
    return {"icons": sorted(hashlib.sha256(icon).hexdigest() for icon in res.get(3, [])), "group": res[14][0].hex(),
            "strings": strings, "versions": list(struct.unpack_from("<4I", version, fixed + 8))}


def check_windows_launcher_resources(pion_launcher: Path, release_launcher: Path, tmp: Path) -> int:
    """Pion launchers carry the current Zan icon and VERSIONINFO, and stay valid once signed."""
    ico = (ROOT / "scripts/release/zan.ico").read_bytes()
    count = struct.unpack_from("<H", ico, 4)[0]
    images = sorted(hashlib.sha256(ico[o:o + n]).hexdigest() for n, o in (struct.unpack_from("<II", ico, 6 + 16 * i + 8)
                                                                          for i in range(count)))
    group = (ico[:6] + b"".join(ico[6 + 16 * i:6 + 16 * i + 12] + struct.pack("<H", i + 1)
                                for i in range(count))).hex()
    version = "1.2.3-rc.1"
    expected_strings = {
        "CompanyName": "AFK-surf",
        "FileDescription": "Zan",
        "FileVersion": version,
        "InternalName": "ZanLauncher",
        "LegalCopyright": "Copyright AFK-surf contributors",
        "OriginalFilename": "ZanLauncher.exe",
        "ProductName": "Zan",
        "ProductVersion": version,
    }
    expected = {"icons": images, "group": group, "strings": expected_strings, "versions": [65538, 196608, 65538, 196608]}
    released = pe_identity(release_launcher)
    assert released == expected, ("Pion launcher identity", released["strings"], expected["strings"])
    default = pe_identity(pion_launcher)
    assert default["icons"] == images and default["group"] == group and default["versions"] == [0, 0, 0, 0], default["versions"]
    assert default["strings"] == {**expected_strings, "FileVersion": "0.0.0", "ProductVersion": "0.0.0"}

    signed = tmp / "signed" / "ZanLauncher.exe"
    signed.parent.mkdir()
    shutil.copyfile(release_launcher, signed)
    script = tmp / "trust-sign.ps1"
    script.write_text(
        '$ErrorActionPreference = "Stop"\n'
        '$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=Zan resource parity" -CertStoreLocation Cert:\\CurrentUser\\My\n'
        '$cer = Join-Path $env:TEMP ($cert.Thumbprint + ".cer")\n'
        '$stores = @("Cert:\\LocalMachine\\Root", "Cert:\\LocalMachine\\TrustedPublisher")\n'
        'try {\n'
        '  Export-Certificate -Cert $cert -FilePath $cer | Out-Null\n'
        '  foreach ($s in $stores) { Import-Certificate -FilePath $cer -CertStoreLocation $s | Out-Null }\n'
        '  $null = Set-AuthenticodeSignature -FilePath $args[0] -Certificate $cert -HashAlgorithm SHA256\n'
        '  (Get-AuthenticodeSignature -FilePath $args[0]).Status.ToString()\n'
        '} finally {\n'
        '  foreach ($s in $stores + "Cert:\\CurrentUser\\My") { Remove-Item -Path (Join-Path $s $cert.Thumbprint) -ErrorAction SilentlyContinue }\n'
        '  Remove-Item -Path $cer -ErrorAction SilentlyContinue\n'
        '}\n', encoding="utf-8")
    with _WIN_CERT_LOCK:
        status = subprocess.check_output(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script), str(signed)],
                                         env=win_powershell_env(), text=True, timeout=120).strip()
    assert status == "Valid", status
    assert pe_identity(signed) == released and signed.stat().st_size > release_launcher.stat().st_size
    return 4


def check_windows_launcher(pion_launcher: Path, tmp: Path, *, defer_early_exit: bool = False):
    """Pion ZanLauncher.exe starts Chrome and zan-updater with the expected Windows command lines."""
    root = Path(os.path.realpath(tmp)) / "launcher"
    root.mkdir(exist_ok=True)
    fake = build_fake_process(root)
    assert pe_subsystem(pion_launcher) == 2, "GUI subsystem, no console window"
    checks = 1

    def layout(base: Path, launcher: Path, chrome: bool = True, pointer: str = "app-0.5.5") -> Path:
        inst = base / "inst"
        app = inst / "app-0.5.5"
        app.mkdir(parents=True)
        (app / "zan-version.json").write_text(json.dumps({"version": "0.5.5", "engineVersion": "e1", "platform": "win32-x64"}), encoding="utf-8")
        if chrome:
            shutil.copyfile(fake, app / "chrome.exe")
        shutil.copyfile(fake, app / "zan-updater.exe")
        (inst / "current.json").write_text(json.dumps({"version": "0.5.5", "appDir": pointer}), encoding="utf-8")
        shutil.copyfile(launcher, inst / "ZanLauncher.exe")
        data = base / "User Data"
        data.mkdir()
        return inst

    def launch(base, tail, env, expect_lines):
        inst = base / "inst"
        log = base / "calls.log"
        cmdline = f'"{inst / "ZanLauncher.exe"}" "--user-data-dir={base / "User Data"}" {tail}'
        result = subprocess.run(cmdline, env={**os.environ, "ZAN_FAKE_LOG": str(log), **env}, capture_output=True, timeout=60)
        deadline = time.monotonic() + 15
        lines: list[str] = []
        while time.monotonic() < deadline:
            lines = log.read_text(encoding="utf-8").splitlines() if log.exists() else []
            if len(lines) >= expect_lines:
                break
            time.sleep(0.2)
        time.sleep(0.5)
        lines = log.read_text(encoding="utf-8").splitlines() if log.exists() else []
        return [result.returncode, sorted(line.replace(str(base), "<base>") for line in lines)]

    chrome_base = 'chrome.exe|<base>\\inst\\app-0.5.5\\chrome.exe --no-first-run "--user-data-dir=<base>\\User Data"'
    updater_line = (
        'zan-updater.exe|<base>\\inst\\app-0.5.5\\zan-updater.exe check '
        '--user-data-dir "<base>\\User Data" '
        '--bundle-dir <base>\\inst\\app-0.5.5 '
        '--install-root <base>\\inst '
        '--version-file <base>\\inst\\app-0.5.5\\zan-version.json '
        '--startup-delay 15s --min-interval 4h'
    )
    # `early-exit` asserts launcher.pion's 500 ms early-crash probe window (LAUNCH_PROBE_MS), so keep it out of
    # the concurrent pool where CPU saturation on 4-core Windows runners can delay fake_process.exe past 500 ms.
    early_exit_case = ("early-exit", {}, {"ZAN_FAKE_EXIT": "3"}, "", 126, [chrome_base])
    cases = [
        ("plain", {}, {}, "--flag", 0, [chrome_base + " --flag", updater_line]),
        ("single-argument", {}, {}, '--single-argument https://example.test/?a="b c"&d=\\"e  x', 0,
         [chrome_base + ' --single-argument https://example.test/?a="b c"&d=\\"e  x', updater_line]),
        ("quoted", {}, {}, '"--title=a b" x\\\\"y --', 0, [chrome_base + ' "--title=a b" "x\\y --"', updater_line]),
        ("running", {}, {"ZAN_FAKE_SLEEP_MS": "2000"}, "", 0, [chrome_base, updater_line]),
        ("no-chrome", {"chrome": False}, {}, "", 127, []),
        ("strict-pointer", {"pointer": "app-0.5.4"}, {"ZAN_LAUNCHER_STRICT_CURRENT": "1"}, "", 127, []),
    ]

    def run_case(name, shape, env, tail, expected_code, expected_lines):
        base = root / f"{name}-pion"
        layout(base, pion_launcher, **shape)
        pion_code, pion_lines = launch(base, tail, env, len(expected_lines))
        assert pion_code == expected_code, (name, pion_code, expected_code, pion_lines)
        assert pion_lines == expected_lines, (name, pion_lines, expected_lines)
        return 1

    checks += sum(run_concurrently(
        [lambda c=case: run_case(*c) for case in cases],
        workers=min(len(cases), cpu_workers()),
    ))

    def run_early_exit(*, skip: bool = False) -> int:
        if skip:
            return 0
        return run_case(*early_exit_case)

    if defer_early_exit:
        return checks, run_early_exit
    checks += run_early_exit()
    return checks


def check_windows_legacy_cleanup(pion_bin: Path, tmp: Path) -> int:
    """The old per-user install goes; User Data and unrelated shortcuts stay."""
    import winreg
    root = Path(os.path.realpath(tmp)) / "legacy"
    root.mkdir()
    fake = build_fake_process(root)
    local = root / "LocalAppData"
    legacy = local / "Programs" / "Zan"
    (legacy / "app-0.5.0").mkdir(parents=True)
    shutil.copyfile(fake, legacy / "app-0.5.0" / "chrome.exe")
    for name in ("ZanLauncher.exe", "Uninstall.exe", "zan-updater.exe"):
        shutil.copyfile(fake, legacy / name)
    (legacy / "current.json").write_text('{"version":"0.5.0","appDir":"app-0.5.0"}', encoding="utf-8")
    (legacy / ".zan-installed").write_text(json.dumps({
        "format": "zan-manifest-v1", "version": "0.5.0", "appDir": "app-0.5.0", "ownedAppDirs": ["app-0.5.0"],
        "ownedRootFiles": ["ZanLauncher.exe", "Uninstall.exe", "zan.ico", "current.json"], "desktopShortcut": True,
    }), encoding="utf-8")
    data = local / "Zan" / "User Data"
    data.mkdir(parents=True)
    (data / "Bookmarks").write_text("keep", encoding="utf-8")
    desktop = root / "Desktop"
    programs = root / "Programs"
    (programs / "Zan").mkdir(parents=True)
    desktop.mkdir()
    machine = root / "ProgramFiles" / "Zan"
    machine.mkdir(parents=True)
    links = [(desktop / "Zan.lnk", legacy / "ZanLauncher.exe"), (programs / "Zan" / "Zan.lnk", legacy / "ZanLauncher.exe"),
             (programs / "Zan" / "Uninstall Zan.lnk", legacy / "Uninstall.exe"), (desktop / "Other.lnk", fake)]
    script = "".join(
        f"$s = (New-Object -ComObject WScript.Shell).CreateShortcut('{lnk}'); $s.TargetPath = '{target}'; $s.Save();"
        for lnk, target in links)
    subprocess.check_call(["powershell", "-NoProfile", "-Command", script], env=win_powershell_env())
    keys = {
        r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan": {"DisplayName": "Zan", "InstallLocation": str(legacy)},
        r"Software\Clients\StartMenuInternet\Zan\shell\open\command": {"": f'"{legacy / "ZanLauncher.exe"}"'},
        r"Software\Classes\ZanHTML\shell\open\command": {"": f'"{legacy / "ZanLauncher.exe"}" -- "%1"'},
    }
    args = ["legacy-cleanup", str(local), str(desktop), str(programs), str(data), str(machine)]
    tops = [r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan", r"Software\Clients\StartMenuInternet\Zan", r"Software\Classes\ZanHTML"]
    try:
        for key, values in keys.items():
            with winreg.CreateKey(winreg.HKEY_CURRENT_USER, key) as handle:
                for name, value in values.items():
                    winreg.SetValueEx(handle, name, 0, winreg.REG_SZ, value)

        # A running copy of the old launcher keeps everything in place.
        busy = subprocess.Popen([str(legacy / "ZanLauncher.exe")], env={**os.environ, "ZAN_FAKE_SLEEP_MS": "20000"})
        try:
            time.sleep(1)
            assert run_bin(pion_bin, args)[0] == 0
            assert (legacy / "app-0.5.0" / "chrome.exe").exists() and (desktop / "Zan.lnk").exists()
        finally:
            busy.kill()
            busy.wait()
        assert run_bin(pion_bin, args) == (0, b"", b"")
        assert not legacy.exists(), list(legacy.rglob("*")) if legacy.exists() else None
        assert (data / "Bookmarks").read_text(encoding="utf-8") == "keep"
        assert not (desktop / "Zan.lnk").exists() and not (programs / "Zan").exists() and (desktop / "Other.lnk").exists()
        for key in keys:
            top = key.split("\\shell\\")[0]
            try:
                winreg.OpenKey(winreg.HKEY_CURRENT_USER, top).Close()
                raise AssertionError(f"registry key kept: {top}")
            except FileNotFoundError:
                pass
    finally:
        # The test's own keys never outlive it, whatever failed above.
        for top in tops:
            try:
                winreg.DeleteTree(winreg.HKEY_CURRENT_USER, top)
            except (FileNotFoundError, AttributeError):
                pass
    return 2


SETUP_UI_C = r"""
#include <windows.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
/* The embedded Setup UI fixture. As ZanLauncher.exe it records a launch; as the
   UI it checks the install environment, runs the pipe worker and records its output. */
static char *utf8(const wchar_t *s) {
  int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
  char *out = (char *)malloc(n);
  WideCharToMultiByte(CP_UTF8, 0, s, -1, out, n, NULL, NULL);
  return out;
}
static const wchar_t *env(const wchar_t *name) {
  static wchar_t values[8][32768];
  static int next;
  wchar_t *value = values[next++ % 8];
  if (!GetEnvironmentVariableW(name, value, 32768)) value[0] = 0;
  return value;
}
static void record(const wchar_t *path, const char *a, const char *b, DWORD blen) {
  HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
  DWORD written;
  if (h == INVALID_HANDLE_VALUE) return;
  WriteFile(h, a, (DWORD)strlen(a), &written, NULL);
  if (b) WriteFile(h, b, blen, &written, NULL);
  CloseHandle(h);
}
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR args, int show) {
  static wchar_t exe[32768], line[65536] = {0};
  static char out[1 << 16];
  GetModuleFileNameW(NULL, exe, 32768);
  const wchar_t *base = wcsrchr(exe, L'\\');
  if (_wcsicmp(base ? base + 1 : exe, L"ZanLauncher.exe") == 0) {
    record(env(L"LAUNCH_RECORD"), "launch", NULL, 0);
    return 0;
  }
  const wchar_t *root = env(L"ZAN_INSTALL_DIR");
  if (wcscmp(env(L"ZAN_INSTALL_VERSION"), L"1.2.3") || wcscmp(env(L"ZAN_INSTALL_DESKTOP"), L"0") ||
      wcscmp(env(L"ZAN_INSTALL_DEFAULT_BROWSER"), L"0") || wcscmp(env(L"ZAN_INSTALL_SCOPE"), L"user")) return 2;
  _snwprintf(line, 65535, L"\"%ls\" --install-pipe \"--dir=%ls\" --no-desktop", env(L"ZAN_INSTALL_ENGINE"), root);
  SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
  HANDLE in_r, in_w, out_r, out_w;
  CreatePipe(&in_r, &in_w, &sa, 0);
  CreatePipe(&out_r, &out_w, &sa, 0);
  SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si = {sizeof si};
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = in_r;
  si.hStdOutput = out_w;
  si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION pi;
  if (!CreateProcessW(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) return 3;
  CloseHandle(in_r);
  CloseHandle(in_w); /* empty stdin */
  CloseHandle(out_w);
  DWORD n = 0, got;
  while (n < sizeof out && ReadFile(out_r, out + n, (DWORD)(sizeof out - n), &got, NULL) && got) n += got;
  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(pi.hProcess, &code);
  char *head = utf8(exe), *done_root = utf8(root);
  size_t head_len = strlen(head);
  char *first = (char *)malloc(head_len + 2);
  memcpy(first, head, head_len);
  memcpy(first + head_len, "\n", 2);
  record(env(L"UI_RECORD"), first, out, n);
  char done[65536];
  size_t len = (size_t)_snprintf(done, sizeof done - 1, "DONE\t%s\n", done_root);
  if (code != 0 || n < len || memcmp(out + n - len, done, len)) return 3;
  return 0;
}
"""


def check_windows_setup_host(binary: Path, machine: Path, tmp: Path) -> int:
    """Use actual GUI stubs. Only the disposable runner's user install is activated."""
    import winreg

    assert pe_subsystem(binary) == pe_subsystem(machine) == 2, "GUI subsystem"
    work = Path(os.path.realpath(tmp)) / "Setup host"
    payload = work / "payload"
    payload.mkdir(parents=True)
    env = dict(os.environ, ZAN_NO_MSGBOX="1")
    root = work / "Zan 用户 ' & tests"
    key = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Zan"
    menu = Path(env["APPDATA"]) / "Microsoft/Windows/Start Menu/Programs/Zan"
    desktop = Path(env["USERPROFILE"]) / "Desktop/Zan.lnk"

    def location():
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, key) as k:
                return winreg.QueryValueEx(k, "InstallLocation")[0]
        except FileNotFoundError:
            return None

    def run(*cmd, data=b""):
        return subprocess.run(cmd, input=data, capture_output=True, env=env, timeout=60)

    denied = run(machine, "--install-pipe", f"--dir={root}")
    assert denied.returncode == 11 and denied.stdout.startswith(b"ERROR\t") and b"PROGRESS" not in denied.stdout, denied
    assert not root.exists()
    # The interactive parent must start only the verified UI. Its child in
    # turn launches the real pipe worker and waits for both DONE and exit 0.
    ui_src = work / "ui.c"
    ui_src.write_text(SETUP_UI_C, encoding="utf-8")
    ui = work / "ui.exe"
    subprocess.check_call([shutil.which("clang") or "clang", "-O1", "-D_CRT_SECURE_NO_WARNINGS", str(ui_src),
                           "-Xlinker", "/subsystem:windows", "-o", str(ui)])
    env.update(UI_RECORD=str(work / "record"), LAUNCH_RECORD=str(work / "launched"))
    shutil.copyfile(ui, payload / "ZanLauncher.exe")
    (payload / "chrome.exe").write_bytes(b"chrome")
    (payload / "zan-updater.exe").write_bytes(b"updater")
    (payload / "zan-version.json").write_text('{"version":"1.2.3"}', encoding="utf-8")
    setup = work / "Zan Setup.exe"
    tool = tmp / "pion-release/ZAN-RELEASE-TOOL.EXE"
    subprocess.check_call([tool, "setup-pack", "--stub", binary, "--ui", ui, "--src", payload,
                           "--version", "1.2.3", "--out", setup])
    subprocess.check_call([tool, "setup-pack", "--verify", setup])
    broken = run(binary, "--dir", root)
    assert broken.returncode != 0 and not root.exists(), broken
    cancelled = run(setup, "--install-pipe", "--dir", root, data=b"CANCEL\r\n")
    assert cancelled.returncode == 1 and b"ERROR\tinstallation cancelled" in cancelled.stdout, cancelled
    assert b"DONE\t" not in cancelled.stdout and not (root / ".zan-installed").exists()
    assert not menu.exists() and not desktop.exists() and location() is None, "requires a clean Windows runner"

    def installed():
        assert location() == str(root), location()
        assert (menu / "Zan.lnk").is_file() and (menu / "Uninstall Zan.lnk").is_file()
        assert not desktop.exists() and not Path(env["LAUNCH_RECORD"]).exists()
        assert (root / "Uninstall.exe").read_bytes() == binary.read_bytes()
        assert (root / "app-1.2.3/chrome.exe").read_bytes() == b"chrome"

    try:
        # An open stdin must not hang the worker. Keep it open until the
        # first flushed record reaches the parent.
        with subprocess.Popen([setup, "--install-pipe", "--no-desktop", "--dir", root],
                              env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE) as child:
            with ThreadPoolExecutor(1) as readers:
                first = readers.submit(child.stdout.readline)
                try:
                    line = first.result(timeout=15)
                except TimeoutError:
                    child.stdin.close()
                    raise
            out, err = child.communicate(timeout=60)
            lines = (line + out).decode().splitlines()
            assert child.returncode == 0 and lines[0].startswith("PROGRESS\t5\t"), (lines, err)
            assert lines[-1] == f"DONE\t{root}" and all(s.startswith("PROGRESS\t") for s in lines[:-1]), lines
            progress = [int(s.split("\t")[1]) for s in lines[:-1]]
            assert progress == sorted(progress) and progress[-1] == 100, progress
        installed()
        silent = run(setup, "/S", "--no-launch", "--no-desktop", f"/D={root}")
        assert silent.returncode == 0 and not silent.stdout, silent
        installed()
        interactive = run(setup, "--no-desktop", "--no-launch", "--dir", root)
        record = Path(env["UI_RECORD"]).read_text(encoding="utf-8").splitlines()
        assert interactive.returncode == 0 and not Path(record[0]).parent.exists(), (interactive, record)
        assert record[-1] == f"DONE\t{root}", record
        installed()
        data = root / "User Data/Bookmarks"
        data.parent.mkdir()
        data.write_text("keep", encoding="utf-8")
        result = run(root / "Uninstall.exe", "/S")
        assert result.returncode == 0, result
        # PowerShell deletes the renamed running image after it exits.
        deadline = time.monotonic() + 30
        while list(root.glob("Uninstall.exe*")) and time.monotonic() < deadline:
            time.sleep(0.2)
        assert set(root.iterdir()) == {data.parent} and data.read_text(encoding="utf-8") == "keep", list(root.iterdir())
        assert not menu.exists() and location() is None and not desktop.exists()
        print("Setup GUI stubs, PF64 refusal, CANCEL, pipe, silent, embedded UI worker and self-delete passed")
    finally:
        if location() == str(root) and (root / "Uninstall.exe").is_file():
            run(root / "Uninstall.exe", "/S")
    return 8


def check_windows_release_tool(tmp: Path) -> int:
    """On Windows the release tool is chosen by an `.exe` name in any letter case."""
    pion_tool = tmp / "pion-release" / "ZAN-RELEASE-TOOL.EXE"
    run = lambda args: subprocess.run([str(pion_tool), *args], capture_output=True, timeout=300)
    snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
    verified = run(["verify-envelope", "--in", str(snapshot), "--allow-expired"])
    assert verified.returncode == 0 and json.loads(verified.stdout)["version"] == "0.5.4", verified
    bad = run(["tree-hash"])
    assert bad.returncode == 1 and bad.stderr, bad
    key = tmp / "release-win.key"
    assert run(["keygen", "--out-priv", str(key)]).returncode == 0
    manifest = tmp / "release-win.json"
    manifest.write_text(json.dumps({
        "version": "0.5.5", "engineVersion": "0.5.5-m160", "minBinaryVersion": "0.5.0",
        "publishedAt": "2026-12-16T12:00:00Z", "expiresAt": "2027-01-15T12:00:00Z",
        "platforms": {"win32-x64": {
            "installer": {"url": "releases/0.5.5/Zan-Setup.exe", "sha256": "a" * 64, "size": 3},
            "archive": {"url": "releases/0.5.5/Zan.zip", "sha256": "b" * 64, "size": 2},
            "treeSha256": "c" * 64,
        }},
    }), encoding="utf-8")
    signed = []
    for index in (0, 1):
        out = tmp / f"release-win-{index}" / "latest.json"
        result = run(["build-manifest", "--in", str(manifest), "--out", str(out), "--priv-key-file", str(key)])
        assert result.returncode == 0, result
        signed.append(out.read_bytes())
    assert signed[0] == signed[1], signed
    return 3 + check_windows_setup_pack(pion_tool, tmp)


def check_windows_setup_pack(pion_tool: Path, tmp: Path) -> int:
    """Pack a real PE stub, sign with Authenticode and verify."""
    root = tmp / "sfx-win"
    stub = root / "zan-setup.exe"
    # Any real, unsigned PE carries the installer.
    root.mkdir()
    shutil.copyfile(pion_tool, stub)
    src = root / "src" / "Application"
    src.mkdir(parents=True)
    (src / "chrome.exe").write_bytes(random.Random(9).randbytes(200000))
    uninstaller = root / "Uninstall.exe"
    shutil.copyfile(stub, uninstaller)
    script = root / "sign.ps1"
    script.write_text(
        '$cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=Zan parity" -CertStoreLocation Cert:\\CurrentUser\\My\n'
        # A freshly written .exe can be briefly held by an on-access scanner; Set-AuthenticodeSignature then
        # reports a result yet leaves the file unsigned. Trust only what is on disk, and retry a few times.
        'try { foreach ($f in $args) { for ($i = 1; -not (Get-AuthenticodeSignature -FilePath $f).SignerCertificate; $i++) {\n'
        '  if ($i -gt 5) { throw "unsigned ${f}: $($r.Status) $($r.StatusMessage)" }\n'
        '  if ($i -gt 1) { [Console]::Error.WriteLine("retry signing ${f}: $($r.Status) $($r.StatusMessage)"); Start-Sleep -Milliseconds 300 }\n'
        '  $r = Set-AuthenticodeSignature -FilePath $f -Certificate $cert -HashAlgorithm SHA256 } } }\n'
        'finally { Remove-Item -Path ("Cert:\\CurrentUser\\My\\" + $cert.Thumbprint) }\n', encoding="utf-8")

    def sign(*files: Path) -> None:
        with _WIN_CERT_LOCK:
            subprocess.check_call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script), *map(str, files)],
                                  env=win_powershell_env(), timeout=300)
        for f in files:
            assert pe_cert_size(f.read_bytes()) > 0, f"{f} has no certificate table after signing"
    sign(uninstaller)
    pack_tool = [str(pion_tool), "setup-pack"]
    checks = 0
    # Pack both first so one PowerShell cert/signing session signs both outputs.
    packed_cases = [("own", ["--uninstaller", str(uninstaller)]), ("plain", [])]
    outputs: list[tuple[str, Path]] = []
    for kind, extra in packed_cases:
        out = root / f"pion-{kind}.exe"
        pack = [*pack_tool, "--stub", str(stub), "--src", str(src.parent), "--version", "0.5.6", "--out", str(out), *extra]
        assert subprocess.run(pack, capture_output=True, timeout=300).returncode == 0, kind
        unsigned = subprocess.run([*pack_tool, "--verify", str(out)], capture_output=True, timeout=300)
        assert unsigned.returncode == 0 and b"signed=false" in unsigned.stdout, (kind, unsigned)
        outputs.append((kind, out))
    sign(*(out for _, out in outputs))
    for kind, out in outputs:
        signed = subprocess.run([*pack_tool, "--verify", str(out), "--require-signature"], capture_output=True, timeout=300)
        assert (signed.returncode == 0) == (kind == "own"), (kind, signed)
        assert kind == "plain" or b"signed=true" in signed.stdout, signed
        checks += 2
    return checks


def check_zdelta_archive(pion_bin: Path, tmp: Path) -> int:
    checks = 0
    old = tmp / "delta-old"
    new = tmp / "delta-new"
    for root in (old, new):
        (root / "bin").mkdir(parents=True)
    previous = random.Random(6827).randbytes(384 * 1024)
    updated = previous[: 320 * 1024] + b"inserted bytes" + previous[320 * 1024 :]
    for root, contents in ((old, previous), (new, updated)):
        (root / "bin" / "large").write_bytes(contents)
        (root / "bin" / "large").chmod(0o755)
    (old / "old-name.txt").write_bytes(b"identical content under a different name")
    (new / "renamed.txt").write_bytes((old / "old-name.txt").read_bytes())
    (new / "add.txt").write_bytes(b"new content\x00\xff")
    (new / "empty").mkdir()
    (new / "tool-link").symlink_to("bin/large")

    platform = "darwin-arm64"
    status, expected, error = run_bin(pion_bin, ["tree-hash", str(new), platform])
    assert status == 0, error
    sha = expected.strip().decode("ascii")
    patch = tmp / "pion.zdelta"
    rc, out, stderr = run_bin(pion_bin, ["build-delta", str(old), str(new), platform, "0.5.3", "0.5.4", str(patch)])
    assert (rc, out) == (0, expected), (stderr, out)
    rc, layout, stderr = run_bin(pion_bin, ["inspect-delta", str(patch)])
    assert rc == 0, stderr
    manifest = json.loads(layout)
    operations = {entry["path"]: entry["op"] for entry in manifest["entries"]}
    assert operations == {
        "add.txt": "add", "bin": "dir", "bin/large": "patch", "empty": "dir",
        "renamed.txt": "copy", "tool-link": "symlink",
    }, operations
    assert manifest["format"] == "zdelta-v1" and manifest["toTreeSha256"] == sha
    checks += 1

    output = tmp / "delta-output"
    rc, out, stderr = run_bin(pion_bin, ["apply-delta", str(old), str(patch), str(output), sha])
    assert (rc, out) == (0, expected), (out, stderr)
    assert (output / "bin" / "large").read_bytes() == updated
    assert (output / "bin" / "large").stat().st_mode & 0o100
    assert os.readlink(output / "tool-link") == "bin/large"
    assert (output / "empty").is_dir()
    rc, actual, stderr = run_bin(pion_bin, ["tree-hash", str(output), platform])
    assert (rc, actual) == (0, expected), (actual, stderr)
    checks += 1

    not_delta = tmp / "not-a-delta.zdelta"
    not_delta.write_bytes(b"\x28\xb5\x2f\xfd" + b"\0" * 64)
    assert run_bin(pion_bin, ["inspect-delta", str(not_delta)])[0] == 1
    checks += 1
    truncated = tmp / "truncated.zdelta"
    truncated.write_bytes(patch.read_bytes()[:-12])
    different_base = tmp / "different-delta-base"
    different_base.mkdir()
    (different_base / "ordinary-file").write_text("A different release", encoding="utf-8")
    for name, original, delta_file, digest in (
        ("truncated stream", old, truncated, sha),
        ("different signed tree", old, patch, "0" * 64),
        ("different source release", different_base, patch, sha),
    ):
        output = tmp / ("delta-bad-" + name.replace(" ", "-"))
        rc, actual, stderr = run_bin(pion_bin, ["apply-delta", str(original), str(delta_file), str(output), digest])
        assert (rc, actual) == (1, b""), (name, rc, actual, stderr)
        assert not output.exists() and not list(tmp.glob(".zan-delta-*"))
        checks += 1
    return checks


def check_shifted_delta_sizes(pion_bin: Path, tmp: Path) -> int:
    old = tmp / "shift-old"
    old.mkdir()
    source = random.Random(92018).randbytes(6 * 1024 * 1024)
    (old / "image").write_bytes(source)
    shifts = (4096, 16384, 28672, -65536)
    targets = {}
    for shift in shifts:
        new = tmp / f"shift-new-{shift}"
        new.mkdir()
        inserted = random.Random(shift).randbytes(max(shift, 0))
        target = bytearray(inserted + source[max(-shift, 0):])
        for at in (1024 * 1024, 3 * 1024 * 1024, 5 * 1024 * 1024):
            target[at:at + 512] = random.Random(at).randbytes(512)
        (new / "image").write_bytes(target)
        targets[shift] = target

    def round_trip(shift):
        new = tmp / f"shift-new-{shift}"
        archive = tmp / f"shift-{shift}.zdelta"
        rc, sha, err = run_bin(pion_bin, ["build-delta", str(old), str(new), "darwin-arm64", "0.5.3", "0.5.4", str(archive)])
        assert rc == 0, (shift, err)
        rc, layout, err = run_bin(pion_bin, ["inspect-delta", str(archive)])
        assert rc == 0 and json.loads(layout)["entries"][0]["op"] == "patch", (shift, layout, err)
        reconstructed = tmp / f"shift-out-{shift}"
        rc, applied_sha, err = run_bin(
            pion_bin, ["apply-delta", str(old), str(archive), str(reconstructed), sha.strip().decode()]
        )
        assert (rc, applied_sha) == (0, sha), (shift, err)
        assert (reconstructed / "image").read_bytes() == targets[shift], shift
        return archive.stat().st_size

    sizes = run_concurrently([lambda s=shift: round_trip(s) for shift in shifts], cpu_workers())
    for shift, size in zip(shifts, sizes):
        print(f"ZDELTA_SHIFT_SIZE shift={shift} target_bytes={len(targets[shift])} pion_bytes={size}", flush=True)
        # A shifted 6 MiB image with 1.5 KiB of edits must remain a compact delta, never a full copy.
        assert size < max(shift, 0) + 64 * 1024, (shift, size, len(targets[shift]))
    return len(shifts)


def wait_for_quiet_gate(gate: Path, timeout_s: float = 120.0, poll_s: float = 0.05) -> str:
    """Wait for the outer CI runner's quiet gate file and return 'ready', 'abort', or 'timeout'."""
    deadline = time.monotonic() + timeout_s
    while True:
        if gate.exists():
            try:
                state = gate.read_text(encoding="utf-8").strip()
            except OSError:
                state = ""
            if state:
                return state
        if time.monotonic() >= deadline:
            print(
                f"WARNING: quiet gate {gate} did not appear within {timeout_s:g}s; "
                "proceeding with early-exit check",
                file=sys.stderr,
                flush=True,
            )
            return "timeout"
        time.sleep(poll_s)


def windows_parity(args, tmp: Path) -> int:
    pion = Path(args.pion_bin).resolve()
    launcher = Path(args.launcher_bin).resolve()
    release = tmp / "pion-release" / "ZAN-RELEASE-TOOL.EXE"
    release.parent.mkdir()
    shutil.copyfile(pion, release)

    def shell_checks():
        # Both manipulate HKCU and shortcuts. The release tool is already staged.
        legacy = check_windows_legacy_cleanup(pion, tmp)
        return legacy + check_windows_setup_host(Path(args.setup_bin).resolve(),
                                                Path(args.machine_setup_bin).resolve(), tmp)

    def pack_and_engine():
        # The engine reads the signed uninstaller, stub and signing script from sfx-win.
        packed = check_windows_release_tool(tmp)
        return packed + check_setup_engine(release, tmp)

    deferred_early_exit: list = []

    def launcher_checks() -> int:
        checks, run_early_exit = check_windows_launcher(launcher, tmp, defer_early_exit=True)
        deferred_early_exit.append(run_early_exit)
        return checks

    total = sum(run_concurrently([
        pack_and_engine, shell_checks,
        lambda: check_updater_commands(pion, tmp),
        launcher_checks,
        lambda: check_windows_launcher_resources(launcher, Path(args.launcher_release_bin).resolve(), tmp),
    ], workers=5))

    # Run `early-exit` only after the 5-way pool and (when invoked via test-updater-win.py) any overlapping
    # `pionc test` work have drained, so the 500 ms early-crash probe runs on an uncontended runner.
    assert len(deferred_early_exit) == 1, "expected deferred early-exit launcher check"
    if args.quiet_gate_file:
        state = wait_for_quiet_gate(Path(args.quiet_gate_file))
        if state == "abort":
            print(
                f"NOTE: quiet gate {args.quiet_gate_file} signaled abort; "
                "skipping deferred early-exit check",
                file=sys.stderr,
                flush=True,
            )
            deferred_early_exit[0](skip=True)
            return total
    total += deferred_early_exit[0]()
    return total


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pion-bin", help="Prebuilt pure-Pion zan_updater_core binary")
    ap.add_argument("--setup-bin", help="Prebuilt user Setup (Windows)")
    ap.add_argument("--machine-setup-bin", help="Prebuilt machine Setup (Windows)")
    ap.add_argument("--launcher-bin", help="Prebuilt Pion ZanLauncher.exe (Windows)")
    ap.add_argument("--launcher-release-bin", help="Pion ZanLauncher.exe built by win-pion-build.mjs as 1.2.3-rc.1")
    ap.add_argument("--quiet-gate-file", help="File created once outer concurrent CI work finishes before timing-sensitive checks")
    ap.add_argument("--live", action="store_true", help="Also check the current production envelope")
    args = ap.parse_args()

    # The executor exits first, so background checks finish before cleanup.
    with tempfile.TemporaryDirectory(prefix="zan_updater_pion_parity_") as td, ThreadPoolExecutor(3) as background:
        tmp = Path(td)
        if os.name == "nt":
            if not args.pion_bin:
                ap.error("Windows integration suite requires --pion-bin")
            if not args.launcher_bin or not args.launcher_release_bin:
                ap.error("Windows launcher integration suite requires --launcher-bin and --launcher-release-bin")
            if not args.setup_bin or not args.machine_setup_bin:
                ap.error("Windows Setup integration suite requires --setup-bin and --machine-setup-bin")
            checks = windows_parity(args, tmp)
            print(f"PION_INTEGRATION_PASS checks={checks}")
            return

        if args.pion_bin:
            pion_bin = Path(args.pion_bin).resolve()
        else:
            pionc = os.environ.get("PIONC", "pionc")
            pion_bin = tmp / "pion_updater_bin"
            subprocess.check_call([pionc, "build", str(PION_PKG_DIR), "-o", str(pion_bin)])

        pion_tool = tmp / "pion-release" / "zan-release-tool"
        pion_tool.parent.mkdir()
        pion_tool.symlink_to(pion_bin)

        # Transport retry backoff and CPU-bound shifted deltas overlap the serial checks below.
        (tmp / "transport").mkdir()
        (tmp / "shift").mkdir()
        background_checks = [
            background.submit(check_release_transport, pion_bin, tmp / "transport"),
            background.submit(check_release_proxy, pion_bin),
            background.submit(check_shifted_delta_sizes, pion_bin, tmp / "shift"),
        ]
        checks = 0
        snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
        checks += check_production_envelope(pion_bin, snapshot, tmp)
        if args.live:
            live = tmp / "production-current.json"
            request = urllib.request.Request(LIVE_MANIFEST, headers={"User-Agent": "zan-updater-parity/1"})
            with urllib.request.urlopen(request, timeout=15) as response:
                live.write_bytes(response.read(1024 * 1024 + 1))
            if live.stat().st_size > 1024 * 1024:
                raise AssertionError("production envelope is larger than 1 MiB")
            checks += check_production_envelope(pion_bin, live, tmp)
            checks += check_mac_signed_workflow(pion_bin, live, tmp)
        checks += check_tree_hashes(pion_bin, tmp)
        checks += check_updater_locks(pion_bin, tmp)
        checks += check_updater_commands(pion_bin, tmp)
        checks += check_bundle_archives(pion_bin, tmp)
        checks += check_machine_delta_pair(pion_bin, tmp)
        checks += check_setup_core(pion_bin, tmp)
        checks += check_setup_engine(pion_tool, tmp)
        checks += check_zdelta_archive(pion_bin, tmp)
        checks += check_release_tool(pion_tool, tmp)
        checks += check_setup_pack(pion_bin, pion_tool, tmp)
        checks += sum(future.result() for future in background_checks)
        print(f"PION_INTEGRATION_PASS checks={checks} live={args.live}")


if __name__ == "__main__":
    main()
