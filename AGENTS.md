# Zan Repository Rules (`AGENTS.md`)

Rules for human contributors and AI agents working in `AFK-surf/zan`.

## 1. Identity & Git Hygiene
- **Commit Author & Committer**: Local commits must set both author and committer to the requester's identity (for repo owner Peng Xiao: `Peng Xiao <pengxiao@outlook.com>`).
- **Merging PRs**: Squash locally into a single clean commit authored by the requester and merge with `gh pr merge --rebase` so `main` preserves `Author: Peng Xiao` (GitHub's rebase merge API stamps the merge token as committer; never use `gh pr merge --squash` under a bot token, which overwrites `Author`).
- **Branches & Tags**: Never force-push `main`, never move published release tags (`v*`), and never push `HEAD:` without an explicit branch name.

## 2. Hard Product & Architecture Boundaries
- **No Widevine DRM**: Permanently excluded. Do not add Widevine build flags, downloaders, or backlog items.
- **Windows Installer Compression**: Keep Windows NSIS on `LZMA` (~151 MB). Do not switch to `zlib`.
- **Clean-Room Only**: Never copy source code from Kaze or other third-party closed/restrictive browsers.
- **Zero New React / WebUI**: Browser custom UI (sidebar, Cmd+K, Settings) and the Windows standalone installer use 100% Pion + Invar native GPU (`ui/`, `installer/ui/`). Do not write new React/WebUI code in `shell/` or embedded WebUI JavaScript in C++ (`kHostApiJs`); only deletions of legacy WebUI are permitted.
- **Upstream Chromium Patch Budget**: Keep `engine/scripts/apply-patches.mjs` within the authorized cap of **≤ 24 upstream Chromium files** (currently **20/24** after Stage 3C-2 removed legacy WebUI patches; reserve +2 for `3B-1` ATC and ≤ 2 for `3A-2`). Place new C++ features in `engine/overlay/chrome/browser/ui/zan/` instead of expanding string-anchor patches.
- **C++ Change Batching**: Batch C++ engine changes into a single wave. Pass `$0` local macOS M159 build + `gn check` + `node engine/scripts/verify-m159-patches.mjs` cold-apply & 2× idempotency + independent review before triggering a single ephemeral GCP Windows build (and destroy the VM + disk immediately afterward).

## 3. Release Discipline
- **R2 Engine & `.zdelta` Sync**: Can be iterated autonomously once verified.
- **Signed Official App Releases (`Release Zan` / `v*` tags / live R2 `latest.json`)**: Do not auto-tag or auto-publish official releases without explicit owner authorization. Always run a `publish_release=false` signed dry-run on the exact commit first, and test `zan-updater check --force --base-url <staging>` against an installed signed prior version before publishing live `latest.json`.

## 4. PR Scope, Review & Verification Gates
- **Single-Domain PRs & Hard R4 Circuit Breaker**: Keep each PR focused on 1 user-visible feature domain (target ≤ ~800–1,200 lines of non-test code). Label each review round `R<n>`. If the same subsystem surfaces P1 bugs for 2 consecutive rounds, or **P0/P1 findings remain after R4**, the reviewer must emit `CIRCUIT_BREAK` and the author must freeze, simplify, and split — **starting R5 while P0/P1 remain is forbidden**. Always ingest independent reviewer reproduction probes directly into repository tests. Before submitting any new Chromium hook, enumerate the upstream caller/input matrix and verify it with table-driven offline tests.
- **Verifier / Probe Changes & Cross-Language Wire Tests**: Changes to executable verifiers (`e2e-real-engine.mjs`, `probe-window-group.mjs`) must cite a real-engine run log justifying the change (no speculative verifier-only PRs without real-engine feedback). Any cross-language helper (ObjC/C#/C → JSON/IPC → JS/Go/Pion) must include a compiled producer → raw JSON → production consumer wire test before R1.
- **Pure C++20 Offline State Machines**: Any new concurrency, persistence, migration, or routing state machine must live in a Chromium-free pure C++20 module (`engine/overlay/chrome/browser/ui/zan/zan_*.{h,cc}`) with offline `-Wall -Wextra -Werror` unit tests wired into `ui/scripts/verify-native-ui.sh` (which must fail loudly if the C++ compiler is absent).
- **Candidate Real-Machine Sign-Off & Honest Evidence Labeling**: Code merge, CI green, and real-machine sign-off are distinct states. Closing a user-facing or OS capability requires recording immutable candidate/component/verifier SHAs, platform/DPI, action, and observed status (`PASS` / `FAIL` / `INVALID` / `NOT RUN` with applicable denominator). Always verify changes to default behavior, persistence, overlay surfaces, or host IPC against the **real prebuilt Chromium M159 engine** (`node engine/scripts/e2e-real-engine.mjs`, zero `--zan-invar-ui` flag, asserting `zanShellTargets === 0`), and label screenshots/logs explicitly as **`Real Chromium <version>`** or **`Mock host`** (distinct SHA-256 hashes, visually inspected).
- **Zero Secrets / Zero PII**: Never commit real tokens, signing keys, employee emails, or customer data in code, tests, fixtures, or PR descriptions.
