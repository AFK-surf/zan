# Zan Decisions (ADR + PDR)

Accepted architecture (ADR) and product (PDR) decisions. Read this before changing the existing architecture, packaging/release flow, or product interaction shape.

| ID | Type | Title | Status | Date | Ref |
|---|---|---|---|---|---|
| ADR-001 | Arch | Prebuilt Chromium host + native Pion/Invar GPU shell over C ABI v1 | Accepted | 2026-12-08 | `docs/architecture.md` |
| ADR-002 | Arch | macOS split remote UI host + GPU-process Metal replay | Accepted | 2026-12-17 | #590, #631, #640 |
| ADR-003 | Arch | Standard Git patch queue replaces the JS patch applier | Accepted | 2026-12-12 | #378, #662 |
| ADR-004 | Arch | Pure Pion updater + single-file Windows installer (`ZANSFX02`) | Accepted | 2026-12-18 | #706, #710, #712, #713 |
| ADR-005 | Arch | Two-step macOS notarization + R2 release distribution | Accepted | 2026-12-18 | #716 |
| ADR-006 | Arch | Layer ownership gate: zero silent Invar/Pion workarounds | Accepted | 2026-12-18 | `AGENTS.md` |
| ADR-007 | Arch | Keep `zan_invar_view_win.cc` fallback until shared texture supports WARP | Accepted | 2026-12-18 | `zan_invar_texture_view_win.cc` |
| ADR-008 | Arch | The Setup's UI is also the "Updating Zan" window, shipped in both bundles | Accepted | 2026-12-19 | `installer/ui/src/update.pion`, `updater/pion/src/relaunch_ui.pion` |
| ADR-009 | Arch | Release safety gates: Chromium Stable promotion, changelog drift & ZAN_ENGINE_FREEZE | Accepted | 2026-12-20 | #906, #907 |
| ADR-010 | Arch | Side-by-side Windows machine updates | Superseded by ADR-011 | 2026-12-20 | `updater/pion/src/machine_layout.pion` |
| ADR-011 | Arch | Fixed `Application\chrome.exe` path for Windows machine installs | Accepted | 2026-12-21 | `updater/pion/src/setup_engine.pion`, `updater/pion/src/machine_layout.pion` |
| ADR-012 | Arch | Windows split remote UI host + D3D11 GPU replay (`zan_remote.dll` + `zan_invar_gpu.dll`) | Proposed | 2026-12-21 | #1030, #1035, #1036, #1051, #1056, #1059, #1060, #1097, #1111, #1130 |
| ADR-013 | Arch | macOS GPU replay reports back to the UI host, and grants 3D pipelines | Proposed | 2026-12-20 | `engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h`, `engine/patches/0012-mac-gpu.patch` |
| ADR-014 | Arch | Windows machine installs apply a staged update on a cold start | Accepted | 2026-12-25 | `updater/pion/src/launcher_apply.pion`, `updater/pion/src/relaunch.pion` |
| ADR-015 | Arch | Testing tiering & anti-over-testing hygiene | Accepted | 2026-12-25 | `AGENTS.md`, `scripts/release/packaging.test.mjs` |
| PDR-001 | Product | Headerless Arc-style Peek card + floating right 3-disc rail | Accepted | 2026-12-16 | #620 |
| PDR-002 | Product | Sidebar: Expanded/Hidden only; no icon rail, no right Web App sidebar | Superseded in part by PDR-008 | 2026-12-16 | #580, #576 |
| PDR-003 | Product | Native Arc-style top address toolbar + Little Zan link window | Accepted | 2026-12-17 | #601, #645 |
| PDR-004 | Product | Reference-first UX parity + permanent exclusions | Superseded in part by PDR-009 | 2026-12-18 | `AGENTS.md` |
| PDR-005 | Product | Keep `chrome://settings` as an explicit fallback entry | Accepted | 2026-12-18 | `overlay_view.pion` |
| PDR-006 | Product | First run: an opening over the desktop, then Welcome and import in one window | Proposed | 2026-12-21 | `ui/packages/zan_shell/src/onboarding.pion`, `ZanOverlayWidget::ShowWelcome` |
| PDR-007 | Product | A pinned tab stands for its page, and belongs to its Profile | Proposed | 2026-12-22 | `pinned_row.pion`, `ZanInvarSidebar::SyncPins` |
| PDR-008 | Product | Collapsed icon-rail sidebar (52 DIP, Top Address Toolbar subordinate, Model Y + 2B) | Accepted | 2026-12-23 | `docs/decisions.md`, `zan_sidebar_mode_policy.h` |
| PDR-009 | Product | Basic Widevine L3 via Chromium Component Updater (no bundled CDM, no VMP) | Accepted | 2026-12-23 | `engine/gn/common.gn`, `ui/scripts/check-pr-budget.sh` |
| PDR-010 | Product | Mixed DRM Tab: strong-DRM playback in a system engine container inside the same tab | Proposed | 2026-12-24 | `docs/mixed-drm-tab.md`, `zan_drm_tab_policy.h`, `zan_drm_tab_state.h`, `zan_drm_container_host.h` |

Rules:
- Add an entry in the same PR that lands a new architecture, packaging/release, or product-shape decision; never renumber IDs.
- A changed decision gets a new entry with `Supersedes: <ID>`; mark the old one `Superseded by <ID>` and leave its text intact.
- Never revert an `Accepted` decision without explicit owner approval and a superseding entry.
- Refs are PR numbers, commit SHAs on `main`, or repo paths only.

---

## ADR-001 — Prebuilt Chromium host + native Pion/Invar GPU shell over C ABI v1

- **Status**: Accepted · **Date**: 2026-12-08 · **Ref**: `docs/architecture.md`, `engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h`
- **Decision**: The engine is a prebuilt upstream `//chrome` with a manifest-checked patch queue and C++ overlay. All Zan chrome (sidebar, top bar, Command Bar, Settings, NTP, Peek rail, toasts, menus, drag cards) is drawn by Pion + Invar directly on Metal / D3D11, loaded behind the versioned C ABI (`ZAN_INVAR_ABI_VERSION = 1`) with capability bits.
- **Why**: UI and updater PRs iterate in minutes without compiling Chromium; one native renderer on every platform.
- **Consequences**: No React, no WebUI, no Views-drawn custom UI. New host/shell features add a `ZAN_INVAR_CAP_*` bit so a host and an older/newer shell library degrade safely. Prefer reusing `shell_ui` primitives.

