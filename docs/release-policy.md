# Zan Release Policy

Repository-level release policy for `AFK-surf/zan`, enforced by `scripts/release/release-cut.mjs` and `.github/workflows/release.yml` (see `docs/decisions.md` ADR-005, ADR-009).

## 1. Decoupled Parallel Release Model

- **UI-only**: Both `darwin-arm64` and `win32-x64` have `0` `ENGINE_INPUTS` drift relative to `engine-manifest.json`. Skip `cut-hosts`. Prepare the version and changelogs, then follow the same signed dry-run and publish gates.
- **Full-Host**: At least one platform has `ENGINE_INPUTS` drift. Cut hosts via `release-cut.mjs cut-hosts`, then prepare the release PR via `release-cut.mjs prepare --update-manifest`.
- **Blocked**: Invalid or unrecorded build provenance in `engine-manifest.json` blocks both channels until fixed.

## 2. `ZAN_ENGINE_FREEZE` & Open PR Triage

- Set `ZAN_ENGINE_FREEZE="Cutting Zan <ver> hosts"` during host cuts. `ui/scripts/check-pr-budget.sh` blocks non-`push` PRs touching `ENGINE_INPUTS` while allowing UI, docs, and release-prep PRs to flow in parallel.
- In-flight `cut-hosts` and `prepare --dispatch-dry-run` serialize via an independent atomic repo variable `ZAN_RELEASE_CUT_LOCK` (create-if-absent `POST`, 409 fail-closed, deleted on exit), keeping `ZAN_ENGINE_FREEZE` persistent across retries without concurrent overlap.
- `release-cut.mjs plan` paginates all open PRs (fail-closed on truncation) into `blocks_freeze`, `release_critical`, and `parallel_safe`.
- `prepare --dispatch-dry-run` verifies remote `main`'s `engine-manifest.json` matches `--version` and that no `release.yml` run is active before clearing the matching `Cutting Zan <ver> hosts` freeze. A different freeze is preserved.

## 3. Parallel Host Cuts, Platform Decoupling & Zero-Leak GCP

1. **Parallel `--platform all` (default)**: When both `darwin-arm64` and `win32-x64` have drift and human `gcloud auth login` is already active, `cut-hosts --version X.Y.Z` runs the macOS build/staging phase (`build-mac-host.mjs --expect-commit <HEAD>` under `zan-chromium-lock`, deferring R2 upload/backfill and manifest promotion) and the Windows GCP phase (`gcp-win-release.mjs --ref <HEAD>` + `HEAD 200` + GCP zero-resource audit + atomic promote) concurrently via `Promise.allSettled`. Only after both macOS and Windows succeed does `cut-hosts` execute the macOS R2 upload/backfill, `HEAD 200` verification, and atomic manifest promotion. If Windows fails, macOS writes `0` R2 objects and leaves its local staged manifest on disk so the same version can be retried cleanly; if macOS fails after Windows succeeds, Windows's verified manifest is preserved on disk. When Windows executes a fresh build, `gcp-win-release.mjs` cleans up its VM/disk on exit and `release-cut.mjs` runs a post-build `0 instances / 0 disks / 0 routers` audit (or `--cleanup` + audit on Win failure) before reporting both sides' statuses.
2. **Zero-wait decoupled `--platform darwin-arm64` / `win32-x64`**: While waiting for a human to complete `gcloud auth login`, start macOS immediately with `cut-hosts --version X.Y.Z --platform darwin-arm64` (skips `gcloud` auth completely; cleanly skips if Mac has 0 drift). Once `gcloud auth login` succeeds, run `cut-hosts --version X.Y.Z --platform win32-x64` — this verifies the promoted `<outDir>/<ver>-darwin-arm64.manifest.json` objects via `HEAD 200` + `content-length` + full `GET` SHA-256 (or verifies `status=current` + `HEAD 200` when Mac has 0 drift) and fails closed before touching GCP if Mac still has unbuilt drift or corrupted objects.
3. **Two-host builder mode**: When `cut-hosts` runs on a build host without `gh` CLI (e.g. `sf-00`), handle PR triage, `ZAN_ENGINE_FREEZE`, and `ZAN_RELEASE_CUT_LOCK` from the control host and invoke `cut-hosts --external-github-coordination --skip-freeze --allow-open-engine-prs "<reason>"` (both companion flags are required; missing either fails closed).
4. **Retry safety**: Build outputs are staged under `<outDir>/.staging/` and promoted atomically only after upload (`upload-engine-r2.mjs` via CF API Token, or `wrangler r2 object put --remote` fallback when `wrangler` is in `PATH` and every object is `< 300 MiB`) + `HEAD 200` + `content-length`. Retries reuse already-promoted platform snippets after `HEAD 200` + `GET` SHA-256 verification without creating new GCP instances or re-uploading immutable R2 keys; staged Windows recovery also enforces the `0 instances / 0 disks / 0 routers` audit before promotion and on recovery failure.
5. **Win GCP hygiene**: Single human `gcloud auth login` only (rejects IAM/WIF, credential override env vars, and impersonation). Fresh builds run full-phase `try/catch` cleanup (`--cleanup --run-id <id>`) + `0 instances / 0 disks / 0 routers` audit; reused promoted Win manifests create no GCP instances; staged recovery failures also run the zero-resource audit.
6. **Local 2-version warm baselines**: Keep the latest 2 archives per platform in `~/.cache/zan-release-baselines` for automatic `.zdelta` generation.
7. **Staggered single-platform host release (`prepare --defer-host <platform>`)**: When one platform's new host is ready to ship while the other remains on its previous verified host, pass `prepare --version X.Y.Z --update-manifest --defer-host <platform>`. This keeps the deferred platform's existing `artifacts[<platform>]` record intact (still enforcing `checkRecord` and `checkRebinding`), requires at least one other platform to have a new snippet and no snippet for the deferred platform, skips only the deferred platform's `engineDrift` failure, and requires `CHANGELOG.md` to list the deferred platform's unbuilt commits via `node scripts/release/check-changelog-drift.mjs --emit-post-cut`. Known limitation: the deferred platform's packaged `engineVersion` metadata label reflects the release's top-level `engineVersion`; actual host build provenance is authoritative in `engine-manifest.json`'s `artifacts[platform].build.zanCommit`.

