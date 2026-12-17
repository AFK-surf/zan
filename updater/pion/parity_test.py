#!/usr/bin/env python3
"""Go <-> pure-Pion parity gate for the Zan updater.

Builds a throwaway Go oracle in a temporary directory (zero checkout writes)
linking directly against the real `updater/internal/{manifest,state,platform,installer,keys}`
and `updater/cmd/zan-launcher/resolve.go`, then asserts strict exit-code (`0`/`1`,
zero signal crashes) and stdout parity (including empty stdout on error) against the
compiled pure-Pion `updater/pion` binary across:
  1. SemVer parsing & comparison (`manifest.CompareSemver`, incl. Unicode spaces like U+00A0)
     + `installer.ValidateVersion`.
  2. Manifest schema validation (incl. omitted optional fields & Go RFC 3339 edge cases),
     compact RFC 8259 canonical JSON (`std/json::stringify`), `SignPayload` domain-separated
     bytes, and **Manifest policy evaluation with pre-verified signer role** (anti-freeze,
     TTL<=60d, future<=10m, anti-rollback watermark, two-tier revocation).
  3. Envelope compact RFC 8259 JSON round-trip (incl. `sigs: null` / omitted vs `sigs: []`).
  4. State JSON round-trip (`ClientState` incl. 64-bit `deviceBucket`, `UpdateStatus`,
     `PendingAppUpdate`, `BundleVersion`, `WindowsCurrentPointer`).
  5. Real host `updater/cmd/zan-launcher/resolve.go` (`resolveActiveAppDir` &
     `resolveUpdaterExe`) across machine, interrupted-swap, legacy SFX (strict & fallback),
     `.` relative cwd, POSIX literal backslash dir names, and portable layouts.
  6. Actual production Ed25519 signatures, deterministic Go v1 signing bytes,
     watermark checks, and streaming file and canonical bundle tree hashes.

`--record` also saves every Go result to testdata/go-oracle/{posix,windows};
`--golden` runs the same checks against those results, without Go (see Oracle).
Re-record after changing a check's inputs, on Linux for posix and on the
Windows CI runner for windows.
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
import re
import select
import shutil
import socketserver
import stat as stat_mod
import struct
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import urllib.request
import zipfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UPDATER_DIR = ROOT / "updater"
PION_PKG_DIR = ROOT / "updater" / "pion"
LIVE_MANIFEST = "https://zan-surf.pages.dev/r/latest.json"
ORACLE_DIR = PION_PKG_DIR / "testdata" / "go-oracle"

# Archives the checks write carry no clock: a recording matches its inputs by digest.
_gzip_init = gzip.GzipFile.__init__
gzip.GzipFile.__init__ = lambda self, *a, mtime=0, **k: _gzip_init(self, *a, mtime=mtime, **k)
_gzip_compress = gzip.compress
gzip.compress = lambda data, compresslevel=9, *, mtime=0: _gzip_compress(data, compresslevel, mtime=mtime)
_zip_writestr = zipfile.ZipFile.writestr
zipfile.ZipFile.writestr = lambda self, info, data, *a, **k: _zip_writestr(
    self, zipfile.ZipInfo(info, (1980, 1, 1, 0, 0, 0)) if isinstance(info, str) else info, data, *a, **k)
_tar_info = tarfile.TarFile.gettarinfo


def _tar_info_epoch(self, *a, **k):
    info = _tar_info(self, *a, **k)
    if info is not None:
        info.mtime, info.uid, info.gid, info.uname, info.gname = 0, 0, 0, "", ""
        info.mode = 0o755 if info.isdir() or info.mode & 0o100 else 0o644  # whatever the umask
    return info


tarfile.TarFile.gettarinfo = _tar_info_epoch

GO_ORACLE_MAIN = r"""package main

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"os"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/AFK-surf/zan/updater/internal/client"
	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/AFK-surf/zan/updater/internal/installer"
	"github.com/AFK-surf/zan/updater/internal/keys"
	"github.com/AFK-surf/zan/updater/internal/manifest"
	"github.com/AFK-surf/zan/updater/internal/platform"
	"github.com/AFK-surf/zan/updater/internal/state"
	"github.com/AFK-surf/zan/updater/internal/tree"
)

func die(err error) {
	fmt.Fprintln(os.Stderr, err)
	os.Exit(1)
}

func writeCompact(v any) {
	out, err := json.Marshal(v)
	if err != nil {
		die(err)
	}
	os.Stdout.Write(out)
}

func main() {
	if setupOracle(os.Args) { return }
	sub := os.Args[1]
	switch sub {
	case "build-delta":
		stats, err := delta.BuildDelta(os.Args[2], os.Args[3], os.Args[4], os.Args[5], os.Args[6], os.Args[7])
		if err != nil {
			die(err)
		}
		fmt.Println(stats.ToTreeSHA)
	case "apply-delta":
		manifest, err := delta.ApplyDelta(os.Args[2], os.Args[3], os.Args[4], os.Args[5])
		if err != nil {
			die(err)
		}
		fmt.Println(manifest.ToTreeSHA256)
	case "inspect-delta":
		manifest, err := readFixtureDeltaManifest(os.Args[2])
		if err != nil {
			die(err)
		}
		writeCompact(manifest)
	case "pack-archive":
		if err := packArchive(os.Args[2], os.Args[3], os.Args[4]); err != nil {
			die(err)
		}
	case "win-cmdline":
		before, _ := platform.SplitWindowsCommandLine(os.Args[5])
		fmt.Println(platform.BuildWindowsChromeCmdLine(os.Args[2], os.Args[3], os.Args[4], os.Args[5]))
		fmt.Println(platform.ExtractUserDataDir(before, "DEFAULT"))
	case "sfx-extract":
		// What the installer stub does with a packed payload.
		trailer, err := installer.ReadTrailer(os.Args[2])
		if err != nil {
			die(err)
		}
		if err := installer.ExtractPayload(os.Args[2], trailer, os.Args[3], nil); err != nil {
			die(err)
		}
	case "extract-archive":
		var err error
		switch os.Args[2] {
		case "tar.gz":
			err = client.ExtractTarGzBundle(os.Args[3], os.Args[4])
		case "zip":
			err = client.ExtractZipBundle(os.Args[3], os.Args[4])
		default:
			err = fmt.Errorf("unknown bundle archive format")
		}
		if err != nil {
			die(err)
		}
	case "lock-owner":
		if pid, locked := state.QueryLockHolderPID(os.Args[2]); locked {
			fmt.Println(pid)
		} else {
			fmt.Println("unlocked")
		}
	case "lock-hold", "lock-try":
		lock, acquired, err := state.TryLock(os.Args[2])
		if err != nil {
			die(err)
		}
		if !acquired {
			fmt.Println("busy")
			return
		}
		defer lock.Unlock()
		lock.WritePID()
		if sub == "lock-try" {
			fmt.Println("free")
			return
		}
		fmt.Println(os.Getpid())
		if _, err := io.Copy(io.Discard, os.Stdin); err != nil {
			die(err)
		}
	case "fetch-latest":
		body, base, err := client.ParityFetchLatest(context.Background(), os.Args[3:], os.Args[2] == "1")
		if err != nil {
			die(err)
		}
		fmt.Println(base)
		os.Stdout.Write(body)
	case "fetch-artifact":
		size, err := strconv.ParseInt(os.Args[5], 10, 64)
		if err != nil {
			die(err)
		}
		path, err := client.ParityDownload(context.Background(), os.Args[2], os.Args[3], os.Args[4], size, os.Args[6] == "1")
		if err != nil {
			die(err)
		}
		fmt.Println(path)
	case "hash-file":
		digest, size, err := tree.HashFile(os.Args[2])
		if err != nil {
			die(err)
		}
		fmt.Printf("%s %d\n", digest, size)
	case "tree-hash", "tree-hash-installed":
		var hash string
		var err error
		if sub == "tree-hash-installed" {
			hash, err = tree.HashInstalledDeltaBase(os.Args[2], os.Args[3])
		} else {
			hash, err = tree.HashDirForPlatform(os.Args[2], os.Args[3])
		}
		if err != nil {
			die(err)
		}
		fmt.Println(hash)
	case "sign-envelope":
		raw, err := os.ReadFile(os.Args[2])
		if err != nil {
			die(err)
		}
		var m manifest.Manifest
		if err := json.Unmarshal(raw, &m); err != nil {
			die(err)
		}
		keyText, err := os.ReadFile(os.Args[4])
		if err != nil {
			die(err)
		}
		key, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(keyText)))
		if err != nil {
			die(err)
		}
		var priv ed25519.PrivateKey
		switch len(key) {
		case ed25519.SeedSize:
			priv = ed25519.NewKeyFromSeed(key)
		case ed25519.PrivateKeySize:
			priv = ed25519.PrivateKey(key)
		default:
			die(fmt.Errorf("invalid test private key length"))
		}
		_, env, err := manifest.BuildEnvelope(&m, map[string]ed25519.PrivateKey{
			os.Args[3]: priv,
		})
		if err != nil {
			die(err)
		}
		os.Stdout.Write(env)
	case "verify-envelope":
		raw, err := os.ReadFile(os.Args[2])
		if err != nil {
			die(err)
		}
		now, err := strconv.ParseInt(os.Args[3], 10, 64)
		if err != nil {
			die(err)
		}
		wm := manifest.Watermark{HighWaterVersion: os.Args[4], RevokedKeyIds: map[string]bool{}}
		if os.Args[5] != "" {
			wm.HighWaterPublishedAt, err = time.Parse(time.RFC3339, os.Args[5])
			if err != nil {
				die(err)
			}
		}
		if os.Args[6] != "" {
			for _, id := range strings.Split(os.Args[6], ",") {
				wm.RevokedKeyIds[id] = true
			}
		}
		pinned, err := keys.DefaultKeys()
		if err != nil {
			die(err)
		}
		verified, err := manifest.VerifyEnvelopeWithOptions(raw, pinned, wm, time.Unix(now, 0),
			manifest.VerifyOptions{AllowExpired: os.Args[7] == "1"})
		if err != nil {
			die(err)
		}
		revoked := make([]string, 0, len(verified.MergedRevoked))
		for key := range verified.MergedRevoked {
			revoked = append(revoked, key)
		}
		sort.Strings(revoked)
		fmt.Printf("OK|%s|%s|%s|%s\n", verified.Manifest.Version,
			verified.VerifiedKeyID, verified.VerifiedRole, strings.Join(revoked, ","))
	case "semver-cmp":
		c, err := manifest.CompareSemver(os.Args[2], os.Args[3])
		if err != nil {
			die(err)
		}
		fmt.Println(c)
	case "validate-version":
		if err := installer.ValidateVersion(os.Args[2]); err != nil {
			die(err)
		}
		fmt.Println("OK")
	case "manifest-marshal", "manifest-canonical", "manifest-validate":
		raw, err := os.ReadFile(os.Args[2])
		if err != nil {
			die(err)
		}
		var m manifest.Manifest
		if err := json.Unmarshal(raw, &m); err != nil {
			die(err)
		}
		if err := manifest.ValidateSchema(&m); err != nil {
			die(err)
		}
		if sub == "manifest-validate" {
			fmt.Println("OK")
			return
		}
		b, err := json.Marshal(&m)
		if err != nil {
			die(err)
		}
		if sub == "manifest-canonical" {
			os.Stdout.Write([]byte(manifest.SignatureDomainSep))
		}
		os.Stdout.Write(b)
	case "manifest-policy":
		raw, err := os.ReadFile(os.Args[2])
		if err != nil {
			die(err)
		}
		var m manifest.Manifest
		if err := json.Unmarshal(raw, &m); err != nil {
			die(err)
		}
		nowSecs, err := strconv.ParseInt(os.Args[3], 10, 64)
		if err != nil {
			die(err)
		}
		wm := manifest.Watermark{HighWaterVersion: os.Args[4], RevokedKeyIds: map[string]bool{}}
		if os.Args[5] != "" {
			t, err := time.Parse(time.RFC3339, os.Args[5])
			if err != nil {
				die(err)
			}
			wm.HighWaterPublishedAt = t
		}
		if os.Args[6] != "" {
			for _, id := range strings.Split(os.Args[6], ",") {
				wm.RevokedKeyIds[id] = true
			}
		}
		allowExpired := os.Args[7] == "1"
		useRoot := os.Args[8] == "1"
		pub, priv, err := ed25519.GenerateKey(rand.Reader)
		if err != nil {
			die(err)
		}
		role := keys.RoleRelease
		keyID := "test-rel"
		if useRoot {
			role = keys.RoleRoot
			keyID = "test-root"
		}
		_, envBytes, err := manifest.BuildEnvelope(&m, map[string]ed25519.PrivateKey{keyID: priv})
		if err != nil {
			die(err)
		}
		vr, err := manifest.VerifyEnvelopeWithOptions(
			envBytes,
			[]keys.PinnedKey{{ID: keyID, Role: role, PublicKey: pub}},
			wm,
			time.Unix(nowSecs, 0).UTC(),
			manifest.VerifyOptions{AllowExpired: allowExpired},
		)
		if err != nil {
			die(err)
		}
		merged := make([]string, 0, len(vr.MergedRevoked))
		for id := range vr.MergedRevoked {
			merged = append(merged, id)
		}
		sort.Strings(merged)
		fmt.Printf("OK|%s\n", strings.Join(merged, ","))
	case "envelope-roundtrip":
		raw, err := os.ReadFile(os.Args[2])
		if err != nil {
			die(err)
		}
		var env manifest.Envelope
		if err := json.Unmarshal(raw, &env); err != nil {
			die(err)
		}
		writeCompact(&env)
	case "state-roundtrip":
		kind, path := os.Args[2], os.Args[3]
		raw, err := os.ReadFile(path)
		if err != nil {
			die(err)
		}
		switch kind {
		case "client":
			var v state.ClientState
			if err := json.Unmarshal(raw, &v); err != nil { die(err) }
			writeCompact(&v)
		case "status":
			var v state.UpdateStatus
			if err := json.Unmarshal(raw, &v); err != nil { die(err) }
			writeCompact(&v)
		case "pending":
			var v state.PendingAppUpdate
			if err := json.Unmarshal(raw, &v); err != nil { die(err) }
			writeCompact(&v)
		case "bundle":
			var v state.BundleVersion
			if err := json.Unmarshal(raw, &v); err != nil { die(err) }
			writeCompact(&v)
		case "current":
			var v platform.WindowsCurrentPointer
			if err := json.Unmarshal(raw, &v); err != nil { die(err) }
			writeCompact(&v)
		default:
			die(fmt.Errorf("unknown kind %s", kind))
		}
	case "resolve-app":
		dir, active, isM, err := resolveActiveAppDir(os.Args[2], os.Args[3] == "1")
		if err != nil {
			die(err)
		}
		mf := "0"
		if isM {
			mf = "1"
		}
		fmt.Printf("OK|%s|%s|%s\n", dir, active, mf)
	case "resolve-updater":
		fmt.Println(resolveUpdaterExe(os.Args[2], os.Args[3], os.Args[4] == "1"))
	default:
		die(fmt.Errorf("unknown subcommand %s", sub))
	}
}
"""

GO_ARCHIVE_ORACLE = """package main

import (
	"archive/tar"
	"archive/zip"
	"compress/gzip"
	"encoding/json"
	"io"
	"io/fs"
	"os"
	"path/filepath"

	"github.com/AFK-surf/zan/updater/internal/delta"
	"github.com/klauspost/compress/zstd"
)

func readFixtureDeltaManifest(path string) (delta.DeltaManifest, error) {
	var manifest delta.DeltaManifest
	file, err := os.Open(path)
	if err != nil { return manifest, err }
	defer file.Close()
	reader, err := zstd.NewReader(file, zstd.WithDecoderConcurrency(1))
	if err != nil { return manifest, err }
	defer reader.Close()
	archive := tar.NewReader(reader)
	if _, err := archive.Next(); err != nil { return manifest, err }
	err = json.NewDecoder(archive).Decode(&manifest)
	return manifest, err
}

func packArchive(format, root, path string) error {
	output, err := os.Create(path)
	if err != nil {
		return err
	}
	defer output.Close()

	if format == "tar.gz" {
		compressed := gzip.NewWriter(output)
		writer := tar.NewWriter(compressed)
		err = filepath.WalkDir(root, func(path string, entry fs.DirEntry, walkErr error) error {
			if walkErr != nil { return walkErr }
			info, err := entry.Info()
			if err != nil { return err }
			var target string
			if info.Mode() & os.ModeSymlink != 0 {
				target, err = os.Readlink(path)
				if err != nil { return err }
			}
			hdr, err := tar.FileInfoHeader(info, target)
			if err != nil { return err }
			rel, err := filepath.Rel(root, path)
			if err != nil { return err }
			hdr.Name = filepath.ToSlash(filepath.Join(filepath.Base(root), rel))
			if err := writer.WriteHeader(hdr); err != nil { return err }
			if !info.Mode().IsRegular() { return nil }
			return streamArchiveFile(path, writer)
		})
		if err != nil { return err }
		if err := writer.Close(); err != nil { return err }
		return compressed.Close()
	}

	writer := zip.NewWriter(output)
	err = filepath.WalkDir(root, func(path string, entry fs.DirEntry, walkErr error) error {
		if walkErr != nil { return walkErr }
		info, err := entry.Info()
		if err != nil { return err }
		hdr, err := zip.FileInfoHeader(info)
		if err != nil { return err }
		rel, err := filepath.Rel(root, path)
		if err != nil { return err }
		hdr.Name = filepath.ToSlash(filepath.Join(filepath.Base(root), rel))
		if entry.IsDir() {
			hdr.Name += "/"
		} else {
			hdr.Method = zip.Deflate
		}
		dst, err := writer.CreateHeader(hdr)
		if err != nil || entry.IsDir() { return err }
		return streamArchiveFile(path, dst)
	})
	if err != nil { return err }
	return writer.Close()
}

func streamArchiveFile(path string, to io.Writer) error {
	in, err := os.Open(path)
	if err != nil { return err }
	defer in.Close()
	_, err = io.Copy(to, in)
	return err
}
"""


# The oracle alone exports these entry points inside its temporary Go module.
# The implementations remain the real updater/internal/client functions.
GO_CLIENT_ORACLE = """package client

import "context"

func ParityFetchLatest(ctx context.Context, bases []string, allowHTTP bool) ([]byte, string, error) {
	return fetchLatestEnvelope(ctx, newSafeHTTPClient(allowHTTP), bases, allowHTTP)
}

