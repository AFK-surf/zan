# Zan

Run before every PR:
- `bash ui/scripts/check-pr-budget.sh`
- `bash ui/scripts/verify-native-ui.sh`

Irreducible rules (not mechanically checkable locally):
- **Decisions**: Read `docs/decisions.md` before changing architecture, packaging/release, or product interaction shape; never revert an `Accepted` decision without explicit owner approval and a superseding entry.
- **Git**: Single commit authored/committed as the requesting `AFK-surf` org member (never hardcoded to one owner or a bot; single-line subject, no body or `Co-Authored-By`); merge via GitHub Merge Queue (`enqueuePullRequest`; never `--squash`, never `HEAD:`, never force-push `main` or move `v*` tags).
- **Clean-room & releases**: Never copy code from Kaze or restrictive browsers. Batch C++ changes into one GCP Windows build (destroy VM + disk after); never publish live releases or R2 `latest.json` without explicit owner approval.
- **Review**: 1 domain per PR; freeze & split (`CIRCUIT_BREAK`) on 2 consecutive P1 rounds in the same subsystem or any P0/P1 after R4; label evidence `Real Chromium <ver>` vs `Mock host`.
- **Reference & real-window parity**: Never invent UI or interaction designs from scratch—inspect real Arc or Zen (`github.com/zen-browser/desktop`) source/captures first (trigger zones, motion, layout coupling, and what NOT to draw). Any feature coupling chrome with web pages (drag-to-split, sidebars, overlays) must integrate with the real Chromium `BrowserView`/`MultiContentsView` window view and be verified on a real browser window, never Mock-host canvas alone.
- **Infra boundary (zero silent workarounds)**: Never silently work around Invar or Pion gaps in Zan (e.g., Win32 `SetWindowSubclass` / macOS responder hooks, `#if IS_WIN` show/present inversions, `in_present_now_` re-entry guards, `at_moment(+1.0)` layout waits, hand-rolled JSON codecs, fake-inert disabled bypasses, or cross-widget slot reclaim rings). Before adding any platform/runtime/compiler workaround: (1) check invar/pion HEAD for an existing first-class primitive; (2) align ownership and tracking with the Invar/Pion coordinator first; (3) any unavoidable P0 stopgap must carry `// INFRA-WORKAROUND(invar|pion): <root cause & exit condition>` and must never be copy-pasted into a second widget/module. Every pion/invar pin bump must retire newly superseded Zan workarounds, and every PR review must enforce this layer-ownership gate.