## 4. One-Run Two-Use & Human Publish Gate

1. **Signed dry-run**: `prepare --dispatch-dry-run` refuses to auto-cancel active `release.yml` runs (prevents aborting an in-flight publish) and dispatches `publish_release=false` + `require_win_signing=true`.
   A signed dry run, a release and a tag build must package where crashes are uploaded (secret `ZAN_SENTRY_MINIDUMP_URL`; without it the browser keeps crash dumps on the machine and sends none) and the Google API key the engine reads at startup: both packagers fail without either, or when secret `ZAN_GOOGLE_API_KEY` is not `AIza` and 35 more of `A-Z a-z 0-9 _ -` (the engine's own rule: it ignores any other value), and check the `zan-version.json` they wrote (lengths only in the log).
   The packaged crash upload URL must be https and not the local machine (the `http://127.0.0.1` / `http://localhost` form is for tests only); an address at Sentry itself must be `/api/<project>/minidump/` with a `sentry_key`.
   A release uploads the build's debug symbols to Sentry before it writes the tag, the GitHub Release or anything on R2, and goes on only when Sentry reports every macOS debug file the artifact holds as assembled (`scripts/release/upload-symbols.mjs`; symbols Sentry already has count, so a second dispatch passes). Missing `SENTRY_AUTH_TOKEN` / `SENTRY_ORG` / `SENTRY_PROJECT`, a missing or empty macOS symbol artifact, or a file Sentry rejects fails the run with nothing of the release written, and the same run can be dispatched again. A run started by pushing a tag is the exception: its tag exists before the run does, so after a failure fix the cause and re-run that run rather than dispatching. Zan's own Windows binaries have no symbols yet; that artifact's absence is a warning.
   The macOS packager, given a symbol directory (every release candidate), fails unless each Mach-O binary Zan builds itself has a dSYM of the same UUID with a non-empty line table in it (`scripts/release/mac-symbols.mjs`), so a dry run cannot pass with symbols of another build. Not covered there, each listed with its reason in that file: the Chromium host's binaries (their dSYMs are made and kept by the host build) and the two Pion programs (built without debug info).
2. **Read-only verify**: `publish --run-id <ID>` verifies exact workflow path, `main`, `run_attempt` artifacts with `sha256` digests, macOS notarization steps, Windows Authenticode verification, skipped `Tag & Publish R2 Incremental Feed`, and that tag `v<ver>` does not already exist. macOS signed dry-run acceptance must also verify the full `Helpers/` least-privilege entitlements snapshot (covering all `.app` helpers and standalone helper executables).
3. **Explicit publish**: Re-run with `--confirm-publish` after owner approval (`dispatched: true, published: false` until workflow succeeds). Optional `--revoke-gcloud` revokes only the active human account.
4. **Website**: No manual step. The publish run dispatches `pages.yml`, which deploys once `/r/latest.json` names `CHANGELOG.md`'s latest release and writes the page's download links from it.

```bash
node scripts/release/release-cut.mjs plan
node scripts/release/release-cut.mjs cut-hosts --version X.Y.Z
# Alternatively, use the two platform commands below in place of the joint cut.
# Start macOS while waiting for human gcloud auth login.
node scripts/release/release-cut.mjs cut-hosts --version X.Y.Z --platform darwin-arm64
node scripts/release/release-cut.mjs cut-hosts --version X.Y.Z --platform win32-x64
node scripts/release/release-cut.mjs prepare --version X.Y.Z --update-manifest
# Merge the release PR with the version and changelogs before dispatch.
node scripts/release/release-cut.mjs prepare --version X.Y.Z --dispatch-dry-run
node scripts/release/release-cut.mjs publish --run-id <RUN_ID>
# Only after owner approval of the signed dry run
node scripts/release/release-cut.mjs publish --run-id <RUN_ID> --confirm-publish --revoke-gcloud
```