func ParityDownload(ctx context.Context, base, path, digest string, size int64, allowHTTP bool) (string, error) {
	return downloadVerified(ctx, newSafeHTTPClient(allowHTTP), base, path, digest, size, allowHTTP, nil)
}
"""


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


class Oracle:
    """Go reference results for the parity checks.

    live runs the Go programs. record runs them too and saves, per call, the
    normalized arguments, a digest of every input path, the exit code, the
    output and what the call wrote. golden replays those recordings without Go:
    small outputs are written back; large ones are produced again by the Pion
    stand-in for the same command, which must give the digest Go gave.
    """

    STORE_LIMIT = 34 * 1024  # compressed bytes an output may take in the store

    def __init__(self, mode: str = "live", folder: Path | None = None, tmp: Path | None = None):
        self.mode = mode
        self.folder = folder
        self.programs: dict[str, tuple[str, list[str] | None]] = {}
        self.aliases: list[tuple[str, str]] = []
        self.arg_aliases: dict[str, str] = {}
        self.calls: dict[str, dict[str, list]] = {}
        self.blobs: dict[str, bytes] = {}
        self.lock = threading.Lock()
        self.local = threading.local()
        if tmp is not None:
            for value in sorted({str(tmp), os.path.realpath(tmp)}, key=len, reverse=True):
                self.alias(value, "{tmp}" if value == str(tmp) else "{tmp-real}")
        if mode == "golden":
            for path in sorted(folder.glob("*.json")):
                group = self.calls.setdefault(path.name.split(".")[0], {})
                for key, queue in json.loads(path.read_text(encoding="utf-8")).items():
                    if key in group:
                        raise ValueError(f"Duplicate oracle key {key} in {path}")
                    group[key] = queue

    @property
    def golden(self) -> bool:
        return self.mode == "golden"

    def alias(self, value: str, name: str) -> None:
        """Replace a run-specific value (a temp root, a PID) in recordings."""
        self.aliases.append((value, name))

    def alias_arg(self, value: str, name: str) -> None:
        """Replace a whole argument (a PID) in recordings."""
        self.arg_aliases[value] = name

    def norm_arg(self, arg: str) -> str:
        return self.arg_aliases.get(arg) or self.norm(arg)

    def norm(self, text: str) -> str:
        for value, name in self.aliases:
            text = text.replace(value, name)
        return text

    def denorm(self, text: str) -> str:
        for value, name in self.aliases:
            text = text.replace(name, value)
        return text

    def byte_aliases(self) -> list[tuple[bytes, bytes]]:
        """Aliases as outputs and files hold them: JSON-escaped, then raw. The order is
        fixed so that "{json}{tmp}" is restored before "{tmp}", which it ends with."""
        pairs = []
        for value, name in self.aliases:
            escaped = json.dumps(value)[1:-1]
            if escaped != value:
                pairs.append((escaped.encode(), b"{json}" + name.encode()))
            pairs.append((value.encode(), name.encode()))
        return pairs

    def norm_bytes(self, data: bytes) -> bytes:
        for value, name in self.byte_aliases():
            data = data.replace(value, name)
        return data

    def denorm_bytes(self, data: bytes) -> bytes:
        for value, name in self.byte_aliases():
            data = data.replace(name, value)
        return data

    def pair(self, go, pion):
        """Programs to check one by one against literal expectations. Go met them when it was
        recorded, so a replay checks Pion alone, and Go's calls here are not recorded."""
        for binary in (pion,) if self.golden else (go, pion):
            self.local.quiet = True
            try:
                yield binary
            finally:
                self.local.quiet = False

    @contextmanager
    def quiet(self, on: bool = True):
        """Go calls whose results a replay does not need: run, never recorded."""
        before = getattr(self.local, "quiet", False)
        self.local.quiet = before or on
        try:
            yield
        finally:
            self.local.quiet = before

    def pair_size(self) -> int:
        return 1 if self.golden else 2

    def value(self, name: str, compute):
        """A Go result the checks compare with Pion's: computed, saved when recording, loaded when replaying."""
        group = self.group()
        if self.golden:
            with self.lock:
                queue = self.calls.get(group, {}).get("value:" + name)
                assert queue, f"[golden] no recorded Go value {name} in {group}"
                return queue.pop(0)["value"]
        result = json.loads(json.dumps(compute()))
        if self.mode == "record":
            with self.lock:
                self.calls.setdefault(group, {}).setdefault("value:" + name, []).append({"value": result, "argv": [name]})
        return result

    def program(self, name: str, path: Path, build=None, stand_in: list | None = None) -> Path:
        """A Go program: built unless replaying; stand_in is the Pion argv prefix for the same commands."""
        if not self.golden and build is not None:
            build(path)
        with self.lock:
            if str(path) in self.programs:
                raise ValueError(f"Duplicate oracle program {path}")
            self.programs[str(path)] = (name, [str(s) for s in stand_in] if stand_in else None)
        return path

    def owns(self, binary) -> bool:
        with self.lock:
            return str(binary) in self.programs

    @staticmethod
    def group() -> str:
        frame = sys._getframe(2)
        while frame:
            name = getattr(frame.f_code, "co_qualname", frame.f_code.co_name).split(".")[0]
            if name.startswith("check_") or name == "main":
                return name
            frame = frame.f_back
        return "main"

    def digest(self, path: Path) -> str | None:
        try:
            info = os.lstat(path)
        except (FileNotFoundError, NotADirectoryError):
            return None
        h = hashlib.sha256()
        if stat_mod.S_ISLNK(info.st_mode):
            h.update(b"l" + self.norm(os.readlink(path)).encode())
        elif stat_mod.S_ISDIR(info.st_mode):
            h.update(b"d")
            for child in sorted(os.listdir(path)):
                h.update(child.encode() + b"\0" + (self.digest(Path(path) / child) or "").encode())
        else:
            h.update(b"f%d%d" % (bool(info.st_mode & 0o100), info.st_nlink > 1))
            try:
                if info.st_size <= 1 << 20:  # small files may name the run's paths
                    data = Path(path).read_bytes()
                    if data[:2] == b"\x1f\x8b":  # zlib builds compress differently
                        try:
                            data = b"gzip\0" + gzip.decompress(data)
                        except (OSError, EOFError, zlib.error):
                            pass
                    h.update(self.norm_bytes(data))
                else:
                    with open(path, "rb") as stream:
                        for block in iter(lambda: stream.read(1 << 20), b""):
                            h.update(block)
            except PermissionError:  # a byte range another process holds locked on Windows
                h.update(b"\0locked")
        return h.hexdigest()

    @staticmethod
    def size(path: Path) -> int:
        if os.path.islink(path) or not os.path.isdir(path):
            return os.lstat(path).st_size
        return sum(os.lstat(Path(d) / n).st_size for d, _, files in os.walk(path) for n in files)

    def snapshot(self, path: Path) -> list:
        """A file or tree as [relative path, kind, permissions, data or link target]."""
        entries = []

        def walk(p: Path, rel: str) -> None:
            info = os.lstat(p)
            if stat_mod.S_ISLNK(info.st_mode):
                entries.append([rel, "l", 0, self.norm(os.readlink(p))])
            elif stat_mod.S_ISDIR(info.st_mode):
                entries.append([rel, "d", 0, ""])
                for child in sorted(os.listdir(p)):
                    walk(p / child, f"{rel}/{child}" if rel else child)
            else:
                data = p.read_bytes()
                entries.append([rel, "f", info.st_mode & 0o777, self.put(self.norm_bytes(data) if len(data) <= 1 << 20 else data)])

        walk(Path(path), "")
        return entries

    def put(self, data: bytes) -> str:
        key = hashlib.sha256(data).hexdigest()[:24]
        with self.lock:
            self.blobs[key] = zlib.compress(data, 9)
        return key

    def blob(self, key: str) -> bytes:
        return zlib.decompress((self.folder / "blobs" / f"{key}.z").read_bytes())

    def restore(self, path: Path, entries: list) -> None:
        if os.path.lexists(path):
            shutil.rmtree(path) if os.path.isdir(path) and not os.path.islink(path) else os.unlink(path)
        for rel, kind, mode, value in entries:
            parts = Path(rel).parts
            assert not Path(rel).is_absolute() and ".." not in parts, ("[golden] tree entry outside its output", rel)
            target = Path(path) / rel if rel else Path(path)
            target.parent.mkdir(parents=True, exist_ok=True)
            if kind == "d":
                target.mkdir(exist_ok=True)
            elif kind == "l":
                os.symlink(self.denorm(value), target)
            else:
                data = self.blob(value)
                target.write_bytes(self.denorm_bytes(data) if len(data) <= 1 << 20 else data)
                target.chmod(mode)

    def paths(self, argv: list[str], cwd) -> list[tuple[int, Path]]:
        """Arguments naming paths under the run's temp roots."""
        found = []
        for i, arg in enumerate(argv):
            candidate = Path(arg) if os.path.isabs(arg) else (Path(cwd) / arg if cwd else None)
            if candidate is not None and self.norm(str(candidate)) != str(candidate):
                found.append((i, candidate))
        return found

    def call(self, binary, args, *, cwd=None, env=None, timeout=None, stand_in=None, umask=-1) -> tuple[int, bytes, bytes]:
        argv = [str(a) for a in args]
        run = lambda cmd: subprocess.run(cmd, capture_output=True, cwd=cwd, env=env, timeout=timeout, umask=umask)
        if not self.owns(binary):
            p = run([str(binary), *argv])
            return p.returncode, p.stdout, p.stderr
        with self.lock:
            name, default_stand_in = self.programs[str(binary)]
        if self.mode == "live" or getattr(self.local, "quiet", False):
            p = run([str(binary), *argv])
            return p.returncode, p.stdout, p.stderr
        group = self.group()
        targets = self.paths(argv, cwd)
        before = {i: self.digest(p) for i, p in targets}
        key = hashlib.sha256(json.dumps([name, [self.norm_arg(a) for a in argv], self.norm(str(cwd or "")),
                                         sorted(before.items())]).encode()).hexdigest()[:32]
        if self.mode == "record":
            p = run([str(binary), *argv])
            outputs = {}
            for i, path in targets:
                after = self.digest(path)
                if after == before[i]:
                    continue
                entry = {"digest": after}
                if after is not None and self.size(path) <= 8 << 20:
                    snap = self.snapshot(path)
                    stored = sum(len(self.blobs[e[3]]) for e in snap if e[1] == "f")
                    if stored <= self.STORE_LIMIT:
                        entry["tree"] = snap
                outputs[str(i)] = entry
            text = lambda data: self.norm_bytes(data).decode("utf-8", "surrogateescape")
            record = {"argv": [self.norm_arg(a) for a in argv], "rc": p.returncode,
                      "stdout": text(p.stdout), "stderr": text(p.stderr), "outputs": outputs}
            with self.lock:
                self.calls.setdefault(group, {}).setdefault(key, []).append(record)
            return p.returncode, p.stdout, p.stderr
        with self.lock:
            queue = self.calls.get(group, {}).get(key)
            if not queue:
                raise AssertionError(f"[golden] no recorded Go call {name} {[self.norm_arg(a) for a in argv]} in {group}: "
                                     "its inputs differ from the recording")
            record = queue.pop(0)
        produced = [(int(i), out) for i, out in record["outputs"].items()]
        if any(out["digest"] is not None and "tree" not in out for _, out in produced):
            prefix = stand_in or default_stand_in
            assert prefix, f"[golden] {name} {record['argv']} needs a Pion stand-in to reproduce its output"
            p = run([*prefix, *argv])
            assert p.returncode == record["rc"], ("[golden] stand-in exit code", record["argv"], p)
        for i, out in produced:
            path = Path(argv[i]) if os.path.isabs(argv[i]) else Path(cwd) / argv[i]
            if out["digest"] is None:
                if os.path.lexists(path):
                    shutil.rmtree(path) if os.path.isdir(path) and not os.path.islink(path) else os.unlink(path)
            elif "tree" in out:
                self.restore(path, out["tree"])
            else:
                assert self.digest(path) == out["digest"], ("[golden] Pion output differs from Go's", record["argv"], i)
        data = lambda text: self.denorm_bytes(text.encode("utf-8", "surrogateescape"))
        return record["rc"], data(record["stdout"]), data(record["stderr"])

    def run(self, binary, args, *, cwd=None, env=None, timeout=None, stand_in=None, umask=-1) -> subprocess.CompletedProcess:
        rc, out, err = self.call(binary, args, cwd=cwd, env=env, timeout=timeout, stand_in=stand_in, umask=umask)
        return subprocess.CompletedProcess([str(binary), *map(str, args)], rc, out, err)

    def save(self) -> None:
        if self.golden:
            left = [(group, record["argv"]) for group, calls in self.calls.items() for queue in calls.values() for record in queue]
            assert not left, f"[golden] recorded Go calls never replayed: {left[:5]}"
            return
        if self.mode != "record":
            return
        shutil.rmtree(self.folder, ignore_errors=True)
        (self.folder / "blobs").mkdir(parents=True)
        used = {e[3] for calls in self.calls.values() for queue in calls.values() for record in queue
                for out in record.get("outputs", {}).values() for e in out.get("tree", []) if e[1] == "f"}
        for group, calls in sorted(self.calls.items()):
            chunks, size = [{}], 0
            for key, queue in sorted(calls.items()):
                entry = len(json.dumps(queue))
                if chunks[-1] and size + entry > 30 * 1024:
                    chunks.append({})
                    size = 0
                chunks[-1][key] = queue
                size += entry
            for n, chunk in enumerate(chunks, 1):
                text = "{\n" + ",\n".join(f"{json.dumps(k)}: {json.dumps(v, sort_keys=True)}" for k, v in chunk.items()) + "\n}\n"
                (self.folder / f"{group}.{n}.json").write_text(text, encoding="utf-8", newline="\n")
        for key in sorted(used):
            (self.folder / "blobs" / f"{key}.z").write_bytes(self.blobs[key])
        sizes = sorted((p.stat().st_size, p.relative_to(self.folder).as_posix()) for p in self.folder.rglob("*") if p.is_file())
        print(f"GO_ORACLE_RECORDED files={len(sizes)} bytes={sum(s for s, _ in sizes)} largest={sizes[-1]}", flush=True)


ORACLE = Oracle()