## ADR-002 — macOS split remote UI host + GPU-process Metal replay

- **Status**: Accepted · **Date**: 2026-12-17 · **Ref**: `d580248e` (#590), `9e2f2ec5` (#631), `a57096fb` (#640)
- **Decision**: On macOS the browser process loads `libzan_remote.dylib` (input + frame encoding, one shared remote UI host for all surfaces); only the GPU process loads `libzan_invar_gpu.dylib` and replays frames on Metal. Every native UI surface routes through the shared GPU process, with per-surface GPU submissions.
- **Why**: Keeps Metal work out of the browser process and matches Chromium's process model; one host instead of one per surface.
- **Consequences**: Remote frame leases are decoupled from Viz scanout buffers (`a57096fb`). New macOS surfaces must go through the remote host, never a direct in-process Metal layer.

## ADR-003 — Standard Git patch queue replaces the JS patch applier

- **Status**: Accepted · **Date**: 2026-12-12 · **Ref**: `544a7ad8` (#378), `30278dcd` (#662), `engine/patches/manifest.json`
- **Decision**: Chromium changes live as domain-scoped `git diff --full-index` patches `engine/patches/NNNN-*.patch` (ordered by `engine/patches/manifest.json`), applied with `git apply` by `engine/scripts/patch-manifest.mjs`; the manifest declares the patch order and the full upstream write surface. Chromium rolls replay the queue with Git (`engine/scripts/roll-chromium.mjs`).
- **Why**: Standard, reviewable, all-or-nothing patches instead of string edits in `apply-patches.mjs`; rolls conflict in Git, not in a custom applier.
- **Supersedes**: the node-entry applier `engine/scripts/apply-patches.mjs` (removed).
- **Consequences**: Undeclared upstream writes fail `patch-manifest.mjs check` / `cold-check`. One patch per domain; keep logic in `engine/overlay/` and patches minimal.

## ADR-004 — Pure Pion updater + single-file Windows installer (`ZANSFX02`)

- **Status**: Accepted · **Date**: 2026-12-18 · **Ref**: `32563cea` (#706), `74121f4c` (#713), `c70a53d9` (#712), `cfc2e24d` (#710)
- **Decision**: The updater, release tool and Windows installer are pure Pion (`updater/pion/` and `installer/ui/`). Windows ships one per-machine self-extracting installer (`ZANSFX02`), packed with zstd v0.3.0 at level 19 with a 32 MiB window.
- **Why**: One language and toolchain for UI, updater and installer; smaller installer; no Go or NSIS toolchain in CI.
- **Supersedes**: the Go updater (`32563cea`), WebUI Layer A shell update paths (`74121f4c`), the NSIS installer (`c70a53d9`).
- **Consequences**: Do not reintroduce Go, NSIS or WebUI update code. Installer/updater changes are verified by the PF64 SFX acceptance suite.

## ADR-005 — Two-step macOS notarization + R2 release distribution

- **Status**: Accepted · **Date**: 2026-12-18 · **Ref**: `5c868206` (#716), `.github/workflows/release.yml`
- **Decision**: Every release run signs and notarizes macOS in two separate bare `notarytool` steps (`Notarize Zan.app`, then `Notarize Zan.dmg`), as the org CI policy requires. Releases create a Git tag `v<version>`; binaries and `latest.json` are distributed from R2 (a GitHub Release is opt-in). Live publishing needs explicit owner approval.
- **Why**: Notarization cannot be skipped by an input; R2 serves full and incremental feeds without GitHub Release limits.
- **Consequences**: GCP builds are used only to update the Chromium host, batched into one Windows build (VM and disk destroyed after); never for ordinary PRs or compile checks.

## ADR-006 — Layer ownership gate: zero silent Invar/Pion workarounds

- **Status**: Accepted · **Date**: 2026-12-18 · **Ref**: `AGENTS.md` (Infra boundary)
- **Decision**: Gaps in Invar or Pion are fixed upstream first. An unavoidable P0 stopgap must carry `// INFRA-WORKAROUND(invar|pion): <root cause & exit condition>` and is never copied into a second module.
- **Why**: Silent workarounds fork platform behavior, hide framework bugs and outlive their cause.
- **Consequences**: Every pion/invar pin bump retires the workarounds it supersedes; every PR review enforces the gate.

## ADR-007 — Keep `zan_invar_view_win.cc` fallback until shared texture supports WARP

- **Status**: Accepted · **Date**: 2026-12-18 · **Ref**: `engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc`, `engine/overlay/chrome/browser/ui/zan/zan_invar_texture_view_win.cc`
- **Decision**: The legacy Windows view path stays. `zan_invar_texture_view_win.cc` rejects attach when the context, adapter LUID or WARP software renderer check fails and falls back to it. Windows real-browser CI runs Chromium on WARP (`--use-angle=d3d11-warp`, `ui/scripts/real_browser/profiles.py`) and depends on that path.
- **Why**: Removing the fallback would break Windows CI and software-rendered machines.
- **Consequences**: Retire the fallback only after the shared-texture path is verified on hardware, WARP and LUID-mismatch configurations; record that as a superseding entry.

## ADR-008 — The Setup's UI is also the "Updating Zan" window, shipped in both bundles

- **Status**: Accepted · **Date**: 2026-12-19 · **Ref**: `installer/ui/src/update.pion`, `updater/pion/src/relaunch_ui.pion`
- **Decision**: `zan-updater relaunch` shows update progress through the Setup's own program (`installer/ui`, `ZAN_UPDATE_UI=1`), fed `PROGRESS`/`DONE`/`ERROR` lines on its stdin and gone with that pipe. It ships as `Application\zan-setup-ui.exe` (run from a copy under the profile's `updates\`, never in place) and `Zan.app/Contents/MacOS/zan-setup-ui` (signed like `zan-updater`; the macOS apply excludes its pid). It shows only after 400 ms, or at once for a failure; on Windows it starts only once the elevated Setup is under way (or to tell a failure), never before the UAC prompt.
- **Why**: One UI program and protocol for install and update; no window for a quick restart, none taking the foreground from UAC.
- **Consequences**: Fail-open: a missing or failing window never holds the update up; relaunch waits at most 12 s for it after the new Zan starts. The window runs unelevated and only reads the PF64 tree.

## ADR-009 — Release safety gates: Chromium Stable promotion, changelog drift & `ZAN_ENGINE_FREEZE`

- **Status**: Accepted · **Date**: 2026-12-20 · **Ref**: `scripts/release/check-chromium-channel.mjs`, `scripts/release/check-changelog-drift.mjs`, `ui/scripts/check-pr-budget.sh`, `.github/workflows/release.yml`, `.github/workflows/pr-redlines.yml`
- **Decision**: (1) Every release build and reused-run publish checks `engine/VERSION` and `engine-manifest.json` against Chromium Dash's authoritative `stable_date` (`fetch_milestone_schedule?mstone=<M>`); milestones before `stable_date` (including early-stable) fail closed unless overridden with a non-empty single-line `allow_channel_mismatch` reason (which also serves as the emergency escape hatch if Chromium Dash is unreachable under `--strict-network`). (2) During host-cut release windows, setting repo variable `ZAN_ENGINE_FREEZE` blocks all non-`push` PRs and merge-group batches touching `ENGINE_INPUTS` (SSOT in `engine/scripts/engine-build-id.mjs`) with no manifest piggyback exemption; the freeze stays in place while the release PR merges. After verifying the version on remote `main` and checking for active releases, `release-cut.mjs prepare --dispatch-dry-run` clears only the matching freeze before dispatch. (3) Release changelog drift gate (`scripts/release/check-changelog-drift.mjs`) runs in `release.yml` (`resolve-version` and `publish-release` reuse path) against `engine-manifest.json` and `CHANGELOG.md`: pure `engineInputs` unbuilt commits (missing from `darwin-arm64` and/or `win32-x64`) must not appear in non-`### Engine` sections, and mixed commits (touching both `engineInputs` and runtime `ui/`/`updater/`/`installer/`) appearing in non-`### Engine` sections must also be disclosed in `### Engine`.
- **Why**: `fetch_releases?channel=Stable&num=1` surfaces early-stable milestones days before official Stable promotion; unguarded engine PRs landing during a host cut cause silent host drift or merge-queue piggybacking; and release notes previously listed single-platform or unbuilt `engine/` commits as shipped features.
- **Consequences**: Normal PRs remain unaffected when `ZAN_ENGINE_FREEZE` is unset; releasing an unpromoted milestone or bypassing a Dash outage leaves an explicit audit reason in workflow inputs; release notes cannot over-claim unbuilt host changes (scope: matches PR references and 7+ hex short SHAs; prose-only bullets without references still rely on `--emit-post-cut` and review).

## ADR-010 — Side-by-side Windows machine updates

- **Status**: Superseded by ADR-011 · **Date**: 2026-12-20 · **Ref**: `updater/pion/src/machine_layout.pion`, `scripts/release/test-win-machine-installer.ps1`
- **Step 1**: Setup and signed deltas share the machine installer mutex and publish `layout=machine-versioned-v2` under Program Files. They validate a sibling `.staging-app-<version>`, rename it to `app-<version>`, replace the root tools and atomically replace `current.json` and then `.zan-installed`. Registry failure restores the previous metadata and files. The staging claim blocks receipts through registration. The launcher follows the pointer. A non-strict launch can recover from the committed app or the original `Application` during migration.
- **Compatibility**: The 0.5.11 updater checks a fixed `Application` receipt. Only its silent ProgramData stage handoff over v1 keeps that layout for one transaction. The replacement updater requests `--layout-v2`. Direct installs and manual upgrades use v2 immediately. The update window from ADR-008 ships in each app directory.
- **Cleanup**: Only same-version repairs wait for the target. Old browsers keep their own files. After commit the installer checks protected, owned, inactive directories and renames idle ones to unique trash paths before retiring ownership and deleting them. Busy versions remain for a later transaction. Uninstall checks all owned versions before removing any. Side-by-side updates require space for both trees.
- **Step 2** installs the demand-start LocalSystem service `ZanUpdateService` and the SYSTEM task `ZanUpdateTaskMachine` (two minutes after logon and every four hours). The service DACL grants interactive users (`IU`) query and start rights only. After activation clears the staging claim, provisioning the service, inbox and task is independent and best effort. A registration failure cannot roll back the installed browser. The client mirrors protected progress and can request a live update without UAC. Missing, disabled or inaccessible services retain the elevated handoff.
- **Trust and locks**. The service takes no paths or commands. If the machine cannot reach the feed, the client downloads through its own proxy and publishes a request in `%ProgramData%\ZanUpdateInbox-<32 lowercase hex digits>`. Setup stores the random name in the administrator-writable `UpdateInboxName` value under `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Zan`. Setup reuses a registered directory only after verifying its path and permissions. An unusable inbox falls back to the elevated handoff. During checks SYSTEM only reads this directory. The client cleans its own request. Both paths validate signatures, revocations and rollback protection and verify the payload in private storage. The apply lock spans the transaction. Downloads and child Setup run outside the installer mutex.
- **Restart**. A running 0.5.x browser keeps its original image until quit and relaunch through ZanLauncher. On restart check `chrome_proxy.exe` and Windows default-browser registration separately. Changing the active directory does not change the user's default browser.

## ADR-011 — Fixed `Application\chrome.exe` path for Windows machine installs

- **Status**: Accepted · **Date**: 2026-12-21 · **Ref**: `updater/pion/src/setup_engine.pion`, `updater/pion/src/machine_layout.pion`, `updater/pion/src/machine_delta.pion`, `scripts/release/test-win-machine-installer.ps1`
- **Supersedes**: ADR-010
- **Decision**: Windows machine-wide installs and updates always place the browser tree at the single fixed physical path `C:\Program Files\Zan\Application\chrome.exe` (with `layout=machine-application-v1` in `.zan-installed`), retiring ADR-010's side-by-side `app-<version>\` directories, `current.json`, and the LocalSystem `ZanUpdateService` / `ZanUpdateTaskMachine` / `%ProgramData%\ZanUpdateInbox-*` machinery. Background update checks, Ed25519 envelope verification, anti-rollback watermark, `zdelta` delta reconstruction against `Application\`, Authenticode verification, and `runas` UAC handoff on Restart to Update are all retained.
- **Why**: Changing `chrome.exe`'s physical path on every release (`app-0.5.14\chrome.exe`, `app-0.5.15\chrome.exe`, ...) broke 1Password's browser path authorization check and caused Windows Defender Firewall to re-prompt on every version on Windows 11 (`v0.5.14`). Accepting a UAC prompt on Restart to Update is a far better trade-off than breaking password managers and firewall rules on every release.
- **Migration & Concurrency**:
  - Downloads and release-envelope signature verification run outside `Global\ZanMachineInstallerLock`. Inside the mutex (`setup_windows.pion`, `machine_delta.pion`), Setup extraction/swap and `zdelta` reconstruction/activation (including Authenticode publisher verification of staged root tools in `machine_delta.pion:210-218`) verify path security, wait for browser processes in `Application\` (including `chrome_crashpad_handler.exe`) to exit (failing with exit code `3` without mutating the install if still busy), and perform a reversible atomic swap (`Application` → `Application.old*`, `Application.staging` → `Application`, root tools, `.zan-installed`, registry/shortcuts) that rolls back in reverse order on any failure.
  - Upgrading from ADR-010 (`v0.5.14`, `app-0.5.14`, `current.json`, `ZanUpdateService`, `ZanUpdateTaskMachine`, `UpdateInboxName`) does not block on a running legacy `app-*` browser; it commits `Application\` and `.zan-installed`, removes `current.json` and `updater-status.json`, best-effort removes the retired service/task/inbox (clearing `UpdateInboxName` only once the inbox directory is gone) without failing the install, and sweeps idle owned `app-*` directories (retaining any busy `app-*` in `owned=` for cleanup on the next upgrade or uninstall).
  - `ZanLauncher.exe` strictly launches `<root>\Application\chrome.exe` once `layout=machine-application-v1` is committed. `Uninstall.exe` checks `Application\` and all remaining owned `app-*` directories (including `chrome_crashpad_handler.exe`) before deleting anything, returning `rc=3` with zero mutation if busy, and otherwise removes everything including any legacy service/task/inbox and `updater-status.json` with zero residue.
- **Consequences**: Machine-wide Restart to Update prompts UAC once per update; `C:\Program Files\Zan\Application\chrome.exe` remains stable across all releases for 1Password, Windows Defender Firewall, and system integrations.

## ADR-012 — Windows split remote UI host + D3D11 GPU replay

- **Status**: Accepted (Phase C Step 1; owner-approved `2026-12-24T19:01Z` / `19:12Z`) · **Date**: 2026-12-24 · **Ref**: #1030, #1035, #1036, #1051, #1056, #1059, #1060, #1097, #1111, #1130, #1163, #1179, #1180, #1190, #1191, #1192, #1193, #1212, #1214, #1242, #1300, `AFK-surf/invar#2276`, `AFK-surf/invar#2558`
- **Decision**: Extend ADR-002 to Windows in phases. Phase A pinned Invar. B1 built the split DLLs and B2a added shared wire checks, submission tracking and Windows recovery policy.
- **Phase B2b merged** (#1056, #1059, #1060). The GPU service replays D3D11 frames from `zan_invar_gpu.dll`. The browser runs `zan_remote.dll` through `RemoteHostWin`, with windowless input and shared textures. The 0.5.19 host update (#1097) pinned both platforms. The subsequent Windows v2 change (#1111) negotiated `IV_CAP_SHADER | IV_CAP_LAYER` with device reports and retained v1 compatibility; #1130 is UI-DLL only (no host rebuild) and extended split replay negotiation to `IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D`, taking effect on any host whose receipt includes #1111.
- **Rollout (Phase C Step 1)**: Owner-approved `2026-12-24T19:01Z` / `19:12Z` (targeting `0.5.26`). Windows split replay is enabled by default in shared `BuildWinRemoteEnvConfig()` (used by both `ZanInvarLoader::StartWinPrewarmIfEligible()` and `RemoteHostWin::Start()`) on hosts whose receipt includes the Phase C Step 1 default-on change (`ZAN_WIN_REMOTE_DEFAULT_V1`) when both `zan_remote.dll` and `zan_invar_gpu.dll` (#1163) are bundled and GPU compositing is available via the single `IsWinGpuCompositingDisabled()` predicate (`content::GpuDataManager::IsGpuCompositingDisabled()` once initialized, mirroring its early switch check during prewarm). Passing `--disable-zan-win-remote-gpu`, passing `--disable-gpu` / `--disable-gpu-compositing` (also skips remote prewarm), passing `--zan-invar-lib` without `--zan-win-remote-gpu`/`--zan-remote-lib`, missing either split DLL, or encountering GPU/LUID unavailability, runtime software-compositing fallback (checked via `IsWinGpuCompositingDisabled()` in both `QueryWinGpuState()` and `GpuDataManagerObserver::OnGpuInfoUpdate()`), `restart()` failure, or 3 device losses within 60 seconds automatically falls back to `zan_invar_view_win.cc` (ADR-007). Resetting the loss budget requires 30 consecutive successful presentations and 30 seconds since the last loss. Reading `Local State` before prewarm to detect disabled hardware acceleration is intentionally omitted: real-host benchmarks (`n=10`) showed remote-prewarm fallback reaches usable legacy UI in `634.0 ms` p50 vs `645.0 ms` p50 (`-11.0 ms`, overlapping ranges) with `--disable-gpu` legacy prewarm.
- **Verification**: Single-GPU RTX 5080 / Win11 150% DPI real Chromium `159.0.8154.113` (`0.5.24` `52f3e8ac` and signed `0.5.25` `5519163c` + matched DLLs): 10/10 hardware remote runs (`hwnd p50 402.1 ms`, 0 legacy child HWNDs, UIA 19 controls sampled on 3/10 runs, 0 `.dmp`), 10/10 WARP (`--use-angle=d3d11-warp --ignore-gpu-blocklist`) remote runs (`hwnd p50 399.9 ms`, 0 legacy child HWNDs, UIA 19 controls sampled on 3/10 runs, 0 `.dmp`), 3×10 interleaved warm cold start (`405.9 ms` remote vs `502.9 ms` legacy = `0.807×`), 3×10 `--disable-gpu` & `Local State` `hardware_acceleration_mode.enabled=false` fallback benchmark, full-screen DWM-composited menu check (`ddagrab rgbaf16`, 0 black border pixels), interactive Microsoft Pinyin (`0x0804`) across 4 sidebar folder paths (1× each) + 1× Address Bar (candidate window below caret by screenshot inspection, Space commit, persisted folders) plus 4-frame falsifiable `Esc`-during-composition check (`目录` + `qu'xiao` → `Esc` → `X` → `Enter` persisted `目录X`), 36.2 s idle soak (`0.43%` CPU), and recorded 3× GPU-process kill circuit-breaker fallback (`exit=0`, 0 `.dmp`). Non-switch runtime software-compositing fallback (including asynchronous `DisableGpuCompositing()` after a raster context provider is already held) is covered via the unified `GpuDataManager::IsGpuCompositingDisabled()` predicate and ASan/UBSan offline tests (no live non-switch repro); full 3-suite Remote `profiles`/`sidebar`/`layout` green run requires the `0.5.26` host cut; iGPU and dual-GPU hardware adapter LUID mismatch remain to be run on multi-GPU hardware before ADR-007 retirement.
- **Phase C Step 2 (ADR-007 retirement)**: Keep ADR-007 and `zan_invar_view_win.cc` for software rendering and fallback for at least one full release cycle. Retirement requires 10/10 real-host runs each on hardware, WARP and adapter LUID mismatch, and a decision superseding ADR-007.

## ADR-013 — macOS GPU replay reports back to the UI host, and grants 3D pipelines

- **Status**: Proposed · **Date**: 2026-12-20 · **Ref**: `engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h` (`ZanGpuApi2`), `engine/overlay/chrome/browser/ui/zan/zan_remote_api.h` (`ZAN_REMOTE_DEVICE_REPORTS`), `engine/patches/0012-mac-gpu.patch`
- **Decision**: The GPU-process replay library exports `zan_gpu_v2`: Invar wire v2 with shader, layer, mesh and 3D capabilities (pion-native `gpu` as the 3D backend), plus `take_report`. Each submission's `Done` carries that device report back over Mojo to `libzan_remote.dylib` (`report`), which is how the UI learns what the device supports and that a 3D resource failed. A host that does not pass `ZAN_REMOTE_DEVICE_REPORTS` gets the old wire and capabilities; `zan_gpu_v1` stays.
- **Why**: Invar's remote host only turns 3D on after the device says it can; without the report channel `ui/gpu3d` never works in the split host (ADR-002).
- **Consequences**: Shader sources are compiled at run time in the GPU process: MSL must pass `newLibraryWithSource`, which is stricter than offline `xcrun metal`. Windows has an HLSL onboarding shader (`ui/packages/zan_shell/src/onboarding_cat.hlsl`). Under ADR-012 Phase C Step 1, its split replay path is enabled by default on Windows hosts whose receipt includes #1111 and the Phase C Step 1 default-on change when both split DLLs (`zan_remote.dll` + `zan_invar_gpu.dll`, #1163) are bundled, negotiating shader, layer, mesh, and 3D capabilities while supporting `--disable-zan-win-remote-gpu` and automatic fallback to `zan_invar_view_win.cc` (ADR-007) when DLLs are missing or GPU compositing is unavailable.

## ADR-014 — Windows machine installs apply a staged update on a cold start

- **Status**: Accepted (the owner agreed on 2026-12-25 to the UAC prompt appearing on a cold start) · **Date**: 2026-12-25 · **Ref**: `updater/pion/src/launcher_apply.pion`, `updater/pion/src/relaunch.pion`, `scripts/release/win_machine_e2e.py`
- **Amends**: ADR-011 (its text stays as written; this adds one more place where its UAC handoff can start)
- **Decision**: Under ADR-011 a downloaded machine update is installed only when the user clicks Restart to Update inside the browser. `ZanLauncher.exe` now also starts that same handoff (`zan-updater relaunch`, the `runas` UAC prompt, the "Updating Zan" window) when Zan is started cold with an update staged. It does so only when all of these hold: the install is machine-wide; a newer installer update for this installation is staged; the last update check did not find the live release paused or outside this install's rollout share; no Zan is running on this profile (its `lockfile` is free; the unelevated launcher cannot probe the installed files, so a Zan of another profile or user is left to the elevated `machine-apply`, which refuses with exit 3); the update has been staged for at least `LAUNCH_APPLY_READY_HOURS` (`0`: the next cold start); this launch was not itself started by `relaunch` (`ZAN_LAUNCHER_SKIP_PENDING_APPLY`); and this offer (version and payload SHA-256) has not been asked for at a cold start before, or was asked for once and that apply found Zan or another installer busy. `relaunch` then starts the launcher again with the arguments the first launch was given, so a clicked link still opens.
- **Why**: A release whose browser UI cannot be used (a blank sidebar, no reachable Restart to Update) could download its fix and never install it: nothing outside the browser's own UI ever applied a staged machine update.
- **Consequences**: A UAC prompt can now appear when Zan is opened, not only after clicking Restart to Update, at most once per offer; cancelling it, or a failed install, opens the installed version as before and the update stays available from Restart to Update. The one failure that is asked again is an install that found Zan or another installer busy, which is nobody's answer: it earns the offer one more cold start and no third, so an installer that stays stuck costs two prompts per version, not one at every start. An account that cannot elevate by itself (a standard user, a managed device) is asked for an administrator password once per new version at a cold start and, without one, never gets the update that way. A pause or a narrowed rollout holds a cold start only from the next update check that sees it (each launch starts one in the background); Restart to Update in the browser is not held by it. The hold reads the live release, not the staged one: while a newer release is paused or has not reached this install's rollout share, an older update already staged here is not installed at a cold start either. A machine that staged an update and has not completed a check since (shut down right after the download, the release paused meanwhile) still installs it at its first cold start. If `relaunch` cannot be started the launcher starts the browser directly. This protects only installs whose `ZanLauncher.exe` already contains it: an install on an earlier version gets the new launcher by taking one update through the browser's UI or by running Setup. Per-user installs and macOS are unchanged.

## ADR-015 — Testing tiering & anti-over-testing hygiene

- **Status**: Accepted (approved by `pengxiao` on 2026-12-25) · **Date**: 2026-12-25 · **Ref**: `AGENTS.md`, `scripts/release/packaging.test.mjs`
- **Decision**: (1) Split verification into clear tiers: PR and Merge Queue run only deterministic, low-noise, high-signal guardrails (offline policy unit tests, redlines, native ABI smoke, and lightweight real-window smoke); heavy real-browser sweeps, forced crash kills, long physical-memory slope soaks, and full action-trace sweeps belong in Nightly / Release rehearsal. (2) Do not add new `*_test.py` harnesses that slice C++ files via string anchors and compile fake stubs; extract new host policy logic into pure headers and test them with standard C++20 `*_policy_test.cc` under ASan/UBSan. (3) Tests must assert user-visible behavior, artifact contracts, and security/architecture invariants rather than locking CI or packaging script internal variable names, step ordering, or historical migration details; real-browser assertions must validate user-visible outcomes and locate controls by role and label without asserting accessibility-tree structure, z-order, or private AX attributes.
- **Why**: Over-coupled string-anchor tests and heavy flaky sweeps slowed PR/MQ iteration, broke on harmless refactors, and obscured real regressions without increasing user-facing confidence.
- **Consequences**: Security, signing, architecture, and anti-cheat redlines remain mandatory; new host policies default to pure C++20 header tests; brittle source-slicing and duplicate offline tests are retired rather than expanded.

## ADR-016 — Windows fixed Application\ path + minimal on-demand LocalSystem update service (0 UAC)

- **Status**: Accepted (approved by `pengxiao` on 2026-12-25) · **Date**: 2026-12-25 · **Ref**: `updater/pion/src/machine_service.pion`, `updater/pion/src/machine_client.pion`, `updater/pion/src/setup_engine.pion`, `updater/pion/src/machine_delta.pion`
- **Supersedes**: ADR-011 (service-retirement clause only; fixed `C:\Program Files\Zan\Application\chrome.exe` layout remains unchanged) and ADR-014 (standard-user cold-start UAC clause when `ZanUpdateService` is available)
- **Decision**: Keep the fixed `C:\Program Files\Zan\Application\chrome.exe` layout (`layout=machine-application-v1`) so 1Password, Windows Defender Firewall rules, and taskbar pins remain valid across updates, and pair it with a minimal pure-Pion on-demand LocalSystem service `ZanUpdateService` (`SERVICE_DEMAND_START`, `"C:\Program Files\Zan\zan-updater.exe" service-run`):
  - **Strict SDDL**: `D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;LCRP;;;IU)` — grants interactive users (`IU`) only `SERVICE_QUERY_STATUS` (`LC`) and `SERVICE_START` (`RP`), with no write, config, delete, or stop rights.
  - **On-demand, no scheduled task**: `ZanUpdateService` is never auto-started and never creates `ZanUpdateTaskMachine`. It starts on demand, scans pending requests in the randomized `ProgramData\ZanUpdateInbox-<32 hex>` (`ManagedParent` ACL) via handle-relative no-follow opens, copies payloads into private `AdminOnly` storage (`ProgramData\Zan\Updater\stage-*`), verifies Ed25519 manifest + revocation + anti-downgrade watermark + SHA-256 + Authenticode publisher, applies atomically with rollback under the machine mutex, reports its exit code via `dwServiceSpecificExitCode`, and exits immediately.
  - **Smooth `v0.5.27` migration & fallback**: When `ZanUpdateService` or its inbox is absent or disabled (upgrading from `v0.5.27` or on machines where an admin disabled the service), `machine_handoff` falls back to one UAC prompt (`run_elevated_with_options`), during which Setup provisions `ZanUpdateService` and the inbox so all subsequent `N -> N+1` updates run with 0 UAC.
  - **Clean uninstall**: Silent uninstall stops and deletes `ZanUpdateService`, deletes the inbox (returning `rc=3` if locked so retry finishes cleanly), and removes `Program Files\Zan` with zero residue while preserving user Profiles.
- **Why**: Everyday UAC prompts on Restart to Update and cold-start apply disrupted updates and blocked standard users, while ADR-010's periodic scheduled task and versioned `app-<ver>\` directories broke `chrome.exe` path stability.
- **Consequences**: Standard and admin users update `N -> N+1` with 0 UAC on an immutable `Application\chrome.exe` path; `v0.5.27` installs prompt UAC at most once to provision the service.

## PDR-001 — Headerless Arc-style Peek card + floating right 3-disc rail

- **Status**: Accepted · **Date**: 2026-12-16 · **Ref**: `c4454a2a` (#620)
- **Decision**: Peek is a headerless card with 12pt rounded corners; Close, Open as Tab and Split View are three floating discs on a rail outside the card's right edge. Shift+Click link-origin zoom motion and page `beforeunload` are kept; Esc, `×`, a click beside the card and Cmd+W close directly with no second-confirmation pill.
- **Why**: Matches real Arc; the header cost 41pt of page and duplicated the rail's controls.
- **Supersedes**: the 41pt built-in top header (`25abe992`, `de5e2b36`).
- **Consequences**: Do not bring the Peek top header back. While Peek is up the pages behind turn see-through and shrink slightly over the window's own frame, as in Arc; no veil is drawn over them.

## PDR-002 — Sidebar: Expanded/Hidden only; no icon rail, no right Web App sidebar

- **Status**: Superseded in part by PDR-008 · **Date**: 2026-12-16 · **Ref**: `39745378` (#580), `1c5f8de7` (#576)
- **Decision**: The sidebar is either expanded (left, Arc-style) or hidden. The collapsed icon rail is disabled (`kCollapsedSidebarEnabled = false`; persisted `"icon_rail"` resolves to Arc) and its Settings rows are hidden. The right-hand Edge-style Web App sidebar is removed (ABI bit 7 stays reserved).
- **Why**: Fewer sidebar modes to keep at Arc parity; one left sidebar layout.
- **Supersedes**: icon rail on the right edge (`233f4622`); right Web App sidebar (`bcddf1f1`, `6f826fad`).
- **Consequences**: Re-enabling the icon rail or a right sidebar needs a new PDR.

## PDR-003 — Native Arc-style top address toolbar + Little Zan link window

- **Status**: Accepted · **Date**: 2026-12-17 · **Ref**: `30880e18` (#601), `69fb97c0` (#645)
- **Decision**: Browser windows host a native Arc-style top address toolbar drawn by the shell. Links opened from other apps go to Little Zan: a small window drawn on its Space's frame that zooms out of the link and stays in front of a starting Zan.
- **Why**: Matches Arc's toolbar and external-link flow without WebUI.
- **Consequences**: Toolbar and Little Zan stay native GPU surfaces in real Chromium windows.

## PDR-004 — Reference-first UX parity + permanent exclusions

- **Status**: Accepted (Superseded in part by PDR-009 for basic dynamic Widevine L3) · **Date**: 2026-12-18 · **Ref**: `AGENTS.md` (Reference & real-window parity, Clean-room), `ui/scripts/check-pr-budget.sh` (Widevine gate)
- **Decision**: Real Arc and Zen behavior is the reference for UI and interaction; no "Inspired by Arc & Zen" copy in the product UI. Permanently out of scope: Widevine DRM, a built-in ad blocker, a 1Password onboarding UI, Chromium binary size slimming, and migrating legacy user-data directories.
- **Why**: Copying proven behavior beats inventing it; the excluded items are owner decisions, not backlog.
- **Consequences**: Clean-room only: never copy code from Kaze or restrictive browsers. Proposals for excluded items are declined unless a new PDR supersedes this one.

## PDR-005 — Keep `chrome://settings` as an explicit fallback entry

- **Status**: Accepted · **Date**: 2026-12-18 · **Ref**: `ui/packages/zan_shell/src/overlay_view.pion` (Browsing Data & Privacy, `open_chromium_settings`)
- **Decision**: Zan Settings covers Zan's own surfaces; everything Chromium still owns (passwords, search engine, cookies, site permissions, clearing browsing data) stays on Chromium's own settings page, reached by name: the **Chromium Settings** row in Zan Settings → General → Browsing Data & Privacy, the **Chromium Settings** action in the unified `Cmd+T` palette, the per-site Site Settings sub-pages, and typing `chrome://settings` in the address bar.
- **Why**: Rebuilding every Chromium setting natively is out of scope; hiding or sealing off Chromium's page would strand those settings.
- **Consequences**: Do not remove or rename away these entries without a superseding PDR. A setting Zan rebuilds natively still keeps its Chromium page reachable.

## PDR-006 — First run: an opening over the desktop, then Welcome and import in one window

- **Status**: Proposed · **Date**: 2026-12-21 · **Ref**: `ui/packages/zan_shell/src/onboarding.pion`, `onboarding_cat.pion`, `ZanOverlayWidget::ShowWelcome`
- **Decision**: On cold start, when onboarding has not yet been seen (`zan.onboarding_seen` local-state pref is false, unless `--zan-no-onboarding` is set; or when `--force-first-run` is passed), the first non-OTR window opens the overlay as Welcome while the browser window itself stays unseen, then records `zan.onboarding_seen = true`. Users can also replay onboarding anytime from Settings → About → Onboarding → Replay. On macOS the overlay first covers the display: the desktop behind it warps and dims, and the site's cat (`site/public/cat.js`, ported to a native shader) rises from the display's foot and follows the pointer. With a Dock shown along the foot the overlay sits just under the Dock instead, and the cat comes up behind it and rests its paws on it. The scene then draws in to one centred glass window, which stays the only window of first run: Welcome, then the import flow in the same window (several sources ticked at once and taken in turn; none ticked: the button skips). It follows the theme's light or dark.
- **Why**: Owner's design. No WebUI and no second window: the scene never changes hands, so the draw-in cannot flicker.
- **Consequences**: Reduced motion and a host that cannot warp the desktop get the window with no opening; a full-screen window gets it over the browser window. On Windows, the browser window is pre-hidden before its first show with a short fail-open watchdog until onboarding stages or restores it. Under the Dock, the Dock and the menu bar are not dimmed. Focus going elsewhere does not close it. An opening that never asks for its window ends by itself.

## PDR-007 — A pinned tab stands for its page, and belongs to its Profile

- **Status**: Proposed · **Date**: 2026-12-22 · **Ref**: `ZanInvarSidebar::SyncPins`, `ui/packages/zan_shell/src/pinned_row.pion`, `pinnedTabs` in `profiles/<id>.json`
- **Decision**: As in Arc, a pinned tab keeps the URL it was pinned at. On another page its row shows a slash after that page's icon, and the icon's end of the row is the way back ("Back to Pinned URL"). Unloaded or restarted, it is its pinned page again, the page it was on behind it. Its menu replaces the pinned URL with the current one, and names it; a name stays wherever the tab goes. Pins are kept with the Profile, so each of its windows lists them all, those it has no tab for as unloaded rows.
- **Why**: The session alone lost pins with their window, and brought back whatever page they had wandered to.
- **Consequences**: Closing a window leaves its pins; closing or unpinning one takes it from the Profile, and another window's tab of it stays open unpinned. A wandered row says the page it is on, not its pin's title.

## PDR-008 — Collapsed icon-rail sidebar (52 DIP, Top Address Toolbar subordinate, Model Y + 2B)

- **Status**: Accepted · **Date**: 2026-12-23 · **Ref**: `engine/overlay/chrome/browser/ui/zan/zan_sidebar_mode_policy.h`, `engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h`
- **Supersedes**: PDR-002 (icon-rail prohibition only; right-hand Web App sidebar and right-edge sidebar placement remain permanently excluded)
- **Decision**: Reintroduce collapsed icon-rail mode strictly as a **collapsed state** (not a static expanded style), subordinate to an effective native Top Address Toolbar (PDR-003):
  - **Scope & Settings**: Default OFF. Exposed only as a subordinate option under Top Address Toolbar ("Keep tab icons when sidebar is collapsed"). When Top Address Toolbar is turned OFF (or unavailable), the rail is automatically inactive and falls back to Arc 0px hidden while preserving the stored preference. Fullscreen keeps existing 0px hidden behavior; member windows never show a rail. Legacy persisted `zan.sidebar_mode = "icon_rail"` continues resolving to Arc so upgrades never silently enable the rail.
  - **Geometry & Motion (Model Y)**: Resting collapsed width is `52 DIP` (real surface width, zero over-wide native clipping or per-frame `SetWindowRgn` hacks; preserves `ADR-007` Windows child-HWND fallback and `ADR-012` remote host parity). Hovering when `Expand Sidebar on Hover` is ON reuses the existing Arc floating flyout card over the page with zero web reflow (`R = 52`), and pinning reuses the existing `zan_pin_handoff` to dock into the exact same wide Arc sidebar with zero layout jump.
  - **Button Ownership (2B)**: The `52 DIP` rail pins a single Expand button at its top, with Windows `Zan Menu (...)` directly below it (`Alt+F`/`F10` also opens it instead of being swallowed when collapsed); the Top Address Toolbar does not churn its fold button between `52 DIP` rail, flyout, and pinned states (it shows Toggle Sidebar only in 0px hidden mode).
  - **Clean Slate**: Remove legacy `#471/#474/#475` right-edge sidebar (`zan.sidebar_side`), static 60 DIP `uncollapsed_width` hijacking, and mode-level resize disabling before landing the new collapsed-width engine path.
  - **ABI & Note on Bit 7**: Negotiate via a dedicated `ZAN_INVAR_CAP_*` bit across both local bridge and macOS/Windows remote hosts (ADR-001, ADR-002, ADR-012) so older/newer host-shell pairs safely degrade to `R = 0`. (Historical note: bit 7 referenced in PDR-002 is now `ZAN_INVAR_CAP_OMNIBOX_DELTA` in `zan_invar_abi.h`.)
- **Why**: The retired `#471/#474/#475` icon rail failed because it hijacked expanded width to a static 60pt column without hover-flyout or a top address bar, and exploded settings with Left/Right placement. Gating collapsed icons on an active native Top Address Toolbar and reusing the existing Arc flyout card eliminates those conflicts and keeps a single left-edge sidebar architecture.
- **Consequences (Real-Window Go/No-Go Gate)**: Because Arc's wide sidebar renders Favorites as a 2–3 column grid and Split View side-by-side whereas the `52 DIP` rail stacks them vertically (up to ~168 DIP vertical delta with 6 Favorites + 1 Split pair), **the user-facing Settings toggle must NOT be exposed until real macOS and Windows Chromium windows pass live verification** across 0/6/9 Favorites, Split View, long lists, fast click, hover-and-click, drag-to-reorder/split, rapid reverse, RTL, DPI scaling, fullscreen, and Windows Snap/static-strip fallback without mis-clicking a shifted tab on a stationary pointer. Masking shift bugs via swallowed first clicks, hidden-target redirection, or inflated hover delays is explicitly forbidden; if real-window feel fails the gate, stop at the dev-flagged prototype rather than shipping a degraded setting.

## PDR-009 — Basic Widevine L3 via Chromium Component Updater (no bundled CDM, no VMP)

- **Status**: Accepted · **Date**: 2026-12-23 · **Ref**: `engine/gn/common.gn`, `ui/scripts/check-pr-budget.sh` (rule 4a), `README.md`, `site/public/about/index.html`
- **Supersedes**: PDR-004 (Widevine DRM clause only)
- **Decision**: Enable `enable_widevine = true` in `engine/gn/common.gn` so Chromium's Component Updater dynamically fetches the Widevine L3 CDM at runtime (`enable_widevine_cdm_component = true`). Because Zan builds without Chrome branding, `bundle_widevine_cdm = false` and `enable_widevine_cdm_host_verification = false` remain off: Zan ships zero closed-source CDM binaries and performs no commercial VMP signing. This supports L3 audio/video sites such as Spotify Web. Strong DRM / VMP sites (such as Netflix and Disney+) and all other permanent exclusions in PDR-004 (built-in ad blocker, 1Password onboarding UI, Chromium binary size slimming, and migrating legacy user-data directories) remain permanently out of scope.
- **Why**: Basic L3 playback covers everyday web audio/video (such as Spotify Web) via a single upstream GN flag, without shipping proprietary binaries or taking on VMP licensing overhead.
- **Consequences**: `ui/scripts/check-pr-budget.sh` rule 4a allows only `enable_widevine = true` in `engine/gn/common.gn` and continues to block bundled CDMs, VMP host verification (`enable_cdm_host_verification` / `enable_widevine_cdm_host_verification`), `is_chrome_branded`, `is_chrome_for_testing_branded`, custom CDM downloaders/URLs, tracked CDM binaries, and any other `widevine` references in `engine/`, `scripts/`, or `ui/`. Takes effect on the next macOS and Windows Chromium host rebuild; the next macOS warm-tree host cut must pass `--allow-args-change` (forwarded as `gen-args.mjs --force` through `release-cut.mjs cut-hosts`, `ensure-mac-host.mjs`, and `build-mac-host.mjs`) because adding `enable_widevine = true` updates `args.gn`.

## PDR-010 — Mixed DRM Tab: strong-DRM playback in a system engine container inside the same tab

- **Status**: Proposed · **Date**: 2026-12-24 · **Ref**: `docs/mixed-drm-tab.md`, `engine/overlay/chrome/browser/ui/zan/zan_drm_tab_policy.h`, `engine/overlay/chrome/browser/ui/zan/zan_drm_tab_state.h`, `engine/overlay/chrome/browser/ui/zan/zan_drm_container_host.h`
- **Supersedes**: Nothing while Proposed. If the owner accepts it, it supersedes only the clause of PDR-009 that keeps strong DRM / VMP sites permanently out of scope, and PDR-009 is then marked `Superseded in part by PDR-010` with its text left intact.
- **Decision (proposed)**: Zan keeps its own Chromium with the dynamic L3 baseline of PDR-009 for everyday browsing. A tab that needs platform-verified DRM (Netflix, Disney+ and the like) switches, inside the same tab, to a container backed by the operating system's own engine: `WKWebView` (FairPlay) on macOS and `WebView2` on Windows, both behind one `DrmContainerHost` contract and one per-tab state machine. Linux stays on Chromium. Zan still ships no closed-source CDM and does no VMP signing, so rule 4a of `ui/scripts/check-pr-budget.sh` is unchanged.
- **Why**: On 2026-12-24 the owner's instruction included the words "开个 subchat 继续分别做双引擎实现" (open a subchat and continue the dual-engine implementation on each platform). Everything else in this entry is the design carried over from the 2026-12-23 work and is not the owner's wording.
- **Acceptance**: Only the owner's explicit decision moves this entry to `Accepted`. Nothing else does: not a merged PR, not passing verification.
- **Open, for the owner to decide before the feature is turned on**:
  1. Whether the default set of dedicated sites (nine domains in `kDefaultDedicatedStreamingDomains`) switches the whole site by itself.
  2. The user-visible cost that Chrome extensions do not run on a page shown in the container.
  3. How far sign-in state travels: which cookies cross between a Profile and its container, and in which direction.
  The wording and look of the prompt and of the active-container indicator are released by the UI owner from rendered images. One constraint on the wording: declining a whole-site prompt keeps this tab from switching to that site by itself afterwards, so the choice must say "this tab, this site", not "this time" or "this video only".
- **Consequences**: Until those are decided the master switch (`DrmRoutingConfig::enabled`) is off by default, and merged code changes nothing a user can see or do: no site is classified, no tab routes, prompts, or creates a container. With the switch on, a tab that never needs the container still pays nothing (no system engine created or warmed, no native view attached, no `MultiContentsView` clipping, split, focus or shortcut path changed), any container failure or crash returns the tab to Chromium, and Incognito uses a non-persistent store that never exchanges cookies with a normal Profile.
