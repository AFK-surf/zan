# Zan Release Policy

Repository-level release policy for `AFK-surf/zan`, enforced by `scripts/release/release-cut.mjs` and `.github/workflows/release.yml` (see `docs/decisions.md` ADR-005, ADR-009).

## 1. Decoupled Parallel Release Model

- **UI-only**: Both `darwin-arm64` and `win32-x64` have `0` `ENGINE_INPUTS` drift relative to `engine-manifest.json`. Bump `appVersion` + changelogs and run `release.yml` directly (~20–28 min).
- **Full-Host**: At least one platform has `ENGINE_INPUTS` drift. Cut hosts via `release-cut.mjs cut-hosts`, then prepare the release PR via `release-cut.mjs prepare --update-manifest`.
- **Blocked**: Invalid or unrecorded build provenance in `engine-manifest.json` blocks both channels until fixed.

## 2. `ZAN_ENGINE_FREEZE` & Open PR Triage

- Set `ZAN_ENGINE_FREEZE="Cutting Zan <ver> hosts"` during host cuts. `ui/scripts/check-pr-budget.sh` blocks non-`push` PRs touching `ENGINE_INPUTS` while allowing UI, docs, and release-prep PRs to flow in parallel.
- In-flight `cut-hosts` and `prepare --dispatch-dry-run` serialize via an independent atomic repo variable `ZAN_RELEASE_CUT_LOCK` (create-if-absent `POST`, 409 fail-closed, deleted on exit), keeping `ZAN_ENGINE_FREEZE` persistent across retries without concurrent overlap.
- `release-cut.mjs plan` paginates all open PRs (fail-closed on truncation) into `blocks_freeze`, `release_critical`, and `parallel_safe`.
- `prepare --dispatch-dry-run` verifies remote `main`'s `engine-manifest.json` matches `--version` and that no `release.yml` run is active before lifting `ZAN_ENGINE_FREEZE`.

## 3. Mac-First, Then Win & Zero-Leak GCP

1. **Mac first**: Build (`build-mac-host.mjs` under `zan-chromium-lock`), upload (`upload-engine-r2.mjs` via CF API Token, or `wrangler r2 object put --remote` fallback when `wrangler` is in `PATH` and every object is `< 300 MiB`), and verify `HEAD 200` + `content-length` on `https://engine.zan.bz` before promoting `<outDir>/<ver>-darwin-arm64.manifest.json`. Even on Windows-only drift, the current macOS host must verify `status=current` + `HEAD 200` first.
2. **Two-host builder mode**: When `cut-hosts` runs on a build host without `gh` CLI (e.g. `sf-00`), handle PR triage, `ZAN_ENGINE_FREEZE`, and `ZAN_RELEASE_CUT_LOCK` from the control host and invoke `cut-hosts --external-github-coordination --skip-freeze --allow-open-engine-prs "<reason>"` (both companion flags are required; missing either fails closed).
3. **Retry safety**: Build outputs are staged under `<outDir>/.staging/` and promoted atomically only after upload + `HEAD 200`. Retries reuse already-verified platform snippets without re-uploading immutable R2 keys.
4. **Win GCP hygiene**: Single human `gcloud auth login` only (rejects IAM/WIF, credential override env vars, and impersonation). Full-phase `try/catch` cleanup (`--cleanup --run-id <id>`) + `0 instances / 0 disks / 0 routers` audit.
5. **Local 2-version warm baselines**: Keep the latest 2 archives per platform in `~/.cache/zan-release-baselines` for automatic `.zdelta` generation.

## 4. One-Run Two-Use & Human Publish Gate

1. **Signed dry-run**: `prepare --dispatch-dry-run` refuses to auto-cancel active `release.yml` runs (prevents aborting an in-flight publish) and dispatches `publish_release=false` + `require_win_signing=true`.
2. **Read-only verify**: `publish --run-id <ID>` verifies exact workflow path, `main`, `run_attempt` artifacts with `sha256` digests, macOS notarization steps, Windows Authenticode verification, skipped `Tag & Publish R2 Incremental Feed`, and that tag `v<ver>` does not already exist.
3. **Explicit publish**: Re-run with `--confirm-publish` after owner approval (`dispatched: true, published: false` until workflow succeeds). Optional `--revoke-gcloud` revokes only the active human account.
4. **Website**: After publish succeeds, update `site/public/downloads.json` and run `node scripts/site/render-downloads.mjs`.

```bash
node scripts/release/release-cut.mjs plan
node scripts/release/release-cut.mjs cut-hosts --version X.Y.Z
node scripts/release/release-cut.mjs prepare --version X.Y.Z --update-manifest
node scripts/release/release-cut.mjs prepare --version X.Y.Z --dispatch-dry-run
node scripts/release/release-cut.mjs publish --run-id <RUN_ID>
node scripts/release/release-cut.mjs publish --run-id <RUN_ID> --confirm-publish --revoke-gcloud
```
