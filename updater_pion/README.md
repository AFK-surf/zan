# Zan updater migration

1. **PR-U1 — offline compatibility.** Keep all five Go programs in production. Exercise Ed25519, the signed feed, tree digests and zdelta-v1 in an isolated directory.
2. **PR-U2 — client and launcher.** Port zan-updater and zan-launcher behind the existing Go path. Exercise check locks, retry, download verification, persisted rollback and revocation state, staging, boot health and recovery. Test macOS bundle identity and relaunch, Windows machine apply, non-elevated launch, legacy per-user cleanup and shell selection on real machines.
3. **PR-U3 — release and installation.** Complete zan-release-tool (defaults, previous-release policy, TTL renewal, archive, shell and resources), zan-setup-pack and zan-setup. Verify ZANSFX02 layout, signatures, embedded UI, uninstall, permissions and interrupted updates. Switch only after the gates below pass. Delete the Go module once CI and release scripts have no Go consumers, old clients accept new artifacts, and the rollout and recovery drills pass.

## Required before replacing production delta generation or switching clients

- Pin Pion with public `std/fs::Metadata.nlink`. Reject hard links even when their other name lies outside the tree. Retest the installed macOS Chromium exception. U1 detects repeated file IDs only inside a scan.
- Pin a public `pion-packages` bsdiff encoder interface. Compare the same real 180 MB Chromium Framework update with the Go baseline and require the delta to remain around 14 MB. U1 uses a single aligned difference run and can fall back to a whole-file add for shifted data. The 14 MB target is a future gate.
- Validate bounded streaming and peak memory on full releases, native Windows path and link semantics, release signatures and trust policy, negative fixtures, staged rollback, CI on both targets and a release dry run with publishing disabled. Preserve a tested rollback path before removing Go.

## Offline checks

Use the compiler, QBE, runtime and standard library at the revision in `ui/deps.env`. With those dependencies present, run from the repository root on macOS or Linux with Go and Python 3.9+.

```bash
source ui/deps.env
bin="$HOME/.cache/shelf/pion-${PION_REV:0:10}/out"
export PIONC="$bin/pionc2" PION_QBE="$bin/qbe" PION_RT_LIB="$bin/libpionrt.a"
export PION_SRC="$PWD/ui/deps/pion"
"$PIONC" test updater_pion
python3 updater_pion/tests/parity.py
```

The driver takes explicit test keys and complete unsigned JSON. It signs the exact bytes, including whitespace. The Go command first marshals its typed manifest. Tests compare the authenticated bytes, signature, platform digests and reconstructed contents. Compression and envelope whitespace may differ. The test-only Go helper injects ephemeral pins into the production verifier inside a temporary module copy.

Invar delegates to the same crypto and updater packages. Its versionCode feed and SFDELTA1 container differ from Zan's domain-separated signed bytes and tar.zst with ZBSDIFF1 streams. Zan uses derived JSON types, the upstream strict metadata reader, crypto, base64, time, tar and zstd. Only the offline driver uses caller-supplied keys. Never install or publish from it.

Use private, stable trees with a fresh output path. Offline limits include the upstream strict feed limits, 512 MiB per file, 256 MiB decompressed tar, 16 MiB delta manifest and 2 GiB restored files in aggregate. The CLI verifies a caller-provided target digest. Download and verification of the signed artifact size and SHA-256 belong to U2.
