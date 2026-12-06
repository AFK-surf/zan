# Zan Shell

Arc-inspired desktop browser UI ported from Farview Shell 3 (`AFK-surf/farview`), built as a hot-reloadable WebUI bundle for Chromium M159 (`chrome://zan-shell/`) over `window.zan`.

## Features Ported from Farview Shell 3

- **Space-Tinted Frame & Theme Engine**: 1–3 point multi-stop Space gradients, procedural noise grain, intensity dial (strict >= 4.5:1 ink contrast clamp), per-Space appearance mode (`Auto` / `Light` / `Dark`), and all 14 curated Farview presets.
- **Arc Sidebar**: Top navigation row (`Back`, `Forward`, `Reload`, `Split View`, `Hide Sidebar`, `Hot Reload`), clean-host Address Capsule (`Site Controls`, hover `Copy Clean URL` / `Bookmark` / `Boost` / `More`), 4-column Favorites grid with luminous Space-accent active ring, collapsible colored Folders, Pinned tabs, `Today` divider with hover `Clear` + `Undo` toast, pointer drag-and-drop tab organization synced with Chromium `TabStripModel`, Mini Media Player, and bottom Instagram-style animated Space Carousel Bar.
- **Sidebar Modes**: `Create a Space` (3-card theme preview + embedded Theme Editor) and `Library` (`Media`, `Downloads`, `Spaces`, `Boosts`, `Archived Tabs` with 1-click restore).
- **Unified Command Palette (`⌘L` / `⌘K` / `⇧⌘A`)**: Ranked open tabs, Spaces, bookmarks, history, built-in safe calculator, full action catalog, and URL/search fallback with Space-accent selection highlight.
- **Dual-Viewport Compatibility**:
  - **Chromium Host (`chrome://zan-shell/`)**: Connects to real `window.zan` injected by `ZanShellDataSource`, loads real favicons via `chrome://favicon2`, and fits all overlays cleanly inside the sidebar WebView with strict CSP compliance (zero inline scripts).
  - **Standalone Browser Preview**: Falls back to `MockZanHost` and renders the full 1280×800 Farview Shell 3 desktop browser stage (interactive Split View, Arc Peek, Reader Mode, Boosts, Bookmarks Bar, Capture Sheet, and Toast) plus a preview toggle for 240px Chromium Sidebar mode.

## Commands

```bash
cd shell
npm install
npm test          # Run Vitest unit tests
npm run build     # Type-check & build into shell/public/ for Chromium hot reload
npm run dev       # Standalone browser preview at http://localhost:5173
node scripts/dev.mjs  # Launch prebuilt Chromium M159 host with --zan-shell-dir=shell/public
```
