#!/usr/bin/env node
// Manual Windows Chromium engine host release driver on company GCP (afk-internal).
// Uses local human gcloud auth login (no WIF / zero hardcoded personal accounts), builds
// incrementally on a throwaway Spot VM from the warm Linux-cross-Win snapshot, verifies
// the artifact, optionally builds a gated .zdelta and uploads to R2, and destroys all
// temporary GCP resources with a post-cleanup audit.
// Optional flags:
//   --keep-disk-on-failure  Preserve boot disk if the build fails after disk creation (still deletes VM, self-created NAT/router, and GCS).
//   --keep-disk             Preserve boot disk whether the build fails or succeeds (the VM and the rest are deleted as usual): a candidate host can be
//                           rebuilt on the warm disk until its checks pass. Delete it afterwards with --cleanup --run-id <id> [--reuse-disk <disk>].
//   --reuse-disk <disk>     Attach an existing READY zan-win-*-boot disk instead of creating one from the warm snapshot (preserved on any failure; deleted on success or --cleanup).
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildPionTool } from "../../scripts/release/win-pion-build.mjs";
import { requirePionc } from "../../scripts/release/pionc-resolve.mjs";
import { assertCleanZanEngineTree, readPatchSurface, shouldKeepDelta } from "./build-mac-host.mjs";
import { GN_PROFILES, recordFor } from "./engine-build-id.mjs";
import {
  hashFile,
  resolveR2UploadAuth,
  uploadEngineFiles,
  uploadEngineFilesWithWrangler,
} from "./upload-engine-r2.mjs";
import { compare, inventory, markdown } from "./verify-host-artifacts.mjs";

const PLATFORM = "win32-x64";
const DEFAULT_R2_BASE_URL = "https://engine.zan.bz";
const DEFAULT_R2_BUCKET = "zan-engine";
const TRANSIENT_RE = /SSLError|ProxyError|ConnectionError|RemoteDisconnected|UNEXPECTED_EOF|TIMEOUT|503|502|429/i;
const ZAN_WIN_BOOT_DISK_RE = /^zan-win-[a-z0-9-]+-boot$/;
const RELEASE_WARM_SNAPSHOT_RE = /^zan-linux-win-m\d+-release-warm-[a-z0-9-]{1,40}$/;
const MACHINE_TYPE_RE = /^[a-z0-9]+(-[a-z0-9]+)+$/;
const ZONE_RE = /^[a-z]+-[a-z0-9]+-[a-z]$/;
const ZONE_RETRYABLE_CREATE_RE =
  /ZONE_RESOURCE_POOL_EXHAUSTED|RESOURCE_POOL_EXHAUSTED|STOCKOUT|does not have enough resources|not available in zone|does not exist in zone/i;
const MAX_GCLOUD_ERR_LEN = 800;

function isRetryableCreateError(msg) {
  return ZONE_RETRYABLE_CREATE_RE.test(msg) || TRANSIENT_RE.test(msg);
}

function summarizeGcloudError(err) {
  const raw = String(err?.stderr || "").trim() || String(err?.stdout || "").trim() || String(err?.message || "").trim();
  if (!raw) return "unknown gcloud error";
  const lines = raw
    .split(/\r?\n/)
    .map((l) => l.replace(/\s+/g, " ").trim())
    .filter(Boolean);
  if (lines.length === 0) return "unknown gcloud error";
  const errIdx = lines.findIndex((l) => /(?:^|\s)ERROR:/.test(l));
  const selected = errIdx >= 0 ? lines.slice(errIdx) : lines;
  const text = selected.join(" | ");
  if (text.length <= MAX_GCLOUD_ERR_LEN) return text;
  return `...${text.slice(-(MAX_GCLOUD_ERR_LEN - 3))}`;
}

export function resolveCandidateZones(opts) {
  const base = opts.zones?.length
    ? opts.zones
    : [opts.config.zone, ...(Array.isArray(opts.config.fallbackZones) ? opts.config.fallbackZones : [])];
  const seen = new Set();
  const out = [];
  for (const z of base) {
    if (z && !seen.has(z)) {
      seen.add(z);
      out.push(z);
    }
  }
  return out;
}

export function sanitizeRunId(raw) {
  const cleaned = String(raw || "")
    .toLowerCase()
    .replace(/[^a-z0-9-]+/g, "-")
    .replace(/^-+|-+$/g, "")
    .slice(0, 40);
  if (!cleaned) throw new Error(`Invalid --run-id: ${raw}`);
  return cleaned;
}

export function resourceNames(config, runId) {
  const safeId = sanitizeRunId(runId);
  const vm = `zan-win-${safeId}`;
  const bootDisk = `${vm}-boot`;
  const gcsPrefix = `${config.gcsPrefix.replace(/^\/+|\/+$/g, "")}/${safeId}`;
  const gcsUri = `gs://${config.gcsBucket}/${gcsPrefix}`;
  return { safeId, vm, bootDisk, gcsPrefix, gcsUri };
}

export function inferPrevWinEngineVersion(prevZip) {
  if (!prevZip) return "";
  const base = path.basename(prevZip.split("?")[0]);
  const m = base.match(/^zan-engine-(.+)-win32-x64\.zip$/);
  return m ? m[1] : "";
}

export function formatReuseDiskCommand(opts, diskName) {
  const quote = (value) => {
    const str = String(value);
    if (/^[A-Za-z0-9_./:=+-]+$/.test(str)) return str;
    return `'${str.replace(/'/g, "'\\''")}'`;
  };
  const parts = ["node", "engine/scripts/gcp-win-release.mjs"];
  if (opts.configPath) {
    parts.push("--config", opts.configPath);
  }
  if (opts.engineVersion) {
    parts.push("--engine-version", opts.engineVersion);
  }
  if (opts.ref && opts.ref !== "HEAD") {
    parts.push("--ref", opts.ref);
  }
  const defaultOutDir = opts.repoDir ? path.resolve(opts.repoDir, "dist", "engine-host") : "";
  if (opts.outDir && (!defaultOutDir || path.resolve(opts.outDir) !== defaultOutDir)) {
    parts.push("--out-dir", opts.outDir);
  }
  if (opts.prevZip) {
    parts.push("--prev-zip", opts.prevZip);
  }
  if (opts.prevEngineVersion) {
    parts.push("--prev-engine-version", opts.prevEngineVersion);
  }
  const defaultDeadline = opts.config?.maxRunMinutes || 40;
  if (opts.deadlineMinutes && opts.deadlineMinutes !== defaultDeadline) {
    parts.push("--deadline-minutes", String(opts.deadlineMinutes));
  }
  if (opts.gnProfile && opts.gnProfile !== "default") {
    parts.push("--gn-profile", opts.gnProfile);
  }
  if (opts.coldFromDefaultSnapshot) {
    parts.push("--cold-from-default-snapshot");
  }
  if (opts.saveSnapshot) {
    parts.push("--save-snapshot", opts.saveSnapshot);
  }
  if (opts.noSpot) {
    parts.push("--no-spot");
  }
  if (opts.machineTypes?.length) {
    parts.push("--machine-types", opts.machineTypes.join(","));
  }
  if (opts.zones?.length) {
    parts.push("--zones", opts.zones.join(","));
  }
  if (opts.uploadR2) {
    parts.push("--upload-r2");
  }
  if (opts.uploadSymbols) {
    parts.push("--upload-symbols");
  }
  if (opts.keepDiskOnFailure) {
    parts.push("--keep-disk-on-failure");
  }
  if (opts.keepDisk) {
    parts.push("--keep-disk");
  }
  parts.push("--reuse-disk", diskName);
  return parts.map(quote).join(" ");
}

export function loadReleaseConfig(repoDir, configPath = "") {
  const p = configPath ? path.resolve(configPath) : path.join(repoDir, "engine", "gcp", "win-release.json");
  const cfg = JSON.parse(fs.readFileSync(p, "utf8"));
  const requiredKeys = [
    "project", "region", "zone", "vpc", "subnet", "router", "nat",
    "gcsBucket", "gcsPrefix", "workerServiceAccount", "snapshot", "diskType", "chromiumVersion", "chromiumCommit",
  ];
  for (const key of requiredKeys) {
    if (!cfg[key] || typeof cfg[key] !== "string") {
      throw new Error(`Missing or invalid "${key}" in ${p}`);
    }
  }
  if (!Array.isArray(cfg.machineTypes) || cfg.machineTypes.length === 0) {
    throw new Error(`Missing or empty "machineTypes" in ${p}`);
  }
  if (cfg.fallbackZones !== undefined) {
    if (
      !Array.isArray(cfg.fallbackZones) ||
      cfg.fallbackZones.some((z) => typeof z !== "string" || !ZONE_RE.test(z) || !z.startsWith(`${cfg.region}-`))
    ) {
      throw new Error(`Invalid "fallbackZones" in ${p} (expected GCE zones in region "${cfg.region}")`);
    }
  }
  return cfg;
}

