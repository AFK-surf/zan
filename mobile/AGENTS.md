# Zan Mobile (`mobile/`)

Independent Pion + Invar workspace for Zan on iOS and Android, isolated from desktop `ui/` and `ENGINE_INPUTS`.

## Architecture & Boundaries

- **Pure Pion + `invar-ui` (`packages/mobile_*`)**: Zero React/WebUI/DOM controls. The shell is `family_shell.pion`: one `mobile_ui::NavStack` (Spaces, the page over it, settings), a bar at the foot and one `MorphTray`, no tab bar; two panes only while the window is wider than tall. It has two styles, `MobileSettings.ui_style`, picked in Settings and turned live: **Family**, the default (`family_*.pion`), and **Tactile** (`retro_*.pion`), hardware you press. What a page does and keeps is written once, in `family_*`; a style only draws it (`family_styled`), and nothing of Tactile is drawn in Family. Settings are the same plain rows in both, their groups on dark plates in Tactile; all else of Tactile, every sheet, card, key, track and notice, is made of `retro_kit.pion` (keys, slabs, grooves, tracks, every colour and travel of them): gradients and inset shadows, never blur or glass; `family_cat.pion`'s cat is Tactile's alone and shows in a search (over its edge, looking down at the suggestions while something is typed), a Space with no tabs and Incognito's plate, never over a page. Words are in the system's own face, no font file shipped. All UI builds on `mobile_ui`, `mobile_tokens`, `invar_icons`, and real `ui::NativeView::browser` (WKWebView on iOS, Android WebView on Android).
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