def run_bin(binary: Path, args: list[str], *, cwd: Path | None = None) -> tuple[int, bytes, bytes]:
    if ORACLE.owns(binary):
        return ORACLE.call(binary, args, cwd=cwd)
    p = subprocess.run([str(binary), *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=str(cwd) if cwd else None)
    return p.returncode, p.stdout, p.stderr


def assert_parity(
    go_bin: Path,
    pion_bin: Path,
    label: str,
    args: list[str],
    *,
    expect_ok: bool | None = None,
    cwd: Path | None = None,
    semantic_json: bool = False,
) -> None:
    g_rc, g_out, g_err = run_bin(go_bin, args, cwd=cwd)
    p_rc, p_out, p_err = run_bin(pion_bin, args, cwd=cwd)
    if g_rc < 0 or p_rc < 0:
        raise AssertionError(f"[{label}] process killed by signal: go_rc={g_rc} pion_rc={p_rc}")
    if g_rc not in (0, 1) or p_rc not in (0, 1):
        raise AssertionError(f"[{label}] unexpected non-0/1 exit code: go_rc={g_rc} pion_rc={p_rc}")
    if g_rc != p_rc:
        raise AssertionError(
            f"[{label}] exit parity mismatch: go_rc={g_rc} (err={g_err!r}) vs pion_rc={p_rc} (err={p_err!r})"
        )
    if expect_ok is True and g_rc != 0:
        raise AssertionError(f"[{label}] expected OK, got rc={g_rc} err={g_err!r}")
    if expect_ok is False and g_rc == 0:
        raise AssertionError(f"[{label}] expected ERR, got OK out={g_out!r}")
    if g_rc != 0:
        if g_out != b"" or p_out != b"":
            raise AssertionError(f"[{label}] non-empty stdout on error: go={g_out!r} pion={p_out!r}")
        return
    if semantic_json:
        g_obj = json.loads(g_out.decode("utf-8"))
        p_obj = json.loads(p_out.decode("utf-8"))
        if g_obj != p_obj:
            raise AssertionError(f"[{label}] JSON SEMANTIC MISMATCH:\n--- GO ---\n{g_obj!r}\n--- PION ---\n{p_obj!r}")
        return
    if g_out != p_out:
        g_sha = hashlib.sha256(g_out).hexdigest()[:16]
        p_sha = hashlib.sha256(p_out).hexdigest()[:16]
        raise AssertionError(
            f"[{label}] STDOUT BYTE MISMATCH (rc={g_rc}, go sha={g_sha} len={len(g_out)} vs pion sha={p_sha} len={len(p_out)}):\n"
            f"--- GO ---\n{g_out.decode('utf-8', 'replace')}\n--- PION ---\n{p_out.decode('utf-8', 'replace')}"
        )


def write_file(p: Path, content: str) -> None:
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(content, encoding="utf-8")


def check_production_envelope(go_bin: Path, pion_bin: Path, path: Path, tmp: Path, literal: bool = False) -> int:
    """literal: an envelope no recording can hold (today's), checked against each case's expected outcome."""
    def expect(label, args, *, expect_ok):
        if not literal:
            return assert_parity(go_bin, pion_bin, label, args, expect_ok=expect_ok)
        rc, out, err = run_bin(pion_bin, args)
        assert rc == (0 if expect_ok else 1) and (expect_ok or out == b""), (label, rc, out, err)

    envelope = json.loads(path.read_bytes())
    manifest = json.loads(base64.b64decode(envelope["signed"]))
    published = int(datetime.fromisoformat(manifest["publishedAt"].replace("Z", "+00:00")).timestamp())
    expired = int(datetime.fromisoformat(manifest["expiresAt"].replace("Z", "+00:00")).timestamp()) + 1
    for label, now, high_ver, high_at, revoked, allow, ok in [
        ("verified", published, "", "", "", "0", True),
        ("expired", expired, "", "", "", "0", False),
        ("renewal", expired, "", "", "", "1", True),
        ("future", published - 601, "", "", "", "0", False),
        ("rollback-version", published, "999.0.0", "", "", "0", False),
        ("rollback-date", published, "", "2999-01-01T00:00:00Z", "", "0", False),
        ("revoked-signers", published, "", "", ",".join(s["keyId"] for s in envelope["sigs"]), "0", False),
    ]:
        args = ["verify-envelope", str(path), str(now), high_ver, high_at, revoked, allow]
        expect(f"{path.name}:{label}", args, expect_ok=ok)

    # Prepending valid JSON whitespace changes the signed bytes, including for
    # decoders that would otherwise see the same fields and values.
    envelope["signed"] = base64.b64encode(b" " + base64.b64decode(envelope["signed"])).decode("ascii")
    tampered = tmp / "modified-signing-bytes.json"
    tampered.write_text(json.dumps(envelope), encoding="utf-8")
    expect(f"{path.name}:modified-payload", ["verify-envelope", str(tampered), str(published), "", "", "", "0"], expect_ok=False)
    return 8


def check_tree_hashes(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    root = tmp / "bundle-tree"
    root.mkdir()
    checks = 0
    assert_parity(go_bin, pion_bin, "empty tree", ["tree-hash", str(root), "darwin-arm64"], expect_ok=True)
    checks += 1
    (root / "empty").mkdir()
    binary = root / "Contents" / "MacOS" / "Chromium"
    binary.parent.mkdir(parents=True)
    binary.write_bytes(bytes(range(256)) * 4097)
    binary.chmod(0o755)
    write_file(root / "résumé-🦉.txt", "utf-8 path")
    write_file(root / "Contents-note.txt", "")
    assert_parity(go_bin, pion_bin, "multi-buffer file", ["hash-file", str(binary)], expect_ok=True)
    checks += 1
    if os.name != "nt":
        (root / "Contents" / "framework").symlink_to("MacOS/Chromium")
    for plat in ["darwin-arm64", "win32-x64", " WINDOWS-x64 "]:
        assert_parity(go_bin, pion_bin, f"tree:{plat}", ["tree-hash", str(root), plat], expect_ok=True)
        checks += 1

    if os.name != "nt":
        alias = tmp / "chromium-external-hardlink"
        os.link(binary, alias)
        assert_parity(go_bin, pion_bin, "unexpected hardlink", ["tree-hash", str(root), "darwin-arm64"], expect_ok=False)
        assert_parity(go_bin, pion_bin, "installed Chromium hardlink", ["tree-hash-installed", str(root), "darwin-arm64"], expect_ok=True)
        checks += 2
        alias.unlink()
        write_file(root / "NUL.txt", "")
        assert_parity(go_bin, pion_bin, "reserved name", ["tree-hash", str(root), "darwin-arm64"], expect_ok=False)
        checks += 1
        (root / "NUL.txt").unlink()
        (root / "root-alias").symlink_to(".")
        assert_parity(go_bin, pion_bin, "link to bundle root", ["tree-hash", str(root), "darwin-arm64"], expect_ok=False)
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
            assert_parity(go_bin, pion_bin, label, ["tree-hash", str(root), "darwin-arm64"], expect_ok=False)
            link.unlink()
            checks += 1
    return checks


GO_LOCK_PROTOCOL = r"""
# Go updater/internal/state lock_{unix,windows}.go, for golden runs. Unix: an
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


def check_updater_locks(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    if os.name == "nt":
        return 0
    if ORACLE.golden:
        # Installed Go updaters take and query locks this way.
        go_bin = tmp / "go-lock-protocol"
        go_bin.write_text(f"#!{sys.executable}\n" + GO_LOCK_PROTOCOL, encoding="utf-8")
        go_bin.chmod(0o755)
    checks = 0
    for holder_bin, observer in [(go_bin, pion_bin), (pion_bin, go_bin)]:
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
                p = subprocess.run([str(observer), action, path], capture_output=True)  # live processes only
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


def check_release_transport(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    artifact_path = "releases/1.0.0/test.zip"
    payload = b"\x00\xffabcdefgh"
    digest = hashlib.sha256(payload).hexdigest()
    alternate_digest = hashlib.sha256(b"x" * len(payload)).hexdigest()
    partial = (200, [("Content-Length", "10"), ("ETag", '"first"')], payload[:3])
    limit = 2 * 1024 * 1024
    # Each case owns its servers and temp folders. Running them concurrently
    # overlaps the binaries' retry backoff without sharing any fixture.
    cases = []

    def call(binary, args, home):
        # Isolate and inspect temp files for both successful and failed transfers.
        env = dict(os.environ, TMPDIR=str(home), TMP=str(home), TEMP=str(home))
        return subprocess.run([str(binary), *args], capture_output=True, timeout=25, env=env)

    def artifact(*args, **kwargs):
        cases.append(lambda: artifact_case(*args, **kwargs))

    def artifact_case(label, responses, ranges, *, error="", expected_digest=digest, allow_http="1"):
        for binary in ORACLE.pair(go_bin, pion_bin):
            with tempfile.TemporaryDirectory(dir=tmp) as folder, release_server(
                lambda i, _path, _headers: responses[i] if i < len(responses) else (418, [], b""),
            ) as (url, seen):
                home = Path(folder)
                result = call(
                    binary, ["fetch-artifact", url, artifact_path, expected_digest, "10", allow_http], home,
                )
                if error:
                    assert (result.returncode, result.stdout, result.stderr.decode()) == (1, b"", error + "\n"), (
                        label, binary, result,
                    )
                else:
                    assert result.returncode == 0, (label, binary, result)
                    path = Path(os.fsdecode(result.stdout.rstrip(b"\n")))
                    assert path.parent.resolve() == home.resolve(), (label, binary, path)
                    assert path.read_bytes() == payload, (label, binary, path.read_bytes())
                    path.unlink()
                assert list(home.iterdir()) == [], (label, binary, list(home.iterdir()))
                offsets = [(headers.get("Range", ""), headers.get("If-Range", "")) for _, headers in seen]
                assert offsets == ranges, (label, binary, offsets)
                assert all(path == "/" + artifact_path for path, _ in seen), (label, binary, seen)
                assert all(h.get("Accept-Encoding") == "identity" for _, h in seen), (label, binary, seen)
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
        for binary in ORACLE.pair(go_bin, pion_bin):
            with release_server(respond) as (url, seen):
                bases = [url + "/missing", url + "/good///"] if fallback else [url]
                result = call(binary, ["fetch-latest", "1", *bases], tmp)
                if error:
                    assert (result.returncode, result.stdout, result.stderr.decode()) == (1, b"", error + "\n"), (
                        label, binary, result,
                    )
                else:
                    chosen = (url + "/good") if fallback else url
                    expected = chosen.encode() + b"\n" + payload
                    assert (result.returncode, result.stdout) == (0, expected), (label, binary, result.stderr)
                assert [path for path, _ in seen] == paths, (label, binary, seen)
                assert all(h.get("Cache-Control") == "no-cache" and not h.get("Range") for _, h in seen), (
                    label, binary, seen,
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
            result = call(pion_bin, ["fetch-latest", "1", url], tmp)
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


def check_release_proxy(go_bin: Path, pion_bin: Path) -> int:
    # An HTTP CONNECT error exercises the proxy route without consulting DNS
    # or contacting the synthetic release origin.
    failure = (502, [], b"private proxy diagnostics")
    with release_server(lambda *_: failure) as (proxy, seen):
        env = {k: v for k, v in os.environ.items() if not k.lower().endswith("_proxy")}
        env.pop("REQUEST_METHOD", None)
        authenticated_proxy = proxy.replace("://", "://user:secret@", 1)
        for proxy_url in (proxy, authenticated_proxy):
            env["HTTPS_PROXY"] = proxy_url
            for binary in ORACLE.pair(go_bin, pion_bin):
                seen.clear()
                p = subprocess.run(
                    [str(binary), "fetch-latest", "0", "https://zan-updates.invalid"],
                    capture_output=True, timeout=25, env=env,
                )
                assert (p.returncode, p.stdout, p.stderr) == (
                    1, b"", b"GET latest.json: proxy connection failed\n",
                ), (binary, p)
                assert [target for target, _ in seen] == ["zan-updates.invalid:443"] * 3, (binary, seen)
                auth = "Basic " + base64.b64encode(b"user:secret").decode() if proxy_url == authenticated_proxy else None
                assert all(headers.get("Proxy-Authorization") == auth for _, headers in seen), (binary, seen)

        # Go's updater bypasses proxies for loopback origins even if
        # HTTP_PROXY is set. Verify that the direct route is used.
        seen.clear()
        env["HTTP_PROXY"] = proxy
        with release_server(lambda *_: (200, [], b"envelope")) as (loopback, direct):
            for binary in ORACLE.pair(go_bin, pion_bin):
                p = subprocess.run(
                    [str(binary), "fetch-latest", "1", loopback],
                    capture_output=True, timeout=25, env=env,
                )
                assert (p.returncode, p.stdout) == (0, loopback.encode() + b"\nenvelope"), (binary, p)
            assert [target for target, _ in direct] == ["/latest.json"] * ORACLE.pair_size(), direct
            assert seen == [], seen
    return 3 + check_socks_route(go_bin, pion_bin, env)


def check_socks_route(go_bin: Path, pion_bin: Path, env: dict[str, str]) -> int:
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
            for binary in ORACLE.pair(go_bin, pion_bin):
                p = subprocess.run(
                    [str(binary), "fetch-latest", "1", base], capture_output=True, timeout=25, env=env,
                )
                assert (p.returncode, p.stdout) == (0, base.encode() + b"\nenvelope"), (binary, p)
        finally:
            server.shutdown()
            thread.join()
    expected = (b"zan-updates.invalid", 80, b"GET /latest.json HTTP/1.1")
    assert targets == [expected] * ORACLE.pair_size(), targets
    return 1


def check_updater_commands(go_exe: str, pion_bin: Path, tmp: Path) -> int:
    if os.name == "nt":
        go_updater = tmp / "go_updater_command.exe"
    else:
        go_updater = ORACLE.program(
            "zan-updater", tmp / "go_updater_command",
            lambda out: subprocess.check_call([go_exe, "build", "-o", str(out), "./cmd/zan-updater"], cwd=UPDATER_DIR),
            stand_in=[pion_bin])
    profile = tmp / "command-profile"
    updates = profile / "updates"
    updates.mkdir(parents=True)
    user_data = ["--user-data-dir", str(profile)]
    for binary in (go_updater, pion_bin):
        code, out, err = run_bin(binary, ["status", *user_data])
        assert (code, json.loads(out), err) == (0, {"state": "idle"}, b""), (binary, code, out, err)
        assert run_bin(binary, ["apply", *user_data]) == (2, b"", b""), binary
    status = {
        "state": "staged_app", "currentVersion": "0.5.3", "bundleVersion": "0.5.3",
        "availableVersion": "0.5.4", "layer": "delta", "downloadedBytes": 37,
        "fullArchiveBytes": 163, "checkedAt": "2026-12-17T06:00:00Z", "message": "Update ready",
    }
    (updates / "status.json").write_text(json.dumps(status), encoding="utf-8")
    results = []
    for binary in (go_updater, pion_bin):
        code, out, err = run_bin(binary, ["status", *user_data])
        assert code == 0 and not err, (binary, code, out, err)
        results.append(json.loads(out))
    assert results[0] == results[1], results

    # A fresh state file exits before checking the bundle or sleeping.
    (updates / "state.json").write_text(json.dumps({
        "lastCheckAt": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "deviceBucket": 0,
    }), encoding="utf-8")
    for binary in ORACLE.pair(go_updater, pion_bin):
        result = subprocess.run(
            [str(binary), "check", *user_data, "--startup-delay", "30s", "--bundle-dir", str(profile / "missing")],
            capture_output=True, timeout=5,
        )
        assert (result.returncode, result.stdout, result.stderr) == (0, b"", b""), (binary, result)
    assert run_bin(pion_bin, ["watch", *user_data]) == (0, b"", b"")
    lifecycle = check_windows_commands if os.name == "nt" else check_shell_lifecycle
    return 5 + check_launcher_shell(go_updater, pion_bin, tmp) + lifecycle(go_updater, pion_bin, tmp)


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


def check_machine_delta_pair(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    base, target = tmp / "machine-old", tmp / "machine-new"
    for folder, version in ((base, "0.5.4"), (target, "0.5.5")):
        folder.mkdir()
        (folder / "zan-version.json").write_text(json.dumps({"version": version}), encoding="utf-8")
        for name in ("chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "zan.ico"):
            (folder / name).write_bytes((name + version).encode())
    for label, builder, applier in (("go", go_bin, pion_bin), ("pion", pion_bin, go_bin)):
        patch = tmp / f"Zan-Delta-{label}.zdelta"
        rc, sha, err = run_bin(builder, ["build-delta", str(base), str(target), "win32-x64",
                                           "0.5.4", "0.5.5", str(patch)])
        assert rc == 0 and len(sha.strip()) == 64, (label, rc, err)
        dest = tmp / f"Application-{label}"
        cmd = ["apply-delta", str(base), str(patch), str(dest), sha.strip().decode()]
        rc, out, err = run_bin(applier, cmd)
        assert rc == 0 and out.strip() == sha.strip(), (label, rc, err)
        assert all((dest / f.name).read_bytes() == f.read_bytes() for f in target.iterdir())
        browser = base / "chrome.exe"
        original = browser.read_bytes()
        browser.write_bytes(b"changed base")
        rejected = tmp / f"rejected-{label}"
        try:
            # Go checks the machine base in its activator, outside ApplyDelta.
            # Pion also enforces it in the decoder for either encoder's output.
            rc, _, _ = run_bin(pion_bin, [*cmd[:3], str(rejected), cmd[-1]])
            assert rc != 0 and not rejected.exists(), (label, rc)
        finally:
            browser.write_bytes(original)
    print("Windows machine delta Go/Pion cross-apply and changed-base rejection passed")
    return 4


def add_setup_oracle(package: Path) -> None:
    shutil.copy2(UPDATER_DIR / "cmd/zan-setup/args.go", package / "setup_args.go")
    shutil.copy2(UPDATER_DIR / "cmd/zan-setup/machine.go", package / "machine.go")
    (package / "setup.go").write_text(r"""package main

import (
    "encoding/json"
    "fmt"
    "os"
    "github.com/AFK-surf/zan/updater/internal/installer"
    "github.com/AFK-surf/zan/updater/internal/state"
)


type fixtureHost struct { fault string; cancel chan struct{} }
func (h fixtureHost) inspect(path string, wantDir bool) (bool, error) {
    info, err := os.Lstat(path)
    if os.IsNotExist(err) { return false, nil }
    if err != nil { return false, err }
    if info.IsDir() != wantDir { return false, fmt.Errorf("wrong type: %s", path) }
    return true, nil
}
func (h fixtureHost) locked(path string) bool { return false }
func (h fixtureHost) grantAppContainer(stage string) error {
    if h.fault == "cancel" { close(h.cancel) }
    return nil
}
func (h fixtureHost) register(root, version string, desktop bool) error {
    if h.fault == "fail" { return fmt.Errorf("registration failed") }
    return nil
}
func (h fixtureHost) unregister(root string) error { return nil }

func setupOracle(args []string) bool {
    write := json.NewEncoder(os.Stdout).Encode
    check := func(err error) {
        if err != nil { fmt.Fprintln(os.Stderr, err); os.Exit(1) }
    }
    switch args[1] {
    case "setup-args":
        check(write(parseSetupArgs(args[3:], args[2])))
    case "setup-owned":
        root := args[2]
        check(installer.ValidateInstallDir(root))
        marker, exists, err := installer.ReadMarker(root)
        check(err)
        owned := installer.ResolveOwned(marker, exists)
        active, err := installer.HasActiveStagingLock(root, owned)
        check(err)
        check(write(map[string]any{"strict": owned.Strict, "apps": owned.AppDirs,
                                    "staging": owned.StagingDirs, "active": active}))
    case "setup-pack-fixture":
        _, err := installer.PackSFXWithUninstaller(args[2], args[3], args[4], args[5], "1.0.0", args[6])
        check(err)
    case "setup-ui":
        tr, err := installer.ReadTrailer(args[2])
        check(err)
        ui, dir, err := installer.ExtractEmbeddedUI(args[2], tr)
        check(err)
        data, err := os.ReadFile(ui)
        os.RemoveAll(dir)
        check(err)
        check(os.WriteFile(args[3], data, 0600))
    case "setup-engine":
        exe, pf, machine, mode := args[2], args[3], args[4] == "machine", args[5]
        host := fixtureHost{mode, make(chan struct{})}
        layout := newMachineLayout(pf, host)
        if mode == "uninstall" {
            if machine { check(layout.uninstall()) } else {
                check(installer.CleanupOwnedFilesWithHook(layout.root, "", nil))
            }
            return true
        }
        tr, err := installer.ReadTrailer(exe)
        check(err)
        if machine {
            check(layout.install(exe, tr, machineInstallOptions{desktop:true, cancel:host.cancel}))
        } else {
            _, err := installer.WriteVersionedInstall(exe, tr, layout.root, nil, &installer.InstallHooks{
                CancelCh: host.cancel, DesktopShortcut: true, PreActivate: host.grantAppContainer,
                PostActivate: func(dir, app string) error { return host.register(dir, tr.Version, true) },
            })
            check(err)
        }
    case "setup-hold":
        lock, acquired, err := state.TryLock(args[2])
        check(err)
        if !acquired { os.Exit(1) }
        fmt.Println("ready")
        os.Stdin.Read(make([]byte, 1))
        lock.Unlock()
    default:
        return false
    }
    return true
}
""", encoding="utf-8")


def go_output(binary: Path, args: list) -> bytes:
    """check_output for a Go program, from the recording when replaying."""
    rc, out, err = run_bin(binary, [str(a) for a in args])
    assert rc == 0, (args, rc, err)
    return out


def check_setup_core(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    cases = [
        (r"Zan-Setup.exe /S /D=D:\a\_temp\zan-smoke", ["/S", r"/D=D:\a\_temp\zan-smoke"]),
        (r"Zan-Setup.exe /S /D=C:\My Apps\Zan", ["/S", r"/D=C:\My", r"Apps\Zan"]),
        (r"Uninstall.exe /S _?=D:\a\_temp\zan-smoke", ["/S", r"_?=D:\a\_temp\zan-smoke"]),
        ("", ["--uninstall", "--no-launch"]),
        ("", ["--install-pipe", r"--dir=C:\Users\lin\AppData\Local\Zan", "--no-desktop", "--default-browser"]),
        ('"C:\\安装 文件\\Setup.exe" /d="C:\\新 目录"', ["/d=ignored", "--ZAN-ELEVATED"]),
        ("", ["--silent", "--DIR", '"C:\\One Two"', "--dir", "--no-launch", "--dir"]),
        ("Uninstall.exe _?=C:\\App Folder", ["/Uninstall", "_?=C:\\App", "Folder"]),
    ]
    for raw, argv in cases:
        args = ["setup-args", raw, *argv]
        expected = json.loads(go_output(go_bin, args))
        actual = json.loads(subprocess.check_output([pion_bin, *args]))
        assert actual == {k: v for k, v in expected.items() if v is not False}, (args, expected, actual)

    root = tmp / "setup-ownership"
    root.mkdir()
    marker = root / ".zan-installed"
    stage = ".staging-app-live"
    strict = {"format": "zan-manifest-v1", "version": "1", "appDir": "app-1",
              "ownedAppDirs": ["app-2", "app-2", "../app-3", "app-CON"],
              "ownedStagingDirs": [stage, ".staging-app-absent", ".staging-app-../bad"]}
    args = ["setup-owned", str(root)]

    def compare(active: str = "") -> None:
        expected = json.loads(go_output(go_bin, args))
        actual = json.loads(subprocess.check_output([pion_bin, *args]))
        for key in ["apps", "staging"]:
            assert sorted(actual.get(key, [])) == sorted(expected[key]), (expected, actual)
        assert actual.get("strict", False) == expected["strict"]
        assert actual.get("active", "") == expected["active"] == active
        assert not (root / ".staging-app-absent.lock").exists()

    compare()
    (root / "current.json").write_text('{"appDir":"app-99"}', encoding="utf-8")
    for binary in [go_bin, pion_bin]:
        assert run_bin(binary, args)[0] == 1
    marker.write_text(json.dumps(strict), encoding="utf-8")
    compare()
    # Replaying, Go's lock protocol in Python holds the staging lock.
    hold = [sys.executable, "-c", GO_LOCK_PROTOCOL, "setup-hold"] if ORACLE.golden else [go_bin, "setup-hold"]
    with subprocess.Popen([*hold, root / (stage + ".lock")], stdin=subprocess.PIPE, stdout=subprocess.PIPE) as holder:
        try:
            assert holder.stdout.readline().strip() == b"ready"
            compare(stage)
            marker.write_text(json.dumps(dict(strict, ownedStagingDirs=[])), encoding="utf-8")
            compare()
            marker.write_text("zan=1\r\n", encoding="utf-8")
            compare(stage)
        finally:
            holder.stdin.close()
            assert holder.wait(timeout=10) == 0
    compare()
    print("Setup args, ownership and live Go staging lock parity passed")
    return len(cases) + 7



def check_setup_engine(go_bin: Path, tmp: Path) -> int:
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
    # Windows installers are signed with a new certificate on every run, so
    # there only Go's results are recorded, and a replay packs with Pion.
    signed_anew = os.name == "nt"
    packages = []
    for label in ("unsigned", "signed"):
        exe = work / (label + ".exe")
        for name in ("chrome.exe", "ZanLauncher.exe", "zan-updater.exe", "zan.ico", "locales/en.pak"):
            (payload / name).write_bytes((name + label).encode())
        if signed_anew and ORACLE.golden:
            subprocess.check_call([tmp / "pion-release" / "ZAN-RELEASE-TOOL.EXE", "setup-pack", "--stub", stub, "--ui", ui,
                                   "--src", payload, "--version", "1.0.0", "--out", exe, *(["--uninstaller", own] if packages else [])],
                                  stdout=subprocess.DEVNULL)
        else:
            with ORACLE.quiet(signed_anew):
                go_output(go_bin, ["setup-pack-fixture", stub, ui, own if packages else "", payload, exe])
        if packages:
            if os.name == "nt":
                subprocess.check_call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                       "-File", tmp / "sfx-win" / "sign.ps1", exe])
            else:
                exe.write_bytes(fake_sign(exe.read_bytes()))
        for idx, tool in enumerate((go_bin, binary)):
            if idx == 0 and signed_anew and ORACLE.golden:
                continue
            out = work / f"{label}-ui-{idx}"
            with ORACLE.quiet(signed_anew):
                go_output(tool, ["setup-ui", exe, out])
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
        # Comparable across runs: which uninstaller, digests, JSON without run paths.
        roles = {stub.read_bytes(): "stub", own.read_bytes(): "own"}
        return {name: roles.get(data) or hashlib.sha256(data).hexdigest() if isinstance(data, bytes)
                else json.loads(ORACLE.norm(json.dumps(data))) for name, data in files.items()}

    def engine(tool, pf, args):
        result = ORACLE.run(tool, ["setup-engine", *args], timeout=60, stand_in=[binary])
        return result.returncode, snapshot(pf / "Zan")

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
        for step, mode in enumerate(("install", "cancel", "fail", "install", "uninstall")):
            states = []
            for idx, tool in enumerate((go_bin, binary)):
                pf = work / f"{scope}-{idx}"
                pf.mkdir(exist_ok=True)
                args = [packages[int(step > 0)], pf, scope, mode]
                if idx == 0 and signed_anew:
                    def go_engine(tool=tool, pf=pf, args=args):
                        with ORACLE.quiet():
                            return engine(tool, pf, args)
                    code, state = ORACLE.value(f"setup-engine:{scope}:{step}", go_engine)
                else:
                    code, state = engine(tool, pf, args)
                assert code == int(mode in ("cancel", "fail")), (scope, mode, idx, code)
                states.append(state)
            a, b = states
            assert a == b, (scope, mode, set(a) ^ set(b), [k for k in a.keys() & b.keys() if a[k] != b[k]])
            if mode in ("cancel", "fail"):
                assert a == previous, (scope, mode, "partial replacement")
            elif mode == "install":
                assert a["Uninstall.exe"] == ("own" if step else "stub"), a["Uninstall.exe"]
            else:
                assert set(a) == {"Uninstall.exe"}, (scope, list(a))
            previous = a
            checks += 1
    print("Setup UI, signed and unsigned install, cancellation, rollback and uninstall parity passed")
    return checks


def windows_delta_oracle(tmp: Path, pion_bin: Path) -> Path:
    return ORACLE.program("delta-oracle", tmp / "delta-oracle.exe", lambda out: build_windows_delta_oracle(tmp, out),
                          stand_in=[pion_bin])


def build_windows_delta_oracle(tmp: Path, binary: Path) -> None:
    mod = tmp / "machine-oracle"
    mod.mkdir()
    for name in ("go.mod", "go.sum"):
        shutil.copy2(UPDATER_DIR / name, mod / name)
    shutil.copytree(UPDATER_DIR / "internal", mod / "internal")
    (mod / "main.go").write_text("""package main
import ("fmt"; "os"; "github.com/AFK-surf/zan/updater/internal/delta")
func main() {
    if setupOracle(os.Args) { return }
    args := os.Args
    if args[1] == "build-delta" {
        s, err := delta.BuildDelta(args[2], args[3], args[4], args[5], args[6], args[7])
        if err != nil { fmt.Fprintln(os.Stderr, err); os.Exit(1) }
        fmt.Println(s.ToTreeSHA)
    } else {
        m, err := delta.ApplyDelta(args[2], args[3], args[4], args[5])
        if err != nil { fmt.Fprintln(os.Stderr, err); os.Exit(1) }
        fmt.Println(m.ToTreeSHA256)
    }
}
""", encoding="utf-8")
    add_setup_oracle(mod)
    subprocess.check_call(["go", "build", "-o", str(binary), "."], cwd=mod)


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


def check_windows_commands(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    import ctypes
    from ctypes import wintypes

    target = tmp / "Zan Launcher.exe"
    source = tmp / "relaunch_target.c"
    source.write_text(RELAUNCH_TARGET_C, encoding="utf-8")
    subprocess.check_call([shutil.which("clang") or "clang", "-O1", "-D_CRT_SECURE_NO_WARNINGS",
                           "-D_WINSOCK_DEPRECATED_NO_WARNINGS", str(source), "-lws2_32", "-o", str(target)])
    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    create = kernel.CreateFileW
    create.argtypes = (wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                       wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE)
    create.restype = wintypes.HANDLE
    kernel.CloseHandle.argtypes = (wintypes.HANDLE,)
    for binary in ORACLE.pair(go_bin, pion_bin):
        profile = tmp / ("Windows profile " + binary.stem)
        _, data, prepare = shell_profile(profile)
        lock = profile / "lockfile"
        handle = create(str(lock), 0xC0000000, 0, None, 2, 0x80, None)
        if handle == ctypes.c_void_p(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
        try:
            assert prepared_shell(binary, prepare) == (profile / "shell-runtime", "")
            marker = profile / "shell-updates/active.json"
            assert json.loads(marker.read_text())["bootFailures"] == 0
        finally:
            kernel.CloseHandle(handle)
        # A leftover, unlocked lockfile does not indicate an active instance.
        assert prepared_shell(binary, prepare) == (profile / "shell-runtime", "0.5.5")
        assert json.loads(marker.read_text())["bootFailures"] == 1
        verify = ["verify-boot", *data, "--shell-version", "0.5.5", "--hold", "1ms", "--pid"]
        # Hold the Python child handle open so an unrelated verifier can
        # observe the signalled process and read its actual exit status.
        for code in (0, 20, 1):
            case = tmp / f"win-exit-{code}-{binary.stem}"
            _, flags, _ = shell_profile(case, bootFailures=1)
            with subprocess.Popen([sys.executable, "-c", f"raise SystemExit({code})"]) as child:
                assert child.wait(timeout=5) == code
                result = run_bin(binary, ["verify-boot", *flags, "--shell-version", "0.5.5",
                                          "--hold", "1ms", "--pid", str(child.pid)])
                assert result == (0, b"", b""), (binary, code, result)
                saved = json.loads((case / "shell-updates/active.json").read_text())
                assert saved["pendingVerify"] and saved["bootFailures"] == int(code == 1), (code, saved)
        with subprocess.Popen([sys.executable, "-c", "raise SystemExit(9)"]) as dead:
            assert dead.wait(timeout=5) == 9
            assert run_bin(binary, [*verify, str(dead.pid)]) == (0, b"", b"")
            assert json.loads(marker.read_text())["bootFailures"] == 1
            # The same early exit with a live singleton is a handoff, not a crash.
            handle = create(str(lock), 0xC0000000, 0, None, 3, 0x80, None)
            if handle == ctypes.c_void_p(-1).value:
                raise ctypes.WinError(ctypes.get_last_error())
            try:
                assert run_bin(binary, [*verify, str(dead.pid)]) == (0, b"", b"")
                active = json.loads(marker.read_text())
                assert active["pendingVerify"] is True and active["bootFailures"] == 0, active
            finally:
                kernel.CloseHandle(handle)
        assert prepared_shell(binary, prepare) == (profile / "shell-runtime", "0.5.5")
        assert run_bin(binary, [*verify, str(os.getpid())]) == (0, b"", b"")
        active = json.loads(marker.read_text())
        assert active["pendingVerify"] is False and active["bootFailures"] == 0, active
        check_windows_relaunch(binary, target, profile)
        root = profile / "Zan"
        root.mkdir()
        pending = profile / "updates/pending.json"
        pending.write_text(json.dumps({"installPath": str(root), "method": "full"}))
        assert run_bin(binary, ["apply", *data, "--install-root", str(root)]) == (0, b"", b"")
        assert run_bin(binary, ["apply", *data, "--install-root", str(profile)])[0] == 1
        assert run_bin(binary, ["machine-apply"])[0] == 2
        assert run_bin(binary, ["machine-apply", "--envelope", str(pending)])[0] == 2
        args = ["machine-apply", "--envelope", str(pending), "--installer", str(target)]
        rc, _, err = run_bin(binary, args)
        assert rc == 1 and err, (binary, rc, err)
        assert run_bin(binary, [*args, "--delta", str(target)])[0] == 2
        if binary == pion_bin:
            assert b"PF64 root updater" in err, err
        rc, _, err = run_bin(binary, [*args[:3], "--delta", str(target)])
        assert rc == 1 and err, (binary, rc, err)
        if binary == pion_bin:
            assert b"PF64 root updater" in err, err
            pending.write_text(json.dumps({"installPath": str(root), "method": "installer"}))
            assert run_bin(binary, ["watch", *data, "--install-root", str(root)]) == (0, b"", b"")
            rc, _, err = run_bin(binary, ["apply", *data])
            assert rc == 1 and b"another installation" in err, (rc, err)
            assert pending.exists() and target.exists()
            # A live parent must time out without ever starting the target.
            rc, _, err = run_bin(binary, ["relaunch", *data, "--target", str(binary),
                                         "--wait-pid", str(os.getpid()), "--timeout", "1ms"])
            assert rc == 1 and b"timed out waiting" in err, (rc, err)
    print("Windows relaunch in restricted Job and verify-boot crash, handoff and live PID passed")
    print("Windows verify-boot exit codes 0/20/1, machine-apply argument, PF64 and delta guards passed")
    oracle = tmp / "delta-oracle.exe"
    return 21 + check_machine_delta_pair(oracle, pion_bin, tmp) + check_setup_core(oracle, pion_bin, tmp)


def check_launcher_shell(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    results = []
    for binary in (go_bin, pion_bin):
        profile = tmp / ("shell-" + binary.name)
        bundled = profile / "bundled"
        bundled.mkdir(parents=True)
        (bundled / "index.html").write_text("bundled", encoding="utf-8")
        version_file = profile / "zan-version.json"
        version_file.write_text(json.dumps({
            "version": "0.5.4", "engineVersion": "0.5.4-engine", "platform": "win32-x64" if os.name == "nt" else "darwin-arm64",
        }), encoding="utf-8")
        active_file = profile / "shell-updates/active.json"
        version = "0.5.5"
        overlay = active_file.parent / "versions" / version
        overlay.mkdir(parents=True)
        (overlay / "index.html").write_text("overlay", encoding="utf-8")
        active = {
            "version": version, "engineVersion": "0.5.4-engine", "sha256": "a" * 64,
            "pendingVerify": True, "bootFailures": 0, "installedAt": "2026-12-17T06:00:00Z",
        }
        active_file.write_text(json.dumps(active), encoding="utf-8")
        (profile / "updates").mkdir()
        user_data = ["--user-data-dir", str(profile)]
        prepare = ["prepare-shell", *user_data, "--bundled-shell-dir", str(bundled), "--version-file", str(version_file)]
        code, out, err = run_bin(binary, prepare)
        assert code == 0 and not err, (binary, code, out, err)
        settings = dict(line.split("=", 1) for line in out.decode().splitlines())
        runtime = Path(settings["SHELL_DIR"])
        assert runtime == profile / "shell-runtime" and settings["VERIFY_VER"] == version, settings
        assert (runtime / "index.html").read_text() == "overlay"
        assert json.loads(active_file.read_text())["bootFailures"] == 1
        code, out, err = run_bin(binary, [
            "verify-boot", *user_data, "--shell-version", version, "--pid", str(os.getpid()), "--hold", "1ms",
        ])
        assert (code, out, err) == (0, b"", b""), (binary, code, out, err)
        finished = json.loads(active_file.read_text())
        assert finished["pendingVerify"] is False and finished["bootFailures"] == 0, finished
        status = json.loads((profile / "updates/status.json").read_text())
        assert status["state"] == "up_to_date" and status["currentVersion"] == version, status
        assert json.loads((runtime / "update-status.json").read_text()) == status
        results.append(finished)

        active_file.write_text(json.dumps({**active, "bootFailures": 2}), encoding="utf-8")
        code, out, err = run_bin(binary, prepare)
        assert (code, out.replace(b"\r\n", b"\n"), err) == (0, f"SHELL_DIR={runtime}\nVERIFY_VER=\n".encode(), b""), (binary, code, out, err)
        assert (runtime / "index.html").read_text() == "bundled"
    assert results[0] == results[1], results
    return 3



def shell_profile(root: Path, **active) -> tuple[Path, list[str], list[str]]:
    """Profile with a bundled shell, a 0.5.5 overlay and an active marker."""
    bundled = root / "bundled"
    bundled.mkdir(parents=True)
    (bundled / "index.html").write_text("bundled", encoding="utf-8")
    version_file = root / "zan-version.json"
    version_file.write_text(json.dumps({
        "version": "0.5.4", "engineVersion": "0.5.4-engine", "platform": "win32-x64" if os.name == "nt" else "darwin-arm64",
    }), encoding="utf-8")
    overlay = root / "shell-updates/versions/0.5.5"
    overlay.mkdir(parents=True)
    (overlay / "index.html").write_text("overlay", encoding="utf-8")
    marker = {
        "version": "0.5.5", "engineVersion": "0.5.4-engine", "sha256": "a" * 64,
        "pendingVerify": True, "bootFailures": 0, "installedAt": "2026-12-17T06:00:00Z", **active,
    }
    (root / "shell-updates/active.json").write_text(json.dumps(marker), encoding="utf-8")
    (root / "updates").mkdir()
    user_data = ["--user-data-dir", str(root)]
    prepare = ["prepare-shell", *user_data, "--bundled-shell-dir", str(bundled), "--version-file", str(version_file)]
    return bundled, user_data, prepare


def prepared_shell(binary: Path, prepare: list[str]) -> tuple[Path, str]:
    code, out, err = run_bin(binary, prepare)
    assert code == 0 and not err, (binary, code, out, err)
    settings = dict(line.split("=", 1) for line in out.decode().splitlines())
    return Path(settings["SHELL_DIR"]), settings["VERIFY_VER"]


def check_shell_lifecycle(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    dead = subprocess.Popen(["true"])
    dead.wait()
    ORACLE.alias_arg(str(dead.pid), "{dead}")
    checks = 0
    outcomes: dict[str, list] = {}

    def record(label, binary, value):
        outcomes.setdefault(label, []).append(value)

    for binary in (go_bin, pion_bin):
        def profile(tag, **active):
            return shell_profile(tmp / f"life-{tag}-{binary.name}", **active)

        def active_of(user_data):
            return json.loads((Path(user_data[1]) / "shell-updates/active.json").read_text())

        # Two boots that exit early fall back to the bundled shell.
        bundled, user_data, prepare = profile("crash")
        for attempt in (1, 2):
            shell, verify = prepared_shell(binary, prepare)
            assert (shell / "index.html").read_text() == "overlay" and verify == "0.5.5", (binary, attempt)
            assert run_bin(binary, ["verify-boot", *user_data, "--shell-version", "0.5.5", "--pid", str(dead.pid),
                                    "--hold", "1ms"]) == (0, b"", b""), binary
            assert active_of(user_data)["bootFailures"] == attempt, (binary, active_of(user_data))
        shell, verify = prepared_shell(binary, prepare)
        assert (shell / "index.html").read_text() == "bundled" and verify == "", (binary, verify)
        record("crash", binary, active_of(user_data))

        # A live browser owning the profile is a rendezvous, not a failed boot.
        bundled, user_data, prepare = profile("singleton", bootFailures=1)
        os.symlink(f"host-{os.getpid()}", Path(user_data[1]) / "SingletonLock")
        shell, verify = prepared_shell(binary, prepare)
        assert verify == "" and active_of(user_data)["bootFailures"] == 1, (binary, verify, active_of(user_data))
        assert run_bin(binary, ["verify-boot", *user_data, "--shell-version", "0.5.5", "--pid", str(dead.pid),
                                "--hold", "1ms"]) == (0, b"", b""), binary
        record("singleton", binary, active_of(user_data))

        # A higher staged app update stays visible after the shell verifies.
        bundled, user_data, prepare = profile("pending")
        root = Path(user_data[1])
        prepared_shell(binary, prepare)
        (root / "updates/status.json").write_text(json.dumps({
            "state": "staged_app", "currentVersion": "0.5.4", "bundleVersion": "0.5.4", "availableVersion": "0.5.6",
            "layer": "full", "downloadedBytes": 9, "fullArchiveBytes": 9, "checkedAt": "2026-12-17T06:00:00Z",
            "message": "Update 0.5.6 ready",
        }), encoding="utf-8")
        (root / "updates/pending.json").write_text(json.dumps({
            "version": "0.5.6", "fromVersion": "0.5.4", "engineVersion": "0.5.4-engine", "treeSha256": "b" * 64,
            "stagedPath": str(root / "staged"), "installPath": str(root / "Zan.app"), "method": "delta",
            "downloadedBytes": 37, "fullArchiveBytes": 163, "readyAt": "2026-12-17T06:00:00Z",
        }), encoding="utf-8")
        assert run_bin(binary, ["verify-boot", *user_data, "--shell-version", "0.5.5", "--pid", str(os.getpid()),
                                "--hold", "1ms"]) == (0, b"", b""), binary
        status = json.loads((root / "updates/status.json").read_text())
        assert json.loads((root / "shell-runtime/update-status.json").read_text()) == status
        assert status["state"] == "staged_app" and status["currentVersion"] == "0.5.5", status
        record("pending", binary, (status, active_of(user_data)))

        # A runtime copy that cannot be written keeps the boot unverified.
        bundled, user_data, prepare = profile("mirror")
        root = Path(user_data[1])
        prepared_shell(binary, prepare)
        (root / "shell-runtime/update-status.json").mkdir(exist_ok=True)
        code, out, err = run_bin(binary, ["verify-boot", *user_data, "--shell-version", "0.5.5",
                                          "--pid", str(os.getpid()), "--hold", "1ms"])
        assert code == 1 and out == b"" and err, (binary, code, out, err)
        assert active_of(user_data)["pendingVerify"] is True, (binary, active_of(user_data))
        record("mirror", binary, active_of(user_data))

        # Unusable overlays launch the bundled shell without a verification.
        for tag, change in (
            ("corrupt", lambda root: (root / "shell-updates/active.json").write_text("{", encoding="utf-8")),
            ("missing-index", lambda root: (root / "shell-updates/versions/0.5.5/index.html").unlink()),
            ("linked-index", lambda root: ((root / "shell-updates/versions/0.5.5/index.html").unlink(),
                                           os.symlink("../../../bundled/index.html",
                                                      root / "shell-updates/versions/0.5.5/index.html"))),
            ("engine", lambda root: None),
            ("older", lambda root: None),
        ):
            active = {"engineVersion": "other"} if tag == "engine" else {"version": "0.5.4"} if tag == "older" else {}
            bundled, user_data, prepare = profile(tag, **active)
            root = Path(user_data[1])
            change(root)
            shell, verify = prepared_shell(binary, prepare)
            assert (shell / "index.html").read_text() == "bundled" and verify == "", (binary, tag, verify)
            marker = root / "shell-updates/active.json"
            record(tag, binary, marker.read_text() if marker.exists() else None)
        assert not (tmp / f"life-older-{binary.name}/shell-updates/active.json").exists(), binary

    for label, values in outcomes.items():
        if label == "pending":
            (go_status, go_active), (pion_status, pion_active) = values
            assert go_active == pion_active and go_status == pion_status, (label, values)
        else:
            assert values[0] == values[1], (label, values)
        checks += 1

    # A held shell state lock makes the Pion launcher use the bundled shell.
    bundled, user_data, prepare = shell_profile(tmp / "life-busy")
    holder = subprocess.Popen([str(pion_bin), "lock-hold", str(Path(user_data[1]) / "shell-updates/state.lock")],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        assert select.select([holder.stdout], [], [], 10)[0] and holder.stdout.readline() == f"{holder.pid}\n".encode()
        started = time.monotonic()
        code, out, err = run_bin(pion_bin, prepare)
        assert (code, out, err) == (0, f"SHELL_DIR={bundled}\nVERIFY_VER=\n".encode(), b""), (code, out, err)
        assert time.monotonic() - started >= 1.5, "prepare-shell waits for the state lock"
        active = json.loads((Path(user_data[1]) / "shell-updates/active.json").read_text())
        assert active["bootFailures"] == 0, active
    finally:
        holder.communicate(b"x", timeout=10)
    return checks + 1 + check_shell_archive_limits(pion_bin, tmp)


def check_shell_archive_limits(pion_bin: Path, tmp: Path) -> int:
    def archive(tag, entries):
        path = tmp / f"shell-{tag}.tar.gz"
        with tarfile.open(path, "w:gz") as out:
            for info, data in entries:
                out.addfile(info, io.BytesIO(data) if data is not None else None)
        return path

    def regular(name, data=b"x"):
        info = tarfile.TarInfo(name)
        info.size = len(data)
        info.mode = 0o755
        return info, data

    def link(name, kind, target):
        info = tarfile.TarInfo(name)
        info.type = kind
        info.linkname = target
        return info, None

    def extract(path, tag):
        dest = tmp / f"shell-out-{tag}"
        result = subprocess.run([str(pion_bin), "extract-archive", "shell-tar.gz", str(path), str(dest)],
                                capture_output=True, umask=0o022, timeout=60)
        return result, dest

    good = archive("good", [regular("index.html"), regular("lib/app.js")])
    result, dest = extract(good, "good")
    assert result.returncode == 0, result
    modes = {p.relative_to(dest).as_posix(): p.stat().st_mode & 0o7777 for p in dest.rglob("*")}
    assert modes == {"index.html": 0o600, "lib": 0o700, "lib/app.js": 0o600}, modes

    oversized = tmp / "shell-oversized.tar.gz"
    header = tarfile.TarInfo("index.html")
    header.size = (32 << 20) + 1
    oversized.write_bytes(gzip.compress(header.tobuf(format=tarfile.USTAR_FORMAT)))
    many = [regular("index.html")] + [regular(f"f{i}") for i in range(512)]
    cases = [
        ("oversized", oversized, b"exceeds max"),
        ("many", archive("many", many), b"file count limit"),
        ("symlink", archive("symlink", [regular("index.html"), link("app.js", tarfile.SYMTYPE, "index.html")]),
         b"disallowed tar entry type"),
        ("hardlink", archive("hardlink", [regular("index.html"), link("app.js", tarfile.LNKTYPE, "index.html")]),
         b"disallowed tar entry type"),
        ("escape", archive("escape", [regular("index.html"), regular("../escape.js")]), b""),
        ("case", archive("case", [regular("index.html"), regular("App.js"), regular("app.js")]), b"case collision"),
    ]
    for tag, path, reason in cases:
        result, dest = extract(path, tag)
        assert result.returncode == 1 and reason in result.stderr, (tag, result)
    assert not (tmp / "escape.js").exists()
    return 1 + len(cases)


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
    write_file(profile / "shell-runtime/update-status.json", "")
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
        mirror = profile / "shell-runtime/update-status.json"
        assert json.loads(mirror.read_bytes()) == json.loads(status_file.read_bytes())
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


def run_umask(binary: Path, args: list[str]) -> subprocess.CompletedProcess:
    """Run with umask 022, as a desktop session would."""
    return ORACLE.run(binary, args, timeout=30, umask=0o022)


def check_bundle_archives(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    checks = 0
    for format_name, platform in (("tar.gz", "darwin-arm64"), ("zip", "win32-x64")):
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

        for packer, packed_by in ((go_bin, "go"), (pion_bin, "pion")):
            archive = tmp / f"from-{packed_by}.{format_name}"
            rc, out, err = run_bin(packer, ["pack-archive", format_name, str(source), str(archive)])
            assert rc == 0 and (packer == go_bin or out == b""), (format_name, packed_by, err)
            for executable, label in ((go_bin, "go"), (pion_bin, "pion")):
                result = tmp / f"{packed_by}-{label}-extract-{format_name}"
                extracted = run_umask(executable, ["extract-archive", format_name, str(archive), str(result)])
                assert (extracted.returncode, extracted.stdout) == (0, b""), (format_name, packed_by, label, extracted.stderr)
                assert (result / "empty").is_dir(), (format_name, packed_by, label)
                assert (result / "zero").read_bytes() == b"", (format_name, packed_by, label)
                mode = (result / "bin" / "tool").stat().st_mode & 0o777
                assert mode == 0o755, (format_name, packed_by, label, oct(mode))
                if format_name == "tar.gz":
                    assert os.readlink(result / "tool-link") == "bin/tool"
                rc_ref, ref, ref_err = run_bin(go_bin, ["tree-hash", str(source), platform])
                rc_hash, actual, actual_err = run_bin(pion_bin, ["tree-hash", str(result), platform])
                assert (rc_ref, rc_hash) == (0, 0) and actual == ref, (ref_err, actual_err, ref, actual)
            checks += 2

        # Pion archives are deterministic and readable by the Python standard library.
        again = tmp / f"from-pion-again.{format_name}"
        assert run_bin(pion_bin, ["pack-archive", format_name, str(source), str(again)]) == (0, b"", b"")
        assert again.read_bytes() == (tmp / f"from-pion.{format_name}").read_bytes(), format_name
        if format_name == "zip":
            with zipfile.ZipFile(again) as archive:
                assert archive.testzip() is None
                names = archive.namelist()
        else:
            with tarfile.open(again, "r:gz") as archive:
                names = [m.name + ("/" if m.isdir() else "") for m in archive.getmembers()]
        assert names[0] == name + "/" and names[1:] == sorted(names[1:]), names
        kept = again.read_bytes()
        assert run_bin(pion_bin, ["pack-archive", format_name, str(source), str(again)])[0] == 1
        assert again.read_bytes() == kept, "an existing output file is left unchanged"
        checks += 1

    # Windows archives carry no links; the writer refuses rather than dropping one.
    linked = tmp / "linked-zip" / "Zan"
    linked.mkdir(parents=True)
    (linked / "index").write_bytes(b"x")
    (linked / "alias").symlink_to("index")
    refused = tmp / "linked.zip"
    rc, out, err = run_bin(pion_bin, ["pack-archive", "zip", str(linked), str(refused)])
    assert rc == 1 and b"cannot contain links" in err and not refused.exists(), (rc, err)
    checks += 1
    checks += check_pack_streaming(go_bin, pion_bin, tmp)

    def bad_archive(path, format_name, both=True, reason=None):
        nonlocal checks
        for binary in (go_bin, pion_bin) if both else (pion_bin,):
            dest = tmp / (path.name + "-" + binary.name)
            rc, out, stderr = run_bin(binary, ["extract-archive", format_name, str(path), str(dest)])
            assert (rc, out) == (1, b""), (path.name, binary, rc, out, stderr)
            if reason is not None:
                assert reason in stderr, (path.name, binary, stderr)
            if binary == pion_bin:
                assert not dest.exists() and not list(tmp.glob(".zan-unpack-*")), (path.name, stderr)
        checks += 1

    bad_zip = tmp / "traversal.zip"
    with zipfile.ZipFile(bad_zip, "w") as archive:
        archive.writestr("Zan/../outside", b"isolated fixture")
    bad_archive(bad_zip, "zip")
    assert not (tmp / "outside").exists()

    link_zip = tmp / "link.zip"
    with zipfile.ZipFile(link_zip, "w") as archive:
        info = zipfile.ZipInfo("Zan/link")
        info.create_system = 3
        info.external_attr = 0o120777 << 16
        archive.writestr(info, "file")
    bad_archive(link_zip, "zip")

    bad_link = tmp / "outside-link.tar.gz"
    with tarfile.open(bad_link, "w:gz") as archive:
        info = tarfile.TarInfo("Zan.app/deep/link")
        info.type = tarfile.SYMTYPE
        info.linkname = "../../outside"
        archive.addfile(info)
    bad_archive(bad_link, "tar.gz")

    linked_parent = tmp / "linked-parent.tar.gz"
    with tarfile.open(linked_parent, "w:gz") as archive:
        directory = tarfile.TarInfo("Zan.app/payload")
        directory.type = tarfile.DIRTYPE
        archive.addfile(directory)
        link = tarfile.TarInfo("Zan.app/alias")
        link.type = tarfile.SYMTYPE
        link.linkname = "payload"
        archive.addfile(link)
        file = tarfile.TarInfo("Zan.app/alias/child")
        file.size = 3
        archive.addfile(file, io.BytesIO(b"new"))
    bad_archive(linked_parent, "tar.gz", both=False)

    for tag, kind in (("hard-link", tarfile.LNKTYPE), ("fifo", tarfile.FIFOTYPE)):
        special = tmp / f"{tag}.tar.gz"
        with tarfile.open(special, "w:gz") as archive:
            payload = tarfile.TarInfo("Zan.app/payload")
            payload.size = 4
            archive.addfile(payload, io.BytesIO(b"data"))
            entry = tarfile.TarInfo("Zan.app/" + tag)
            entry.type = kind
            if kind == tarfile.LNKTYPE:
                entry.linkname = "Zan.app/payload"
            archive.addfile(entry)
        bad_archive(special, "tar.gz", reason=b"disallowed tar entry type")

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
    for binary in (go_bin, pion_bin):
        dest = tmp / ("special-mode-" + binary.name)
        result = run_umask(binary, ["extract-archive", "tar.gz", str(special_mode), str(dest)])
        assert result.returncode == 0 and result.stdout == b"", (binary, result)
        mode = (dest / "tool").stat().st_mode & 0o7777
        assert mode == 0o755, (binary, oct(mode))
    checks += 1

    collision = tmp / "collision.zip"
    with zipfile.ZipFile(collision, "w") as archive:
        archive.writestr("Zan/FILE", b"first")
        archive.writestr("Zan/file", b"second")
    bad_archive(collision, "zip")

    checksum = tmp / "checksum.zip"
    with zipfile.ZipFile(checksum, "w", compression=zipfile.ZIP_STORED) as archive:
        archive.writestr("Zan/file", b"original content")
    checksum.write_bytes(checksum.read_bytes().replace(b"original content", b"modified content", 1))
    bad_archive(checksum, "zip")

    cut = tmp / "truncated.zip"
    cut.write_bytes((tmp / "from-go.zip").read_bytes()[:-8])
    bad_archive(cut, "zip")

    bad_gzip = tmp / "crc.tar.gz"
    broken = bytearray((tmp / "from-go.tar.gz").read_bytes())
    broken[-8] ^= 1
    bad_gzip.write_bytes(broken)
    bad_archive(bad_gzip, "tar.gz", both=False)

    cut_gzip = tmp / "truncated.tar.gz"
    cut_gzip.write_bytes((tmp / "from-go.tar.gz").read_bytes()[:-6])
    bad_archive(cut_gzip, "tar.gz", both=False)
    return checks



def check_pack_streaming(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    """A large file is streamed: peak memory stays far below its size."""
    size = 96 << 20
    probe = (
        "import resource, subprocess, sys\n"
        "code = subprocess.run(sys.argv[1:]).returncode\n"
        "print(code, resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)\n"
    )
    for format_name, platform in (("tar.gz", "darwin-arm64"), ("zip", "win32-x64")):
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
        print(f"PACK_STREAM_PEAK format={format_name} input_bytes={size} peak_rss_bytes={peak_bytes}", flush=True)
        result = tmp / f"large-extract-{format_name}"
        rc, out, err = run_bin(go_bin, ["extract-archive", format_name, str(archive), str(result)])
        assert (rc, out) == (0, b""), (format_name, err)
        hashes = [run_bin(go_bin, ["tree-hash", str(root), platform]) for root in (source, result)]
        assert hashes[0][0] == 0 and hashes[0] == hashes[1], (format_name, hashes)
        shutil.rmtree(source.parent)
        shutil.rmtree(result)
        archive.unlink()
    return 2


def check_release_tool(go_exe: str, pion_bin: Path, tmp: Path) -> int:
    """The Go and Pion `zan-release-tool` agree subcommand by subcommand."""
    pion_tool = tmp / "pion-release" / "zan-release-tool"
    pion_tool.parent.mkdir()
    pion_tool.symlink_to(pion_bin)
    go_tool = ORACLE.program(
        "zan-release-tool", tmp / "go-release" / "zan-release-tool",
        lambda out: subprocess.check_call([go_exe, "build", "-o", str(out), "./cmd/zan-release-tool"], cwd=UPDATER_DIR),
        stand_in=[pion_tool])
    tools = (("go", go_tool), ("pion", pion_tool))
    root = tmp / "release-tool"
    root.mkdir()
    checks = 0

    def call(tool, args, env=None):
        return ORACLE.run(tool, args, timeout=300, env=None if env is None else {**os.environ, **env})

    def both(args, env=None):
        return [call(tool, args, env) for _, tool in tools]

    # Usage errors exit 2; command errors exit 1 with the same message.
    for args, code in (([], 2), (["no-such"], 2), (["tree-hash", "--bogus"], 2), (["tree-hash"], 1),
                       (["delta", "--old-dir", "a"], 1),
                       (["extract-archive", "--archive", "a.rar", "--out-dir", str(root / "x")], 1)):
        results = both(args)
        assert [r.returncode for r in results] == [code, code] and not any(r.stdout for r in results), (args, results)
        if code == 1:
            assert results[0].stderr == results[1].stderr, (args, results)
        checks += 1

    # Keys from either tool are 64-byte Ed25519 keys whose public half is printed.
    keys = {}
    for label, tool in tools:
        path = root / f"keys-{label}" / "release.key"
        result = call(tool, ["keygen", "--out-priv", str(path), "--key-id", "zan-rel-test"])
        assert result.returncode == 0, (label, result)
        printed = json.loads(result.stdout)
        private = base64.b64decode(path.read_text())
        assert sorted(printed) == ["keyId", "privPath", "publicKey"] and printed["keyId"] == "zan-rel-test"
        assert len(private) == 64 and base64.b64decode(printed["publicKey"]) == private[32:], label
        assert path.stat().st_mode & 0o777 == 0o600, label
        keys[label] = path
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
    for key_label, key in keys.items():
        outputs = []
        for label, tool in tools:
            if ORACLE.golden and key_label == "pion":
                # A fresh Pion key has no recording: signing twice still shows determinism.
                tool = pion_tool
            out = root / f"signed-{key_label}-{label}" / "latest.json"
            with ORACLE.quiet(key_label == "pion"):
                result = call(tool, ["build-manifest", "--in", str(fixed), "--out", str(out), "--priv-key-file", str(key)])
            assert (result.returncode, result.stdout) == (0, b""), (label, result)
            outputs.append(out.read_bytes())
        assert outputs[0] == outputs[1], (key_label, outputs)
        checks += 1
    secret = base64.b64encode(base64.b64decode(keys["go"].read_text())[:32]).decode()
    signed = []
    for label, tool in tools:
        out = root / f"env-{label}.json"
        result = call(tool, ["build-manifest", "--in", str(loose), "--out", str(out), "--ttl-days", "3"],
                      env={"ZAN_UPDATE_SIGNING_KEY": secret})
        assert result.returncode == 0, (label, result)
        payload = json.loads(base64.b64decode(json.loads(out.read_text())["signed"]))
        published = datetime.fromisoformat(payload.pop("publishedAt").replace("Z", "+00:00"))
        expires = datetime.fromisoformat(payload.pop("expiresAt").replace("Z", "+00:00"))
        assert (expires - published).total_seconds() == 3 * 86400, (label, payload)
        assert payload["rolloutPercent"] == 100 and payload["channel"] == "stable" and payload["schemaVersion"] == 1
        signed.append(payload)
    assert signed[0] == signed[1], signed
    checks += 1
    live = root / "signed-go-go" / "latest.json"
    for extra, code in (([], 1), (["--allow-same-version"], 0)):
        results = both(["build-manifest", "--in", str(fixed), "--out", str(root / "again.json"),
                        "--priv-key-file", str(keys["go"]), "--prev-envelope", str(live), *extra])
        assert [r.returncode for r in results] == [code, code], (extra, results)
        if code:
            assert results[0].stderr == results[1].stderr, results
        checks += 1
    bad_key = root / "short.key"
    bad_key.write_text(base64.b64encode(b"k" * 31).decode(), encoding="utf-8")
    results = both(["build-manifest", "--in", str(fixed), "--out", str(root / "bad.json"), "--priv-key-file", str(bad_key)])
    assert [r.returncode for r in results] == [1, 1], results
    checks += 1

    # Verification prints the signed manifest bytes of a production envelope.
    snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
    results = both(["verify-envelope", "--in", str(snapshot), "--allow-expired"])
    assert [r.returncode for r in results] == [0, 0] and results[0].stdout == results[1].stdout, results
    tampered = root / "tampered.json"
    envelope = json.loads(snapshot.read_text())
    envelope["sigs"][0]["sig"] = base64.b64encode(b"\0" * 64).decode()
    tampered.write_text(json.dumps(envelope), encoding="utf-8")
    assert [r.returncode for r in both(["verify-envelope", "--in", str(tampered), "--allow-expired"])] == [1, 1]
    results = both(["verify-envelope", "--in", str(live)])
    assert [r.returncode for r in results] == [1, 1], results
    checks += 2

    # Shell archives hold the same entries; delta stats and cross-application agree.
    shell = root / "shell"
    (shell / "assets").mkdir(parents=True)
    (shell / "index.html").write_text("<html></html>", encoding="utf-8")
    (shell / "assets" / "app.js").write_bytes(random.Random(7).randbytes(16000))
    (shell / "assets" / "app.js").chmod(0o755)
    members = []
    for label, tool in tools:
        out = root / f"shell-{label}.tar.gz"
        result = call(tool, ["shell-pack", "--shell-dir", str(shell), "--out", str(out)])
        printed = json.loads(result.stdout)
        assert result.returncode == 0 and printed == {
            "path": str(out), "sha256": hashlib.sha256(out.read_bytes()).hexdigest(), "size": out.stat().st_size,
        }, (label, result)
        with tarfile.open(out, "r:gz") as archive:
            members.append([(m.name, m.type, m.mode, m.size, archive.extractfile(m).read() if m.isfile() else b"")
                            for m in archive.getmembers()])
    assert members[0] == members[1], members
    checks += 1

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
    stats = {}
    for label, tool in tools:
        patch = root / "deltas" / f"{label}.zdelta"
        result = call(tool, ["delta", "--old-dir", str(old), "--new-dir", str(new), "--platform", "darwin-arm64",
                             "--from-version", "0.5.4", "--to-version", "0.5.5", "--out", str(patch)])
        assert result.returncode == 0, (label, result)
        printed = json.loads(result.stdout)
        assert list(printed) == ["DeltaSHA256", "DeltaSize", "FromTreeSHA", "ToTreeSHA", "CopiedFiles",
                                 "PatchedFiles", "AddedFiles", "CopiedBytes", "PatchedBytes", "AddedBytes"], printed
        assert printed["DeltaSHA256"] == hashlib.sha256(patch.read_bytes()).hexdigest()
        assert printed["DeltaSize"] == patch.stat().st_size
        stats[label] = printed
    for field in ("FromTreeSHA", "ToTreeSHA", "CopiedFiles", "PatchedFiles", "AddedFiles", "CopiedBytes", "AddedBytes"):
        assert stats["go"][field] == stats["pion"][field], (field, stats)
    assert stats["go"]["PatchedFiles"] == 1 and stats["go"]["AddedFiles"] == 1, stats
    target = stats["go"]["ToTreeSHA"]
    # Engine sync keeps a `.sha256` marker in the base; scripts pre-create the output.
    marked = root / "old-marked" / "Zan.app"
    shutil.copytree(old, marked, symlinks=True)
    (marked / ".sha256").write_text(stats["go"]["FromTreeSHA"] + "\n", encoding="utf-8")
    for built in ("go", "pion"):
        for label, tool in tools:
            for pinned in (True, False):
                if pinned:
                    out = root / "applied" / f"{built}-{label}-pinned"
                    out.mkdir(parents=True)
                else:
                    out = root / "applied" / "nested" / f"{built}-{label}" / "out"
                args = ["apply-delta", "--old-dir", str(marked), "--delta", str(root / "deltas" / f"{built}.zdelta"),
                        "--out-dir", str(out)]
                result = call(tool, args + (["--expected-tree-sha256", target] if pinned else []))
                printed = json.loads(result.stdout) if result.returncode == 0 else {}
                assert sorted(printed) == ["elapsedSec", "toTreeSha256"] and printed["toTreeSha256"] == target, (built, label, result)
            wrong = call(tool, ["apply-delta", "--old-dir", str(marked), "--delta", str(root / "deltas" / f"{built}.zdelta"),
                                "--out-dir", str(root / "applied" / f"{built}-{label}-wrong"),
                                "--expected-tree-sha256", "0" * 64])
            assert wrong.returncode == 1, (built, label, wrong)
            checks += 1

    # Archive extraction and tree hashes agree for both bundle formats.
    for name, platform, suffix in (("Zan.app", "darwin-arm64", ".tar.gz"), ("Zan", "win32-x64", ".zip")):
        archive = root / f"bundle{suffix}"
        if suffix == ".zip":
            with zipfile.ZipFile(archive, "w") as out:
                out.writestr("Zan/bin/core", previous)
                out.writestr("Zan/same", b"same bytes")
        else:
            with tarfile.open(archive, "w:gz") as out:
                out.add(new, arcname=name)
        hashes = []
        for label, tool in tools:
            if suffix == ".zip":
                extracted = root / "extract-nested" / label / f"out{suffix}"
            else:
                extracted = root / f"extract-{label}{suffix}"
                extracted.mkdir()
            result = call(tool, ["extract-archive", "--archive", str(archive), "--out-dir", str(extracted)])
            assert (result.returncode, result.stdout) == (0, b""), (label, result)
            hashes.append([call(t, ["tree-hash", "--platform", platform, "--dir", str(extracted)]).stdout for _, t in tools])
        assert hashes[0][0] and hashes[0] == hashes[1] and hashes[0][0] == hashes[0][1], hashes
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


def sfx_trailer(path: Path) -> dict:
    data = path.read_bytes()
    entry = 0x98 + 112 + 4 * 8
    cert = int.from_bytes(data[entry:entry + 4], "little") if data[:2] == b"MZ" else 0
    end = len(data) if cert == 0 else cert - next(p for p in range(8) if data[cert - p - 144:cert - p - 136] == b"ZANSFX02")
    raw = data[end - 144:end]
    num = lambda at: int.from_bytes(raw[at:at + 8], "little")
    return {"version": raw[8:40].rstrip(b"\0").decode(), "ui_offset": num(40), "ui_size": num(48),
            "payload_offset": num(88), "payload_size": num(96), "uncompressed": num(104)}


def check_setup_pack(go_exe: str, go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    """Go `zan-setup-pack` and Pion `zan-release-tool setup-pack` pack and verify each other's installers."""
    pion_tool = tmp / "pion-release" / "zan-release-tool"
    go_pack = ORACLE.program(
        "zan-setup-pack", tmp / "go-setup-pack" / "zan-setup-pack",
        lambda out: subprocess.check_call([go_exe, "build", "-o", str(out), "./cmd/zan-setup-pack"], cwd=UPDATER_DIR),
        stand_in=[pion_tool, "setup-pack"])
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

    def go_run(args):
        return ORACLE.run(go_pack, args, timeout=300)

    def pion_run(args):
        return subprocess.run([str(pion_tool), "setup-pack", *args], capture_output=True, timeout=300)

    def verify_both(path, *extra):
        go = go_run(["--verify", str(path), *extra])
        pion = pion_run(["--verify", str(path), *extra])
        return go, pion

    packed = {}
    for label, run in (("go", go_run), ("pion", pion_run)):
        for kind, extra in (("plain", []), ("own", ["--uninstaller", str(signed_uninstaller)])):
            out = root / f"{label}-{kind}" / "Zan-Setup.exe"
            result = run(["--stub", str(stub), "--ui", str(ui), "--src", str(src), "--version", "0.5.6", "--out", str(out), *extra])
            assert result.returncode == 0 and result.stdout.startswith(f"Packed {out} (version=0.5.6, ui=".encode()), (label, kind, result)
            packed[(label, kind)] = out
    for kind in ("plain", "own"):
        go_trailer, pion_trailer = (sfx_trailer(packed[(label, kind)]) for label in ("go", "pion"))
        for field in ("version", "ui_offset", "uncompressed"):
            assert go_trailer[field] == pion_trailer[field], (kind, field, go_trailer, pion_trailer)
        assert packed[("pion", kind)].read_bytes()[:len(stub.read_bytes())] == stub.read_bytes()
        print(f"SETUP_PACK_SIZE kind={kind} uncompressed={go_trailer['uncompressed']} go_payload={go_trailer['payload_size']}"
              f" pion_payload={pion_trailer['payload_size']} go_ui={go_trailer['ui_size']} pion_ui={pion_trailer['ui_size']}", flush=True)
        checks += 1

    # Each tool verifies, and the installer stub extracts, the other's unsigned installer.
    for label in ("go", "pion"):
        installer = packed[(label, "plain")]
        go, pion = verify_both(installer, "--version", "0.5.6")
        assert go.returncode == 0 and pion.returncode == 0 and go.stdout == pion.stdout, (label, go, pion)
        assert b"signed=false, Uninstall.exe=the stub, cut out at install time" in pion.stdout, pion
        out = root / f"extract-{label}"
        assert run_bin(go_bin, ["sfx-extract", str(installer), str(out)])[0] == 0, label
        hashes = [run_bin(go_bin, ["tree-hash", str(root_dir), "win32-x64"]) for root_dir in (src, out)]
        assert hashes[0][0] == 0 and hashes[0] == hashes[1], (label, hashes)
        # Pion's installer engine unpacks the same tree.
        pion_out = root / f"pion-extract-{label}"
        assert run_bin(pion_bin, ["sfx-extract", str(installer), str(pion_out)]) == (0, b"", b""), label
        assert run_bin(pion_bin, ["tree-hash", str(pion_out), "win32-x64"]) == hashes[0], label
        checks += 3

    # Signing: a signed installer must carry its own signed Uninstall.exe.
    for label in ("go", "pion"):
        for kind, ok in (("own", True), ("plain", False)):
            signed = root / f"signed-{label}-{kind}.exe"
            signed.write_bytes(fake_sign(packed[(label, kind)].read_bytes()))
            go, pion = verify_both(signed, "--require-signature")
            assert (go.returncode == 0, pion.returncode == 0) == (ok, ok), (label, kind, go, pion)
            if ok:
                assert go.stdout == pion.stdout and b"signed=true, Uninstall.exe=the payload's own signed file" in pion.stdout
            checks += 1

    # Both refuse the same damaged or mismatched installers.
    base = packed[("pion", "plain")].read_bytes()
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
        go, pion = verify_both(bad, *extra)
        assert go.returncode != 0 and pion.returncode != 0, (name, go, pion)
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
        go = go_run([*args, "--out", str(root / "refused-go.exe")])
        pion = pion_run([*args, "--out", str(root / "refused-pion.exe")])
        assert go.returncode != 0 and pion.returncode != 0 and not (root / "refused-pion.exe").exists(), (name, go, pion)
        checks += 1
    return checks


def check_win_cmdline(go_bin: Path, pion_bin: Path) -> int:
    """Chrome's command line built from the launcher's raw Windows command line."""
    raws = [
        "",
        '"C:\\Program Files\\Zan\\ZanLauncher.exe"',
        "ZanLauncher.exe --flag --user-data-dir=D:\\Profile\\ x",
        'x.exe --single-argument https://a.test/?q="b c"&d=\\"e  trailing ',
        'x.exe "--single-argument" tail "with space"',
        'x.exe a\\\\"b "c d" e\\\\\\\\ ""quoted"" "x""y" --',
        "x.exe -- --user-data-dir=X --zan-shell-dir=Y",
        "x.exe --zan-shell-dir=S --no-first-run --user-data-dir",
        "x.exe --force-first-run\t\t\"tab\targ\"",
        "x.exe --title=\u65e5\u672c \"e \u00e9\" \u00a0nbsp",
        "  \"spaced exe.exe\"   --a   --single-argument",
        'x.exe "unterminated arg',
    ]
    shapes = [
        ("C:\\Zan\\app-0.5.5\\chrome.exe", "C:\\Users\\A B\\Zan\\User Data\\shell-runtime", "C:\\Users\\A B\\Zan\\User Data"),
        ("C:\\Zan\\chrome.exe", "", ""),
        ('C:\\odd"dir\\chrome.exe', "S\\trailing\\", "U\\x\\\\"),
    ]
    checks = 0
    for raw in raws:
        for chrome, shell, user_data in shapes:
            assert_parity(go_bin, pion_bin, f"win-cmdline({raw!r}, {chrome!r})", ["win-cmdline", chrome, shell, user_data, raw], expect_ok=True)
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
    """Pion launchers carry the Zan icon and VERSIONINFO Go's winres writes, and stay valid once signed."""
    ico = (UPDATER_DIR / "pion/res/zan.ico").read_bytes()
    images = sorted(hashlib.sha256(ico[o:o + n]).hexdigest() for n, o in (struct.unpack_from("<II", ico, 6 + 16 * i + 8)
                                                                          for i in range(struct.unpack_from("<H", ico, 4)[0])))
    version = "1.2.3-rc.1"
    go_launcher = tmp / "go-resources" / "ZanLauncher.exe"
    helper = (UPDATER_DIR.parent / "scripts/release/win-go-build.mjs").as_uri()

    def go_identity():
        subprocess.check_call(["node", "--input-type=module", "-e",
                               f"import {{ buildWinGoExe }} from {json.dumps(helper)};"
                               "buildWinGoExe({ pkg: './cmd/zan-launcher', out: process.argv[1], ldflags: '-H=windowsgui -s -w',"
                               " version: process.argv[2], description: 'Zan', filename: 'ZanLauncher.exe' });",
                               str(go_launcher), version])
        return pe_identity(go_launcher)
    expected = ORACLE.value("go-launcher-identity", go_identity)
    assert expected["icons"] == images and expected["strings"]["FileVersion"] == version, expected["strings"]
    released = pe_identity(release_launcher)
    assert released == expected, ("Pion and Go launcher identity", released["strings"], expected["strings"])
    default = pe_identity(pion_launcher)
    assert default["icons"] == images and default["versions"] == [0, 0, 0, 0], default["versions"]
    assert default["strings"] == {**expected["strings"], "FileVersion": "0.0.0", "ProductVersion": "0.0.0"}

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
    status = subprocess.check_output(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script), str(signed)],
                                     text=True, timeout=120).strip()
    assert status == "Valid", status
    assert pe_identity(signed) == released and signed.stat().st_size > release_launcher.stat().st_size
    return 4


