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
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import select
import shutil
import subprocess
import tempfile
import urllib.request
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
UPDATER_DIR = ROOT / "updater"
PION_PKG_DIR = ROOT / "updater" / "pion"
LIVE_MANIFEST = "https://zan-surf.pages.dev/r/latest.json"

GO_ORACLE_MAIN = r"""package main

import (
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
	sub := os.Args[1]
	switch sub {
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


def run_bin(binary: Path, args: list[str], *, cwd: Path | None = None) -> tuple[int, bytes, bytes]:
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


def check_production_envelope(go_bin: Path, pion_bin: Path, path: Path, tmp: Path) -> int:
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
        assert_parity(go_bin, pion_bin, f"{path.name}:{label}", args, expect_ok=ok)

    # Prepending valid JSON whitespace changes the signed bytes, including for
    # decoders that would otherwise see the same fields and values.
    envelope["signed"] = base64.b64encode(b" " + base64.b64decode(envelope["signed"])).decode("ascii")
    tampered = tmp / "modified-signing-bytes.json"
    tampered.write_text(json.dumps(envelope), encoding="utf-8")
    assert_parity(
        go_bin, pion_bin, f"{path.name}:modified-payload",
        ["verify-envelope", str(tampered), str(published), "", "", "", "0"], expect_ok=False,
    )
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


def check_updater_locks(go_bin: Path, pion_bin: Path, tmp: Path) -> int:
    if os.name == "nt":
        return 0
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
                rc, out, err = run_bin(observer, [action, path])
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
            rc, out, err = run_bin(observer, [action, path])
            if (rc, out) != (0, f"{expected}\n".encode()):
                raise AssertionError(f"{observer.name} {action} after release: {rc=} {out=!r} {err=!r}")
            checks += 1
    return checks


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pion-bin", help="Prebuilt pure-Pion zan_updater_core binary")
    ap.add_argument("--live", action="store_true", help="Also check the current production envelope")
    args = ap.parse_args()

    go_exe = shutil.which("go")
    if not go_exe:
        raise SystemExit("ERROR: `go` not found in PATH")

    with tempfile.TemporaryDirectory(prefix="zan_updater_pion_parity_") as td:
        tmp = Path(td)
        mod_root = tmp / "updater_mod"
        mod_root.mkdir()
        for name in ("go.mod", "go.sum", "internal"):
            src = UPDATER_DIR / name
            if src.exists():
                os.symlink(src, mod_root / name)
        oracle_pkg = mod_root / "cmd" / "parity-oracle"
        oracle_pkg.mkdir(parents=True)
        shutil.copy2(UPDATER_DIR / "cmd/zan-launcher/resolve.go", oracle_pkg / "resolve.go")
        (oracle_pkg / "main.go").write_text(GO_ORACLE_MAIN, encoding="utf-8")
        go_bin = tmp / "go_oracle_bin"
        subprocess.check_call([go_exe, "build", "-o", str(go_bin), "./cmd/parity-oracle"], cwd=str(mod_root))

        if args.pion_bin:
            pion_bin = Path(args.pion_bin).resolve()
        else:
            pionc = os.environ.get("PIONC", "pionc")
            pion_bin = tmp / "pion_updater_bin"
            subprocess.check_call([pionc, "build", str(PION_PKG_DIR), "-o", str(pion_bin)])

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
            checks += check_production_envelope(go_bin, pion_bin, live, tmp)
        checks += check_tree_hashes(go_bin, pion_bin, tmp)
        checks += check_updater_locks(go_bin, pion_bin, tmp)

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

        print(f"GO_PION_PARITY_PASS checks={checks} policy_only_checks={policy_checks} "
              f"ed25519_in_pion=true live={args.live}")


if __name__ == "__main__":
    main()
