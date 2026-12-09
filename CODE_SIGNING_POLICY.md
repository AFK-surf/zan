# Code signing policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/).

## Team roles

All team members are required to use multi-factor authentication (MFA) on both GitHub and SignPath.

- **Committers and reviewers**: [AFK-surf Members](https://github.com/orgs/AFK-surf/people)
- **Approvers**: [AFK-surf Owners](https://github.com/orgs/AFK-surf/people?query=role%3Aowner)

All source code changes, build scripts, and GitHub Actions workflow changes are submitted via pull requests and reviewed before merge. Every release signing request requires explicit manual approval by an Approver.

## Build origin and signing scope

- All signed Windows release artifacts (`Zan-Setup-*-win32-x64.exe`, `ZanLauncher.exe`, `zan-updater.exe`, `zan_invar_shell.dll`, and `Uninstall.exe`) are built directly from public `AFK-surf/zan` commits in GitHub Actions (`.github/workflows/release.yml`).
- Zan's native GPU shell dependencies (`AFK-surf/pion` and `AFK-surf/invar`) are public MIT-licensed repositories pinned by exact 40-character commit SHA in `ui/deps.env` and `installer/deps.env`.
- Upstream Chromium (`//chrome`) binaries are included under Chromium's open-source licenses and are not misrepresented as separately authored binaries.
- Uninstallation is provided through Windows Settings (Installed Apps) and the bundled `Uninstall.exe`.

## Privacy policy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

When operating as a web browser, Zan connects to websites navigated by the user, user-selected search engines, Chrome Web Store extensions installed by the user, and Zan's signed release feed (`latest.json`) for update checks. Zan contains no proprietary telemetry and excludes Widevine DRM.