export function parseReleaseArgs(
  argv,
  {
    repoDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", ".."),
    nowSec = () => Math.floor(Date.now() / 1000),
  } = {},
) {
  const flags = {
    config: "",
    engineVersion: "",
    ref: "HEAD",
    runId: "",
    outDir: "",
    prevZip: "",
    prevEngineVersion: "",
    gnProfile: "default",
    deadlineMinutes: null,
    coldFromDefaultSnapshot: false,
    saveSnapshot: null,
    noSpot: false,
    machineTypes: null,
    zones: null,
    uploadR2: false,
    uploadSymbols: false,
    dryRun: false,
    cleanup: false,
    keepDiskOnFailure: false,
    keepDisk: false,
    reuseDisk: null,
  };
  const valueFlags = new Map([
    ["--config", "config"],
    ["--engine-version", "engineVersion"],
    ["--ref", "ref"],
    ["--run-id", "runId"],
    ["--out-dir", "outDir"],
    ["--prev-zip", "prevZip"],
    ["--prev-engine-version", "prevEngineVersion"],
    ["--gn-profile", "gnProfile"],
    ["--deadline-minutes", "deadlineMinutes"],
    ["--save-snapshot", "saveSnapshot"],
    ["--machine-types", "machineTypes"],
    ["--zones", "zones"],
    ["--reuse-disk", "reuseDisk"],
  ]);

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--upload-r2") flags.uploadR2 = true;
    else if (a === "--upload-symbols") flags.uploadSymbols = true;
    else if (a === "--cold-from-default-snapshot") flags.coldFromDefaultSnapshot = true;
    else if (a === "--no-spot") flags.noSpot = true;
    else if (a === "--dry-run") flags.dryRun = true;
    else if (a === "--cleanup") flags.cleanup = true;
    else if (a === "--keep-disk-on-failure") flags.keepDiskOnFailure = true;
    else if (a === "--keep-disk") flags.keepDisk = true;
    else if (valueFlags.has(a)) {
      if (i + 1 >= argv.length) throw new Error(`${a} requires a value`);
      flags[valueFlags.get(a)] = argv[++i];
    } else {
      const eq = a.indexOf("=");
      if (eq > 0 && valueFlags.has(a.slice(0, eq))) {
        flags[valueFlags.get(a.slice(0, eq))] = a.slice(eq + 1);
      } else {
        throw new Error(`Unknown argument: ${a}`);
      }
    }
  }

  const config = loadReleaseConfig(repoDir, flags.config);
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const chromiumVersion = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const r2BaseUrl = (manifest.r2BaseUrl || DEFAULT_R2_BASE_URL).replace(/\/+$/, "");

  if (flags.cleanup && !flags.runId) {
    throw new Error("--cleanup requires --run-id <id>");
  }

  let reuseDisk = "";
  if (flags.reuseDisk !== null) {
    if (flags.reuseDisk.length > 63 || !ZAN_WIN_BOOT_DISK_RE.test(flags.reuseDisk)) {
      throw new Error(`Invalid --reuse-disk: ${flags.reuseDisk} (must match /^zan-win-[a-z0-9-]+-boot$/ and length <= 63)`);
    }
    reuseDisk = flags.reuseDisk;
  }

  if (!GN_PROFILES.includes(flags.gnProfile)) {
    throw new Error(`Unsupported --gn-profile "${flags.gnProfile}" (expected ${GN_PROFILES.join(" or ")})`);
  }
  if (flags.coldFromDefaultSnapshot && flags.gnProfile !== "release") {
    throw new Error("--cold-from-default-snapshot is only valid with --gn-profile release");
  }

  let saveSnapshot = "";
  if (flags.saveSnapshot !== null) {
    if (flags.gnProfile !== "release") {
      throw new Error("--save-snapshot is only valid with --gn-profile release");
    }
    if (!RELEASE_WARM_SNAPSHOT_RE.test(flags.saveSnapshot)) {
      throw new Error(
        `Invalid --save-snapshot: ${flags.saveSnapshot} (must match /^zan-linux-win-m\\d+-release-warm-[a-z0-9-]{1,40}$/)`,
      );
    }
    saveSnapshot = flags.saveSnapshot;
  }

  let machineTypes = null;
  if (flags.machineTypes !== null) {
    const list = String(flags.machineTypes)
      .split(",")
      .map((s) => s.trim())
      .filter(Boolean);
    if (list.length === 0 || list.some((m) => !MACHINE_TYPE_RE.test(m))) {
      throw new Error(
        `Invalid --machine-types: ${flags.machineTypes} (expected comma-separated GCE machine types like c2d-highcpu-112,c2d-highcpu-56)`,
      );
    }
    machineTypes = list;
  }

  let zones = null;
  if (flags.zones !== null) {
    const list = String(flags.zones)
      .split(",")
      .map((s) => s.trim())
      .filter(Boolean);
    if (list.length === 0 || list.some((z) => !ZONE_RE.test(z) || !z.startsWith(`${config.region}-`))) {
      throw new Error(
        `Invalid --zones: ${flags.zones} (expected comma-separated GCE zones in region "${config.region}", e.g. ${config.region}-c,${config.region}-a)`,
      );
    }
    zones = list;
  }

  const rawDeadline = flags.deadlineMinutes !== null ? String(flags.deadlineMinutes) : String(config.maxRunMinutes || 40);
  if (!/^[1-9]\d*$/.test(rawDeadline)) {
    throw new Error(`Invalid --deadline-minutes: ${rawDeadline} (must be a positive integer)`);
  }
  const deadlineMinutes = Number(rawDeadline);

  const runId = sanitizeRunId(flags.runId || `rel-${nowSec()}`);
  const engineVersion = flags.engineVersion || `${manifest.appVersion}-m${chromiumVersion}`;
  const outDir = path.resolve(flags.outDir || path.join(repoDir, "dist", "engine-host"));
  let prevZip = flags.prevZip ? (/^https?:\/\//i.test(flags.prevZip) ? flags.prevZip : path.resolve(flags.prevZip)) : "";
  const prevEngineVersion = flags.prevEngineVersion || inferPrevWinEngineVersion(prevZip);
  if (!prevZip && prevEngineVersion) {
    prevZip = `${r2BaseUrl}/${prevEngineVersion}/zan-engine-${prevEngineVersion}-${PLATFORM}.zip`;
  }

  return {
    repoDir,
    configPath: flags.config ? path.resolve(flags.config) : "",
    config,
    r2BaseUrl,
    engineVersion,
    chromiumVersion,
    expectedChromiumCommit: (manifest.chromiumCommit || config.chromiumCommit).toLowerCase(),
    ref: flags.ref || "HEAD",
    runId,
    outDir,
    prevZip,
    prevEngineVersion,
    gnProfile: flags.gnProfile,
    deadlineMinutes,
    coldFromDefaultSnapshot: flags.coldFromDefaultSnapshot,
    saveSnapshot,
    noSpot: flags.noSpot,
    machineTypes,
    zones,
    uploadR2: flags.uploadR2,
    uploadSymbols: flags.uploadSymbols,
    dryRun: flags.dryRun,
    cleanup: flags.cleanup,
    keepDiskOnFailure: flags.keepDiskOnFailure,
    keepDisk: flags.keepDisk,
    reuseDisk,
  };
}

