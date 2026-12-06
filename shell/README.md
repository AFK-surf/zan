# Zan Shell

Arc-inspired desktop browser UI ported from Farview Shell 3 (`AFK-surf/farview`), built as a hot-reloadable WebUI bundle for Chromium M159 (`chrome://zan-shell/`) over `window.zan`.

## Features Ported from Farview Shell 3

- **Space-Tinted Frame & Theme Engine**: 1–3 point multi-stop Space gradients, procedural noise grain, intensity dial (strict >= 4.5:1 ink contrast clamp), per-Space appearance mode (`Auto` / `Light` / `Dark`), and all 14 curated Farview presets.
- **Arc Sidebar**: Top navigation row (`Back`, `Forward`, `Reload`, `Split View`, `Hide Sidebar`, `Hot Reload`), clean-host Address Capsule (`Site Controls` with `Bookmark` & `Boost`, single hover `Copy Clean URL`, `More`), 4-column Favorites grid with luminous Space-accent active ring, collapsible colored Folders, Pinned tabs, `Today` divider with hover `Clear` + `Undo` toast, 1:1 pointer drag-and-drop tab organization synced with Chromium `TabStripModel`, Mini Media Player, and bottom Instagram-style animated Space Carousel Bar.
- **Sidebar Modes**: `Create a Space` (3-card theme preview + embedded Theme Editor) and `Library` (`Media`, `Downloads`, `Spaces`, `Boosts`, `Archived Tabs` with 1-click restore).
- **Unified Cmd+K Command Bar (`⌘K` / `⌘L` / Address Bar / `⌘T` / `+ New tab` / `⇧⌘A`)**: Single unified entry point for URL navigation, new-tab creation, open tab switching, Spaces, bookmarks, history, built-in safe calculator, and the full action catalog—with a removable `Tabs` filter chip for `⇧⌘A` and Space-accent selection highlight.
- **Window-Level Overlay Foundation (`?surface=overlay` / `window.zan.openOverlay`)**:
  - When the Chromium host advertises capability `"overlay"` and mounts a centered transparent `views::Widget` WebView pointing at `chrome://zan-shell.top-chrome/?surface=overlay`, clicking the sidebar address bar, `+ New tab`, or pressing `⌘K` / `⌘L` / `⌘T` / `⇧⌘A` delegates to `window.zan.openOverlay({ kind: "cmdk", intent, scope, initialQuery })` so the full 640px unified Cmd+K floats across `BrowserView` instead of clipping inside the sidebar WebView.
  - Multi-WebView state (`Spaces`, `Folders`, `Bookmarks`, `History`, theme, and appearance) stays synchronized via `localStorage` `storage` events and `window.zan.on("overlay", ...)`.
  - On hosts without `"overlay"` (e.g. `engine` v0.2.2) or in standalone preview, `shell/` falls back seamlessly to rendering the unified Cmd+K in-place (full centered modal in wide viewports, compact layout below 640px).
- **Native Arc Peek (`window.zan.openPeek` / capability `"peek"`)**:
  - The Chromium host (`ZanPeekWidget`) previews a link in a real `views::WebView` (same Profile: cookies, logins, storage) inside a rounded floating card at ~84% of the content area, over a dimmed veil. Native control bar: `Open as Tab` (`promotePeekToTab`, moves the same WebContents into the tab strip), `Split View` (`openPeekInSplit`, native M159 Split View next to the active tab), `Close`. `Esc`, clicking the veil, or clicking back into the browser window closes it. Only `http://` / `https://` URLs are accepted.
  - Shell entry points when `"peek"` is advertised: `Shift+Click` on sidebar tabs / Favorites / bookmarks, `Shift+Enter` or `Shift+Click` on Cmd+K page results, `Open in Peek` in tab and Favorite context menus, and `⇧⌘P` / `toggle_peek`. Peek state arrives as `snapshot.peek`.
  - Hosts without `"peek"` (e.g. `engine` v0.2.2) keep every Peek entry point hidden. `MockZanBridge` implements the same contract for the standalone preview and tests.
- **Dual-Viewport Compatibility**:
  - **Chromium Host (`chrome://zan-shell.top-chrome/`)**: Connects to real `window.zan` injected by `ZanShellDataSource`, loads real favicons via `chrome://favicon2`, and obeys strict CSP (zero inline scripts).
  - **Standalone Browser Preview**: Falls back to `MockZanHost` and renders the full 1280×800 Farview Shell 3 desktop browser stage (interactive Split View, Arc Peek, Reader Mode, Boosts, Bookmarks Bar, Capture Sheet, and Toast) plus a preview toggle for 260px Chromium Sidebar mode and `?surface=overlay` preview.

## Commands

```bash
cd shell
npm install
npm test          # Run Vitest unit tests
npm run build     # Type-check & build into shell/public/ for Chromium hot reload
npm run dev       # Standalone browser preview at http://localhost:5173
node scripts/dev.mjs  # Launch prebuilt Chromium M159 host with --zan-shell-dir=shell/public
```