def check_windows_launcher(pion_launcher: Path, tmp: Path) -> int:
    """Go and Pion ZanLauncher.exe start the same Chrome and updater command lines."""
    # Long path names, as both launchers resolve their own location.
    root = Path(os.path.realpath(tmp)) / "launcher"
    root.mkdir(exist_ok=True)
    fake = build_fake_process(root)
    go_launcher = root / "go-build" / "ZanLauncher.exe"
    go_subsystem = ORACLE.value("go-launcher-subsystem", lambda: pe_subsystem(go_launcher))
    assert pe_subsystem(pion_launcher) == 2 and go_subsystem == 2, "GUI subsystem, no console window"
    checks = 1

    def layout(base: Path, launcher: Path, chrome: bool = True, pending: bool = False, pointer: str = "app-0.5.5") -> Path:
        inst = base / "inst"
        app = inst / "app-0.5.5"
        (app / "zan-shell").mkdir(parents=True)
        (app / "zan-shell" / "index.html").write_text("bundled", encoding="utf-8")
        (app / "zan-version.json").write_text(json.dumps({"version": "0.5.5", "engineVersion": "e1", "platform": "win32-x64"}), encoding="utf-8")
        if chrome:
            shutil.copyfile(fake, app / "chrome.exe")
        shutil.copyfile(fake, app / "zan-updater.exe")
        (inst / "current.json").write_text(json.dumps({"version": "0.5.5", "appDir": pointer}), encoding="utf-8")
        shutil.copyfile(launcher, inst / "ZanLauncher.exe")
        data = base / "User Data"
        data.mkdir()
        if pending:
            overlay = data / "shell-updates" / "versions" / "0.5.6"
            overlay.mkdir(parents=True)
            (overlay / "index.html").write_text("overlay", encoding="utf-8")
            (data / "shell-updates" / "active.json").write_text(json.dumps({
                "version": "0.5.6", "engineVersion": "e1", "sha256": "a" * 64, "pendingVerify": True,
                "bootFailures": 0, "installedAt": "2026-12-17T06:00:00Z",
            }), encoding="utf-8")
        return inst

    def launch(label, base, tail, env, expect_lines):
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
        normal = sorted(re.sub(r"--pid \d+", "--pid N", line.replace(str(base), "<base>")) for line in lines)
        return [result.returncode, normal]

    cases = [
        ("plain", {}, {}, "--flag", 2, 0),
        ("single-argument", {}, {}, '--single-argument https://example.test/?a="b c"&d=\\"e  x', 2, 0),
        ("quoted", {}, {}, '"--title=a b" x\\\\"y --', 2, 0),
        ("early-exit", {}, {"ZAN_FAKE_EXIT": "3"}, "", 1, 126),
        ("running", {}, {"ZAN_FAKE_SLEEP_MS": "2000"}, "", 2, 0),
        ("verify-boot", {"pending": True}, {}, "", 3, 0),
        ("no-chrome", {"chrome": False}, {}, "", 0, 127),
        ("strict-pointer", {"pointer": "app-0.5.4"}, {"ZAN_LAUNCHER_STRICT_CURRENT": "1"}, "", 0, 127),
    ]
    for name, shape, env, tail, lines, code in cases:
        outcomes = []
        for label, launcher in (("go", go_launcher), ("pion", pion_launcher)):
            base = root / f"{name}-{label}"

            def run(base=base, launcher=launcher, label=label):
                layout(base, launcher, **shape)
                return launch(label, base, tail, env, lines)
            outcomes.append(ORACLE.value(f"launch:{name}", run) if label == "go" else run())
        (go_code, go_lines), (pion_code, pion_lines) = outcomes
        assert go_code == pion_code == code, (name, outcomes)
        assert go_lines == pion_lines and len(pion_lines) == lines, (name, outcomes)
        checks += 1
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
    subprocess.check_call(["powershell", "-NoProfile", "-Command", script])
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
    go_tool = tmp / "go-release" / "zan-release-tool.exe"
    tools = (go_tool, pion_tool)
    run = lambda tool, args: ORACLE.run(tool, args, timeout=300)
    snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
    results = [run(tool, ["verify-envelope", "--in", str(snapshot), "--allow-expired"]) for tool in tools]
    assert [r.returncode for r in results] == [0, 0] and results[0].stdout == results[1].stdout, results
    results = [run(tool, ["tree-hash"]) for tool in tools]
    assert [r.returncode for r in results] == [1, 1] and results[0].stderr == results[1].stderr, results
    key = tmp / "release-win.key"
    assert run(go_tool, ["keygen", "--out-priv", str(key)]).returncode == 0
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
    for index, tool in enumerate(tools):
        out = tmp / f"release-win-{index}" / "latest.json"
        result = run(tool, ["build-manifest", "--in", str(manifest), "--out", str(out), "--priv-key-file", str(key)])
        assert result.returncode == 0, (tool, result)
        signed.append(out.read_bytes())
    assert signed[0] == signed[1], signed
    return 3 + check_windows_setup_pack(pion_tool, tmp)


