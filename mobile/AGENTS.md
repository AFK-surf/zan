# Zan Mobile (`mobile/`)

Independent Pion + Invar workspace for Zan on iOS and Android, isolated from desktop `ui/` and `ENGINE_INPUTS`.

## Architecture & Boundaries

- **Pure Pion + `invar-ui` (`packages/mobile_*`)**: Zero React/WebUI/DOM controls. The shell is `family_shell.pion`: one `mobile_ui::NavStack` (Spaces, the page over it, settings), a frame of keys at the foot and one `MorphTray`, no tab bar; two panes only while the window is wider than tall. What it is made of (keys, grooves, tracks, the frame, every colour and travel of them) is `retro_kit.pion` alone: gradients and inset shadows, never blur or glass; words are in the system's own face, no font file shipped; `mobile_cat.pion`'s cat shows in a search (over its edge, looking down at the suggestions while something is typed), a Space with no tabs and Incognito's plate, never over a page. All UI builds on `mobile_ui`, `mobile_tokens`, `invar_icons`, and real `ui::NativeView::browser` (WKWebView on iOS, Android WebView on Android).
- **Zero UI/hostapi in `mobile_core`**: `packages/mobile_core` is pure Pion + `std/json` (omnibox, tab/archive state machine, sync models) with sub-second deterministic unit tests.
- **No silent infra workarounds**: Follow root `AGENTS.md` infra boundary rules. Report Invar/Pion gaps upstream first; any unavoidable P0 stopgap must carry `// INFRA-WORKAROUND(invar|pion): <root cause & exit condition>`.
- **Desktop isolation**: `mobile/deps.env` pins mobile's `PION_REV`, `INVAR_REV`, and `INVAR_UI_REV` independently of `ui/deps.env` and never touches `ENGINE_INPUTS`.
- **Incognito isolation**: Incognito tabs always use `persistent = false` on `NativeView::browser` and never enter persisted snapshots.

## Fast Checks

```sh
# Logic core (~seconds)
pionc test --locked mobile/packages/mobile_core

# Mobile app walking skeleton + mobile_audit gates
pionc test --locked mobile/packages/zan_mobile_app

# Full mobile workspace check before push
pionc fmt --check mobile
pionc check --locked --json mobile
pionc test --locked --json mobile
```
