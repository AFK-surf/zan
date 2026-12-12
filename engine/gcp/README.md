# Windows engine compile gate (GCP)

`.github/workflows/engine-compile-win.yml` compiles a candidate's engine sources incrementally on a throwaway GCP VM.
This is the only CI lane that compiles them: the real browser cases run the published host (`engine-drift.mjs` lists
what that host lacks).

## How a run works

1. The driver, `engine/scripts/gcp-win-incremental.mjs`, runs on a GitHub-hosted Ubuntu runner and checks whether there is anything to compile.
   - First, if the candidate's Chromium commit or `args.gn` (`gnArgsSha256`) differs from `win-warm.json`, the run is **unverified**: a new snapshot is needed, and nothing compiles. A change that only moves the pin is never skipped.
   - Then, with `--since` (the PR, merge group or push base): if nothing in the bundle changed since then, there is nothing for the gate, and it succeeds without starting a VM. The bundle is the win32-x64 engine inputs plus `engine/patches/` and `patch-manifest.mjs`.
2. It stages the win32-x64 engine inputs (`engineInputs` in `engine-build-id.mjs`) at the candidate commit, applies an acceptance case if one was asked for, and uploads the bundle, `params.json` and `gcp-win-incremental.ps1` to `gs://zan-build-code-kitchen-343607/ci/<run>/in/`. `params.json` carries the run id, the candidate commit, the bundle's sha256 and the Chromium paths to restore.
3. It signs V4 URLs for this run only, valid for `maxRunMinutes + 10`, and passes them as VM metadata:
   - GET for the three inputs;
   - PUT for one fresh output name per phase (`status-NN-<phase>.json`), `build.log` and `RESULT.json`.

   It signs with `--region` set to `gcsRegion`, which avoids a bucket metadata lookup. Every PUT is signed and sent with `x-goog-if-generation-match: 0`, so GCS refuses a second write to a name (412).
4. It creates disk `zan-ci-<run>` from the snapshot (read only) and VM `zan-ci-<run>` booting from it.
   - The VM has **no service account**, `--max-run-duration` and `--instance-termination-action=DELETE`.
   - Both carry the labels `zan-ci=true` and `zan-ci-run=<run>`.
5. On the VM, `gcp-win-incremental.ps1`:
   - checks the bundle digest;
   - restores the warm tree, checking the exit code of every git command. It refuses staged changes, restores modified files, restores or deletes every non-Zan-owned overlay path from the snapshot's base and the candidate's `upstreamDirAdditions` / `upstreamOverwrites`, and removes the Zan-owned dirs. It then requires an empty `git diff HEAD`, and that the Chromium commit and `args.gn` match the pin;
   - applies the patches twice and requires the candidate's `args.gn` to be byte-identical to the snapshot's;
   - runs `gn gen` and `gn check //chrome/browser/ui/zan:*`;
   - runs `autoninja -k 0 chrome`, which reports every failing object;
   - verifies the binaries, the native GPU marker and the pak branding.

   It writes every output once through its signed URL and never overwrites one.
6. The driver judges `RESULT.json` strictly:
   - it must carry this run's id, candidate commit and bundle digest;
   - `infra !== false` is **unverified**, whatever else it says;
   - **green** only for `ok === true` in the last phase (`verify`);
   - **red** for `ok === false` in a known phase;
   - anything else is unverified.

   Exit codes: 0 green or nothing to compile, 1 red, 2 unverified.
7. Cleanup:
   - The driver deletes the VM and disk in `finally` and on SIGTERM/SIGINT.
   - The workflow's `if: always()` step deletes them again by name, so cancellation and timeouts are covered.
   - A delete counts as done only if it succeeded, or if GCE reports that this very `zan-ci-<run>` instance or disk was not found. Any other error (credentials, permission, quota) is a failure that exits non-zero; such a run never says "deleted".
   - Older leftovers: `node engine/scripts/gcp-win-incremental.mjs --sweep --older-than-minutes 120` deletes every `zan-ci=true` instance and disk older than that (for a daily cron).

A run writes no snapshot, image, release artifact or R2 object, and the VM holds no credential.

Warm incremental builds of this tree took 90–196 s for 750-ish ninja actions on `c2d-highcpu-32`; a cold build took 97 min. Not measured yet: boot time from a disk restored from the snapshot, since such a disk loads its blocks on first read. The driver waits at most 18 min, so the 25-min job keeps time for cleanup; P1-1B measures it.

