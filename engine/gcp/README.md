# Windows engine host release (Company GCP)

`.github/workflows/engine-release-win.yml` builds the `win32-x64` Chromium engine host incrementally on a throwaway Spot
VM in the company GCP project (`afk-internal`, configured in `engine/gcp/win-release.json`). The workflow is **manual
`workflow_dispatch` only**—GCP is reserved for explicit host-update releases and is never triggered on pull requests,
merge queue groups, pushes, or schedules.

## Active stack

- **Config**: `engine/gcp/win-release.json` (project `afk-internal`, region `us-central1`, zone `us-central1-c`,
  VPC `zan-build-vpc`, bucket `gs://zan-build-afk-internal`, prefix `win-release`, active warm snapshot, and pinned
  Chromium version/commit).
- **Driver**: `engine/scripts/gcp-win-release.mjs` (tested by `engine/scripts/gcp-win-release.test.mjs`).
- **VM worker**: `engine/scripts/gcp-win-release.ps1` (Linux-cross-Win incremental build on a Spot VM).
- **Workflow**: `.github/workflows/engine-release-win.yml` (authenticates via repository variables
  `ZAN_AFK_GCP_WIF_PROVIDER` and `ZAN_AFK_GCP_CI_SA`).

## How a run works

1. The driver (`engine/scripts/gcp-win-release.mjs`) validates arguments, verifies the clean Zan engine tree and patch
   surface against `engine/gcp/win-release.json`, and stages the engine inputs to
   `gs://zan-build-afk-internal/win-release/<run-id>/`.
2. It provisions a throwaway Spot VM (`zan-win-<run-id>`) and boot disk (`zan-win-<run-id>-boot`) from the warm
   Linux-cross-Win snapshot (`win-release.json#snapshot`), trying `machineTypes` in order (`c2d-highcpu-56`,
   `c2d-highcpu-32`).
3. Inside the VM, `gcp-win-release.ps1` applies the Zan patches/overlay onto the warm Chromium tree, runs an
   incremental build, packages `zan-engine-<version>-win32-x64.zip`, and uploads outputs back to GCS.
4. Back on the runner, the driver verifies the packaged host inventory, optionally builds a gated `.zdelta` against
   `--prev-engine-version`, optionally uploads to R2 (`--upload-r2`), and emits the manifest snippet and audit report.
5. Cleanup always runs both in the driver and in the workflow's `if: always()` step (`--cleanup --run-id <id>`),
   destroying the temporary VM, boot disk, and staging objects and auditing that zero temporary instances/disks remain.

### Dry-run & manual CLI usage

```sh
# Validate plan and VM script without touching GCP or R2
node engine/scripts/gcp-win-release.mjs \
  --engine-version 0.5.9-m160.0.8195.45 \
  --ref HEAD \
  --run-id local-dryrun \
  --out-dir dist/engine-host \
  --dry-run

# Clean up temporary GCP resources for a specific run id
node engine/scripts/gcp-win-release.mjs \
  --cleanup \
  --run-id <run-id> \
  --out-dir dist/engine-host
```

## Dual-version warm snapshot retention policy

Company GCP (`afk-internal`) maintains **two warm Chromium snapshot slots** at all times:

1. **Current active release slot**: matches the Chromium version currently shipping in `engine-manifest.json`, so
   urgent hotfixes to the active release line can rebuild incrementally without re-baking from scratch.
2. **Next candidate slot**: holds the warm tree for the upcoming Chromium roll/candidate branch, so version upgrades
   can be baked and verified in parallel without evicting the active release snapshot.

When a candidate Chromium version promotes to the active release, update `engine/gcp/win-release.json` to point at its
snapshot and retire only snapshots older than the previous active slot once the new release is verified.