def check_windows_setup_pack(pion_tool: Path, tmp: Path) -> int:
    """Pack the real Go installer stub with both tools, sign with Authenticode and verify with both."""
    root = tmp / "sfx-win"
    stub = root / "zan-setup.exe"
    go_pack = root / "zan-setup-pack.exe"
    if ORACLE.golden:
        # No Go stub: any real, unsigned PE carries the installer.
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
        'try { foreach ($f in $args) { $r = Set-AuthenticodeSignature -FilePath $f -Certificate $cert -HashAlgorithm SHA256;'
        ' if (-not $r.SignerCertificate) { throw "unsigned $f" } } }\n'
        'finally { Remove-Item -Path ("Cert:\\CurrentUser\\My\\" + $cert.Thumbprint) }\n', encoding="utf-8")
    sign = lambda *files: subprocess.check_call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(script), *map(str, files)])
    sign(uninstaller)
    tools = {"go": [str(go_pack)], "pion": [str(pion_tool), "setup-pack"]}
    checks = 0
    if ORACLE.golden:
        # Signatures are new on every run, so nothing of Go's applies: Pion packs, verifies,
        # and refuses a signed installer whose Uninstall.exe is not signed.
        for kind, extra in (("own", ["--uninstaller", str(uninstaller)]), ("plain", [])):
            out = root / f"pion-{kind}.exe"
            pack = [*tools["pion"], "--stub", str(stub), "--src", str(src.parent), "--version", "0.5.6", "--out", str(out), *extra]
            assert subprocess.run(pack, capture_output=True, timeout=300).returncode == 0, kind
            unsigned = subprocess.run([*tools["pion"], "--verify", str(out)], capture_output=True, timeout=300)
            assert unsigned.returncode == 0 and b"signed=false" in unsigned.stdout, (kind, unsigned)
            sign(out)
            signed = subprocess.run([*tools["pion"], "--verify", str(out), "--require-signature"], capture_output=True, timeout=300)
            assert (signed.returncode == 0) == (kind == "own"), (kind, signed)
            assert kind == "plain" or b"signed=true" in signed.stdout, signed
            checks += 2
        return checks
    for label, cmd in tools.items():
        out = root / f"{label}.exe"
        result = subprocess.run([*cmd, "--stub", str(stub), "--src", str(src.parent), "--version", "0.5.6", "--out", str(out),
                                 "--uninstaller", str(uninstaller)], capture_output=True, timeout=300)
        assert result.returncode == 0, (label, result)
        unsigned = [subprocess.run([*c, "--verify", str(out)], capture_output=True, timeout=300) for c in tools.values()]
        assert [r.returncode for r in unsigned] == [0, 0] and unsigned[0].stdout == unsigned[1].stdout, (label, unsigned)
        sign(out)
        signed = [subprocess.run([*c, "--verify", str(out), "--require-signature"], capture_output=True, timeout=300) for c in tools.values()]
        assert [r.returncode for r in signed] == [0, 0] and signed[0].stdout == signed[1].stdout, (label, signed)
        assert b"signed=true" in signed[1].stdout, signed
        checks += 2
    return checks

