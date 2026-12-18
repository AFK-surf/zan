#!/usr/bin/env bash
# Install into a fresh .pion. Callers bootstrap from source on any failure.
set -euo pipefail
[[ ${PION_REV:-} =~ ^[0-9a-f]{40}$ ]] || { echo "Invalid Pion revision" >&2; exit 1; }
case "${1:-}" in
  windows-x86_64) extension=zip ;;
  darwin-arm64|linux-x86_64) extension=tar.gz ;;
  *) echo "Invalid Pion target" >&2; exit 1 ;;
esac
name="pion-$PION_REV-$1.$extension"
url="https://github.com/AFK-surf/pion/releases/download/ci-toolchains-${PION_REV:0:1}/$name"
# Git Bash can resolve python3 to a Windows Store launcher.
python_bin=$(command -v python || command -v python3)
"$python_bin" - "$url" "$name" "$1" "$PION_REV" <<'PY'
import gzip
import hashlib
import json
from pathlib import Path
import platform
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import tempfile
import time
import zipfile

_, url, name, target, revision = sys.argv
windows = target == "windows-x86_64"
limit = 100 * 1024**2
dest = Path.cwd() / ".pion"


# A transient failure (timeout, refused connection, HTTP 408/429/5xx) is tried up to 3 more times, 2 s apart, none
# started after 50 s, each try at most 20 s: a network blip on GitHub's release CDN does not fall back to the
# 2-minute source bootstrap. curl's --retry does not cover TLS handshake resets (35) or mid-transfer drops (52, 56),
# so retry those here without --retry-all-errors. A 404 (exit 22, no package for this commit) still fails at once.
TRANSIENT_CURL_EXITS = (35, 52, 56)


def download(url, path, size):
    deadline = time.monotonic() + 50
    for attempt in range(4):
        try:
            subprocess.run([
                "curl", "-q", "-fsSL", "--proto", "=https", "--connect-timeout", "5",
                "--max-time", "20", "--retry", "3", "--retry-delay", "2", "--retry-connrefused", "--retry-max-time", "50",
                "--max-filesize", str(size), "-o", path, url,
            ], check=True, timeout=75)
            break
        except subprocess.CalledProcessError as err:
            path.unlink(missing_ok=True)
            if err.returncode not in TRANSIENT_CURL_EXITS or attempt == 3 or time.monotonic() + 2 >= deadline:
                raise
            time.sleep(2)
    if not 0 < path.stat().st_size <= size:
        sys.exit("Invalid Pion download size")


def unpack(package, root):
    prefix = None
    total = 0
    seen = set()

    def write(path, size, directory, reader):
        nonlocal prefix, total
        parts = path.split("/")
        for part in parts:
            if (not part or part.endswith((" ", ".")) or re.search(r'[\x00-\x1f\\:<>"/|?*]', part)
                    or re.match(r"(?i)^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\.|$)", part)):
                sys.exit("Unsafe Pion archive path")
        if prefix is None:
            prefix = parts[0]
        if prefix != parts[0] or not re.fullmatch(r"pion-.+-" + target, prefix):
            sys.exit("Invalid Pion package root")
        if path.casefold() in seen:
            sys.exit("Duplicate Pion archive entry")
        seen.add(path.casefold())
        total += size
        if size < 0 or total > limit or len(seen) > 20000:
            sys.exit("Oversized Pion archive")
        output = root.joinpath(*parts[1:])
        if directory:
            if size:
                sys.exit("Unexpected directory contents")
            output.mkdir(parents=True, exist_ok=True)
            output.chmod(0o755)
        else:
            output.parent.mkdir(parents=True, exist_ok=True)
            with reader() as src, output.open("xb") as dst:
                shutil.copyfileobj(src, dst)
            if output.stat().st_size != size:
                sys.exit("Incomplete Pion archive entry")
            output.chmod(0o644)

    if windows:
        with zipfile.ZipFile(package) as archive:
            for entry in archive.infolist():
                kind = stat.S_IFMT(entry.external_attr >> 16)
                directory = entry.is_dir()
                if (entry.orig_filename != entry.filename
                        or kind not in (0, stat.S_IFDIR if directory else stat.S_IFREG)):
                    sys.exit("Unsafe Pion zip entry")
                path = entry.filename[:-1] if directory else entry.filename
                write(path, entry.file_size, directory, lambda: archive.open(entry))
    else:
        # Bound decompression before parsing variable-length tar metadata too.
        raw = package.with_suffix(".tarfile")
        with gzip.open(package) as src, raw.open("xb") as dst:
            for block in iter(lambda: src.read(1024**2), b""):
                if dst.tell() + len(block) > limit:
                    sys.exit("Oversized Pion tar")
                dst.write(block)
        with tarfile.open(raw, "r:") as archive:
            for entry in archive:
                if entry.type not in (tarfile.REGTYPE, tarfile.AREGTYPE, tarfile.DIRTYPE) or entry.sparse:
                    sys.exit("Unsafe Pion tar entry")
                write(entry.name, entry.size, entry.isdir(), lambda: archive.extractfile(entry))


# Keep all staging on the destination volume, including on Windows runners.
with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
    stage = Path(tmp)
    package = stage / name
    checksum = stage / "checksum"
    download(url + ".sha256", checksum, 1024)
    match = re.fullmatch(r"([0-9a-fA-F]{64}) [ *]" + re.escape(name) + r"\n?",
                         checksum.read_text(encoding="ascii"))
    if not match:
        sys.exit("Invalid Pion checksum or filename")
    download(url, package, limit)
    digest = hashlib.sha256()
    with package.open("rb") as stream:
        for block in iter(lambda: stream.read(1024**2), b""):
            digest.update(block)
    if digest.hexdigest() != match[1].lower():
        sys.exit("Pion checksum mismatch")

    root = stage / "package"
    root.mkdir()
    unpack(package, root)
    metadata = json.loads((root / "pion-package.json").read_text(encoding="utf-8"))
    if metadata["commit"] != revision or metadata["platform"] != target:
        sys.exit("Unexpected Pion package identity")
    install = stage / "install"
    out = install / "out"
    out.mkdir(parents=True)
    compiler = out / ("pionc_win_s3.exe" if windows else "pionc2")
    backend = out / ("qbe.exe" if windows else "qbe")
    (root / "bin" / ("pionc.exe" if windows else "pionc")).rename(compiler)
    (root / "bin" / backend.name).rename(backend)
    (root / "share/pion/std").rename(install / "std")
    if windows:
        (root / "share/pion/runtime").rename(install / "runtime")
        runtime = [install / "runtime/pion_rt.c", install / "runtime/pion_rt.h"]
    else:
        # pionc finds the SIMD runtime beside libpionrt.a; without it, it
        # silently falls back to scalar code and a different cache key.
        runtime = [out / "libpionrt.a", out / "libpionrt_simd.a"]
        for library in runtime:
            (root / "lib" / library.name).rename(library)
    for path in (compiler, backend, install / "std/os/pion.toml", *runtime):
        if not path.is_file() or not path.stat().st_size:
            sys.exit(f"Missing or empty Pion file {path.name}")
    compiler.chmod(0o755)
    backend.chmod(0o755)
    arch = platform.machine().lower()
    host = platform.system().lower() + "-" + ("x86_64" if arch == "amd64" else arch)
    if host == target:
        subprocess.run([compiler, "--version"], check=True, timeout=10)
        subprocess.run([backend, "-h"], check=True, timeout=10)
    install.rename(dest)
PY