export function renderVmStartupScript({
  gcsBucket,
  gcsPrefix,
  chromiumVersion,
  expectedChromiumCommit,
  zanOwnedDirs,
  upstreamDirAdditions,
  gnProfile = "default",
  uploadSymbols = false,
}) {
  const surfaceJson = JSON.stringify({ zanOwnedDirs, upstreamDirAdditions });
  const ensurePgoBlock =
    gnProfile === "release"
      ? `
phase "ensure_pgo_profile"
"$NODE_BIN" /b/zan/engine/scripts/ensure-pgo-profile.mjs --src /b/c/src --platform win32-x64
`
      : "";
  const packageSymbolsBlock = uploadSymbols
    ? `
phase "package_host_symbols"
(
  set +e
  PDB_FILES=()
  for pdb in chrome.dll.pdb chrome.exe.pdb chrome_elf.dll.pdb; do
    if [ -f "$OUT/$pdb" ]; then
      PDB_FILES+=("$pdb")
    fi
  done
  if [ "\${#PDB_FILES[@]}" -eq 0 ]; then
    echo "WARNING: no Windows PDB files found in $OUT (expected --gn-profile release); skipping symbol archive"
  else
    if tar -C "$OUT" -czf /tmp/host-symbols.tar.gz "\${PDB_FILES[@]}"; then
      echo "Packaged \${#PDB_FILES[@]} Windows PDB symbol file(s) into /tmp/host-symbols.tar.gz ($(stat -c %s /tmp/host-symbols.tar.gz) bytes)"
      if ! gcs_put /tmp/host-symbols.tar.gz "\${GCS_PREFIX}/\${RUN_ID}/host-symbols.tar.gz" "application/gzip"; then
        echo "WARNING: failed to upload host-symbols.tar.gz to GCS (non-fatal; host.zip already uploaded)"
      fi
    else
      echo "WARNING: failed to archive Windows PDB files (non-fatal; host.zip already uploaded)"
    fi
  fi
) || echo "WARNING: optional package_host_symbols failed (non-fatal; host.zip already uploaded)"
`
    : "";
  return `#!/usr/bin/env bash
set -euo pipefail

export HOME=/root
export USER=root
export DEBIAN_FRONTEND=noninteractive
export PATH="/b/depot_tools:/b/c/src/third_party/node/linux/node-linux-x64/bin:$PATH"
export DEPOT_TOOLS_UPDATE=0
export DEPOT_TOOLS_WIN_TOOLCHAIN=1
export DEPOT_TOOLS_WIN_TOOLCHAIN_BASE_URL="/b/winsdk_pkg"
export GYP_MSVS_HASH_3bfcb536c8="784b5367a4"

LOG=/var/log/zan-win-release.log
: > "$LOG"
exec >> "$LOG" 2>&1

META="http://metadata.google.internal/computeMetadata/v1"
HDR="Metadata-Flavor: Google"
BUCKET=${JSON.stringify(gcsBucket)}
GCS_PREFIX=${JSON.stringify(gcsPrefix.replace(/^\/+|\/+$/g, ""))}
CHROMIUM_VERSION=${JSON.stringify(chromiumVersion)}
EXPECTED_CHROMIUM_COMMIT=${JSON.stringify(expectedChromiumCommit)}
RUN_ID=$(curl -fsS -H "$HDR" "$META/instance/attributes/zan-run-id")
ZAN_TAR_SHA=$(curl -fsS -H "$HDR" "$META/instance/attributes/zan-tar-sha")

PHASE="init"
COMPILE_SECS=0
HOST_SHA=""
HOST_BYTES=0
ARGS_SHA=""
OK="false"
ERR=""

get_token() {
  curl -fsS -H "$HDR" "$META/instance/service-accounts/default/token" | python3 -c 'import json,sys; print(json.load(sys.stdin)["access_token"])'
}

gcs_put() {
  local src="$1" dst="$2" ct="\${3:-application/octet-stream}"
  local enc
  enc=$(python3 -c 'import urllib.parse,sys; print(urllib.parse.quote(sys.argv[1], safe=""))' "$dst")
  for i in 1 2 3 4; do
    local tok
    tok=$(get_token || true)
    if [ -n "\${tok:-}" ] && curl -fsS -X POST \\
      -H "Authorization: Bearer $tok" \\
      -H "Content-Type: $ct" \\
      -H "Expect:" \\
      -T "$src" \\
      "https://storage.googleapis.com/upload/storage/v1/b/\${BUCKET}/o?uploadType=media&name=\${enc}" >/dev/null 2>&1; then
      return 0
    fi
    sleep 2
  done
  return 1
}

gcs_get() {
  local src="$1" dst="$2"
  local enc
  enc=$(python3 -c 'import urllib.parse,sys; print(urllib.parse.quote(sys.argv[1], safe=""))' "$src")
  for i in 1 2 3 4; do
    local tok
    tok=$(get_token || true)
    if [ -n "\${tok:-}" ] && curl -fsS \\
      -H "Authorization: Bearer $tok" \\
      "https://storage.googleapis.com/storage/v1/b/\${BUCKET}/o/\${enc}?alt=media" -o "$dst"; then
      return 0
    fi
    sleep 2
  done
  return 1
}

status_up() {
  local note="\${1:-}"
  python3 - "$RUN_ID" "$PHASE" "$note" <<'PY' > /tmp/status.json
import json, sys, datetime
print(json.dumps({
  "runId": sys.argv[1], "phase": sys.argv[2], "note": sys.argv[3],
  "at": datetime.datetime.now(datetime.timezone.utc).isoformat()
}))
PY
  gcs_put /tmp/status.json "\${GCS_PREFIX}/\${RUN_ID}/status.json" "application/json" || true
}

phase() {
  PHASE="$1"
  echo "=== [$(date -u +%H:%M:%S)] PHASE: $PHASE ==="
  status_up ""
}

finish() {
  local rc=$?
  set +e
  if [ "$rc" -ne 0 ] && [ "$OK" != "true" ]; then
    ERR="Failed at phase=$PHASE rc=$rc"
  fi
  echo "=== FINISH ok=$OK phase=$PHASE rc=$rc err=$ERR ==="
  gcs_put "$LOG" "\${GCS_PREFIX}/\${RUN_ID}/build.log" "text/plain" || true
  python3 - "$RUN_ID" "$OK" "$PHASE" "$ERR" "$COMPILE_SECS" "$HOST_SHA" "$HOST_BYTES" "$ARGS_SHA" <<'PY' > /tmp/RESULT.json
import json, sys, datetime
print(json.dumps({
  "runId": sys.argv[1],
  "ok": sys.argv[2] == "true",
  "phase": sys.argv[3],
  "error": sys.argv[4],
  "compileSeconds": float(sys.argv[5] or 0),
  "hostSha256": sys.argv[6],
  "hostBytes": int(sys.argv[7] or 0),
  "argsGnSha256": sys.argv[8],
  "at": datetime.datetime.now(datetime.timezone.utc).isoformat()
}, indent=2))
PY
  gcs_put /tmp/RESULT.json "\${GCS_PREFIX}/\${RUN_ID}/RESULT.json" "application/json" || true
  sync
  nohup bash -c 'sleep 3; poweroff' >/dev/null 2>&1 &
}
trap finish EXIT

phase "mount_casefold_winsdk"
VS_FILES="/b/c/src/third_party/depot_tools/win_toolchain/vs_files"
mkdir -p "$VS_FILES" /b/winsdk_casefold_mnt
mountpoint -q /b/winsdk_casefold_mnt || mount -o loop,noatime /b/winsdk_casefold.img /b/winsdk_casefold_mnt
mountpoint -q "$VS_FILES" || mount --bind /b/winsdk_casefold_mnt/vs_files "$VS_FILES"
test -f "\${VS_FILES}/784b5367a4/Windows Kits/10/bin/SetEnv.x64.json"
echo "Casefold WinSDK mounted OK"
ACTUAL_HEAD=$(git -C /b/c/src rev-parse HEAD)
echo "CHROMIUM_HEAD=$ACTUAL_HEAD"
test "$ACTUAL_HEAD" = "$EXPECTED_CHROMIUM_COMMIT"

phase "fetch_zan_archive"
echo "BUILDER_GIT path=$(command -v git) version=$(git --version)"
echo "BUILDER_GIT core.autocrlf=$(git config --show-origin core.autocrlf || echo unset)"
mkdir -p /tmp/zan_in
gcs_get "\${GCS_PREFIX}/\${RUN_ID}/zan.tar.gz" /tmp/zan_in/zan.tar.gz
GOT_SHA=$(sha256sum /tmp/zan_in/zan.tar.gz | awk '{print $1}')
echo "ZAN_TAR_SHA got=$GOT_SHA want=$ZAN_TAR_SHA"
test "$GOT_SHA" = "$ZAN_TAR_SHA"
rm -rf /b/zan
mkdir -p /b/zan
tar -xzf /tmp/zan_in/zan.tar.gz -C /b/zan
echo "Extracted Zan engine archive OK (VERSION=$(cat /b/zan/engine/VERSION))"

phase "apply_patches_preserving_unchanged_mtimes"
python3 - <<'PY'
import json, os, pathlib, shutil, subprocess as sp

src = pathlib.Path("/b/c/src")
zan = pathlib.Path("/b/zan")
node = "/b/c/src/third_party/node/linux/node-linux-x64/bin/node"
surface = json.loads(${JSON.stringify(surfaceJson)})
zan_dirs = [src / d for d in surface["zanOwnedDirs"]]
zan_files = [src / f for f in surface["upstreamDirAdditions"]]

snap = {}
mod = sp.check_output(["git", "-C", str(src), "diff", "--name-only"], text=True).splitlines()
for rel in mod:
    p = src / rel
    if p.is_file():
        st = p.stat()
        snap[rel] = (p.read_bytes(), st.st_atime_ns, st.st_mtime_ns)
for d in zan_dirs:
    if d.exists():
        for p in d.rglob("*"):
            if p.is_file():
                rel = p.relative_to(src).as_posix()
                st = p.stat()
                snap[rel] = (p.read_bytes(), st.st_atime_ns, st.st_mtime_ns)
for p in zan_files:
    if p.is_file():
        rel = p.relative_to(src).as_posix()
        st = p.stat()
        snap[rel] = (p.read_bytes(), st.st_atime_ns, st.st_mtime_ns)

print(f"Snapshotted {len(snap)} warm files before reset", flush=True)

if mod:
    sp.run(["git", "-C", str(src), "checkout", "--", *mod], check=True)
for d in zan_dirs:
    if d.exists():
        shutil.rmtree(d)
for p in zan_files:
    if p.is_file():
        p.unlink()
state_file = src / ".zan-patch-state.json"
if state_file.is_file():
    state_file.unlink()

sp.run([node, str(zan / "engine/scripts/patch-manifest.mjs"), "apply", "--src", str(src), "--repo", str(zan)], check=True)
sp.run([node, str(zan / "engine/scripts/patch-manifest.mjs"), "apply", "--src", str(src), "--repo", str(zan)], check=True)

preserved = 0
changed = 0
for rel, (old_bytes, at_ns, mt_ns) in snap.items():
    p = src / rel
    if p.is_file():
        if p.read_bytes() == old_bytes:
            os.utime(p, ns=(at_ns, mt_ns))
            preserved += 1
        else:
            changed += 1
print(f"Incremental mtime preservation: preserved={preserved} changed={changed}", flush=True)
PY

NODE_BIN="/b/c/src/third_party/node/linux/node-linux-x64/bin/node"
"$NODE_BIN" /b/zan/engine/scripts/gen-args.mjs win /tmp/zan-args.gn --profile ${JSON.stringify(gnProfile)} --force
NEW_ARGS_SHA=$(sha256sum /tmp/zan-args.gn | awk '{print $1}')
OLD_ARGS_SHA=""
if [ -f /b/c/src/out/Release/args.gn ]; then
  OLD_ARGS_SHA=$(sha256sum /b/c/src/out/Release/args.gn | awk '{print $1}')
fi
echo "args.gn old=$OLD_ARGS_SHA new=$NEW_ARGS_SHA"
if [ "$OLD_ARGS_SHA" != "$NEW_ARGS_SHA" ]; then
  mkdir -p /b/c/src/out/Release
  cp /tmp/zan-args.gn /b/c/src/out/Release/args.gn
fi
ARGS_SHA="$NEW_ARGS_SHA"
${ensurePgoBlock}
phase "gn_gen_and_incremental_compile"
cd /b/c/src
gn gen out/Release
if gn check out/Release //chrome/browser/ui/zan:* > /tmp/gn_check.log 2>&1; then
  echo "GN_CHECK_ZAN=ok"
  head -n 40 /tmp/gn_check.log
else
  echo "GN_CHECK_ZAN=failed"
  cat /tmp/gn_check.log
  exit 1
fi

T0=$(date +%s)
NINJA_STATUS="[%f/%t %es] " autoninja -C out/Release -k 0 chrome/browser/ui/zan:zan 2>&1 | tee /tmp/ninja_win_zan_preflight.log
NINJA_STATUS="[%f/%t %es] " autoninja -C out/Release -k 0 chrome 2>&1 | tee /tmp/ninja_win_release.log
T1=$(date +%s)
COMPILE_SECS=$((T1 - T0))
echo "INCREMENTAL_COMPILE_SECS=$COMPILE_SECS"

phase "verify_and_package_host_zip"
OUT=/b/c/src/out/Release
for f in chrome.exe chrome.dll chrome_elf.dll icudtl.dat resources.pak snapshot_blob.bin "\${CHROMIUM_VERSION}.manifest"; do
  test -f "$OUT/$f" || { echo "MISSING $OUT/$f"; exit 1; }
done
test ! -f "$OUT/chrome_renderer.dll"
grep -a -q "ZAN_DEFAULT_NATIVE_GPU_V1" "$OUT/chrome.dll"
grep -a -q "Customize Zan" "$OUT/locales/en-US.pak"
if grep -a -q "Customize Chromium" "$OUT/locales/en-US.pak"; then echo "FOUND Customize Chromium in en-US.pak"; exit 1; fi

python3 - "$OUT" /tmp/host.zip "$CHROMIUM_VERSION" <<'PY'
import os, sys, zipfile
out_dir, out_zip, tag = sys.argv[1], sys.argv[2], sys.argv[3]
files_to_copy = [
  "chrome.exe", "chrome.dll", "chrome_elf.dll", "chrome_proxy.exe",
  "chrome_100_percent.pak", "chrome_200_percent.pak", "resources.pak",
  "icudtl.dat", "v8_context_snapshot.bin", "snapshot_blob.bin",
  "libEGL.dll", "libGLESv2.dll", "d3dcompiler_47.dll", "dxcompiler.dll", "dxil.dll",
  "vk_swiftshader.dll", "vk_swiftshader_icd.json", "vulkan-1.dll",
  "libLiteRtWebGpuAccelerator.dll", "notification_helper.exe", "optimization_guide_internal.dll",
  "chrome.VisualElementsManifest.xml", "chrome_wer.dll", "elevation_service.exe",
  "eventlog_provider.dll", "headless_lib_data.pak", "headless_lib_strings.pak",
  f"{tag}.manifest"
]
assert os.path.isfile(os.path.join(out_dir, f"{tag}.manifest")), f"Missing {tag}.manifest"
v8_snap_found = [f for f in ("v8_context_snapshot.bin", "snapshot_blob.bin") if os.path.isfile(os.path.join(out_dir, f))]
print("V8_SNAPSHOT_FILES:", v8_snap_found)
assert len(v8_snap_found) > 0, "Missing V8 snapshot"
count = 0
with zipfile.ZipFile(out_zip, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
  for f in files_to_copy:
    p = os.path.join(out_dir, f)
    if os.path.isfile(p):
      zf.write(p, f"zan-host-win32-x64/{f}")
      count += 1
  for sub in ("locales", "MEIPreload", "IwaKeyDistribution"):
    sd = os.path.join(out_dir, sub)
    if os.path.isdir(sd):
      for root_d, _, fnames in os.walk(sd):
        for fn in sorted(fnames):
          fp = os.path.join(root_d, fn)
          rel = os.path.relpath(fp, out_dir).replace("\\\\", "/")
          zf.write(fp, f"zan-host-win32-x64/{rel}")
          count += 1
print(f"Packaged {count} files into {out_zip} ({os.path.getsize(out_zip)} bytes)")
PY

HOST_SHA=$(sha256sum /tmp/host.zip | awk '{print $1}')
HOST_BYTES=$(stat -c %s /tmp/host.zip)
echo "HOST_ZIP_SHA256=$HOST_SHA HOST_BYTES=$HOST_BYTES"
gcs_put /tmp/host.zip "\${GCS_PREFIX}/\${RUN_ID}/host.zip" "application/zip"
OK="true"
${packageSymbolsBlock}
phase "complete"
`;
}

