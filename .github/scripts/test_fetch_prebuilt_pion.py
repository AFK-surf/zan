"""Exercise the real installer offline with a local curl stand-in."""
import hashlib
import io
import json
import os
from pathlib import Path
import stat
import subprocess
import tarfile
import tempfile
import unittest
import zipfile

SCRIPT = Path(__file__).resolve().with_name("fetch-prebuilt-pion.sh")
REV = "abcd" * 10
MAC = "darwin-arm64"
WIN = "windows-x86_64"


class InstallTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name)
        self.work = self.base / "work"
        self.work.mkdir()
        self.dest = self.work / ".pion"
        curl = self.base / "curl"
        curl.write_text("""#!/bin/sh
set -eu
printf '%s\n' "$*" >> "$FIXTURES/curl-args"
while [ "$1" != "-o" ]; do shift; done
if [ -s "$FIXTURES/curl-exits" ]; then
  IFS= read -r code < "$FIXTURES/curl-exits"
  tail -n +2 "$FIXTURES/curl-exits" > "$FIXTURES/curl-exits.next"
  mv "$FIXTURES/curl-exits.next" "$FIXTURES/curl-exits"
  if [ "$code" != "0" ]; then
    printf 'partial' > "$2"
    exit "$code"
  fi
fi
case "$3" in
  https://github.com/AFK-surf/pion/releases/download/ci-toolchains-a/*)
    cp "$FIXTURES/${3##*/}" "$2" ;;
  *) exit 1 ;;
esac
""")
        curl.chmod(0o755)

    def package(self, target, extra=None, omit="", commit=REV):
        ext = "zip" if target == WIN else "tar.gz"
        package = self.base / f"pion-{REV}-{target}.{ext}"
        prefix = f"pion-test-{target}/"
        files = {
            "pion-package.json": json.dumps(dict(commit=commit, platform=target)).encode(),
            "share/pion/std/os/pion.toml": b"std",
        }
        if target == WIN:
            files.update({"bin/pionc.exe": b"win", "bin/qbe.exe": b"qbe",
                          "share/pion/runtime/pion_rt.c": b"source",
                          "share/pion/runtime/pion_rt.h": b"header"})
            with zipfile.ZipFile(package, "w") as archive:
                for path, data in files.items():
                    if path != omit:
                        archive.writestr(prefix + path, data)
                if extra:
                    info = zipfile.ZipInfo(prefix + extra[0])
                    info.external_attr = extra[1] << 16
                    archive.writestr(info, b"extra")
        else:
            files.update({"bin/pionc": b'#!/bin/sh\ntest "$1" = --version\n',
                          "bin/qbe": b'#!/bin/sh\ntest "$1" = -h\n',
                          "lib/libpionrt.a": b"library", "lib/libpionrt_simd.a": b"simd"})
            with tarfile.open(package, "w:gz") as archive:
                for path, data in files.items():
                    if path != omit:
                        info = tarfile.TarInfo(prefix + path)
                        info.size = len(data)
                        info.mode = 0o6777
                        archive.addfile(info, io.BytesIO(data))
                if extra:
                    info = tarfile.TarInfo(prefix + "other")
                    info.type = extra[1]
                    info.pax_headers = {"path": prefix + extra[0]}
                    archive.addfile(info)
        self.sign(package)
        return package

    def sign(self, package):
        self.checksum = self.base / (package.name + ".sha256")
        digest = hashlib.sha256(package.read_bytes()).hexdigest()
        self.checksum.write_text(f"{digest}  {package.name}\n")

    def install(self, target, success=False, rev=REV):
        env = dict(os.environ, PION_REV=rev, FIXTURES=str(self.base),
                   PATH=str(self.base) + os.pathsep + os.environ["PATH"])
        result = subprocess.run(["bash", SCRIPT, target], env=env, cwd=self.work,
                                capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode == 0, success, result.stderr)
        self.assertEqual(list(self.work.iterdir()), [self.dest] if success else [])

    def test_windows(self):
        self.package(WIN)
        self.install(WIN, True)
        self.assertEqual((self.dest / "out/pionc_win_s3.exe").read_bytes(), b"win")
        self.assertEqual((self.dest / "out/qbe.exe").read_bytes(), b"qbe")
        self.assertEqual((self.dest / "runtime/pion_rt.c").read_bytes(), b"source")

    def test_macos(self):
        self.package(MAC)
        self.install(MAC, True)
        # every download rides out a transient network error instead of falling back to the source bootstrap
        calls = (self.base / "curl-args").read_text().splitlines()
        self.assertEqual(len(calls), 2)
        for call in calls:
            self.assertIn("--retry 3 --retry-delay 2 --retry-connrefused --retry-max-time 50", call)
        for path in ("out/pionc2", "out/qbe", "out/libpionrt.a", "out/libpionrt_simd.a", "std/os/pion.toml"):
            mode = stat.S_IMODE((self.dest / path).stat().st_mode)
            self.assertEqual(mode, 0o755 if path in ("out/pionc2", "out/qbe") else 0o644)

    def test_transient_tls_and_reset_retries(self):
        self.package(WIN)
        (self.base / "curl-exits").write_text("35\n56\n0\n52\n")
        self.install(WIN, True)
        calls = (self.base / "curl-args").read_text().splitlines()
        self.assertEqual(len(calls), 5)

    def test_transient_retry_exhausted(self):
        self.package(WIN)
        (self.base / "curl-exits").write_text("35\n35\n35\n35\n")
        self.install(WIN, False)
        calls = (self.base / "curl-args").read_text().splitlines()
        self.assertEqual(len(calls), 4)

    def test_http_404_does_not_retry(self):
        self.package(WIN)
        (self.base / "curl-exits").write_text("22\n")
        self.install(WIN, False)
        calls = (self.base / "curl-args").read_text().splitlines()
        self.assertEqual(len(calls), 1)

    def test_unavailable_or_invalid_request(self):
        self.install(MAC)
        self.install("unsupported")
        self.install(WIN, rev="bad")

    def test_checksum(self):
        package = self.package(WIN)
        original = self.checksum.read_text()
        self.checksum.write_text(original.replace(package.name, "different.zip"))
        self.install(WIN)
        self.checksum.write_text(original)
        with package.open("ab") as stream:
            stream.write(b"changed")
        self.install(WIN)

    def test_incomplete_or_wrong_package(self):
        for target, path in [(MAC, "lib/libpionrt.a"), (MAC, "lib/libpionrt_simd.a"), (WIN, "share/pion/runtime/pion_rt.h"),
                             (MAC, "bin/qbe"), (WIN, "share/pion/std/os/pion.toml")]:
            with self.subTest(path=path):
                self.package(target, omit=path)
                self.install(target)
        self.package(WIN, commit="0" * 40)
        self.install(WIN)

    def test_tar_entries(self):
        for kind in (tarfile.SYMTYPE, tarfile.LNKTYPE, tarfile.CHRTYPE, tarfile.FIFOTYPE):
            with self.subTest(kind=kind):
                self.package(MAC, ("other", kind))
                self.install(MAC)
        for path in ("nul\0suffix", "../bad", "bin/pionc"):
            with self.subTest(path=path):
                self.package(MAC, (path, tarfile.REGTYPE))
                self.install(MAC)

    def test_expanded_zip_limit(self):
        package = self.package(WIN)
        with zipfile.ZipFile(package, "a", compression=zipfile.ZIP_DEFLATED) as archive:
            with archive.open(f"pion-test-{WIN}/large", "w") as dst:
                block = bytes(1024**2)
                for _ in range(100):
                    dst.write(block)
        self.sign(package)
        self.install(WIN)

    def test_zip_entries(self):
        for kind in (stat.S_IFLNK, stat.S_IFCHR, stat.S_IFIFO):
            with self.subTest(kind=kind):
                self.package(WIN, ("other", kind))
                self.install(WIN)
        for path in ("../escape", "dir\\bad", "dir:ads", "NUL", "BIN/QBE.EXE", "dir./x"):
            with self.subTest(path=path):
                self.package(WIN, (path, stat.S_IFREG))
                self.install(WIN)


if __name__ == "__main__":
    unittest.main()