The workflow runs, without path filters, on every `pull_request`, every `push` to main, `merge_group` (`checks_requested`) and `workflow_dispatch`. A required check always starts, and it finishes in seconds when nothing in the bundle changed.

## Acceptance cases (`cases.json`)

Run one with **Actions → Engine compile (Windows, GCP) → Run workflow → case**. A case passes only when the gate turns
red in the expected phase with a matching log line. A green run fails the case as a false green.

| id | what | must fail in |
|---|---|---|
| `raw-ptr-plugin` | revert of #345: raw pointer fields | `compile` (`[chromium-rawptr]`) |
| `win-header-order` | revert of #346: `<knownfolders.h>` before `<windows.h>` | `compile` (`unknown type name 'EXTERN_C'`) |
| `missing-gn-dep` | `zan_switches.cc` includes `components/crash/core/app/crashpad.h`, not a dependency of `zan_switches` | `gn_check` |
| `undefined-symbol` | a declared, called, never defined function | `compile` (the link: `lld-link: error: undefined symbol`) |
| `missing-read-only-input` | `engine/patches/0001-startup-and-crash.patch`, which the manifest declares, is left out of the bundle | `apply` |
| `combined` | #345 and #346 together: both objects reported in one run | `compile` (both patterns) |

## Turning it on (P1-1B, needs the project owner)

These are the minimum permissions. Nothing here is created by this repository. The exact commands, with rollback, are in the P1-1B setup script attached to PR #369.

1. Create a Workload Identity pool `github` and an OIDC provider `zan-ci` (GCP needs at least 4 characters) for `https://token.actions.githubusercontent.com`:
   - attribute mapping: `attribute.repository=assertion.repository,attribute.workflow_ref=assertion.workflow_ref`;
   - attribute condition: `assertion.repository == 'AFK-surf/zan' && assertion.workflow_ref.startsWith('AFK-surf/zan/.github/workflows/engine-compile-win.yml@')`.
2. Create the CI service account `zan-engine-ci@code-kitchen-343607.iam.gserviceaccount.com`:
   - grant it `roles/iam.workloadIdentityUser` for `principalSet://…/workloadIdentityPools/github/attribute.repository/AFK-surf/zan`;
   - give it a custom role `zanEngineCi` on the project:
     - `compute.instances.create`, `delete`, `get`, `list`, `setMetadata`, `setLabels`, `getSerialPortOutput`
     - `compute.disks.create`, `delete`, `get`, `list`, `use`, `setLabels`
     - `compute.snapshots.get`, `useReadOnly`
     - `compute.subnetworks.use`, `useExternalIp`
     - `compute.zoneOperations.get`

     **No** `snapshots.create`, `images.*`, `setIamPolicy`, `setServiceAccount` or `actAs`: the VM has no service account.
   - grant it `roles/iam.serviceAccountTokenCreator` **on itself only**, to sign the per-run URLs;
   - grant it `roles/storage.objectUser` on `gs://zan-build-code-kitchen-343607`, with the condition `resource.name.startsWith('projects/_/buckets/zan-build-code-kitchen-343607/objects/ci/')`.
3. Set these repository variables (Variables, not Secrets; they are identifiers, not credentials):
   - `ZAN_GCP_WIF_PROVIDER = projects/<number>/locations/global/workloadIdentityPools/github/providers/zan-ci`
   - `ZAN_GCP_CI_SA = zan-engine-ci@code-kitchen-343607.iam.gserviceaccount.com`
4. **In the same change**, make `Engine compile (win32-x64, GCP warm snapshot)` a required check for merges. Otherwise a due run that fails, is cancelled or never runs would not block the merge.
5. Recommended: a budget alert on the project, and a daily `--sweep --older-than-minutes 120`.

The VM can touch nothing but this run's named objects, through URLs that expire.

Residual risk: anyone who can push a branch to this repository can change this workflow in a pull request and use the CI account. They can create and delete labelled VMs and disks, and read and write objects under `ci/`. Fork pull requests get no OIDC token and are reported as unverified.

## Baking a new snapshot

A new snapshot is needed when the Chromium version, `engine/gn` (including a `symbol_level` change) or a large
overlay change makes runs slow. Bake it by hand: a full build at a main commit, snapshot the boot disk, delete the VM.
Then update `win-warm.json` in its own PR, with `base` set to `node engine/scripts/engine-build-id.mjs describe
--platform win32-x64 --commit <that commit>`. CI never writes a snapshot.