export function validateBashSyntax(scriptText, run = execFileSync) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-bash-check-"));
  const p = path.join(tmp, "startup.sh");
  try {
    fs.writeFileSync(p, scriptText, "utf8");
    run("bash", ["-n", p], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] });
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

export function resolveBuildCommit(opts, run = execFileSync) {
  if (opts.ref === "HEAD") {
    assertCleanZanEngineTree(opts.repoDir, run);
  }
  const sha = run("git", ["-C", opts.repoDir, "rev-parse", "--verify", `${opts.ref}^{commit}`], {
    encoding: "utf8",
  }).trim();
  if (!/^[0-9a-f]{40}$/i.test(sha)) {
    throw new Error(`Could not resolve --ref "${opts.ref}" to a 40-char commit SHA (got "${sha}")`);
  }
  return sha.toLowerCase();
}

function sleepMs(ms) {
  Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
}

function stripSentryToken(env = process.env) {
  const clean = { ...env };
  delete clean.SENTRY_AUTH_TOKEN;
  return clean;
}

function retryGcloud(args, { run = execFileSync, attempts = 6, delayMs = 4000, sleep = sleepMs, allowNotFound = false, env = process.env } = {}) {
  const cleanEnv = stripSentryToken(env);
  let lastErr;
  for (let i = 1; i <= attempts; i++) {
    try {
      return run("gcloud", args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv });
    } catch (err) {
      const msg = `${err.stdout || ""}\n${err.stderr || ""}\n${err.message || ""}`;
      if (allowNotFound && /was not found|NOT_FOUND|matched no objects/i.test(msg)) return "";
      lastErr = err;
      if (i < attempts) sleep(delayMs);
    }
  }
  throw lastErr;
}