def check_zdelta_archive(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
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
    status, expected, error = run_bin(go_bin, ["tree-hash", str(new), platform])
    assert status == 0, error
    sha = expected.strip().decode("ascii")
    for label, encoder, decoder in (("go", go_bin, pion_bin), ("pion", pion_bin, go_bin)):
        patch = tmp / f"{label}.zdelta"
        build_args = ["build-delta", str(old), str(new), platform, "0.5.3", "0.5.4", str(patch)]
        rc, out, stderr = run_bin(encoder, build_args)
        assert (rc, out) == (0, expected), (label, stderr, out)
        assert_parity(go_bin, pion_bin, f"inspect-delta:{label}", ["inspect-delta", str(patch)], expect_ok=True)
        checks += 1
        rc, layout, stderr = run_bin(pion_bin, ["inspect-delta", str(patch)])
        assert rc == 0, (label, stderr)
        manifest = json.loads(layout)
        operations = {entry["path"]: entry["op"] for entry in manifest["entries"]}
        assert operations == {
            "add.txt": "add", "bin": "dir", "bin/large": "patch", "empty": "dir",
            "renamed.txt": "copy", "tool-link": "symlink",
        }, (label, operations)
        assert manifest["format"] == "zdelta-v1" and manifest["toTreeSha256"] == sha

        output = tmp / f"delta-output-{label}"
        rc, out, stderr = run_bin(decoder, ["apply-delta", str(old), str(patch), str(output), sha])
        assert (rc, out) == (0, expected), (label, out, stderr)
        assert (output / "bin" / "large").read_bytes() == updated
        assert (output / "bin" / "large").stat().st_mode & 0o100
        assert os.readlink(output / "tool-link") == "bin/large"
        assert (output / "empty").is_dir()
        rc, actual, stderr = run_bin(go_bin, ["tree-hash", str(output), platform])
        assert (rc, actual) == (0, expected), (label, actual, stderr)
        checks += 1

    good = tmp / "go.zdelta"
    not_delta = tmp / "not-a-delta.zdelta"
    not_delta.write_bytes(b"\x28\xb5\x2f\xfd" + b"\0" * 64)
    assert_parity(go_bin, pion_bin, "inspect-delta:not a delta", ["inspect-delta", str(not_delta)], expect_ok=False)
    checks += 1
    truncated = tmp / "truncated.zdelta"
    truncated.write_bytes(good.read_bytes()[:-12])
    different_base = tmp / "different-delta-base"
    different_base.mkdir()
    (different_base / "ordinary-file").write_text("A different release", encoding="utf-8")
    for name, original, patch, digest in (
        ("truncated stream", old, truncated, sha),
        ("different signed tree", old, good, "0" * 64),
        ("different source release", different_base, good, sha),
    ):
        output = tmp / ("delta-bad-" + name.replace(" ", "-"))
        rc, actual, stderr = run_bin(pion_bin, ["apply-delta", str(original), str(patch), str(output), digest])
        assert (rc, actual) == (1, b""), (name, rc, actual, stderr)
        assert not output.exists() and not list(tmp.glob(".zan-delta-*"))
        checks += 1
    return checks


def check_shifted_delta_sizes(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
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

    def round_trip(shift, label, builder, applier):
        new = tmp / f"shift-new-{shift}"
        archive = tmp / f"shift-{shift}-{label}.zdelta"
        args = ["build-delta", str(old), str(new), "darwin-arm64", "0.5.3", "0.5.4", str(archive)]
        rc, sha, err = run_bin(builder, args)
        assert rc == 0, (shift, label, err)
        rc, layout, err = run_bin(pion_bin, ["inspect-delta", str(archive)])
        assert rc == 0 and run_bin(go_bin, ["inspect-delta", str(archive)])[1] == layout, (shift, label, err)
        assert json.loads(layout)["entries"][0]["op"] == "patch", (shift, label, layout)
        reconstructed = tmp / f"shift-out-{shift}-{label}"
        rc, applied_sha, err = run_bin(
            applier, ["apply-delta", str(old), str(archive), str(reconstructed), sha.strip().decode()]
        )
        assert (rc, applied_sha) == (0, sha), (shift, label, err)
        assert (reconstructed / "image").read_bytes() == targets[shift], (shift, label)
        return archive.stat().st_size

    # Every encoder/decoder round trip has its own archive and output tree.
    pairs = (("Go", go_bin, pion_bin), ("Pion", pion_bin, go_bin))
    jobs = [(shift, *pair) for shift in shifts for pair in pairs]
    results = run_concurrently([lambda job=job: round_trip(*job) for job in jobs], cpu_workers())
    all_sizes = {(shift, label): size for (shift, label, _, _), size in zip(jobs, results)}
    checks = 0
    for shift in shifts:
        sizes = {label: all_sizes[shift, label] for label, _, _ in pairs}
        print(f"ZDELTA_SHIFT_SIZE shift={shift} target_bytes={len(targets[shift])} go_bytes={sizes['Go']} "
              f"pion_bytes={sizes['Pion']}", flush=True)
        # Different matching and Zstd encoders need not emit the same bytes.
        # A shifted image must remain a delta, with only a bounded gap penalty.
        assert sizes["Pion"] <= sizes["Go"] * 2 + 16 * 1024, (shift, sizes)
        checks += 1
    return checks


def go_oracle_module(tmp: Path) -> Path:
    """The Go oracle's module: the real updater packages plus the oracle commands."""
    mod_root = tmp / "updater_mod"
    mod_root.mkdir()
    for name in ("go.mod", "go.sum"):
        src = UPDATER_DIR / name
        if src.exists():
            os.symlink(src, mod_root / name)
    oracle_internal = mod_root / "internal"
    oracle_internal.mkdir()
    for src in (UPDATER_DIR / "internal").iterdir():
        if src.name == "client":
            shutil.copytree(src, oracle_internal / src.name, symlinks=True)
        else:
            os.symlink(src, oracle_internal / src.name)
    (oracle_internal / "client" / "parity_export.go").write_text(GO_CLIENT_ORACLE, encoding="utf-8")
    oracle_pkg = mod_root / "cmd" / "parity-oracle"
    oracle_pkg.mkdir(parents=True)
    shutil.copy2(UPDATER_DIR / "cmd/zan-launcher/resolve.go", oracle_pkg / "resolve.go")
    add_setup_oracle(oracle_pkg)
    (oracle_pkg / "main.go").write_text(GO_ORACLE_MAIN, encoding="utf-8")
    (oracle_pkg / "archive.go").write_text(GO_ARCHIVE_ORACLE, encoding="utf-8")
    return mod_root


def windows_parity(args, go_exe, tmp: Path) -> int:
    pion = Path(args.pion_bin).resolve()
    launcher = Path(args.launcher_bin).resolve()
    release = tmp / "pion-release" / "ZAN-RELEASE-TOOL.EXE"
    release.parent.mkdir()
    shutil.copyfile(pion, release)
    updater = ORACLE.program("zan-updater", tmp / "go_updater_command.exe", stand_in=[pion])
    tool = ORACLE.program("zan-release-tool", tmp / "go-release" / "zan-release-tool.exe", stand_in=[release])

    def build(cmd, out, *flags):
        subprocess.check_call([go_exe, "build", *flags, "-o", str(out), "./cmd/" + cmd], cwd=UPDATER_DIR)

    # Keep the original relative paths: the golden keys include normalized argv.
    builds = [] if ORACLE.golden else [
        lambda: build("zan-updater", updater),
        lambda: build("zan-release-tool", tool),
        lambda: build("zan-setup", tmp / "sfx-win/zan-setup.exe", "-ldflags", "-H=windowsgui -s -w"),
        lambda: build("zan-setup-pack", tmp / "sfx-win/zan-setup-pack.exe"),
        lambda: build("zan-launcher", tmp / "launcher/go-build/ZanLauncher.exe", "-ldflags", "-H=windowsgui"),
    ]
    run_concurrently([lambda: windows_delta_oracle(tmp, pion), *builds], workers=4)

    def shell_checks():
        # Both manipulate HKCU and shortcuts. The release tool is already staged.
        legacy = check_windows_legacy_cleanup(pion, tmp)
        return legacy + check_windows_setup_host(Path(args.setup_bin).resolve(),
                                                Path(args.machine_setup_bin).resolve(), tmp)

    def pack_and_engine():
        # The engine reads the signed uninstaller, stub and signing script from sfx-win.
        packed = check_windows_release_tool(tmp)
        return packed + check_setup_engine(tmp / "delta-oracle.exe", tmp)

    return sum(run_concurrently([
        pack_and_engine, shell_checks,
        lambda: check_updater_commands(go_exe, pion, tmp),
        lambda: check_windows_launcher(launcher, tmp),
        lambda: check_windows_launcher_resources(launcher, Path(args.launcher_release_bin).resolve(), tmp),
    ], workers=4))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pion-bin", help="Prebuilt pure-Pion zan_updater_core binary")
    ap.add_argument("--setup-bin", help="Prebuilt user Setup (Windows)")
    ap.add_argument("--machine-setup-bin", help="Prebuilt machine Setup (Windows)")
    ap.add_argument("--launcher-bin", help="Prebuilt Pion ZanLauncher.exe (Windows)")
    ap.add_argument("--launcher-release-bin", help="Pion ZanLauncher.exe built by win-pion-build.mjs as 1.2.3-rc.1")
    ap.add_argument("--live", action="store_true", help="Also check the current production envelope")
    mode = ap.add_mutually_exclusive_group()
    mode.add_argument("--record", action="store_true", help="Run Go and save its results in testdata/go-oracle")
    mode.add_argument("--golden", action="store_true", help="Compare Pion with the saved Go results; no Go needed")
    args = ap.parse_args()

    go_exe = None
    if not args.golden:
        go_exe = shutil.which("go")
        if not go_exe:
            raise SystemExit("ERROR: `go` not found in PATH")

    # The executor exits first, so background checks finish before cleanup.
    with tempfile.TemporaryDirectory(prefix="zan_updater_pion_parity_") as td, ThreadPoolExecutor(3) as background:
        tmp = Path(td)
        global ORACLE
        folder = ORACLE_DIR / ("windows" if os.name == "nt" else "posix")
        ORACLE = Oracle("record" if args.record else "golden" if args.golden else "live", folder, tmp)
        ORACLE.alias(str(ROOT), "{root}")
        ORACLE.alias_arg(str(os.getpid()), "{pid}")
        ORACLE.alias(f"host-{os.getpid()}", "host-{pid}")
        if os.name == "nt":
            # Unix oracle cases use symlinks, POSIX signals and select on pipes.
            # Exercise the actual Windows Go and Pion executables instead.
            if not args.pion_bin:
                ap.error("Windows command parity requires --pion-bin")
            if not args.launcher_bin or not args.launcher_release_bin:
                ap.error("Windows launcher parity requires --launcher-bin and --launcher-release-bin")
            if not args.setup_bin or not args.machine_setup_bin:
                ap.error("Windows Setup parity requires --setup-bin and --machine-setup-bin")
            checks = windows_parity(args, go_exe, tmp)
            ORACLE.save()
            print(f"{'PION_ORACLE_PASS' if ORACLE.golden else 'Windows updater parity:'} checks={checks}")
            return
        mod_root = None if ORACLE.golden else go_oracle_module(tmp)
        go_bin = tmp / "go_oracle_bin"
        builds = [] if ORACLE.golden else [lambda: subprocess.check_call(
            [go_exe, "build", "-o", str(go_bin), "./cmd/parity-oracle"], cwd=str(mod_root),
        )]

        if args.pion_bin:
            pion_bin = Path(args.pion_bin).resolve()
        else:
            pionc = os.environ.get("PIONC", "pionc")
            pion_bin = tmp / "pion_updater_bin"
            builds.append(lambda: subprocess.check_call([pionc, "build", str(PION_PKG_DIR), "-o", str(pion_bin)]))
        run_concurrently(builds)
        ORACLE.program("oracle", go_bin, stand_in=[pion_bin])

        # Transport retry backoff and the CPU-bound shifted deltas overlap the
        # serial matrices below. Each group has its own directory, so temp-file
        # assertions only see their own files.
        (tmp / "transport").mkdir()
        (tmp / "shift").mkdir()
        background_checks = [
            background.submit(check_release_transport, go_bin, pion_bin, tmp / "transport"),
            background.submit(check_release_proxy, go_bin, pion_bin),
            background.submit(check_shifted_delta_sizes, go_bin, pion_bin, tmp / "shift"),
        ]
        checks = 0
        policy_checks = 0

        # --- Matrix 1: SemVer (incl. Unicode spaces U+00A0 / U+3000) & ValidateVersion ---
        semver_cases = [
            ("0.3.1", "0.3.0", True),
            ("0.3.0", "0.3.0", True),
            ("v0.3.1", "0.3.1", True),
            ("0.3.1+build.1", "0.3.1+build.999", True),
            ("0.3.1", "0.3.1-rc.1", True),
            ("0.3.1-alpha", "0.3.1-alpha.1", True),
            ("0.3.1-alpha.1", "0.3.1-alpha.beta", True),
            ("0.3.1-beta.2", "0.3.1-beta.11", True),
            ("0.3.1-beta.11", "0.3.1-rc.1", True),
            ("0.3.1-1", "0.3.1-alpha", True),
            ("0.3.1-01", "0.3.1-1", True),
            ("0.3.1-999999999999999999999", "0.3.1-2", True),
            ("1.0.0", "0.99.99", True),
            (" 0.3.2\t", "v0.3.2", True),
            ("\u00a01.2.3", "1.2.3", True),
            ("\u30001.2.3\u00a0", "1.2.3", True),
            ("", "0.3.0", False),
            ("0.3", "0.3.0", False),
            ("1.2.3.4", "1.2.3", False),
            ("-1.2.3", "1.2.3", False),
            ("1.a.3", "1.2.3", False),
            ("01.2.3", "1.2.3", True),
            ("1.02.3", "1.2.3", True),
            ("1.2.3-", "1.2.3", False),
            ("1.2.3-a..b", "1.2.3", True),
            ("1.2.3+", "1.2.3", True),
            ("1.2.3-a_b", "1.2.3", True),
            ("V1.2.3", "1.2.3", False),
        ]
        for a, b, ok in semver_cases:
            assert_parity(go_bin, pion_bin, f"semver({a!r},{b!r})", ["semver-cmp", a, b], expect_ok=ok)
            checks += 1

        for ver, ok in [
            ("0.4.7", True),
            ("0.4.7-beta.1", True),
            ("0.4.7_rc1", True),
            ("0.4.7+build_1", False),
            ("", False),
            (".", False),
            ("..", False),
            ("1.0.0.", False),
            ("1.0.0 ", False),
            ("a/b", False),
            ("a\\b", False),
            ("CON", False),
            ("nul.1", False),
            ("com1.2", False),
            ("LPT9", False),
        ]:
            assert_parity(go_bin, pion_bin, f"validate-version({ver!r})", ["validate-version", ver], expect_ok=ok)
            checks += 1

        # --- Matrix 2: Manifest canonical JSON (RFC 8259), SignPayload, RFC 3339 & policy ---
        sha_a = "a" * 64
        sha_b = "b" * 64
        sha_c = "c" * 64
        full_manifest = {
            "schemaVersion": 1,
            "channel": "stable",
            "version": "0.4.8-rc.1",
            "engineVersion": "0.4.8-m160.0.8200.1",
            "minBinaryVersion": "0.3.0",
            "publishedAt": "2026-12-16T12:00:00Z",
            "expiresAt": "2027-01-15T12:00:00Z",
            "paused": True,
            "rolloutPercent": 0,
            "shellUpdatesPaused": True,
            "shellDenylist": ["0.3.1", "0.3.2"],
            "revokedKeyIds": ["zan-rel-old"],
            "shell": {
                "url": "releases/0.4.8-rc.1/zan-shell-0.4.8-rc.1.tar.gz",
                "sha256": sha_a,
                "size": 152340,
                "engineVersion": "0.4.8-m160.0.8200.1",
            },
            "platforms": {
                "win32-x64": {
                    "installer": {"url": "releases/0.4.8-rc.1/Zan-Setup.exe", "sha256": sha_a, "size": 120000000, "label": "Win x64 signed"},
                    "archive": {"url": "releases/0.4.8-rc.1/Zan-win32-x64.zip", "sha256": sha_b, "size": 115000000},
                    "treeSha256": sha_c,
                    "deltas": [{
                        "fromVersion": "0.4.7",
                        "fromTreeSha256": sha_b,
                        "url": "releases/0.4.8-rc.1/deltas/win32-x64-from-0.4.7.zdelta",
                        "sha256": sha_c,
                        "size": 9123456,
                        "format": "zdelta-v1",
                    }],
                },
                "darwin-arm64": {
                    "installer": {"url": "releases/0.4.8-rc.1/Zan-darwin-arm64.dmg", "sha256": sha_a, "size": 200000000},
                    "archive": {"url": "releases/0.4.8-rc.1/Zan-darwin-arm64.tar.gz", "sha256": sha_b, "size": 190000000},
                    "treeSha256": sha_a,
                },
            },
        }
        min_manifest = {
            "schemaVersion": 1,
            "channel": "stable",
            "version": "0.4.7",
            "engineVersion": "0.4.7-m160",
            "minBinaryVersion": "0.3.0",
            "publishedAt": "2026-12-16T00:00:00+09:00",
            "expiresAt": "2027-01-10T00:00:00Z",
            "rolloutPercent": 100,
            "platforms": {
                "darwin-arm64": {
                    "installer": {"url": "releases/0.4.7/Zan.dmg", "sha256": sha_a, "size": 1000},
                    "archive": {"url": "releases/0.4.7/Zan.tar.gz", "sha256": sha_b, "size": 2000},
                    "treeSha256": sha_c,
                }
            },
        }
        omitted_manifest = {
            "schemaVersion": 1,
            "channel": "stable",
            "version": "0.4.7",
            "engineVersion": "0.4.7-m160",
            "minBinaryVersion": "0.3.0",
            "publishedAt": "2026-12-16T1:00:00,5Z",
            "expiresAt": "2027-01-10T12:00:00.1234567890Z",
            "revokedKeyIds": None,
            "shell": None,
            "platforms": {
                "darwin-arm64": {
                    "installer": {"url": "releases/0.4.7/Zan.dmg", "sha256": sha_a},
                    "archive": {"url": "releases/0.4.7/Zan.tar.gz", "sha256": sha_b, "size": 2000},
                    "treeSha256": sha_c,
                    "deltas": None,
                }
            },
        }
        for name, obj in [("full", full_manifest), ("minimal", min_manifest), ("omitted_installer_size", omitted_manifest)]:
            mf = tmp / f"manifest_{name}.json"
            mf.write_text(json.dumps(obj), encoding="utf-8")
            assert_parity(go_bin, pion_bin, f"manifest-marshal:{name}", ["manifest-marshal", str(mf)], expect_ok=True)
            assert_parity(go_bin, pion_bin, f"manifest-canonical:{name}", ["manifest-canonical", str(mf)], expect_ok=True)
            checks += 2

        signing_input = tmp / "signing-input.json"
        # Go encoding/json's escaping of HTML and line separators is part of
        # the deterministic v1 bytes. This is a public, throwaway test seed.
        signed_fixture = json.loads(json.dumps(min_manifest))
        signed_fixture["platforms"]["darwin-arm64"]["installer"]["label"] = "a<&>\u2028b\u2029c"
        signing_input.write_text(json.dumps(signed_fixture), encoding="utf-8")
        # RFC 8032's public test vector exercises seed and seed+public-key encodings.
        seed = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
        public_key = bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
        for label, key in [("seed", seed), ("expanded key", seed + public_key)]:
            key_file = tmp / "signing-key.b64"
            key_file.write_bytes(base64.b64encode(key) + b"\n")
            assert_parity(
                go_bin, pion_bin, f"v1 signing bytes and Ed25519 signature ({label})",
                ["sign-envelope", str(signing_input), "test-release", str(key_file)], expect_ok=True, semantic_json=True,
            )
            checks += 1
        snapshot = PION_PKG_DIR / "testdata" / "production-v0.5.4.json"
        checks += check_production_envelope(go_bin, pion_bin, snapshot, tmp)
        if args.live:
            live = tmp / "production-current.json"
            request = urllib.request.Request(LIVE_MANIFEST, headers={"User-Agent": "zan-updater-parity/1"})
            with urllib.request.urlopen(request, timeout=15) as response:
                live.write_bytes(response.read(1024 * 1024 + 1))
            if live.stat().st_size > 1024 * 1024:
                raise AssertionError("production envelope is larger than 1 MiB")
            checks += check_production_envelope(go_bin, pion_bin, live, tmp, literal=ORACLE.mode != "live")
            checks += check_mac_signed_workflow(pion_bin, live, tmp)
        checks += check_tree_hashes(go_bin, pion_bin, tmp)
        checks += check_updater_locks(go_bin, pion_bin, tmp)
        checks += check_updater_commands(go_exe, pion_bin, tmp)
        checks += check_bundle_archives(go_bin, pion_bin, tmp)
        checks += check_machine_delta_pair(go_bin, pion_bin, tmp)
        checks += check_setup_core(go_bin, pion_bin, tmp)
        checks += check_setup_engine(go_bin, tmp)
        checks += check_zdelta_archive(go_bin, pion_bin, tmp)
        checks += check_release_tool(go_exe, pion_bin, tmp)
        checks += check_setup_pack(go_exe, go_bin, pion_bin, tmp)
        checks += check_win_cmdline(go_bin, pion_bin)

        # Go time.Parse(time.RFC3339, s) exact boundary matrix
        rfc_cases = [
            ("frac_10digits", "2026-12-16T12:00:00.1234567890Z", True),
            ("frac_14digits", "2026-12-16T12:00:00.12345678999999Z", True),
            ("comma_frac", "2026-12-16T12:00:00,5Z", True),
            ("single_digit_hour", "2026-12-16T1:00:00Z", True),
            ("tz_plus_24_00", "2026-12-16T12:00:00+24:00", True),
            ("tz_plus_00_60", "2026-12-16T12:00:00+00:60", True),
            ("empty_dot_frac", "2026-12-16T12:00:00.Z", False),
            ("empty_comma_frac", "2026-12-16T12:00:00,Z", False),
            ("lower_t", "2026-12-16t12:00:00Z", False),
            ("lower_z", "2026-12-16T12:00:00z", False),
            ("tz_plus_25_00", "2026-12-16T12:00:00+25:00", False),
            ("tz_plus_00_61", "2026-12-16T12:00:00+00:61", False),
            ("non_leap_feb29", "2026-02-29T00:00:00Z", False),
        ]
        for name, ts, ok in rfc_cases:
            mf = tmp / f"rfc_{name}.json"
            mf.write_text(json.dumps(dict(min_manifest, publishedAt=ts)), encoding="utf-8")
            assert_parity(go_bin, pion_bin, f"rfc3339:{name}", ["manifest-validate", str(mf)], expect_ok=ok)
            checks += 1

        # Policy parity (pre-verified signer role in Phase 1 vs Go VerifyEnvelopeWithOptions)
        now_ok = "1797430000"
        now_exp = "1800500000"
        mf_full = tmp / "manifest_full.json"
        mf_min = tmp / "manifest_minimal.json"
        policy_cases = [
            ("valid_release", mf_min, now_ok, "", "", "", "0", "0", True),
            ("expired_reject", mf_min, now_exp, "", "", "", "0", "0", False),
            ("expired_allow", mf_min, now_exp, "", "", "", "1", "0", True),
            ("rollback_ver", mf_min, now_ok, "0.4.8", "", "", "0", "0", False),
            ("rollback_pub", mf_min, now_ok, "0.4.7", "2026-12-16T00:00:00Z", "", "0", "0", False),
            ("same_ver_refresh", mf_min, now_ok, "0.4.7", "2026-12-15T15:00:00Z", "", "0", "0", True),
            ("revoke_denied_rel", mf_full, now_ok, "", "", "", "0", "0", False),
            ("revoke_allowed_root", mf_full, now_ok, "", "", "zan-rel-0", "0", "1", True),
        ]
        for name, mf, ns, wv, wp, wr, ae, rt, ok in policy_cases:
            assert_parity(go_bin, pion_bin, f"policy:{name}", ["manifest-policy", str(mf), ns, wv, wp, wr, ae, rt], expect_ok=ok)
            checks += 1
            policy_checks += 1

        bad_manifests = [
            ("bad_schema", dict(min_manifest, schemaVersion=2)),
            ("bad_channel", dict(min_manifest, channel="beta")),
            ("bad_semver", dict(min_manifest, version="not-a-ver")),
            ("empty_engine", dict(min_manifest, engineVersion="")),
            ("rollout_hi", dict(min_manifest, rolloutPercent=101)),
            ("rollout_lo", dict(min_manifest, rolloutPercent=-1)),
            ("empty_plats", dict(min_manifest, platforms={})),
            ("traversal_url", {**min_manifest, "platforms": {"darwin-arm64": {
                "installer": {"url": "releases/../evil.dmg", "sha256": sha_a, "size": 100},
                "archive": {"url": "releases/0.4.7/a.tar.gz", "sha256": sha_b, "size": 200},
                "treeSha256": sha_c,
            }}}),
            ("upper_sha", {**min_manifest, "platforms": {"darwin-arm64": {
                "installer": {"url": "releases/0.4.7/a.dmg", "sha256": "A" * 64, "size": 100},
                "archive": {"url": "releases/0.4.7/a.tar.gz", "sha256": sha_b, "size": 200},
                "treeSha256": sha_c,
            }}}),
        ]
        for name, obj in bad_manifests:
            mf = tmp / f"bad_{name}.json"
            mf.write_text(json.dumps(obj), encoding="utf-8")
            assert_parity(go_bin, pion_bin, f"manifest-validate:{name}", ["manifest-validate", str(mf)], expect_ok=False)
            checks += 1

        # --- Matrix 3: Envelope compact RFC 8259 round-trip (sigs null/omitted vs []) ---
        env_cases = [
            ("populated", {
                "schemaVersion": 1,
                "signed": "eyJzY2hlbWFWZXJzaW9uIjoxfQ==",
                "sigs": [
                    {"keyId": "zan-rel-2026-01", "sig": "AAAA=="},
                    {"keyId": "zan-root-2026-01", "sig": "BBBB=="},
                ],
            }),
            ("omitted_sigs", {}),
            ("null_sigs", {"schemaVersion": 1, "signed": "abc", "sigs": None}),
            ("empty_sigs", {"schemaVersion": 1, "signed": "abc", "sigs": []}),
            ("top_null", None),
        ]
        for name, obj in env_cases:
            ep = tmp / f"env_{name}.json"
            ep.write_text(json.dumps(obj), encoding="utf-8")
            assert_parity(go_bin, pion_bin, f"envelope:{name}", ["envelope-roundtrip", str(ep)], expect_ok=True)
            checks += 1

        # --- Matrix 4: State compact RFC 8259 round-trips (incl. 64-bit Int64 & null fields) ---
        state_cases = [
            ("client", "minimal", {"deviceBucket": 0}, False),
            ("client", "int64_bucket", {"deviceBucket": 2147483648, "highWaterVersion": None, "revokedKeyIds": None}, False),
            ("client", "full", {
                "highWaterVersion": "0.4.7",
                "highWaterPublishedAt": "2026-12-16T12:00:00Z",
                "revokedKeyIds": ["zan-rel-old", "zan-rel-2"],
                "deviceBucket": 73,
                "lastCheckAt": "2026-12-16T13:00:00Z",
            }, False),
            ("status", "idle", {"state": "idle", "currentVersion": "0.4.6", "bundleVersion": "0.4.6", "checkedAt": "2026-12-16T00:00:00Z"}, False),
            ("status", "null_scalars", {"state": "error", "message": "hi", "downloadedBytes": None, "totalBytes": None}, False),
            ("status", "top_null", None, False),
            # `<>&` verified for semantic RFC 8259 JSON equality (Pion does not emulate Go HTML-escaping).
            ("status", "downloading_html_chars", {
                "state": "downloading",
                "currentVersion": "0.4.6",
                "bundleVersion": "0.4.6",
                "availableVersion": "0.4.7",
                "layer": "delta",
                "downloadedBytes": 12000000,
                "fullArchiveBytes": 180000000,
                "totalBytes": 15000000,
                "checkedAt": "2026-12-16T00:00:00Z",
                "message": "Downloading <0.4.7> & verifying",
            }, True),
            ("status", "manifest_expired", {
                "state": "manifest_expired",
                "currentVersion": "0.4.6",
                "bundleVersion": "0.4.6",
                "checkedAt": "2026-12-16T00:00:00Z",
                "message": "expired",
            }, False),
            ("pending", "delta", {
                "version": "0.4.7",
                "fromVersion": "0.4.6",
                "deltaFromVersion": "0.4.6",
                "engineVersion": "0.4.7-m160",
                "treeSha256": sha_a,
                "stagedPath": "/tmp/staged/Zan.app",
                "installPath": "/Applications/Zan.app",
                "runningBundlePath": "/Applications/Zan.app",
                "method": "delta",
                "downloadedBytes": 12000000,
                "fullArchiveBytes": 180000000,
                "readyAt": "2026-12-16T00:00:00Z",
            }, False),
            ("pending", "pf64_resume", {
                "version": "0.4.7",
                "fromVersion": "0.4.7",
                "engineVersion": "0.4.7-m160",
                "treeSha256": sha_a,
                "stagedPath": "C:\\Users\\u\\staged\\ZanSetup.exe",
                "installPath": "C:\\Program Files\\Zan",
                "method": "installer",
                "installerSha256": sha_b,
                "envelopePath": "C:\\Users\\u\\staged\\latest.json",
                "downloadedBytes": 95000000,
                "fullArchiveBytes": 95000000,
                "readyAt": "2026-12-16T00:00:00Z",
                "swapped": True,
                "resume": True,
            }, False),
            ("bundle", "basic", {"version": "0.4.7", "engineVersion": "0.4.7-m160", "platform": "darwin-arm64"}, False),
            ("current", "basic", {"version": "0.3.4", "appDir": "app-0.3.4", "updatedAt": "2026-12-16T00:00:00Z"}, False),
        ]
        for kind, name, obj, sem in state_cases:
            sf = tmp / f"state_{kind}_{name}.json"
            sf.write_text(json.dumps(obj), encoding="utf-8")
            assert_parity(go_bin, pion_bin, f"state:{kind}:{name}", ["state-roundtrip", kind, str(sf)], expect_ok=True, semantic_json=sem)
            checks += 1

        # --- Matrix 5: Real host updater/cmd/zan-launcher/resolve.go ---
        m1 = tmp / "m1"
        write_file(m1 / "Application/chrome.exe", "engine")
        (m1 / "Application/zan-version.json").write_bytes(b'\xef\xbb\xbf{"version":"0.4.6"}')
        write_file(m1 / "app-9.9.9/chrome.exe", "decoy")
        assert_parity(go_bin, pion_bin, "resolve:machine_root", ["resolve-app", str(m1), "0"], expect_ok=True)
        assert_parity(go_bin, pion_bin, "resolve:machine_sub", ["resolve-app", str(m1 / "Application"), "0"], expect_ok=True)
        checks += 2

        m2 = tmp / "m2"
        write_file(m2 / "Application/chrome.exe", "engine")
        write_file(m2 / "Application/zan-version.json", "{corrupt")
        write_file(m2 / "Application.old/chrome.exe", "old")
        write_file(m2 / "app-9.9.9/chrome.exe", "decoy")
        assert_parity(go_bin, pion_bin, "resolve:machine_corrupt", ["resolve-app", str(m2), "0"], expect_ok=False)
        assert_parity(go_bin, pion_bin, "resolve:machine_old", ["resolve-app", str(m2 / "Application.old"), "0"], expect_ok=False)
        checks += 2

        m3 = tmp / "m3"
        write_file(m3 / ".zan-installed", "zan=0.4.6\r\nlayout=machine-application-v1\r\n")
        write_file(m3 / "Application.old/chrome.exe", "old")
        write_file(m3 / "Application.staging/chrome.exe", "new")
        write_file(m3 / "app-0.4.5/chrome.exe", "legacy")
        write_file(m3 / "current.json", '{"version":"0.4.5","appDir":"app-0.4.5"}')
        assert_parity(go_bin, pion_bin, "resolve:interrupted_swap", ["resolve-app", str(m3), "0"], expect_ok=False)
        assert_parity(go_bin, pion_bin, "resolve:staging_dir", ["resolve-app", str(m3 / "Application.staging"), "0"], expect_ok=False)
        checks += 2

        m4 = tmp / "m4"
        write_file(m4 / "app-0.3.3/chrome.exe", "v33")
        write_file(m4 / "app-0.3.10-rc.1/chrome.exe", "v310rc1")
        write_file(m4 / "app-0.3.10/chrome.exe", "v310")
        (m4 / "app-0.4.0").mkdir(parents=True)
        write_file(m4 / "current.json", '{"version":"0.4.0","appDir":"app-0.4.0"}')
        assert_parity(go_bin, pion_bin, "resolve:sfx_strict_fail", ["resolve-app", str(m4), "1"], expect_ok=False)
        assert_parity(go_bin, pion_bin, "resolve:sfx_fallback_semver", ["resolve-app", str(m4), "0"], expect_ok=True)
        write_file(m4 / "current.json", '{"version":"0.3.10","appDir":"app-0.3.10"}')
        assert_parity(go_bin, pion_bin, "resolve:sfx_strict_ok", ["resolve-app", str(m4), "1"], expect_ok=True)
        assert_parity(go_bin, pion_bin, "resolve:sfx_dot_cwd", ["resolve-app", ".", "1"], expect_ok=True, cwd=m4)
        write_file(m4 / "current.json", '{"version":"0.3.10","appDir":"../app-0.3.3"}')
        assert_parity(go_bin, pion_bin, "resolve:sfx_strict_traversal", ["resolve-app", str(m4), "1"], expect_ok=False)
        checks += 5

        m5 = tmp / "m5"
        write_file(m5 / "chrome.exe", "portable")
        assert_parity(go_bin, pion_bin, "resolve:portable_flat", ["resolve-app", str(m5), "0"], expect_ok=True)
        assert_parity(go_bin, pion_bin, "resolve:portable_dot_cwd", ["resolve-app", ".", "0"], expect_ok=True, cwd=m5)
        assert_parity(go_bin, pion_bin, "resolve:portable_strict", ["resolve-app", str(m5), "1"], expect_ok=False)
        checks += 3

        # On POSIX hosts, verify literal `\\server\\share` directory name is NOT treated as Windows UNC.
        if os.name != "nt":
            bs_parent = tmp / "posix_bs"
            bs_dir = bs_parent / "\\\\server\\share"
            write_file(bs_dir / "Application/chrome.exe", "engine")
            write_file(bs_dir / "Application/zan-version.json", '{"version":"0.4.9"}')
            assert_parity(go_bin, pion_bin, "resolve:posix_literal_backslash", ["resolve-app", "\\\\server\\share", "0"], expect_ok=True, cwd=bs_parent)
            checks += 1

        u1 = tmp / "upd1"
        write_file(u1 / "zan-updater.exe", "root")
        write_file(u1 / "Application/zan-updater.exe", "app")
        assert_parity(go_bin, pion_bin, "resolve-updater:root_sibling", ["resolve-updater", str(u1), str(u1 / "Application"), "1"], expect_ok=True)
        assert_parity(go_bin, pion_bin, "resolve-updater:dot_cwd", ["resolve-updater", ".", ".", "0"], expect_ok=True, cwd=u1)
        (u1 / "Application/zan-updater.exe").unlink()
        assert_parity(go_bin, pion_bin, "resolve-updater:no_parent_climb", ["resolve-updater", str(u1 / "Application"), str(u1 / "Application"), "1"], expect_ok=True)
        checks += 3

        checks += sum(future.result() for future in background_checks)
        ORACLE.save()
        tag = "PION_ORACLE_PASS" if ORACLE.golden else "GO_PION_PARITY_PASS"
        print(f"{tag} checks={checks} policy_only_checks={policy_checks} "
              f"ed25519_in_pion=true live={args.live}")


if __name__ == "__main__":
    main()