export function cleanupGcpResources(opts, { run = execFileSync, log = console.log, sleep = sleepMs, keepDisk = false, env = process.env, zone = "" } = {}) {
  const { config, runId, outDir } = opts;
  const names = resourceNames(config, runId);
  const diskName = opts.reuseDisk || names.bootDisk;
  const preserveDisk = Boolean(keepDisk && !opts.cleanup);
  const delOpts = { run, attempts: 6, delayMs: 4000, sleep, allowNotFound: true, env: stripSentryToken(env) };
  const targetZones = zone
    ? [zone]
    : opts.cleanup
      ? resolveCandidateZones({ ...opts, reuseDisk: "" })
      : [config.zone];
  const primaryZone = targetZones[0] || config.zone;

  const routerMark = path.join(outDir, `.created-router-${names.safeId}`);
  const natMark = path.join(outDir, `.created-nat-${names.safeId}`);
  const delNat = fs.existsSync(natMark);
  const delRouter = fs.existsSync(routerMark);

  const keepReason = opts.keepDisk ? "--keep-disk" : opts.keepDiskOnFailure ? "--keep-disk-on-failure" : "--reuse-disk";
  if (preserveDisk) {
    log(`=== [CLEANUP] Destroying ${names.vm}${delNat ? ", NAT" : ""}${delRouter ? ", router" : ""}, and ${names.gcsUri} (keeping boot disk ${diskName} due to ${keepReason}) ===`);
  } else {
    log(`=== [CLEANUP] Destroying ${names.vm}, ${diskName}${delNat ? ", NAT" : ""}${delRouter ? ", router" : ""}, and ${names.gcsUri} ===`);
  }
  const zoneSteps = targetZones.flatMap((z) => [
    { args: ["compute", "instances", "delete", names.vm, `--zone=${z}`, `--project=${config.project}`, "--quiet"] },
    ...(preserveDisk ? [] : [{ args: ["compute", "disks", "delete", diskName, `--zone=${z}`, `--project=${config.project}`, "--quiet"] }]),
  ]);
  const steps = [
    ...zoneSteps,
    ...(delNat ? [{ args: ["compute", "routers", "nats", "delete", config.nat, `--router=${config.router}`, `--region=${config.region}`, `--project=${config.project}`, "--quiet"], mark: natMark }] : []),
    ...(delRouter ? [{ args: ["compute", "routers", "delete", config.router, `--region=${config.region}`, `--project=${config.project}`, "--quiet"], mark: routerMark }] : []),
    { args: ["storage", "rm", "-r", names.gcsUri] },
  ];
  const errors = [];
  for (const { args, mark } of steps) {
    try {
      retryGcloud(args, delOpts);
      if (mark) fs.rmSync(mark, { force: true });
    } catch (err) {
      errors.push(`${args.slice(0, 4).join(" ")}: ${err.message}`);
    }
  }

  const auditSections = [
    ["instances", ["compute", "instances", "list", `--project=${config.project}`, "--filter=name~^zan-", "--format=table(name,zone,status)"]],
    ["disks", ["compute", "disks", "list", `--project=${config.project}`, "--filter=name~^zan-", "--format=table(name,zone,sizeGb,status)"]],
    ["routers", ["compute", "routers", "list", `--project=${config.project}`, "--filter=name~^zan-", "--format=table(name,region,network)"]],
    ["snapshots", ["compute", "snapshots", "list", `--project=${config.project}`, "--filter=name~^zan-", "--format=table(name,status,diskSizeGb,storageBytes)"]],
  ];
  const lines = [`=== [AUDIT] Remaining Zan resources in ${config.project} ===`];
  for (const [label, args] of auditSections) {
    lines.push(`--- ${label} ---`);
    try {
      lines.push((retryGcloud(args, { run, attempts: 3, delayMs: 2000, sleep }) || "(none)").trim());
    } catch (err) {
      lines.push(`(audit error: ${err.message})`);
    }
  }
  if (preserveDisk) {
    const reuseCmd = formatReuseDiskCommand(opts, diskName);
    const cleanupCmd = opts.reuseDisk
      ? `node engine/scripts/gcp-win-release.mjs --cleanup --run-id ${names.safeId} --reuse-disk ${diskName}`
      : `node engine/scripts/gcp-win-release.mjs --cleanup --run-id ${names.safeId}`;
    const gcloudDeleteCmd = `gcloud compute disks delete ${diskName} --zone=${primaryZone} --project=${config.project} --quiet`;
    lines.push(`=== [KEPT DISK] Boot disk preserved (${keepReason}) ===`);
    lines.push(`disk: ${diskName}`);
    lines.push(`reuse: ${reuseCmd}`);
    lines.push(`cleanup: ${cleanupCmd}`);
    lines.push(`gcloud: ${gcloudDeleteCmd}`);
  }
  const auditText = `${lines.join("\n")}\n`;
  fs.mkdirSync(outDir, { recursive: true });
  const auditPath = path.join(outDir, "gcp-audit.txt");
  fs.writeFileSync(auditPath, auditText, "utf8");
  log(auditText);
  return { names, diskName, keptDisk: preserveDisk ? diskName : null, auditPath, auditText, errors };
}

function defaultComputeWinTreeSha256(extractedDir, run, env = process.env) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-tree-hash-"));
  try {
    const toolBin = path.join(tmp, "zan-release-tool");
    buildPionTool({ out: toolBin, run, env, stdio: "pipe" });
    return run(toolBin, ["tree-hash", "--platform", PLATFORM, "--dir", extractedDir], { encoding: "utf8", env }).trim();
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

export async function finalizeWinHostArtifacts(
  opts,
  {
    zipPath,
    resolvedSha,
    run = execFileSync,
    log = console.log,
    fetchImpl = fetch,
    computeTreeSha256 = null,
    buildDelta = null,
    buildRecordFn = (sha256) => recordFor(opts.repoDir, resolvedSha, PLATFORM, sha256, "receipt", opts.gnProfile || "default"),
    uploadFn = uploadEngineFiles,
    env = process.env,
    existsSync = fs.existsSync,
    statSync = fs.statSync,
  } = {},
) {
  const resolveTreeSha256 = computeTreeSha256 || ((dir) => defaultComputeWinTreeSha256(dir, run, env));
  const { sha256, size } = hashFile(zipPath);
  const stage = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-host-verify-"));
  let treeSha256 = "";
  const deltas = [];
  let deltaOut = "";
  try {
    let prevZipPath = opts.prevZip;
    if (prevZipPath && /^https?:\/\//i.test(prevZipPath)) {
      const dest = path.join(stage, path.basename(prevZipPath.split("?")[0]) || "prev.zip");
      log(`Downloading baseline ${prevZipPath} -> ${dest} ...`);
      const res = await fetchImpl(prevZipPath);
      if (!res.ok) throw new Error(`Failed to download --prev-zip (${res.status}): ${prevZipPath}`);
      fs.writeFileSync(dest, Buffer.from(await res.arrayBuffer()));
      prevZipPath = dest;
    }

    const id = { platform: PLATFORM, role: "host", profile: opts.gnProfile || "default" };
    const candInv = inventory(zipPath, id);
    const baseInv = prevZipPath ? inventory(prevZipPath, id) : candInv;
    const report = compare(candInv, baseInv);
    process.stderr.write(markdown(report));
    if (!report.passed) {
      throw new Error(`verify-host-artifacts failed: ${report.errors.join("; ")}`);
    }

    const newDir = path.join(stage, "new");
    fs.mkdirSync(newDir, { recursive: true });
    run("unzip", ["-q", zipPath, "-d", newDir], { stdio: "inherit" });

    if (prevZipPath) {
      if (!opts.prevEngineVersion) {
        throw new Error("--prev-engine-version is required when it cannot be inferred from --prev-zip");
      }
      const oldDir = path.join(stage, "old");
      fs.mkdirSync(oldDir, { recursive: true });
      run("unzip", ["-q", prevZipPath, "-d", oldDir], { stdio: "inherit" });
      const deltaName = `${PLATFORM}-from-${opts.prevEngineVersion}.zdelta`;
      deltaOut = path.join(opts.outDir, deltaName);
      const deltaUrl = `${opts.engineVersion}/deltas/${deltaName}`;
      const deltaEntry = buildDelta
        ? buildDelta({ oldDir, newDir, deltaOut, deltaUrl })
        : JSON.parse(
            run(
              process.execPath,
              [
                path.join(opts.repoDir, "engine", "scripts", "build-engine-delta.mjs"),
                "--from-dir", oldDir, "--to-dir", newDir, "--platform", PLATFORM,
                "--from-version", opts.prevEngineVersion, "--to-version", opts.engineVersion,
                "--out", deltaOut, "--url", deltaUrl,
              ],
              { encoding: "utf8" },
            ),
          );
      if (deltaEntry?.toTreeSha256 && /^[0-9a-f]{64}$/.test(deltaEntry.toTreeSha256)) {
        treeSha256 = deltaEntry.toTreeSha256;
      }
      if (shouldKeepDelta(deltaEntry, size, log)) {
        deltas.push(deltaEntry);
      } else {
        fs.rmSync(deltaOut, { force: true });
        deltaOut = "";
      }
    }

    if (!treeSha256) {
      treeSha256 = resolveTreeSha256(newDir);
    }
    if (!/^[0-9a-f]{64}$/.test(treeSha256)) {
      throw new Error(`Invalid treeSha256: ${treeSha256}`);
    }
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
  }

  const buildRecord = buildRecordFn(sha256);
  const snippet = {
    platform: PLATFORM,
    url: `${opts.engineVersion}/${path.basename(zipPath)}`,
    sha256,
    size,
    treeSha256,
    symbolsUrl: "",
    build: buildRecord,
    deltas,
  };
  fs.mkdirSync(opts.outDir, { recursive: true });
  const snippetPath = path.join(opts.outDir, `${PLATFORM}.manifest.json`);
  fs.writeFileSync(snippetPath, `${JSON.stringify(snippet, null, 2)}\n`, "utf8");

  let uploadResults = null;
  if (opts.uploadR2) {
    const files = [{ localPath: zipPath, r2Key: snippet.url }];
    for (const d of deltas) {
      if (deltaOut) files.push({ localPath: deltaOut, r2Key: d.url });
    }
    const r2BaseUrl = (env.ZAN_ENGINE_R2_BASE_URL || opts.r2BaseUrl || DEFAULT_R2_BASE_URL).trim().replace(/\/+$/, "");
    const r2Auth = resolveR2UploadAuth({ env, existsSync });
    if (!r2Auth) {
      throw new Error(
        "--upload-r2 requires CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN), or wrangler in PATH",
      );
    }
    if (r2Auth.method === "api") {
      uploadResults = await uploadFn(
        {
          files,
          dryRun: false,
          allowOverwrite: false,
          accountId: r2Auth.accountId,
          apiToken: r2Auth.apiToken,
          bucket: r2Auth.bucket,
          r2BaseUrl,
        },
        { fetchImpl, log },
      );
    } else {
      uploadResults = await uploadEngineFilesWithWrangler(
        {
          files,
          wranglerBin: r2Auth.wranglerBin,
          allowOverwrite: false,
          bucket: r2Auth.bucket,
          r2BaseUrl,
        },
        { run, fetchImpl, log, env, statSync, verify: true, stdio: "inherit" },
      );
    }
  }

  log(JSON.stringify(snippet, null, 2));
  return { zipPath, snippetPath, snippet, uploadResults };
}

export async function runWinRelease(
  opts,
  {
    run = execFileSync,
    log = console.log,
    sleep = sleepMs,
    fetchImpl = fetch,
    env = process.env,
    homeDir = os.homedir(),
    existsSync = fs.existsSync,
    statSync = fs.statSync,
    isExecutable = undefined,
  } = {},
) {
  const startMs = Date.now();
  const cleanEnv = stripSentryToken(env);
  if (opts.cleanup) {
    const res = cleanupGcpResources(opts, { run, log, sleep, env: cleanEnv });
    if (res.errors.length > 0) throw new Error(`GCP cleanup failed: ${res.errors.join("; ")}`);
    return res;
  }

  if (opts.config.chromiumVersion !== opts.chromiumVersion || opts.config.chromiumCommit.toLowerCase() !== opts.expectedChromiumCommit) {
    throw new Error(
      `Warm snapshot config mismatch: config=${opts.config.chromiumVersion}@${opts.config.chromiumCommit} vs repo=${opts.chromiumVersion}@${opts.expectedChromiumCommit}`,
    );
  }

  const releaseSnap = String(opts.config.releaseSnapshot || "").trim();
  const snapshotName =
    opts.gnProfile === "release"
      ? releaseSnap || (opts.coldFromDefaultSnapshot ? opts.config.snapshot : "")
      : opts.config.snapshot;
  if (opts.gnProfile === "release" && !opts.reuseDisk && !snapshotName) {
    throw new Error(
      `--gn-profile release requires a dedicated release warm snapshot (set "releaseSnapshot" in win-release.json or pass --cold-from-default-snapshot): release 档需要先烘 release 暖快照`,
    );
  }
  const machineTypes = opts.machineTypes?.length ? opts.machineTypes : opts.config.machineTypes;
  const zones = resolveCandidateZones(opts);

  const resolvedSha = resolveBuildCommit(opts, run);
  const surface = readPatchSurface(opts.repoDir);
  const names = resourceNames(opts.config, opts.runId);
  const diskName = opts.reuseDisk || names.bootDisk;
  const sentryOrg = (env.SENTRY_ORG || "").trim();
  const sentryProject = (env.SENTRY_PROJECT || "").trim();
  const sentryAuthToken = (env.SENTRY_AUTH_TOKEN || "").trim();
  const startupScript = renderVmStartupScript({
    gcsBucket: opts.config.gcsBucket,
    gcsPrefix: opts.config.gcsPrefix,
    chromiumVersion: opts.chromiumVersion,
    expectedChromiumCommit: opts.expectedChromiumCommit,
    zanOwnedDirs: surface.zanOwnedDirs,
    upstreamDirAdditions: surface.upstreamDirAdditions,
    gnProfile: opts.gnProfile,
    uploadSymbols: opts.uploadSymbols,
  });
  validateBashSyntax(startupScript, run);

  const zipName = `zan-engine-${opts.engineVersion}-${PLATFORM}.zip`;
  const zipFinal = path.join(opts.outDir, zipName);
  const plan = {
    platform: PLATFORM,
    project: opts.config.project,
    zone: zones[0],
    zones,
    snapshot: snapshotName || null,
    machineTypes,
    coldFromDefaultSnapshot: Boolean(opts.coldFromDefaultSnapshot),
    saveSnapshot: opts.saveSnapshot || null,
    noSpot: Boolean(opts.noSpot),
    engineVersion: opts.engineVersion,
    chromiumVersion: opts.chromiumVersion,
    expectedChromiumCommit: opts.expectedChromiumCommit,
    gnProfile: opts.gnProfile,
    resolvedSha,
    runId: names.safeId,
    vm: names.vm,
    bootDisk: diskName,
    reuseDisk: opts.reuseDisk || null,
    keepDiskOnFailure: opts.keepDiskOnFailure,
    gcsUri: names.gcsUri,
    outDir: opts.outDir,
    zipPath: zipFinal,
    prevZip: opts.prevZip || null,
    prevEngineVersion: opts.prevEngineVersion || null,
    deadlineMinutes: opts.deadlineMinutes,
    uploadR2: opts.uploadR2,
    uploadSymbols: opts.uploadSymbols,
    zanOwnedDirs: surface.zanOwnedDirs,
    upstreamDirAdditions: surface.upstreamDirAdditions,
    startupScriptSyntaxOk: true,
  };

  if (opts.dryRun) {
    log(JSON.stringify({ dryRun: true, plan }, null, 2));
    return { dryRun: true, plan, startupScript };
  }

  if (opts.uploadR2) {
    const r2Auth = resolveR2UploadAuth({ env, existsSync });
    if (!r2Auth) {
      throw new Error(
        "--upload-r2 requires CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN), or wrangler in PATH",
      );
    }
  }
  if (opts.uploadSymbols) {
    const missing = [
      ["SENTRY_AUTH_TOKEN", sentryAuthToken],
      ["SENTRY_ORG", sentryOrg],
      ["SENTRY_PROJECT", sentryProject],
    ]
      .filter(([, v]) => !v)
      .map(([k]) => k);
    if (missing.length > 0) {
      throw new Error(`--upload-symbols requires ${missing.join(", ")} in the environment`);
    }
  }

  const pionToolchain = requirePionc({
    repoDir: opts.repoDir,
    env: cleanEnv,
    homeDir,
    ...(isExecutable ? { isExecutable } : {}),
  });
  const toolEnv = { ...cleanEnv, PIONC: pionToolchain.pionc, ...pionToolchain.envOverrides };

  if (opts.saveSnapshot) {
    let snapshotExists = false;
    try {
      run(
        "gcloud",
        ["compute", "snapshots", "describe", opts.saveSnapshot, `--project=${opts.config.project}`, "--format=value(name)"],
        { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv },
      );
      snapshotExists = true;
    } catch (err) {
      const msg = `${err.stdout || ""}\n${err.stderr || ""}\n${err.message || ""}`;
      if (!/was not found|NOT_FOUND/i.test(msg)) {
        throw new Error(`Failed to check existing snapshot ${opts.saveSnapshot}: ${err.message}`);
      }
    }
    if (snapshotExists) {
      throw new Error(`Snapshot "${opts.saveSnapshot}" already exists in project ${opts.config.project}; choose a new name`);
    }
  }

  fs.mkdirSync(opts.outDir, { recursive: true });
  const stage = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-win-release-"));
  const tarPath = path.join(stage, `zan-${names.safeId}.tar.gz`);
  const scriptPath = path.join(stage, `vm-${names.safeId}.sh`);
  fs.writeFileSync(scriptPath, startupScript, "utf8");

  const { config } = opts;
  let primaryErr = null;
  let diskReadyOnGcp = Boolean(opts.reuseDisk);
  let keepDiskForSnapshotFailure = false;
  let activeZone = zones[0];
  try {
    run("git", ["-C", opts.repoDir, "archive", "--format=tar.gz", "-o", tarPath, resolvedSha, "--", "engine", "engine-manifest.json"], { env: cleanEnv });
    const { sha256: zanTarSha, size: zanTarSize } = hashFile(tarPath);
    log(`Archive ${resolvedSha.slice(0, 12)} (${zanTarSize} bytes, sha256=${zanTarSha})`);
    retryGcloud(["storage", "cp", tarPath, `${names.gcsUri}/zan.tar.gz`], { run, sleep, env: cleanEnv });

    // Ensure temporary Cloud Router + NAT on the build VPC; mark only resources created by this run.
    try {
      run("gcloud", ["compute", "routers", "describe", config.router, `--region=${config.region}`, `--project=${config.project}`], { stdio: "ignore", env: cleanEnv });
    } catch {
      retryGcloud(
        ["compute", "routers", "create", config.router, `--network=${config.vpc}`, `--region=${config.region}`, `--project=${config.project}`, "--quiet"],
        { run, sleep, env: cleanEnv },
      );
      fs.writeFileSync(path.join(opts.outDir, `.created-router-${names.safeId}`), "", "utf8");
    }
    try {
      run("gcloud", ["compute", "routers", "nats", "describe", config.nat, `--router=${config.router}`, `--region=${config.region}`, `--project=${config.project}`], { stdio: "ignore", env: cleanEnv });
    } catch {
      retryGcloud(
        ["compute", "routers", "nats", "create", config.nat, `--router=${config.router}`, `--region=${config.region}`, "--auto-allocate-nat-external-ips", "--nat-all-subnet-ip-ranges", `--project=${config.project}`, "--quiet"],
        { run, sleep, env: cleanEnv },
      );
      fs.writeFileSync(path.join(opts.outDir, `.created-nat-${names.safeId}`), "", "utf8");
    }

    // Prepare boot disk and boot VM across candidate zones & machine types (Spot by default; Standard with --no-spot).
    // GCE supports --max-run-duration + --instance-termination-action=DELETE on both Standard and Spot VMs.
    let candidateZones = zones;
    if (opts.reuseDisk) {
      const probeZones = resolveCandidateZones({ ...opts, reuseDisk: "" });
      const foundZones = [];
      for (const z of probeZones) {
        try {
          run(
            "gcloud",
            ["compute", "disks", "describe", diskName, `--zone=${z}`, `--project=${config.project}`, "--format=value(status)"],
            { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv },
          );
          foundZones.push(z);
        } catch (err) {
          const msg = `${err.stdout || ""}\n${err.stderr || ""}\n${err.message || ""}`;
          if (/was not found|NOT_FOUND/i.test(msg)) continue;
          throw err;
        }
      }
      if (foundZones.length === 0) {
        throw new Error(`Reused boot disk ${diskName} not found in any candidate zone (${probeZones.join(", ")})`);
      }
      if (foundZones.length > 1) {
        throw new Error(
          `Reused boot disk ${diskName} found in multiple candidate zones (${foundZones.join(", ")}); pass --zones <zone> to disambiguate`,
        );
      }
      candidateZones = foundZones;
      activeZone = foundZones[0];
    }

    let created = false;
    const createErrors = [];
    for (let zi = 0; zi < candidateZones.length; zi++) {
      activeZone = candidateZones[zi];
      if (opts.reuseDisk) {
        log(`Reusing existing boot disk ${diskName} in ${activeZone} (skipping snapshot create)`);
      } else {
        retryGcloud(
          ["compute", "disks", "create", diskName, `--project=${config.project}`, `--zone=${activeZone}`, `--source-snapshot=projects/${config.project}/global/snapshots/${snapshotName}`, `--type=${config.diskType}`, `--size=${config.diskSizeGb}GB`, "--labels=zan-ci=true,zan-purpose=win-host-release", "--quiet"],
          { run, sleep, env: cleanEnv },
        );
        diskReadyOnGcp = true;
      }
      for (let i = 0; i < 120; i++) {
        const st = run(
          "gcloud",
          ["compute", "disks", "describe", diskName, `--zone=${activeZone}`, `--project=${config.project}`, "--format=value(status)"],
          { encoding: "utf8", env: cleanEnv },
        ).trim();
        if (st === "READY") break;
        if (i === 119) throw new Error(`Disk ${diskName} in ${activeZone} did not reach READY (status=${st})`);
        sleep(5000);
      }

      let zoneHasRetryable = false;
      for (const mtype of machineTypes) {
        let lastErrSummary = "";
        let mtypeRetryable = false;
        for (let attempt = 1; attempt <= 5; attempt++) {
          try {
            run(
              "gcloud",
              [
                "compute",
                "instances",
                "create",
                names.vm,
                `--project=${config.project}`,
                `--zone=${activeZone}`,
                `--machine-type=${mtype}`,
                ...(opts.noSpot ? [] : ["--provisioning-model=SPOT"]),
                "--instance-termination-action=DELETE",
                `--max-run-duration=${(opts.deadlineMinutes + 5) * 60}s`,
                `--network-interface=subnet=${config.subnet},no-address`,
                `--service-account=${config.workerServiceAccount}`,
                "--scopes=https://www.googleapis.com/auth/devstorage.read_write",
                `--disk=name=${diskName},boot=yes,auto-delete=no`,
                `--metadata=zan-run-id=${names.safeId},zan-tar-sha=${zanTarSha},serial-port-logging-enable=true`,
                `--metadata-from-file=startup-script=${scriptPath}`,
                "--labels=zan-ci=true,zan-purpose=win-host-release",
                "--quiet",
              ],
              { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv },
            );
            log(`VM created: ${names.vm} (${activeZone}, ${mtype}, ${opts.noSpot ? "STANDARD" : "SPOT"})`);
            created = true;
            break;
          } catch (err) {
            const outputMsg = `${err.stderr || ""}\n${err.stdout || ""}`.trim() || String(err.message || "");
            lastErrSummary = summarizeGcloudError(err);
            if (TRANSIENT_RE.test(outputMsg)) {
              mtypeRetryable = true;
              sleep(5000);
              continue;
            }
            if (isRetryableCreateError(outputMsg)) {
              mtypeRetryable = true;
            }
            break;
          }
        }
        if (created) break;
        if (mtypeRetryable) zoneHasRetryable = true;
        const entry = `${activeZone}/${mtype}: ${lastErrSummary || "failed"}`;
        createErrors.push(entry);
        log(`VM create ${mtypeRetryable ? "exhausted" : "failed"} (${activeZone}, ${mtype}, ${opts.noSpot ? "STANDARD" : "SPOT"}): ${lastErrSummary || "failed"}`);
      }
      if (created) break;
      if (!zoneHasRetryable) {
        const modelLabel = opts.noSpot ? "Standard" : "Spot";
        throw new Error(`Failed to create ${modelLabel} VM ${names.vm} in ${activeZone} (non-retryable): ${createErrors.join(" | ")}`);
      }
      if (!opts.reuseDisk && zi + 1 < candidateZones.length) {
        log(`Zone ${activeZone} exhausted for ${names.vm}; deleting boot disk ${diskName} in ${activeZone} before trying ${candidateZones[zi + 1]}`);
        retryGcloud(
          ["compute", "disks", "delete", diskName, `--zone=${activeZone}`, `--project=${config.project}`, "--quiet"],
          { run, attempts: 6, delayMs: 4000, sleep, allowNotFound: true, env: cleanEnv },
        );
        diskReadyOnGcp = false;
      }
    }
    if (!created) {
      const modelLabel = opts.noSpot ? "Standard" : "Spot";
      const detail = createErrors.length > 0 ? `: ${createErrors.join(" | ")}` : "";
      throw new Error(`Failed to create ${modelLabel} VM ${names.vm} in ${candidateZones.join(",")}${detail}`);
    }

    // Poll GCS for RESULT.json.
    const deadlineMs = startMs + (opts.deadlineMinutes || config.maxRunMinutes || 40) * 60 * 1000;
    const resultLocal = path.join(opts.outDir, `RESULT-${names.safeId}.json`);
    const logLocal = path.join(opts.outDir, `build-${names.safeId}.log`);
    let lastStatus = "";
    let result = null;
    while (Date.now() < deadlineMs) {
      sleep(20000);
      try {
        run("gcloud", ["storage", "ls", `${names.gcsUri}/RESULT.json`], { stdio: "ignore", env: cleanEnv });
        retryGcloud(["storage", "cp", `${names.gcsUri}/RESULT.json`, resultLocal], { run, sleep, env: cleanEnv });
        try {
          retryGcloud(["storage", "cp", `${names.gcsUri}/build.log`, logLocal], { run, sleep, attempts: 3, env: cleanEnv });
        } catch {}
        result = JSON.parse(fs.readFileSync(resultLocal, "utf8"));
        break;
      } catch {}

      try {
        const st = run("gcloud", ["storage", "cat", `${names.gcsUri}/status.json`], { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"], env: cleanEnv }).trim();
        if (st && st !== lastStatus) {
          log(`STATUS: ${st}`);
          lastStatus = st;
        }
      } catch {}

      let vmState = "";
      try {
        vmState = run(
          "gcloud",
          ["compute", "instances", "describe", names.vm, `--zone=${activeZone}`, `--project=${config.project}`, "--format=value(status)"],
          { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv },
        ).trim();
      } catch (err) {
        const msg = `${err.stdout || ""}\n${err.stderr || ""}\n${err.message || ""}`;
        if (/was not found|NOT_FOUND/i.test(msg)) vmState = "DELETED";
      }
      if (vmState === "TERMINATED" || vmState === "STOPPED" || vmState === "DELETED") {
        sleep(15000);
        try {
          retryGcloud(["storage", "cp", `${names.gcsUri}/build.log`, logLocal], { run, sleep, attempts: 2, env: cleanEnv });
        } catch {}
        try {
          retryGcloud(["storage", "cp", `${names.gcsUri}/RESULT.json`, resultLocal], { run, sleep, attempts: 2, env: cleanEnv });
          result = JSON.parse(fs.readFileSync(resultLocal, "utf8"));
        } catch {}
        if (!result && vmState === "DELETED") {
          throw new Error("GCP Windows host VM disappeared without RESULT.json: vmState=DELETED (preempted/deleted)");
        }
        break;
      }
    }

    if (!result || result.ok !== true || result.runId !== names.safeId) {
      throw new Error(`GCP Windows host build failed: ${JSON.stringify(result)}`);
    }

    retryGcloud(["storage", "cp", `${names.gcsUri}/host.zip`, zipFinal], { run, sleep, env: cleanEnv });
    const { sha256, size } = hashFile(zipFinal);
    if (sha256 !== result.hostSha256 || size !== result.hostBytes) {
      throw new Error(`Downloaded host.zip mismatch: got sha=${sha256} bytes=${size}, expected sha=${result.hostSha256} bytes=${result.hostBytes}`);
    }

    let savedSnapshot = null;
    if (opts.saveSnapshot) {
      try {
        retryGcloud(
          ["compute", "instances", "delete", names.vm, `--zone=${activeZone}`, `--project=${config.project}`, "--quiet"],
          { run, sleep, allowNotFound: true, env: cleanEnv },
        );
        retryGcloud(
          [
            "compute",
            "snapshots",
            "create",
            opts.saveSnapshot,
            `--source-disk=${diskName}`,
            `--source-disk-zone=${activeZone}`,
            `--project=${config.project}`,
            "--labels=zan-ci=true,zan-purpose=win-release-warm",
            "--quiet",
          ],
          { run, sleep, env: cleanEnv },
        );
        for (let i = 0; i < 180; i++) {
          const st = run(
            "gcloud",
            ["compute", "snapshots", "describe", opts.saveSnapshot, `--project=${config.project}`, "--format=value(status)"],
            { encoding: "utf8", env: cleanEnv },
          ).trim();
          if (st === "READY") break;
          if (st === "FAILED") throw new Error(`Snapshot ${opts.saveSnapshot} entered FAILED state`);
          if (i === 179) throw new Error(`Snapshot ${opts.saveSnapshot} did not reach READY (status=${st})`);
          sleep(5000);
        }
        savedSnapshot = opts.saveSnapshot;
        log(`Saved release warm snapshot: ${savedSnapshot}`);
      } catch (err) {
        keepDiskForSnapshotFailure = true;
        const snapCmd = `gcloud compute snapshots create ${opts.saveSnapshot} --source-disk=${diskName} --source-disk-zone=${activeZone} --project=${config.project} --labels=zan-ci=true,zan-purpose=win-release-warm --quiet`;
        const delCmd = `gcloud compute disks delete ${diskName} --zone=${activeZone} --project=${config.project} --quiet`;
        log(
          `WARNING: failed to save snapshot ${opts.saveSnapshot} (non-fatal; host.zip verified, preserving boot disk ${diskName}): ${err.message}\n` +
            `  retry snapshot: ${snapCmd}\n` +
            `  delete disk after: ${delCmd}`,
        );
      }
    }

    let symbolsUploaded = false;
    if (opts.uploadSymbols) {
      const redact = (text) => (sentryAuthToken ? String(text || "").split(sentryAuthToken).join("***") : String(text || ""));
      const symbolsStage = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-symbols-"));
      try {
        fs.chmodSync(symbolsStage, 0o700);
        const symTar = path.join(symbolsStage, "host-symbols.tar.gz");
        let hasSymbolsArchive = false;
        try {
          run("gcloud", ["storage", "ls", `${names.gcsUri}/host-symbols.tar.gz`], { stdio: "ignore", env: cleanEnv });
          hasSymbolsArchive = true;
        } catch {}
        if (!hasSymbolsArchive) {
          log("WARNING: no host-symbols.tar.gz produced on VM (expected --gn-profile release); skipping local Sentry symbol upload");
        } else {
          retryGcloud(["storage", "cp", `${names.gcsUri}/host-symbols.tar.gz`, symTar], { run, sleep, env: cleanEnv });
          const extractDir = path.join(symbolsStage, "pdb");
          fs.mkdirSync(extractDir, { recursive: true, mode: 0o700 });
          run("tar", ["-xzf", symTar, "-C", extractDir], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], env: cleanEnv });
          const pdbs = fs
            .readdirSync(extractDir)
            .filter((n) => n.endsWith(".pdb"))
            .sort()
            .map((n) => path.join(extractDir, n));
          if (pdbs.length === 0) {
            log("WARNING: host-symbols.tar.gz contained no .pdb files; skipping local Sentry symbol upload");
          } else {
            log(`Uploading ${pdbs.length} Windows PDB symbol file(s) locally to Sentry (${sentryOrg}/${sentryProject})...`);
            const out = run("sentry-cli", ["debug-files", "upload", ...pdbs], {
              encoding: "utf8",
              stdio: ["ignore", "pipe", "pipe"],
              env: {
                ...cleanEnv,
                SENTRY_AUTH_TOKEN: sentryAuthToken,
                SENTRY_ORG: sentryOrg,
                SENTRY_PROJECT: sentryProject,
              },
            });
            if (out && String(out).trim()) log(redact(String(out).trim()));
            symbolsUploaded = true;
          }
        }
      } catch (err) {
        const detail = `${err?.message || err}\n${err?.stdout || ""}\n${err?.stderr || ""}`.trim();
        log(`WARNING: optional Windows symbol upload failed (non-fatal; host zip still published): ${redact(detail)}`);
      } finally {
        fs.rmSync(symbolsStage, { recursive: true, force: true });
      }
    }

    const finalized = await finalizeWinHostArtifacts(opts, {
      zipPath: zipFinal,
      resolvedSha,
      run,
      log,
      fetchImpl,
      env: toolEnv,
      existsSync,
      statSync,
    });
    return { ...finalized, symbolsUploaded, savedSnapshot };
  } catch (err) {
    primaryErr = err;
    throw err;
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
    const keepDisk = Boolean(
      keepDiskForSnapshotFailure || (diskReadyOnGcp && opts.keepDisk) || (primaryErr && diskReadyOnGcp && (opts.keepDiskOnFailure || opts.reuseDisk)),
    );
    const cleanupRes = cleanupGcpResources(opts, { run, log, sleep, keepDisk, env: cleanEnv, zone: activeZone });
    if (cleanupRes.errors.length > 0) {
      const msg = `GCP cleanup failed: ${cleanupRes.errors.join("; ")}`;
      if (primaryErr) log(`ERROR: ${msg}`);
      else throw new Error(msg);
    }
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const opts = parseReleaseArgs(process.argv.slice(2));
    await runWinRelease(opts);
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
