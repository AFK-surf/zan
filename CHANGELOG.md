# Changelog

All notable changes to **Zan** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and desktop release notes are published at [zan.bz/changelog](https://zan.bz/changelog).

## [Unreleased]

## [0.6.16] - 2027-01-01

### Added & Improved
- **Native GPU permission prompts (#1892, #1896, #1898, #1899, #1902, #1915, #1920, #1929, #1931, #1936, #1944)**: Uses Zan's native GPU permission prompt card for supported permission requests (retaining native fallback for Web App, embedded, and quiet prompts), with camera/microphone device picker, preference ranking, live mic level meter, 52pt unclipped shadow room with dual-OS outer-ring click-through, dark-mode Liquid Glass contrast, PiP occlusion guard, cross-platform same-family activation cooldown fix (refs #1927), and strict `zan-gpu` single-click real-browser smoke gate.
- **Desktop English & Simplified Chinese localization (#1894, #1897, #1900, #1901, #1903, #1906)**: Adds reactive `en` / `zh-Hans` localization across desktop browser UI surfaces (including Boost editor, Site Controls, Settings, and permission prompts) with live language switching and cross-restart persistence via `zan.ui_language` in Local State, and initializes installer and updater windows from the system locale (or `ZAN_UI_LOCALE`).
- **Multi-profile single-account Sync enabled by default (#1921, #1923, #1924, #1928)**: Enables `kZanMultiProfileSync` by default (`--disable-features=ZanMultiProfileSync` kill-switch preserved) so optional Sync covers multiple isolated local profiles under one Google account, fixes Sync toggle off-to-on recovery and post-restart Settings visibility, and upgrades five-scope real-browser E2E to test default-ON staged switching.
- **Sidebar, Site Controls & GitHub Live Folder polish (#1908, #1909, #1911, #1913, #1917, #1922)**: Moves toolbar extension overflow into Site Controls (removing the standalone puzzle button), adds a persistent sidebar Settings gear with Space menu fallback and footer tooltips, shows recovery actions for GitHub Live Folder errors, keeps live folder caches strictly local on device, speeds up `trace.settings_gear` real-browser smoke by 89.7% on macOS, and adds dark-launched Live Pages UI gated behind `livePagesV1`.

### Fixed
- **Reliable first click on Windows permission prompts (#1936, #1944, refs #1934)**: Synchronizes Windows remote input view bounds after widget layout and avoids resetting the 500ms anti-clickjacking cooldown on 0px no-op anchor or bounds callbacks (including fractional DPI rounding), so the first click on an inactive permission card registers reliably.
- **Little Zan download feedback (#1907, refs #1904)**: Restores download flight animation, dock button visibility, and toast feedback for Little Zan windows.
- **Native bubble anchoring & Windows test stability (#1889, #1895, #1914)**: Anchors remaining native Chromium bubbles to Zan address surfaces and settles window layout/DWM frames in Windows padding pixel tests.

### Engine
- Rebuilt `darwin-arm64` (`b450a277`, `160.9 MiB` / `168,680,025 B`) and `win32-x64` (`b450a277`, `211.1 MiB` / `221,363,713 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.16-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.13] - 2027-01-01

### Fixed
- **Lower idle and tab-burst CPU/GPU overhead (#1878, #1879)**: Throttles background favicon sync on inactive tabs while flushing deferred icons before overlay pushes, coalesces rapid selection-only tab bursts without delaying single clicks, and paces Windows remote GPU unpause wakes after present to prevent spin loops.

### Added & Improved
- **Optional multi-profile Sync staged switching, cross-profile Space moves, and display names (#1860, #1863, #1865, #1870, #1873, #1876, #1877, #1880)**: Wires cross-profile "Set Space Profile" moves to the Sync helper, adds staged account switching and post-commit pause recovery, synthesizes baseline multi-profile `index.json` safely, converges host profile display names in the Sync engine, and adds dev-only isolated loopback OAuth support (unconditionally disabled in official builds). Multi-profile Sync remains off by default.
- **Faster desktop CI & governance (#1869, #1875, #1882, #1883, #1884, #1885, #1886)**: Shares browser sessions across stateless `extended_smoke` cases (`Browser darwin-arm64 / desktop` down from `195s` to `123s`, `-36.9%`), isolates multi-profile Sync real-browser E2E accounts, and aligns CI classification and review-seat gates.

### Engine
- Rebuilt `darwin-arm64` (`c389a9fa`, `160.8 MiB` / `168,601,882 B`) and `win32-x64` (`c389a9fa`, `211.0 MiB` / `221,275,092 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.13-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.12] - 2026-12-31

### Fixed
- **Collapsed sidebar hover recovery on Windows and macOS (#1856, #1859, fixes #1854)**: Keeps the sidebar surface bounds synchronized across layout and visibility transitions so hovering the left edge in collapsed mode no longer reveals an empty shadow frame, clears stale hover state on collapse, and aligns Windows remote surface pause gating with macOS.

### Added & Improved
- **Optional multi-profile Sync foundations (#1851, #1853, #1858)**: Adds async local profile provisioning, ownership-aware cross-profile Space moves in the Sync helper with monotonic pending-move ledger hardening, and `--login-hint` backend support. Multi-profile Sync remains off by default.

### Engine
- Rebuilt `darwin-arm64` (`2d5c6946`, `160.7 MiB` / `168,537,793 B`) and `win32-x64` (`2d5c6946`, `210.9 MiB` / `221,199,367 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.12-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.11] - 2026-12-31

### Added & Improved
- **Smoother sidebar under heavy tab bursts (#1829, #1833)**: Coalesces burst tab-strip updates and skips loading-only metadata churn, and throttles background tab snapshots to 200ms with fast preemption so active-tab switches stay responsive.
- **Optional multi-profile Sync foundations & safe remote-delete unlink (#1813, #1821, #1826, #1832, #1834, #1839, #1848)**: Shares one set of Sync settings across profiles with one-time migration, a unified `16 MiB` sync-message cap, and startup deferral recovery. Removing a profile on another device stops Sync for that profile and keeps its local data. Sync remains off by default.
- **Release pipeline & CI reliability (#1824, #1825, #1827, #1830, #1836, #1838, #1842, #1845, #1847, #1849)**: Improved release checks and expanded Sync testing on macOS and Windows.

### Engine
- Rebuilt `darwin-arm64` (`91cd34a8`, `160.7 MiB` / `168,512,692 B`) and `win32-x64` (`91cd34a8`, `210.9 MiB` / `221,158,050 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.11-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.10] - 2026-12-30

### Added & Improved
- **Streamlined Settings → Sync (#1812)**: Simplifies **Settings → Sync** to a single two-row card — Google account with **Sign Out**, and a single **Sync** switch with live status — with a dynamic footnote listing the active categories (preserving any category preferences previously turned off by existing users) and a bottom **Delete Cloud Data** action. Sync remains off by default.
- **Windows multi-window GPU memory headroom & fallback diagnostics (#1809, #1802)**: Raises the Windows Remote GPU `live_bytes` memory budget to 512 MiB to reduce fallback during multi-window sessions and dense text rendering, and reports diagnostic context to Sentry if the Windows Remote GPU circuit breaker falls back.
- **Little Zan focus & window open polish (#1793)**: On macOS, opening an external link in Little Zan avoids flashing the main window and closing it returns focus to the source app when appropriate (takes effect with the `0.6.10` engine hosts).
- **Updater busy & refusal safety (#1807, #1811)**: Stops the updater from writing `updater-status.json` when exiting busy (code 3) and enforces zero-byte modification of the install directory across all refusal exit paths.
- **Toolchain & internal foundations (#1816, #1810, #1808, #1815, #1817)**: Pins desktop Pion to `v0.4.0` (`abc8f487`), retires expired legacy-host fallback paths, advances optional Sync helper foundations, and splits Windows CI desktop regression suites for faster runs.

### Engine
- Rebuilt `darwin-arm64` (`c5248cbe`, `160.6 MiB` / `168,425,121 B`) and `win32-x64` (`c5248cbe`, `210.8 MiB` / `221,050,067 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.10-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.9] - 2026-12-30

### Added & Improved
- **Settings → Sync account avatar (#1762)**: Displays your Google account profile picture in the **Settings → Sync** header row with zero-layout-shift letter-circle fallback and a subtle edge ring in light and dark themes.
- **Desktop Space icon parity (#1780)**: Resolves all 200 mobile custom Space icon keys cleanly on desktop.
- **Windows multi-window & CJK text GPU atlas fix (#1801)**: Cuts the Windows remote GPU glyph atlas memory footprint by 8× via a compact non-square D3D11 atlas (`invar@fed52ca7`) so multi-window sessions and dense CJK tab titles stay well within the default 128 MiB GPU budget instead of triggering sidebar or top-toolbar fallback, and logs exact D3D11 error codes on replay failures.
- **Optional Sync reliability & cross-account isolation (#1770, #1771, #1772, #1776, #1779, #1796)**: Deduplicates offline-copied bookmark `zan_sync_id` values before export or removal (#1770); prevents legacy single-label Boost entries from resurrecting across sync inbox space patches (#1771); tightens avatar read cancellation guards during sign-out and teardown (#1772); consolidates account ownership and in-flight operation lifecycle into a single `LoginSession` state machine (#1776); clears per-profile `syncTombstones` and global space tombstones on sign-out and account switch with rollback on partial failure while serializing owner verification against account operations so previous accounts' deletion tombstones never leak into a newly signed-in account (#1779); and caches unchanged peer files across sync rounds in `zan-sync` to avoid redundant Drive downloads (#1796). Sync remains off by default.
- **Toolchain & UI runtime update (#1777)**: Updates Pion (`2e5f4ea7`), `pion-packages` (`75e17b81`, including `updater`/`zstd`), and Invar (`fed52ca7`) across desktop UI, sync helper, and updater.

### Engine
- Rebuilt `darwin-arm64` (`275fac55`, `160.6 MiB` / `168,412,118 B`) and `win32-x64` (`275fac55`, `210.8 MiB` / `221,047,304 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.9-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry). Delta from `0.6.8`: macOS `74.5 MiB` (`78,113,796 B`, 46.4% of full `160.6 MiB`), Windows `35.2 MiB` (`36,943,699 B`, 16.7% of full `210.8 MiB`).

## [0.6.8] - 2026-12-29

### Added & Improved
- **Faster, more reliable optional Google Drive Sync (off by default)**: Skips redundant same-bucket readbacks, adds resumable batch uploads and parallel Drive I/O, preserves transient 401 refresh errors, persists error state with redacted logs on 120s timeouts, and pulls before pushing with content-based bookmark deduplication on first sync to prevent bookmark trees from doubling on a new device.
- **Pin & tab restore reliability**: Connects `PinRestoreStateMachine` to sidebar pin transactions, tombstone cleanup, native `⌘⇧T`/`⌘Z` tab restore, and orphan cleanup.
- **Windows auto-updater reliability**: Replaces `icacls.exe` subprocesses with native Windows `advapi32` AppContainer ACL calls, classifies directory-swap access contention accurately as busy with failure-stage diagnostics, and dismisses the progress window before performing a single automatic UAC fallback install if the update service fails.
- **Accurate packaged version on About**: Seeds the packaged version at startup and preserves it during update checks, eliminating the `Development` flash on the About page.

### Engine
- Rebuilt `darwin-arm64` (`d2faaab1`, `160.6 MiB` / `168,399,951 B`) and `win32-x64` (`d2faaab1`, `210.8 MiB` / `221,045,123 B`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.8-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads to Sentry).

## [0.6.7] - 2026-12-29

### Added & Improved
- **Optional desktop Sync (off by default)**: Completes optional Google Drive Sync across all five desktop data categories — Open Tabs, Spaces (including Favorites, Folders, Pinned Tabs with default-space pins, Archived Tabs, and Boosts), History, Bookmarks, and Extensions — with in-browser Google OAuth sign-in, a streamlined single-row status and on/off switch in **Settings → Sync**, and improved offline and error recovery. Sync remains off by default.
- **In-place collapsed icon rail & Sidebar Position (Left / Right)**: The optional collapsed icon rail (**Keep Tab Icons When Collapsed**, still off by default) now grows in place on hover, and a new **Sidebar Position** setting moves the sidebar to the left or right edge. Icons sit centered in a 60pt channel around the 52pt rail, with smooth 8pt concave hover joins, Space tint parity, and drag-reorder, inline rename, and multi-select support inside the hover card.
- **Refreshed navigation icons & smoother sidebar motion**: Introduces new Back, Forward, and Reload arrow icons with follow-the-hand motion, restores the smooth 120ms tab close curve, and keeps the docked scrollbar aligned in the card gap in Split View.
- **HiDPI 2× extension icons & dynamic icon updates**: Extracts crisp 2× HiDPI extension action icons and updates extension icons and states dynamically.
- **Windows sidebar surface & legacy cleanup**: Clears the Windows sidebar surface transparently across shadow and motion regions, retires legacy non-remote Windows handles and helpers, and replaces onboarding pointer polling with event-driven listeners.

### Engine
- Rebuilt `darwin-arm64` (`6a69416a`) and `win32-x64` (`6a69416a`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.7-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads). Delta from `0.6.1`: macOS `132.1 MiB` (`138,501,150 B`, 82.3% of full `160.5 MiB`), Windows `96.6 MiB` (`101,261,499 B`, 45.8% of full `210.7 MiB`).

## [0.6.6] - 2026-12-28

### Added & Improved
- **Air Traffic Control link routing (#1616, #1622)**: Adds an Air Traffic Control rule engine and a management section in **Settings → General** to route external links opened from other apps on macOS and Windows into the Space or Profile matching your rules.
- **Windows custom shortcut recording (#1629, #1630)**: Routes keyboard chords directly to the native Settings recorder on Windows so custom shortcuts can be recorded reliably without falling through to browser commands.
- **Windows Peek header accessibility & status bubble polish (#1611, #1613, #1619)**: Makes Peek header buttons reachable by Windows screen readers and clears the link-hover status address bar as Peek opens.
- **Native GPU UI upgrade & Split View drag fix (#1582, #1636)**: Upgrades the native GPU UI toolchain to Invar `90c8a437` and Pion `v0.2.4` (`5bb3d4d6`), fixing Split View drag-and-drop reliability.
- **Optional Sync foundations (#1604, #1610, #1612, #1621, #1624, #1631)**: Adds cross-window pinned-tab transaction handling, pin/archive write guards, rollback helpers, and profile/space cleanup lifecycles (Sync remains off by default).
- **Updater & release infrastructure (#1627, #1628, #1633)**: Upgrades the updater's `zstd` dependency to `v0.3.3`, documents the 12-hour desktop-only release policy (ADR-018) with host-change extended smoke enforcement, and expands real-window smoke coverage for `0.6.5` features and Air Traffic Control routing.

### Engine
- Rebuilt `darwin-arm64` (`5294be30`) and `win32-x64` (`5294be30`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.6-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads). Delta from `0.6.1`: macOS `127.1 MiB` (`133,252,250 B`, 79.3% of full `160.3 MiB`), Windows `71.4 MiB` (`74,845,159 B`, 33.9% of full `210.4 MiB`).

## [0.6.5] - 2026-12-28

### Added & Improved
- **Custom keyboard shortcuts (#1596)**: Custom keyboard shortcuts configured in Settings now persist and take effect across both macOS and Windows.
- **Auto-archive inactive tabs (#1599)**: Adds an opt-in **Auto-Archive Tabs** selector in **Settings → General** (off by default, with `12h`, `24h`, `7d`, and `30d` options) to automatically archive inactive unpinned tabs while skipping active and pinned tabs, tabs playing media, and pages that ask for confirmation before closing.
- **Drag completed downloads out of Zan (#1602, #1608)**: Drag completed files directly from the sidebar Downloads popover or Library into Finder, Explorer, or other desktop apps on macOS and Windows.
- **Clean URLs on Super Copy & Mini Player play/pause (#1594, #1598)**: Automatically strips tracking query parameters on Super Copy and sidebar Copy URL/Links, and adds a play/pause button directly to the sidebar mini player card.
- **Peek & Split View polish (#1285, #1486, #1605)**: Unifies the Peek and Split View header, plays the opening transition in reverse on close, moves smoothly between Peek and Split View without a cut, and removes first-frame and close-frame visual glitches.
- **Crisper fractional-DPI menus, smoother sidebar & memory fix (#1592, #1601, #1603, #1606)**: Aligns fractional-DPI (125% / 150% / 175%) remote GPU layers to exact texture pixels for sharp context menus and overlays on Windows and macOS, widens the sidebar resize hit target to 8 DIP, restores smooth tab open/close transitions and middle-click close, and eliminates an overlay attach/detach memory retention cycle.
- **Optional Sync backend foundations (#1569, #1595)**: Adds sync metadata/tombstone persistence, fail-closed inbox validation, and `archivedTabs` LWW merge (Sync remains off by default).

### Engine
- Rebuilt `darwin-arm64` (`e49013cc`) and `win32-x64` (`e49013cc`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.5-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads). Delta from `0.6.1`: macOS `124.1 MiB` (`130,161,074 B`, 77.5% of full `160.2 MiB`), Windows `74.7 MiB` (`78,369,071 B`, 35.5% of full `210.3 MiB`).

## [0.6.4] - 2026-12-28

### Added & Improved
- **Windows software-rendering / `--disable-gpu` fallback**: Launching Zan on Windows without GPU acceleration (or under `--disable-gpu`) now cleanly restores Chromium's native vertical tab strip and native top toolbar/address bar without leaving dead sidebar space.
- **Optional Google Drive Sync (off by default)**: Adds the early-access Sync UI and desktop sync helper — including **Settings → Sync**, an **About → Early Access** opt-in toggle, **Library → Other Devices**, a sidebar footer recovery strip for sync errors or re-sign-in prompts (#1590), and a polished light/dark OAuth callback page. Sync remains off by default.
- **Windows & macOS visual, layout & stability refinements**: Aligns Windows 11 menu Acrylic translucency with native system menus, removes a 1–2px fractional-DPI side shadow seam beside the claimed sidebar on Windows, casts the web card shadow from both Split View panes while showing all Split View header buttons on hover and dimming the unfocused pane's address, vertically centers the Little Zan top bar strip (#1591), opens opener-retaining popups from Little Zan in real popup windows, and updates documentation and site copy.

### Engine
- Rebuilt `darwin-arm64` (`20b60612`) and `win32-x64` (`20b60612`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.3-m159.0.8154.113`, release profile). Delta from `0.6.1`: macOS `92.9 MiB` (`97,387,624 B`, 58.0% of full), Windows `41.9 MiB` (`43,902,476 B`, 19.9% of full). Versions `0.6.2` and `0.6.3` were not released.

## [0.6.1] - 2026-12-27

### Added & Improved
- **Real file previews in Downloads (#1503)**: The Downloads popover and Library now render real content thumbnails for system-supported images, videos, and PDFs (QuickLook on macOS, Windows Shell previews with a crash-guard blocklist on Windows), falling back cleanly to file-type icons when previewing is unavailable.
- **Hover-flyout Split View drag & smoother sidebar (#1470, #1478, #1487, #1493, #1498, #1499, #1507)**: Dragging a tab out of a collapsed hover-flyout sidebar to the page edge to open Split View keeps tracking the pointer cleanly even after the flyout closes on both macOS and Windows. Fixed macOS sidebar drag-reorder after closing a tab (#1470, bumping `invar` to `c21cd659`), removed the 15 DIP resize snap dead-zone for smoother sidebar width dragging (#1478), anchored the right sidebar while pinning on macOS and Windows (#1487), aligned Split View tab inner corners concentrically with their cards (#1498), and kept pinned tab titles synced with the live page title (#1499).
- **Windows Remote GPU UI, Acrylic popups, VSync stability & accessibility (#1465, #1492, #1497, #1500, #1501, #1506, #1514, #1531)**: Completed the unified Remote GPU UI cleanup on macOS and Windows (~14.9k legacy lines removed) and fixed a main-thread VSync observer self-reentrancy hang during `BeginMainFrame` on both macOS and Windows (#1531, #1532). Improved Windows System Playback rounded corners and fractional-DPI edge seams, restored docked page-card shadows at fractional DPI, enabled native rounded Acrylic backdrops for supported Windows 11 popups with automatic solid fallback, and exposed tab selection state (`SelectionItem.IsSelected`) for Windows accessibility tools.
- **macOS cold-start links, import polish & DMG refresh (#1463, #1464, #1481, #1484)**: Improved cold-start external link handling and Dock reopen on macOS (#1463), clarified required macOS privacy permissions when browser import is blocked (#1464), refreshed the import window artwork with a dusk card and Zan icon (#1484), and gave the macOS installer DMG its own branded window layout (#1481).
- **Extensions in standalone windows & Windows updater focus (#1482, #1489)**: Expanded extension query support (`tabs.query` / `windows.getAll`) for Little Zan and Peek windows (#1489), and raised the Windows "Updating Zan" progress window above normal desktop windows (#1482, takes effect for subsequent updates initiated from 0.6.1+).
- **Refreshed Invar icon set (#1525)**: Upgraded all 185 desktop and installer UI/Space icons to the latest `invar-ui` icon set, replacing proxy aliases for `handshake`, `suitcase`, `books`, and `school` with native icons.

### Engine
- Rebuilt `darwin-arm64` (`ada95594`) and `win32-x64` (`ada95594`, incl. `#1522`, `#1531`) release hosts on Chromium Stable `159.0.8154.113` (`0.6.1-m159.0.8154.113`, release profile, with macOS dSYM and Windows PDB symbol uploads). Delta from `0.6.0`: macOS `86.6 MiB` (`90,827,011 B`, 54.1% of full), Windows `62.7 MiB` (`65,794,846 B`, 29.9% of full).

## [0.6.0] - 2026-12-26

### Added & Improved
- **System Playback for protected video**: System Playback is on by default. On supported streaming sites, Zan can play protected video in the same tab using WKWebView with FairPlay on macOS or WebView2 with PlayReady or Widevine on Windows. Playback depends on the service, device and available system runtime. Windows video players can enter fullscreen directly from the tab.
- **Playback controls by site (#1424, #1427, #1439)**: If protected playback fails on an unlisted site, a prompt lets you choose whether to switch and remember your choice. Click the sidebar badge to open the System Playback status card. From the card or Site Controls, you can choose “Switch Back to Normal”, retry playback or forget a saved choice.
- **Windows installation and updates**: For all-users installs, the uninstaller and update files now inherit the correct folder permissions. The progress bar in Settings → About stays in place as the percentage changes.
- **Sidebar and menus**: Switching tabs in a large sidebar highlights the new selection faster. Pressing Escape returns focus to the control that opened a sidebar menu. Submenus stay open under the pointer as the parent list scrolls.
- **Spaces and Live Folders**: Live Folders catch up when you reconnect. Moving a Space to another Profile keeps archived tabs in order. Editing a folder or pin from the Library now opens the right Space and closes the Library before editing.

### Engine
- Rebuilt both darwin-arm64 and win32-x64 hosts at 6dde02da on Chromium Stable 159.0.8154.113 (0.6.0-m159.0.8154.113). For upgrades from 0.5.29, the macOS delta is 121.67 MiB versus 160.02 MiB for the full download (-24.0%). The Windows delta is 77.34 MiB versus 210.18 MiB for the full download (-63.2%).

## [0.5.29] - 2026-12-25

### Added & Improved
- **Live Folders in Spaces (#1292, #1294, #1358)**: **New Live Folder…** in a Space's menu can now create a folder backed by an RSS or Atom feed (refreshed every 30 minutes or on demand, fetched without cookies and parsed in an isolated process) or by your ten most recently updated open **GitHub Pull Requests** (using the active Profile's GitHub session). Cross-origin redirects, item links, and favicon fetches in RSS live folders are hardened against SSRF.
- **Spaces: per-Space search engine, Set Profile, Export into Folder & menu actions (#1284, #1289, #1290, #1291, #1359, #1364)**: A Space's menu now lets you pick a dedicated **Search Engine** for that Space without changing the Profile default, reassign a Space to another **Profile** (after confirmation, reopening its tabs in the target Profile), and **Export into Folder** to move a Space and its folders, pins, and rules into another Space with **Undo** (`Cmd/Ctrl+Z`) that preserves subsequent edits and restores moved subfolders cleanly. Right-clicking any inactive Space's icon now also offers **Rename…**, **Change Icon…**, and **New Folder**, switching to that Space and focusing the inline field automatically.
- **Split View: drag panes to swap or undock & adaptive header color (#1305, #1324, #1353)**: Dragging a Split View pane by its header now swaps sides with its sibling or drags the pane back out into the sidebar, and the Split View header tints itself to match the top edge of the page beneath it.
- **Downloads fly into the Library on Windows & settle in the Library (#1269, #1356, #1365, #1366, #1399)**: Downloads now fly into the Library on Windows by default too (removing the `--zan-win-download-flight` opt-in flag). Downloads held for confirmation or blocked by a scan or policy now explain why directly on their row in **Library → Downloads** with **Keep**, **Discard**, or **Review** actions (only offering **Keep** where Chromium supports keeping the file), and Chromium's native download bubble no longer opens on its own. While a download is waiting for a decision, the Library button shows an indicator dot, and a blocked download's toast displays an info icon instead of a checkmark.
- **Cascading side cards for Move to Folder and Move to Space (#1330, #1331, #1367, #1375)**: **Move to Folder** and **Move to Space** in tab and multi-selection menus now open as cascading cards beside the menu (sharing the Zan Menu's side-card layout), supporting nested folder levels, keyboard navigation (`→`, `←`, `Esc`), scrolling on long lists, sizing the side-card window to the actual folder count while keeping open cards level with their row, and reliable native glass material even when a pending frame is canceled.
- **Sidebar transitions, folder sheet animation, docked shadow & Library alignment (#1272, #1282, #1283, #1352)**: Keeps tab rows at a steady width while the docked sidebar slides open or closed, expands and collapses sidebar folder rows smoothly as one sheet instead of jumping, smooths the docked sidebar's left page-card shadow fade and removes the seam flash when pinning a floating sidebar on macOS and Windows, and aligns the Library search box and Boost switches with the rows below them.
- **Settings → General: Default Browser entry (#1400)**: Adds a **Default Browser** entry in **Settings → General** (included in the `0.5.29` hosts) with platform-accurate status and prompts (macOS system prompt and Windows Default Apps) and live refresh on window activation.
- **Page-first undo/redo & URL paste sanitization (#1392, #1387)**: Offers `Cmd/Ctrl+Z`, `Cmd/Ctrl+Shift+Z`, and `Ctrl+Y` to the active web page first (fixing canvas editors) before falling back to Zan's tab undo/redo, and sanitizes pasted line breaks in both the main Command Bar and Little Zan URL bar so URLs with trailing or wrapped newlines no longer appear blank.
- **macOS: instant rapid `Cmd+L` address bar focus (#1385)**: Eliminates rapid `Cmd+L` focus delay on macOS by routing `Cmd+L`, `Cmd+T`, `Cmd+K`, `Cmd+W`, and `Cmd+Shift+T` straight to `BrowserCommandController` without re-entering AppKit's menu key-equivalent scan.
- **Windows: startup first paint after uncloak & remote UIA focus preservation (#1383, #1384, #1406)**: Prevents Windows startup from staying hidden with zero first paint after the pre-show cloak lifts by waking Chromium's native window occlusion tracker after uncloak, preserves webpage keyboard focus on the Windows remote GPU host when opening **Zan Menu** via UI Automation and pressing `Esc`, and re-establishes active descendant focus when Chromium clears it upon removing sibling virtual nodes (such as Omnibox suggestions).
- **Windows: UAC-free machine updates via `ZanUpdateService` (#1351, #1360, #1374)**: Restores the minimal on-demand `ZanUpdateService` for machine-wide Windows installs (`C:\Program Files\Zan`), falls back to an elevated UAC prompt if the service exits without committing the update, and hardens the service's request inbox against exit-17 poisoning and write amplification. Fresh `0.5.29` Setup installs register `ZanUpdateService` and receive UAC-free updates starting with `0.5.29 → 0.5.30`; existing `0.5.27` installs upgrading to `0.5.29` take at most two more UAC prompts on the delta path (`0.5.27 → 0.5.29` via `0.5.27`'s updater, then `0.5.29 → 0.5.30` to install the service, becoming UAC-free from `0.5.30 → 0.5.31`), while a full-installer fallback registers the service immediately.
- **Windows: remote GPU accessibility hardening & multi-select recovery (#1333)**: Hardens UI Automation hit-testing, accessibility tree synchronization gating, and keyed virtual-child diffing on the Windows remote GPU host, and restores multi-select re-resolution.
- **Little Zan & Peek shortcuts (#1337, #1347)**: Adds missing keyboard shortcuts and a Copy URL toast to Little Zan and Peek, and fixes Windows remote `Alt+Right` and `Ctrl+F5` handling in standalone windows.
- **Suppress unanchored automatic Translate bubble (#1350)**: Stops Chromium's automatic Translate bubble from floating unanchored over web pages while keeping manual right-click **Translate to…** and follow-up updates to an already-open Translate bubble working as before.
- **First-run onboarding waits for GPU readiness (#1321)**: Delays the opening desktop warp until the GPU finishes compiling the 3D cat shaders so both appear together instead of the cat popping in late (falling back to Welcome if readiness takes more than 3 seconds).
- **Pion & Invar upgrades (`b50e8585` / `f239e912`) (#1234, #1354)**: Upgrades Pion to `b50e8585` and Invar to `f239e912` (building on `04aea662`), delivering pixel-snapped crisp 1px borders on 1× displays, retiring the previous Windows remote GPU workaround, and gating Windows warp and scrim rendering cleanly.
- **Groundwork, off by default — Mixed DRM Tab (#1257, #1295, #1301, #1306, #1309, #1318, #1362, #1363, #1368, #1380, #1382, #1389, #1390, #1393)**: Adds the platform-neutral Mixed DRM Tab controller, navigation/keyboard/geometry/prompt handling, cookie handoff and CHIPS partition reconciliation, private Windows container store cleanup, fallback-off-site rules, a shared `DrmInvarContainerHost` (macOS WKWebView and Windows WebView2) with C++-to-Pion JSON wire codec and Windows `ZanDrmInvarSurface`, and the `ZanDrmTabHelper` wiring policy layer. Chromium lifecycle hooks and the Invar DRM container surface are wired in behind the default-off preference `zan.mixed_drm_tab.enabled` (`false` by default) / `--zan-mixed-drm-tab` flag and are not enabled or user-visible by default in `0.5.29`.
- **Release, CI & security gates (#1340, #1341, #1344, #1345, #1346, #1348, #1349, #1355, #1357, #1361, #1373, #1391)**: Extends the PR approval gate to `updater/`, `installer/`, and `ui/native/`, enforces the `astra`/`neon`/`fable` review seat allowlist, and ignores non-PR 404 issue suffixes from commit subjects in the merge-queue approval gate; adds bidirectional `BUILD.gn` coverage checks for `engine/overlay/`, automatic re-runs of freeze-blocked PR redline checks on unfreeze, Windows executable version resource verification, a symmetric browser smoke tier with per-case timing and 4-hour patrol, debrittled real-browser tests, and an updated Windows release warm snapshot.

### Engine
- Rebuilt both `darwin-arm64` (`159.95 MiB`, `0.5.27 → 0.5.29` `.zdelta` `113.42 MiB`, `-29.1%`, built at `fbd8ff59`) and `win32-x64` (`210.10 MiB`, `0.5.27 → 0.5.29` `.zdelta` `75.93 MiB`, `-63.9%`, built at `fbd8ff59`) `0.5.29-m159.0.8154.113` hosts with the `release` GN profile (official PGO + ThinLTO) on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `b50e8585` and Invar `f239e912` (1 post-cut engine commit on main: `0a2360e8` — #1394, default-off Windows DRM `prepare_show` behind `zan.mixed_drm_tab.enabled=false`; ABI-compatible with `fbd8ff59` hosts, C++ changes ship in `0.5.30` hosts). Version 0.5.28 was not released.

## [0.5.27] - 2026-12-25

### Added & Improved
- **Windows: the sidebar and toolbar now run on the remote GPU host by default (#1173, #1300, #1307)**: On Windows the sidebar, toolbar and pop-ups are now drawn by the split remote GPU host by default (it was opt-in in 0.5.24). Where GPU compositing is unavailable or is lost while running, Zan falls back to the previous host; the address bar reports its text to screen readers through UI Automation's ValuePattern.
- **Windows: keyboard focus stays on the page, and Ctrl+N works from the sidebar (#1322)**: Clicking blank space, a tab row, a folder or the toolbar buttons no longer takes keyboard focus away from the web page; after going to an address from the Address Bar, typing and Space go to the page again; and Ctrl+N opens a new window while the sidebar or the Address Bar has focus.
- **Windows: a downloaded update installs the next time Zan is started (#1316)**: On a machine install (`C:\Program Files\Zan`), an update that was downloaded but never applied is now installed when Zan is next started, after a Windows administrator prompt; declining it starts Zan as usual and it is not asked again for that update. Before, it was installed only from **Restart to Update** inside the browser.
- **Undo on toasts (#1277)**: A toast that says something can be undone now ends in an **Undo** button: it restores the folder or Space just deleted, or reopens every tab closed by **Clear Today**.
- **Sidebar: drag a Space's icon to reorder Spaces (#1323)**: Dragging a Space's icon in the row at the foot of the sidebar now moves that Space to another place in the order.
- **Welcome animation renders faster (#1327, #1328)**: The 3D welcome animation shown the first time Zan starts does less work each frame on macOS and Windows.
- **Settings glass (#1279, #1278, #1302)**: On macOS the page behind Settings is blurred from the first frame instead of showing sharp text as the dialog fades in, a second sheet of glass keeps large bold text from showing through once it has settled, and opening **Import from Another Browser…** over Settings no longer leaves a Settings-shaped pane of glass behind.
- **Settings no longer flashes after closing (#1230)**: Pressing Cmd/Ctrl+T right after closing Settings could show the closed dialog and its dimmed backdrop for one frame; it no longer does, on macOS and Windows.
- **Sidebar: New Folder eases in (#1280)**: The New Folder and New Subfolder rows now open and close smoothly instead of jumping the list, and the list scrolls to the row only when it is out of sight.
- **Sidebar menus & screen readers (#1308, #1325, #1326)**: A sidebar menu card that is not on screen yet can no longer be reached by screen readers, the keyboard or clicks; this includes the Zan Menu, whose items could appear twice to screen readers for a moment while it opened on Windows, and the picture that follows the pointer while a tab or folder is dragged, which is now hidden from screen readers.
- **Groundwork, not visible yet (#1304, #1299)**: Adds the interface side of dragging a Split View pane by a grip in its header, which shows once a later host supports it, and corrects one rule of the Mixed DRM Tab state machine, which is not connected to the browser yet.
- **Release & build tooling (#1312, #1317, #1310, #1314, #1311, #1298, #1303, #1281, #1319, #1320, #1329, #1332, #1338)**: A release can now be published to a percentage of installs, and that percentage changed or the release paused afterwards; the Windows host build stops when `gn check` fails and prints all of it; a hung `git` can no longer hold the Chromium build lock; and the Windows browser suites stage and verify all three remote host libraries; on the remote GPU host the multi-select check is skipped until a follow-up.

### Engine
- Rebuilt both `darwin-arm64` (`159.84 MiB`, `0.5.25 → 0.5.27` `.zdelta` `93.42 MiB`, `-41.6%`, built at `b62b6e81`) and `win32-x64` (`209.94 MiB`, `0.5.25 → 0.5.27` `.zdelta` `74.15 MiB`, `-64.7%`, built at `b62b6e81`) `0.5.27-m159.0.8154.113` hosts with the `release` GN profile (official PGO + ThinLTO) on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `322fddc5` and Invar `a3241d66` (0 post-cut engine commits). Version 0.5.26 was not released.

## [0.5.25] - 2026-12-25

### Added & Improved
- **Downloads fly into the Library on macOS (#1231)**: Clicking a download link now sends a small badge from the click into the Library button, and the Library opens on Downloads next; Chromium's own download panel still appears for a file that needs a keep-or-discard decision or was blocked. On Windows this is off by default for now (`--zan-win-download-flight`) and Chromium's panel stays.
- **Peek opens from its link (#1239)**: The Peek card now grows out of the link you clicked and moves to the centre, and the pages behind turn see-through and shrink slightly instead of being covered by a veil, on macOS and Windows.
- **Space menu from the Space title (#1232)**: Right-clicking a Space title in the sidebar, or pressing the Menu key or Shift+F10 on it, now opens that Space's menu instead of Settings, and the menu no longer keeps the title lit while it is open.
- **Sidebar: type right away after New Folder or Rename (#1263)**: After choosing **New Folder**, **Rename…**, or **New Subfolder** from a sidebar menu, the inline field now takes typing at once; in 0.5.24 on Windows it had to be clicked again first.
- **macOS: Site Controls no longer opens invisible (#1266)**: Site Controls opened again within about 10 seconds of its last opening could come up invisible while still taking clicks; it now shows every time.
- **macOS: input-source and launcher tools no longer slow the browser (#1265)**: A helper app that only sets `AXEnhancedUserInterface` on the frontmost app (input-source switchers, input methods, launchers) no longer makes Zan turn on its complete accessibility mode and slow down.
- **Less background work (#1261)**: Zan no longer runs Chromium's stack sampling profiler, which sampled its own threads for a metrics upload Zan does not have; crash reporting is not affected.
- **Settings close button (#1275)**: The Settings close button now sits the same 16pt from the pane's top and side edges.
- **Packaged Google API key, crash upload address & debug symbols (#1264, #1273, #1267, #1270, #1274)**: Release packages now carry a Google API key that the engine reads at startup and the address crash reports are sent to, and macOS debug symbols are uploaded with each release.
- **Release & website tooling (#1262, #1255, #1256, #1258, #1268, #1250)**: The website now deploys from the live release feed with no manual step after a release and refuses a stale feed; the upgrade drill accepts the full package only where a delta was left out on purpose; and a Mac host build restores what the previous build left on record in the shared tree instead of refusing.

### Engine
- Rebuilt both `darwin-arm64` (`159.82 MiB`, `0.5.24 → 0.5.25` `.zdelta` `103.20 MiB`, `-35.4%`, built at `5519163c`) and `win32-x64` (`209.93 MiB`, `0.5.24 → 0.5.25` `.zdelta` `68.38 MiB`, `-67.4%`, built at `5519163c`) `0.5.25-m159.0.8154.113` hosts with the `release` GN profile (official PGO + ThinLTO) on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `322fddc5` and Invar `a3241d66` (0 post-cut engine commits).

## [0.5.24] - 2026-12-24

### Added & Improved
- **Windows: typing in web pages after a click (#1242)**: Fixes web page text fields on Windows that could not be typed into after being clicked; a click on the page now takes keyboard focus back from the toolbar, Split View header, or sidebar, and switching tabs from the sidebar hands focus back to the page.
- **Windows: 3D first-run onboarding on by default (#1241)**: First run on Windows now opens with the 3D onboarding by default (previously behind `--zan-win-onboarding`), keeps the browser window hidden until the opening is ready (with a fail-open watchdog), and puts keyboard focus on the Welcome card when it settles.
- **Windows: sidebar menus & Space tooltip (#1211)**: Opens sidebar pop-up menus and the Space switcher tooltip from the sidebar surface that is actually on screen on Windows, and closes them cleanly when that surface changes.
- **Native pop-ups for sidebar menus & Site Controls (#1210, #1215, #1218, #1219, #1207)**: Moves the sidebar's New (+), Favorite, and folder-item menus and the Site Controls panel into native pop-up windows, widens the pop-up shadow margin to 52pt so macOS Liquid Glass shadows are no longer cut off, removes the faint tint a pop-up left over the page, aligns context menu type and spacing with the system menu, and brings glass back to the Library's + button and menus.
- **Settings on native glass (#1217)**: Draws Settings on native macOS Liquid Glass and Windows 11 Acrylic, with an opaque Solid fallback.
- **Create a Space & toast polish (#1226, #1222)**: Sizes Create a Space after Arc's, fills its button with the theme color, redraws the Profile and theme icons, and opens it from the Library's +; the toast now fades and springs in, dips when the same message repeats, and has a clear edge on pale pages.
- **Folders: inline New Folder & Rename, pinned on move, one Delete Folder (#1221, #1220, #1233)**: New Folder appears in place where it will land and is named inline, and folders gain an inline **Rename…**; tabs moved into a folder are pinned, so closing one unloads it instead of deleting it; and the folder menu's last row is always **Delete Folder** and always asks first, as does the folder row in Settings.
- **Startup infobars, extension pop-ups & hover card flash (#1224, #1225, #1227)**: Suppresses Chromium's promotional startup infobars, keeps extension pop-ups anchored inside the browser window, and stops a native tab hover card from flashing over the address bar when closing a tab with macOS Keyboard navigation turned on.
- **Windows remote GPU host (opt-in, off by default) (#1212, #1214, #1228)**: Exposes the Zan Menu, routes the Space tooltip to the remote host, prewarms `zan_remote.dll`, and keeps a reused window hidden until a fresh frame is presented.
- **Release builds with official PGO + ThinLTO & release tooling (#1237, #1243, #1240, #1229, #1213, #1244, #1223)**: Release hosts are now built with Chromium's official PGO profile and ThinLTO; release tooling gains staggered single-platform host releases (`prepare --defer-host`), cross-profile host pin verification, a configurable cross-engine `.zdelta` base limit (default 3), and `pionc` preflight before host cuts; and Invar is upgraded to `a3241d66`.
- **Download fly-in animation groundwork (not visible yet) (#1245, #1246)**: Adds the badge drawing and pop-up plumbing for an upcoming download fly-in animation; nothing triggers it in this release.

### Engine
- Rebuilt both `darwin-arm64` (`159.82 MiB`, `0.5.23 → 0.5.24` `.zdelta` `115.20 MiB`, `-27.9%`, built at `52f3e8ac`) and `win32-x64` (`209.91 MiB`, `0.5.23 → 0.5.24` `.zdelta` `177.71 MiB`, `-15.3%`, built at `52f3e8ac`) `0.5.24-m159.0.8154.113` hosts with the `release` GN profile (official PGO + ThinLTO) on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `322fddc5` and Invar `a3241d66` (0 post-cut engine commits).

## [0.5.23] - 2026-12-24

### Added & Improved
- **macOS Widevine L3 signing & helper verification fix (#1196, #1197, #1202)**: Grants `disable-library-validation` to macOS utility helpers for dynamic Widevine L3 CDM loading and enforces fail-closed exact 11-item `Helpers/` entitlements and Team ID verification.
- **Pinned folder tab ordering, narrow 80 DIP sidebar & Space interactions (#1198, #1177, #1178, #1188, #1171, #1145, #1181)**: Keeps activated saved folder tabs in place without Library drag snap-back and anchors Split View slots; lowers the minimum uncollapsed sidebar width to 80 DIP with smooth 1-column top-row wrapping; adds Space icon right-click menus and sliding transitions when switching Spaces; and adds undo/redo for folder deletion with a toast while keeping remaining undone actions redoable after redoing a Space deletion.
- **UI & overlay polish (#1170, #1200, #1199, #1167, #1148, #1201, #1204)**: Switches the default icon pack to `invar-icons`, expands popup menu shadow margins to 24pt while removing double shadows on macOS Liquid Glass, prevents closed Settings from ghost-flashing on the next `Cmd+T`, shows deletion confirmation dialogs only in the overlay opened for them, matches Library text weights and window ground to the sidebar while restyling the new Space column, and upgrades Pion to `322fddc5` and Invar to `9e92aa16` (including the Liquid Glass transparent-surface fix).
- **Windows remote GPU host hardening (opt-in, off by default) & updater reliability (#1163, #1195, #1180, #1187, #1189, #1179, #1192, #1193, #1194, #1166)**: Builds, bundles, and signs the three Windows remote GPU DLLs while keeping remote GPU UI opt-in (`--zan-win-remote-gpu`, off by default), exposes the remote UIA accessibility tree with per-window root discovery, reattaches local surfaces cleanly on remote fallback, preserves IME state across focus/attach with encode-failure backoff and initial onboarding surface epoch synchronization, and retries transient file locks during Windows uninstall.

### Engine
- Rebuilt both `darwin-arm64` (`161.21 MiB`, `0.5.22 → 0.5.23` `.zdelta` `79.13 MiB`, `-50.9%`, built at `bc71a63e`) and `win32-x64` (`211.58 MiB`, `0.5.22 → 0.5.23` `.zdelta` `41.80 MiB`, `-80.2%`, built at `bc71a63e`) `0.5.23-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `322fddc5` and Invar `9e92aa16` (0 post-cut engine commits).

## [0.5.22] - 2026-12-23

### Added & Improved
- **Basic Widevine L3 DRM via Component Updater (#1126)**: Enables dynamic Widevine L3 CDM downloads on demand (`enable_widevine = true`, PDR-009; no bundled CDM).
- **Collapsed 52 DIP icon-rail sidebar (#1134, #1139, #1143, #1129)**: Adds an optional collapsed 52 DIP icon rail (PDR-008) with a **Keep Tab Icons When Collapsed** toggle under Top Address Toolbar (off by default).
- **Windows Zen-style dynamic curtain compact topbar (#1135, #1142, #1147, #1157)**: Replaces the compact header with a hover-revealed dynamic curtain topbar and native shadow on Windows.
- **Drag Favorites anywhere (#1114)**: Sorts Favorites by dragging within the grid, moves them out to Pinned, folders, or Today, and drops them at either edge of the page for Split View or outside the window to open a new one; tabs dragged into the grid now land in the slot where they are released.
- **Arc-style pinned tabs that keep their page and Profile (#1102)**: Pinned tabs show when they have navigated away and return with one click on **Back to Pinned URL**, add **Replace Pinned URL** and inline **Rename…**, reopen on their pinned page after unload or restart, and are saved with the Profile instead of the window.
- **Open saved folder items in place & download ID guard (#1108)**: Opens a saved folder item as a pinned tab inside its own folder without duplicating the row, and prevents download commands from being mistaken for pinned rows with the same ID.
- **Downloads right-click menu & Windows download crash fix (#1123, #1153)**: Adds right-click menus on recent downloads and Library rows, and upgrades Invar to `4654a6ed` to fix the Windows download-row right-click crash.
- **Native glass Space switcher tooltip & folder delete dialog (#1133, #1138, #1132)**: Hosts the Space switcher tooltip in a native glass popup and moves folder removal confirmation to the window dialog (matching Delete Space).
- **Tab close focus, faster close motion & closed-tab undo fix (#1124, #1136, #1137)**: Selects the adjacent upper tab on close, tunes tab close motion to 120 ms, and fixes `ShouldRecordClosedTabUndo` so closed tabs restore reliably.
- **Little Zan & Peek shared page host & direct-download auto-close (#1099, #1127)**: Gives Little Zan and Peek one shared standalone host aligned with Chromium `TabFeatures` (enabling external app links, web-modal dialogs, zoom, downloads, password autofill, and find in page), groups Little Zan with the main Zan icon on the Windows taskbar (`AFKSurf.Zan` AUMID), and auto-closes empty Little Zan/Peek windows on initial direct download.
- **Windows `Ctrl+Tab` MRU fix, Crashpad panic capture & Remote Host v2 (`SHADER|LAYER|MESH|GPU3D`) (#1125, #1151, #1111, #1130, #1144, #1149)**: Keeps `Ctrl+Tab` / `Ctrl+Shift+Tab` cycling smoothly after HUD focus, traps Pion panics via `__debugbreak` for Crashpad capture, guards Win32 HWND ops against remote handles, and extends opt-in Windows Remote Host v2 to `SHADER|LAYER|MESH|GPU3D` (off by default).
- **macOS system glass pop-up menus, Space theme color wheel, background update checks, steady favicons & faster onboarding 3D (#1096, #1098, #1107, #1101, #1112)**: Restores behind-window system glass (`NSGlassEffectView`, with an `NSVisualEffectView` fallback before macOS 26) under sidebar row, Space, and folder menus; links Space theme dots around a color wheel; adds periodic background update checks with retry backoff; keeps cached favicons visible while reloading (stale-while-revalidate); and cuts macOS onboarding startup wave build from 78.6 ms to 12.0 ms.
- **Reproducible macOS builds, R2 conflict preflight & toolchain upgrades (#1103, #1113, #1155, #1153)**: Makes macOS UI builds, bundle archives, and `libzan_remote.dylib` reproducible, adds pre-build R2 HEAD conflict preflight, and upgrades Pion to `9ca6e447` and Invar to `4654a6ed`.

### Engine
- Rebuilt both `darwin-arm64` (`161.21 MiB`, `0.5.19 → 0.5.22` `.zdelta` `98.86 MiB`, `-38.7%`, built at `ebec1fcf`) and `win32-x64` (`211.55 MiB`, `0.5.19 → 0.5.22` `.zdelta` `89.89 MiB`, `-57.5%`, built at `ebec1fcf`) `0.5.22-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `9ca6e447` and Invar `4654a6ed` (0 post-cut engine commits).

## [0.5.19] - 2026-12-22

### Added & Improved
- **Windows Compact Header clipping, corner rounding & side shadow (#1093)**: Fixes compact-mode webpage clipping, top-corner alignment, and side shadow clipping on Windows via native M159 `ui::Layer::SetClipRect` and shadow layer bounds.
- **Translucent theme corners & macOS empty-canvas shadow fix (#1087)**: Eliminates translucent 10 DIP corner artifacts on Aura, smooths macOS 4× MSAA corner edges, and prevents opaque macOS blank-page backdrops from covering inset corner shadows.
- **Arc-style `Ctrl+Tab` narrow-window overflow (#1090)**: Keeps all 5 full-size `Ctrl+Tab` cards cleanly overflowing narrow browser windows.
- **Windows onboarding watchdog & release automation (#1095, #1094, #1089)**: Hardens Windows 3D onboarding watchdog/timer recovery (opt-in, off by default), automatically triggers non-blocking `N-1→N` macOS/Windows upgrade drills after release publish, and adds CI regression guards.

### Engine
- Rebuilt `darwin-arm64` (`161.16 MiB`, `0.5.18→0.5.19` `.zdelta` `58.01 MiB`, `-64.0%`) and `win32-x64` (`211.47 MiB`, `0.5.18→0.5.19` `.zdelta` `47.07 MiB`, `-77.7%`) hosts for `0.5.19-m159.0.8154.113` at `12db678c` (`Chromium 159.0.8154.113`, `Pion e9451f7b`, `Invar 719a3cee`).

## [0.5.18] - 2026-12-22

### Added & Improved
- **Arc-style `Ctrl+Tab` MRU tab switcher (#1083, #1084, #1088)**: Adds an Arc-style recent-tabs switcher (`Ctrl+Tab` / `Ctrl+Shift+Tab`) with quick-tap instant toggle, hold-to-browse 5-card live webpage thumbnails, keyboard/mouse selection, native macOS Liquid Glass (`NSGlassEffectView` on `platform=0`) and Windows 11 Acrylic backing, and fixed full-size Arc cards across window widths.
- **Little Zan & Peek media and file controls (#1080)**: Adds HTML5 fullscreen, file chooser dialogs, and Picture-in-Picture support to Little Zan and Peek windows.
- **Menu rhythm, Zoom row & sidebar handoff polish (#1078, #1082)**: Tightens menu spacing and rebuilds the Zoom row in one consistent rhythm, and prevents the sidebar card from flashing while the host popup takes over a context or app menu.
- **Secondary window slot leak fix (#1085)**: Upgrades Invar to `719a3cee` so closing secondary windows preserves active window slots cleanly without leaking.

### Engine
- Rebuilt both `darwin-arm64` (`161.16 MiB`, `0.5.17 → 0.5.18` `.zdelta` `68.47 MiB`, `-57.5%`, built at `f45670c2`) and `win32-x64` (`211.45 MiB`, `0.5.17 → 0.5.18` `.zdelta` `23.81 MiB`, `-88.7%`, built at `f45670c2`) `0.5.18-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `e9451f7b` and Invar `719a3cee` (0 post-cut engine commits).

## [0.5.17] - 2026-12-22

### Added & Improved
- **macOS first-run onboarding & multi-browser import (#1023, #1024, #1025, #1026, #1027, #1044, #1045, #1048, #1050)**: Launches first run on macOS with a fullscreen Metal 3D sunset cat and opening light animation that transitions into Welcome and sequential multi-browser import in one window, serializes multi-source extension and scan transitions with state cleanup on Space switch, decouples welcome auto-show from `--no-first-run`, and gates Replay UI and About search by host capabilities.
- **Space-adaptive sidebar hover tooltips (#1072)**: Adds Direction C hover tooltips for sidebar tabs and controls that adapt their surface and contrast to the active Space theme.
- **App Menu cascading More Tools submenu (#1065)**: Replaces the inline page swap in the App Menu popup with a native hover-activated cascading **More Tools** submenu.
- **Tab close focus & hover sidebar persistence (#1049, #1062)**: Aligns post-close tab focus selection with Arc’s sibling-chain and spatial fallback rules, and keeps the hover-expanded sidebar open while context or transient pop-up menus are active.
- **Windows context menus, icon & Little Zan polish (#1074, #1058, #1067, #1046)**: Improves visual distinction of disabled rows and keycaps in Windows page context menus, replaces the cropped Windows app icon with the full sunset cat head asset, enables resizing Little Zan from its top edge, and handles Win32 virtual-key shortcuts in Little Zan’s unhandled-key callback.
- **Passkey & updater hardening (#1055, #1064, #1047, #1037)**: Declares macOS Bluetooth (`caBLE`) usage for passkeys, reuses the existing Windows machine-wide install root, stops the macOS **Restart to Update** loop while surfacing relaunch failure notices, enforces the Apple codesign anchor and downgrade guard on macOS updates, and takes ADR-011 busy-refusal revocations from verified updater state.

### Engine
- Rebuilt both `darwin-arm64` (`161.14 MiB`, `0.5.16 → 0.5.17` `.zdelta` `69.87 MiB`, `-56.6%`, built at `7d0e8e7a`) and `win32-x64` (`211.43 MiB`, `0.5.16 → 0.5.17` `.zdelta` `122.52 MiB`, `-42.1%`, built at `7d0e8e7a`) `0.5.17-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `e9451f7b` and Invar `2f860c18` (0 post-cut engine commits).

## [0.5.16] - 2026-12-21

### Added & Improved
- **Pinned tab discard stability & Arc close motion (#1022)**: Keeps pinned tab rows and hover state stable across Chromium tab discard without visual jumps, adds Arc-style symmetric 9% squeeze-and-bounce (245 ms) with a 140 ms `−` to `×` scissor morph when unloading an active pinned tab, smoothly archives unloaded/at-home pins in 125 ms, and restores the pinned URL on wake.
- **Windows 11 empty compact header backdrop (#1020)**: Exposes the Space backdrop transparently under the empty-page compact header and keeps card corner mask and docked sidebar shadow geometry synchronized across resize transitions.
- **macOS content fullscreen exit stability (#1013)**: Prevents `CHECK(tabstrip_bounds)` crashes when exiting video or webpage fullscreen with `Esc` by avoiding vertical tab strip reparenting in content fullscreen.
- **Windows machine updater status & icon refresh (#1018, #1019)**: Fixes already-running pre-ADR-011 `app-*` processes falsely reporting `up_to_date` after a machine-wide upgrade commits to `Application\`, and refreshes the Windows Explorer icon cache on machine install/upgrade commits and first per-user launch.

### Engine
- Rebuilt both `darwin-arm64` (`161.13 MiB`, `0.5.15 → 0.5.16` `.zdelta` `8.82 MiB`, `-94.5%`, built at `9d88c22f`) and `win32-x64` (`211.38 MiB`, `0.5.15 → 0.5.16` `.zdelta` `42.19 MiB`, `-80.0%`, built at `9d88c22f`) `0.5.16-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `77c3b899` and Invar `2484f030` (0 post-cut engine commits).

## [0.5.15] - 2026-12-21

### Added & Improved
- **Boosts 2.0 right-side floating overlay (#989, #991, #992)**: Redesigned Boosts panel and Site Controls section as a non-modal right-side floating overlay modeled after Arc Boosts 2.0, adding custom Boost renaming, 20 font stacks, saturation and color controls, and an in-page Zap element picker.
- **macOS last-window tab preservation & favicon startup speed (#998, #996, #997)**: Preserves tabs and pins when closing the last macOS window with a configurable window-close tab policy in Settings, adds a persistent per-profile favicon disk cache with fast startup prefetch, and persists macOS updater relaunch failures with restart UI feedback.
- **Windows 11 polish, shortcuts & reliable exit (#1005, #1006, #1004, #1003, #1002, #1001, #1000, #999, #995, #993)**: Fixes an 8-second Windows exit hang by upgrading Invar to `2484f030`; dismisses sidebar popups cleanly before forwarding browser shortcuts (`Ctrl+Shift+S`, `Ctrl+W`, `Ctrl+T`, `Ctrl+L`, `Ctrl+,`); brings native Windows 11 Acrylic to Little Zan; returns Windows machine installs to the standard `Application\chrome.exe` layout; eliminates first-frame sidebar backdrop flash and coarse compact header grain; aligns Windows caption buttons and removes duplicate top toolbar insets and icons; adds a standard Windows taskbar Jump List; and updates the Windows app and taskbar icon to a transparent tight-cropped cat head.

### Engine
- Rebuilt both `darwin-arm64` (`161.13 MiB`, `0.5.14 → 0.5.15` `.zdelta` `90.95 MiB`, `-43.6%`, built at `d6404e38`) and `win32-x64` (`211.37 MiB`, `0.5.14 → 0.5.15` `.zdelta` `77.74 MiB`, `-63.2%`, built at `d6404e38`) `0.5.15-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `77c3b899` and Invar `2484f030` (0 post-cut engine commits).

## [0.5.14] - 2026-12-21

### Added & Improved
- **Shell motion & sidebar interaction (#986, #985, #984, #981, #977, #971)**: Tightens shell motion curves and durations for a crisper, non-sticky feel across drag, expand, and collapse; fixes clicking the tab close `×` button after an idle hover frame; disables desktop mouse drag-scrolling in the sidebar; aligns 2× favicon padding; paints an opaque Space switcher tooltip on translucent sidebars; keeps Split View drag dwell armed on horizontal card overhang with a wider middle hotzone; and lays the recent downloads peek directly on the sidebar's own ground with no opaque backing block or hard edge.
- **Closed-tab undo/redo & Retina favicons (#983, #982)**: Records closed tabs in the per-window undo stack with `Cmd/Ctrl+Z` undo and redo support, and materializes lazy 2× `PNGImageSource` representations with Lanczos3 downscaling for sharp Retina/HiDPI favicons.
- **Library upgrades (#974, #970, #958)**: Renders real Space background effects in Library columns with full tab and folder interactions, adds a Liquid Glass `+` button with an inline placeholder column for creating a new Space, and remembers the last shown Library section per Profile.
- **Windows 11 frame, popups & shortcuts (#975, #976, #978, #980)**: Restores empty-page card corners, shadows, and compact bar cutouts; keeps DWM captions out of the compact frame and aligns compact header reveal on empty pages; suppresses the DWM frame around overlay popup shadows; and forwards modified clipboard shortcuts to Views in texture views.
- **macOS updater reliability (#959)**: Prevents `chrome_crashpad_handler` from blocking **Restart to Update** on macOS.

### Engine
- Rebuilt both `darwin-arm64` (`161.07 MiB`, `0.5.13 → 0.5.14` `.zdelta` `62.38 MiB`, `-61.3%`, built at `f9999834`) and `win32-x64` (`211.30 MiB`, `0.5.13 → 0.5.14` `.zdelta` `42.21 MiB`, `-80.0%`, built at `f9999834`) `0.5.14-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `77c3b899` and Invar `de9c9031` (0 post-cut engine commits).

## [0.5.13] - 2026-12-20

### Added & Improved
- **Windows interaction & sidebar fixes (#944, #945, #946, #955)**: Restores full-width hover reveal and keep-open for the Windows compact top bar (including mixed-DPI cross-monitor coordinates and a top-edge fling-out fallback), lets the hover-expanded Windows sidebar retract after clicking a passive area while keeping it open for inputs and transient menus, fixes Peek `Shift+Click` (`<a target="_blank">`), CJK IME `Shift`, and `kKeyDown` `Esc` handling, and fixes Windows close buttons that intermittently stopped working and lost the close-tab animation when several sidebar trees were mounted.
- **Sidebar, command bar & Little Zan polish (#915, #949, #950, #951, #952, #953, #954, #956)**: Tunes tab close/open motion to 280ms/240ms, matches Arc Semibold (600) input weight in the floating New Tab command bar, raises active Space contrast in dark mode, draws site icons without a backing plate, paints opaque context menus and routes the Space menu through a work-area-bounded popup overlay, draws the footer `+` button in the Semibold stroke, and makes Little Zan forward unhandled keys and reload on `Cmd/Ctrl+R`.
- **Crash reporting privacy & pipeline (#938, #942, #948)**: Adds a default-on "Send Crash Reports" switch to Settings (hidden on older hosts without crash reporting), wires Sentry Crashpad crash upload with command-line PII scrubbing and uploads disabled in headless/CI runs, and adds attempt-bound symbol upload to the release pipeline.

### Engine
- Rebuilt both `darwin-arm64` (`161.07 MiB`, `0.5.12-r2 → 0.5.13` `.zdelta` `70.24 MiB`, `-56.4%`, built at `6c589588`) and `win32-x64` (`211.28 MiB`, `0.5.12-r2 → 0.5.13` `.zdelta` `47.74 MiB`, `-77.4%`, built at `6c589588`) `0.5.13-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `edc8d48b` and Invar `df9364eb` (0 post-cut engine commits).

## [0.5.12] - 2026-12-20

### Performance
- **Windows cold-start D3D11 prewarm (#931 / `invar#2161`)**: Starts a joinable background thread after `AcquireProcessSingleton` to preload `zan_invar_shell.dll` and warm up the D3D11 device/pipeline off the browser UI thread, gracefully joins on `ProcessExiting`, and ensures deferred first-window attach registers UI heartbeat monitoring.

### Added & Improved
- **Windows pop-up menus with system Acrylic (#925, #922 / `invar#2152`)**: Switches Windows independent page and sidebar/host pop-up context menus from Liquid Glass to native DWM Acrylic with flash-free solid fallback when unsupported; macOS unchanged.
- **Win11 compact top bar, light Paper Acrylic & frame backdrop parity (#920, #927, #929)**: Scopes Windows compact top bar hover reveal/keep-open to the caption corner, enforces opaque compact header fill and caption-button layer alignment, blends Win11 light Paper Acrylic smoothly across Space swipes (including corner cutouts), and unifies `MultiContentsView` empty-tab and fullscreen split backdrop visibility between layout and sync.
- **Sidebar stability & Windows flyout docking (#921)**: Fixes a crash (`CHECK(current_motion_)`) when collapsing the sidebar on an empty tab and removes the 250ms translucent dock flash when pinning the Windows flyout sidebar.
- **Peek & `Cmd+T` palette (#919, #923, #930)**: Auto-opens cross-site links from Pinned/Favorite tabs in Peek, hardens `Shift+Click` and `Esc` handling, adds `Cmd/Ctrl+O` to promote Peek to a full tab, and aligns `Cmd+T` keyword matching, ranking, and Row 0 selection with Zen.
- **Windows machine-wide updater (#926, #928)**: Activates versioned Windows machine installs side by side and supports signed on-demand machine updates without UAC prompts.
- **M159 software-compositing crash fix (#936)**: Guards `VizProcessTransportFactory::SharedMainThreadRasterContextProvider()` against synchronous re-entrancy into `DisableGpuCompositing()` during `EstablishGpuChannelSync()` and returns the retried GPU channel host to callers on M159.

### Engine
- Rebuilt both `darwin-arm64` (`161.06 MiB`, `0.5.11 → 0.5.12` `.zdelta` `80.30 MiB`, `-50.1%`, built at `09256bd9`) and `win32-x64` (`211.26 MiB`, `0.5.11 → 0.5.12` `.zdelta` `64.63 MiB`, `-69.4%`, built at `09256bd9`) `0.5.12-r2-m159.0.8154.113` hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `edc8d48b` and Invar `99188b55` (0 post-cut engine commits).

## [0.5.11] - 2026-12-20

### Added & Improved
- **Unified `Cmd+T` / `Ctrl+T` palette & freed `Cmd/Ctrl+K` (#912)**: Consolidates the legacy `Cmd+K` Command Bar into the unified `Cmd+T` palette (adding word-prefix Space switching alongside all 24+ built-in commands) and removes `Cmd/Ctrl+K` shortcut interception and menu entries so web apps (Slack, Linear, Notion, GitHub, etc.) receive `Cmd/Ctrl+K` cleanly; retains `Cmd/Ctrl+Shift+A` Tab Search.
- **Windows Little Zan top bar & window dragging (#913, #914 / `invar#2138`)**: Mirrors the Windows Little Zan top bar around the native window controls—moving `Open in <Space>` and Copy URL to the left and placing the Profile tag beside Minimize/Maximize/Close with a left-aligned Space dropdown—and fixes Windows embedded child-window drag handoff so Little Zan, top bar, sidebar, and empty tab surfaces drag smoothly.
- **Sidebar drag-to-split & Space icon menu (#866, #886)**: Requires a 160ms linger in the middle band before arming drag-to-split (keeping quick drag-to-reorder crisp), collapses vacated slots during Split View previews with zero empty gap, renders opaque dragged cards over the sidebar ground in light and dark modes, and adds **Change Icon…** to the Space menu with an icon-anchored Liquid Glass picker.
- **Spaces, Split View, Little Zan & macOS overlay reliability (`b4b1fb13`, `a1772d1e`, `83667009`, `ef891b67`, `d2c7839d`, `80548865` / #896, `0f3d26ed`, `0f0b39a6`)**: Ships all post-`0.5.10` engine fixes—bidirectional active-tab and active-Space sync with per-Space active-tab memory, undo/redo when deleting a Space with a toast hint, split-undo neighbor tab anchor, keeping existing Zan windows behind the source app when opening links into Little Zan on macOS, auto-dismissing overlays before browser commands, discarding pre-hide stale frames on rapid macOS overlay reopen, steady Space header vertical position during collapse, and docked scrollbar gap alignment on empty placeholder tabs.
- **Chromium downgrade snapshot guard (#916)**: Disables Chromium’s enterprise downgrade user-data snapshot restore (`DowngradeManagerDelegateImpl::UserDataSnapshotEnabled() = false`) so cross-milestone switches never roll back user data to an older snapshot.

### Engine
- Rebuilt both `darwin-arm64` (`161.05 MiB`, `0.5.10 → 0.5.11` `.zdelta` `89.42 MiB`, `-44.5%`, built at `e42557e1`) and `win32-x64` (`211.25 MiB`, `0.5.10 → 0.5.11` `.zdelta` `41.70 MiB`, `-80.3%`, built at `e42557e1`) hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz`, paired with Pion `edc8d48b` and Invar `4c36ec6a` (0 post-cut engine commits).

## [0.5.10] - 2026-12-19

### Changed
- **Switched to Chromium Stable `159.0.8154.113` (`d5259508`)**: Moves Zan from pre-release Chromium `160.0.8195.45` onto the Stable `159` channel for production stability. **Upgrade note for existing `0.5.9` users**: downgrading from Chromium 160 to 159 resets Chromium's `Web Data` database (form autofill, saved payment cards, and custom search engines); bookmarks, browsing history, cookies, saved passwords, localStorage, extensions, and Spaces are preserved intact.

### Added & Improved
- **Translucent window backdrop**: Adds native macOS vibrancy and Windows 11 Acrylic translucent window backdrops with reduced-transparency and software-renderer fallbacks.
- **macOS UI responsiveness & anti-flash**: Keeps remote overlay GPU bindings and buffer pools warm while hidden, pre-shows remote overlay frames with a fail-open compositor lock, hides overlays synchronously on `Cmd+F`, routes overlay keyWindow menu commands directly to the browser, adds an incremental Omnibox delta channel to avoid card collapse while typing, and preserves VSync wakeups during settling animations.
- **Sidebar drag-to-split & Split View**: Lets dragged sidebar tabs follow horizontally with live row displacement and morph smoothly into a split card, uses compositor transform layers and static placeholders for zero-reflow Split View previews, replaces Chromium's split border/notch with an Arc-style 32pt split header, records drag-to-split in a per-window `Cmd+Z` / `Ctrl+Z` undo stack, and reduces UI main-thread overhead during drag.
- **Menus, Spaces & Library**: Rebuilds the macOS menu bar as `Zan | File | Edit | View | Spaces | Tabs | History | Window | Help`; redesigns the Windows/Linux Zan Menu with an in-place More Tools page plus Zoom, Full Screen, Print, and Exit; deletes Space tabs, folders, and metadata cleanly with a red Delete Space confirmation dialog; adds Space Rename, a trailing `+` button in Library Spaces columns, a Liquid Glass Space icon picker and context menus, quieter inactive Space glyphs in Light mode, and tighter sidebar foot/gap spacing.
- **Updater & reliability (#871)**: Shows a native `Updating Zan` progress window while relaunch applies an update, speeds up delta/SFX apply, and hardens Windows updater retries, failed-offer recovery, relaunch status reporting, and download stability.
- **Import, Omnibox, Downloads & Little Zan**: Prevents early `FinishRun` crashes and fixes Safari probe/expiry during import, seeds Omnibox TopSites on history import and live-queries fresh history, keeps concurrent active download rows in stable order, and draws Windows minimize/maximize/close controls in Little Zan's bar.

### Engine
- Rebuilt `darwin-arm64` (`161.0 MiB`, `0.5.9 → 0.5.10` `.zdelta` `145.6 MiB`, `-9.6%`, built at `3a9a2240`) and `win32-x64` (`211.2 MiB`, `0.5.9 → 0.5.10` `.zdelta` `185.1 MiB`, `-12.4%`, built at `cb40f0f4`) hosts on Chromium Stable `159.0.8154.113` (`d5259508`) hosted on `https://engine.zan.bz` (UI pins at both host cuts were Pion `b6a0dfb7` and Invar `930e3ac0`; shipped release UI libraries built at `3f6587e7` with Pion `d0e3fea1` and Invar `76c14e8f`).
- **Post-cut engine commits** (landed on `main` after the `0.5.10` host cut and not included in the `0.5.10` `darwin-arm64` or `win32-x64` host binaries; will ship in the next host rebuild): split-undo neighbor tab anchor (`b4b1fb13`), Little Zan window ordering behind source app on macOS (`a1772d1e`), undo/redo deleting a Space (`83667009`), steady sidebar header vertical position during collapse (`ef891b67`), docked scrollbar gap on empty placeholder tabs (`d2c7839d`), and bidirectional active tab and active Space sync (`80548865` / `#896`).

## [0.5.9] - 2026-12-19

### Added & Improved
- **Browser import (#781, #788, #790, #793, #794, #796, #797, #798, #800, #802, #814, #825, #826)**: Adds Firefox-family cookies, localStorage, and saved passwords; Safari bookmarks, history, cookies, localStorage, and Full Disk Access guidance; Chromium and Firefox form input history; Zen Browser workspaces, essentials, and pinned tabs; open and pinned tabs from Chromium and Firefox sessions; Chromium site permissions, custom search engines, autofill addresses, and pre-install extension storage copy; checks Chromium IndexedDB version for Arc, Dia, Vivaldi, and Opera; fixes Arc `%s` keyword searches hijacking their keyword.
- **macOS UI & performance (#823, #827)**: Eliminates the macOS remote UI 8ms wake delay, aligns continuous settling to compositor VSync, and overlaps SyncToken verification for crisp key and overlay response; fixes macOS remote overlay shadow clipping using each card’s explicit shadow outset.
- **Little Zan (#829)**: Opens new-tab and new-window links inside the Little Zan window itself.
- **Automatic Picture-in-Picture (#803)**: Enables Automatic Picture-in-Picture by default, with a Settings switch and a per-site permission row in Site Controls.
- **Window frame, tabs & sidebar (#786, #789, #804)**: Cuts the macOS web card with the window’s continuous corner curve, keeps the closing last tab active until it leaves the strip to avoid white flashes, and stops the sidebar resize bar where the web card’s corners begin.
- **Settings (#801, #811)**: Records keyboard shortcuts on raised keycaps and aligns Settings row buttons and single-line input fields.

### Engine
- Rebuilt `darwin-arm64` (`163.9 MiB`, `0.5.8 → 0.5.9` `.zdelta` `109.1 MiB`, `-33.4%`, built at `a463a02a`) and `win32-x64` (`212.1 MiB`, `0.5.8 → 0.5.9` `.zdelta` `115.9 MiB`, `-45.4%`, built at `2d0360af`) hosts on Chromium `160.0.8195.45` hosted on `https://engine.zan.bz` with Pion `b6a0dfb7` and Invar `04af5791` (#807, #810, #813, #819). Post-cut engine commits (Windows Microsoft Store Firefox import #824 and Little Zan window zoom/history #828, #831) will ship in the next host rebuild.

## [0.5.8] - 2026-12-18

### Added & Improved
- **Browser import (#750, #761, #766, #772, #779, #780)**: Extended browser import to Chromium-family browsers (bookmarks, history, cookies, localStorage, and IndexedDB) and Firefox-family browsers (bookmarks and history), with official browser icons for each import source.
- **Library (#769, #770, #771, #776, #777, #778)**: Shows each Space as an editable column inside a 416pt Library that replaces the sidebar and pushes the web page aside instead of resizing it, with drag-and-drop and column-menu Space reordering.
- **New Tab & empty canvas (#747, #783)**: Empty tabs no longer show an inline input field; the New Tab palette opens on demand centered on the whole window with a deeper shadow and an opaque light/dark ground over web pages.
- **Sidebar, menus & Spaces (#748, #751, #752, #756, #757, #760, #787)**: Right-clicking an open sidebar, Library, Site Controls, or Little Zan menu scrim dismisses it and opens the menu under the pointer at once; adds `Ctrl+1..9` (macOS) / `Alt+1..9` (Windows) Space shortcuts and Space tooltips showing Profile and shortcut; elastic-width overflow Space bar; synchronized Space swipe backgrounds; muted inactive emoji Space icons; breathing favicon loading skeleton; Liquid Glass Update pill.
- **Window frame, extensions & Little Zan (#723, #742, #749, #754, #759, #768, #774)**: Supports Arc-style window drag from top blank web content; draws the web card’s shadow on macOS and beside the docked sidebar; gives extension popups the Zan 12pt rounded frame, soft shadow, and hairline stroke; ships Little Zan permission prompts, editable top-bar domain, and open/close zoom animation; owns Windows shell dialogs by the root of member-profile windows.
- **Settings (#791, #792, #795)**: Gives Profiles and Spaces their own pages beside General, raises the light Settings window’s contrast for the pane, filter field, and selected page, and drops the outline from an off switch’s thumb in Light.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.45` (`113c1465`) with Pion `ccda76fd`, Invar `85603db2`, and a `0.5.6 → 0.5.8` macOS `.zdelta` patch (`142.3 MiB`; Windows uses the full `212.0 MiB` package). Post-cut engine fixes (Firefox cookies/localStorage #781, background last-tab close placeholder #786, Firefox saved passwords #788, sidebar resize bar corner inset #789, and Arc `%s` keyword search #790) will ship in the next host rebuild.

## [0.5.7] - 2026-12-18

### Added & Improved
- **New Tab palette (#739)**: Unified the New Tab palette geometry and frosted glass, added Space selection, and labels results that live in another Space.
- **Sidebar (#725, #730, #732, #733, #738)**: Switches Spaces on a horizontal mouse wheel, shows the tab close button without an enter animation, sharpens the active tab card’s contrast across themes, and sets tab titles, New Tab, Library and Create New at weight 500.
- **Space theme editor (#728)**: Added trackpad scrolling and haptic feedback to the Space theme editor and the Space swipe.
- **Address field (#737)**: Page actions take the field’s corner instead of a circle.
- **Little Zan (#724)**: Breathes a load pill under the domain in place of the full-width loading line and quiets the Profile tag.
- **Settings (#731)**: Names the Chromium Settings entry and adds it to the Command Bar.
- **Updater & installer (#706, #710, #712, #713, #729)**: Moved the release scripts and CI to the Pion updater and deleted the Go updater, retired the NSIS installer and the WebUI update paths, packs the Windows SFX with zstd `v0.3.0` at level 19, and clears `com.apple.quarantine` after a verified macOS bundle swap.
- **Website (#736, #740)**: Added the `/about` page and restored the Boost popover layout, font card padding and disabled key states.

### Engine
- Reuses the `0.5.6` `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`b67c1d17`) with Pion `ccda76fd` and Invar `8854b58d`; the Little Zan permission prompts (#723) and editable domain (#742) need the next host rebuild.

## [0.5.6] - 2026-12-17

### Added & Improved
- **macOS clipboard & text fields (#696)**: Fixed `Cmd+V` paste and `Cmd+C`/`Cmd+X` copy from text fields on the macOS remote GPU host (Invar `fbd9b024`).
- **Window & sidebar polish (#643, #675, #695, #701)**: Stopped laying out replaced native tabs, pruned them from the accessibility tree, and guarded pinned-tab collapse math; kept the empty page seamless with the Space background; placed the docked sidebar scrollbar in the gap beside the page card.
- **Little Zan (#645, #698)**: Draws on its Space’s frame, zooms out from the clicked link, and stays in front of a starting Zan window.
- **Boosts (#649)**: Loads custom CSS lazily only when needed.
- **Settings (#658, #670, #678, #681)**: Unified Settings switches, Theme picker, buttons, icon buttons, and download progress bar onto native `invar/lg` controls, and shows update errors directly beneath Updates.
- **Windows installer & updater (#671–#694)**: Ported Zan’s Windows one-click `Zan-Setup.exe` installer, `ZanLauncher.exe`, `zan-updater`, and single-file SFX packaging to pure Pion, verified end-to-end on Windows PF64 acceptance and SFX smoke tests.
- **Website (#669)**: Shows the mobile homepage browser tour as a scaled desktop window.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`b67c1d17`) with Pion `cc110ccf`, Invar `fbd9b024` and `0.5.5 → 0.5.6` `.zdelta` patches (`10.4 MiB` macOS / `16.2 MiB` Windows).

## [0.5.5] - 2026-12-17

### Added & Improved
- **macOS responsiveness (#640)**: Fixed a freeze that could last 1–2 seconds while scrolling or clicking. Remote GPU frames no longer hold on to the buffers Chromium uses to display the window.
- **Window corners on macOS (#641)**: The dimmed backdrops behind Settings and other dialogs now follow the rounded corners of the browser window.
- **Nested folders (#644)**: Organize sidebar folders inside other folders. Importing from Arc now keeps your folder hierarchy intact.
- **Settings (#647)**: The Folders and Extensions lists in General now render only the rows in and around the viewport, keeping scrolling smooth even with large collections.
- **Favicons (#646)**: At startup, Zan fetches icons for Favorites and expanded folders first and defers remote requests for collapsed folders.
- **Spaces (#642)**: The bottom of the sidebar now shows each Space’s icon. If the icons don’t all fit, Zan switches to dots.
- **Updater (#648, #650)**: The pure Pion implementation of the v1 update protocol now verifies Ed25519 signatures and hashes bundle trees. CI checks that its results match the Go implementation.
- **Website (`5be26f80`)**: The interactive browser tour now fits phone screens in both portrait and landscape.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`691145d1`) with Pion `434a5cd2`, Invar `c89e6f55` and `0.5.4 → 0.5.5` `.zdelta` patches (`9.9 MiB` macOS / `15.8 MiB` Windows).

## [0.5.4] - 2026-12-16

### Added & Improved
- **Shared GPU on macOS (#613, #615, #617, #626, #631)**: All seven native UI surfaces now share Chromium’s GPU process by default. Zan uses zero-copy CALayer compositing where available and keeps the last frame visible during resizing to prevent blank flashes. Removed the temporary GPU switches.
- **Little Zan (#581, #583, #600)**: Right-click a link and choose `Open with Little Zan` to open it in a separate small window. Choose a Space from the GPU-rendered top bar. To open links from other apps this way, turn on Little Zan in Settings. It’s off by default.
- **Top Address Toolbar (#589, #601, #605)**: The Arc-style address bar now sits in a frameless, GPU-rendered toolbar built into the browser window.
- **Peek (#597, #620)**: Peek opens without a header again. The card has 12pt corners and three round buttons floating along its right edge. Close it without a second confirmation.
- **Spaces & sidebar (#572, #575, #576, #580, #593, #609, #614)**: Adjust saturation and grain against a background that follows light and dark mode. The icon grid gives emoji more room, and popovers share a consistent shadow. Hover over a Space heading to reveal its menu button or click outside a popover to dismiss it. Removed the right-hand Web App Sidebar and the collapsed icon rail.
- **Windows & shortcuts (#610, #612, #618, #619, #622)**: Windows can shrink to 360 DIP with the sidebar hidden or 380 DIP with it visible, where content permits. On macOS, the traffic lights slide with the sidebar and return to position when you turn off the top toolbar. Fixed a crash when closing a window with the sidebar collapsed. Web pages now receive `F1` without opening Chrome Help.
- **Windows compositing & input (#565, #579, #584, #585, #595)**: Chromium now composites sidebar and empty-page textures by default. Clicks reach the page as the compact header slides away, and clicking the Arc import card no longer drags the window. Updated Pion and Invar and retired the Win32 texture input workaround for IMEs.
- **Favicons & Chromium experiments (#582, #596, #633)**: Zan can fetch icons by origin and display icons for `chrome://` pages and extensions. Disabled Chromium’s Canary field trial configuration at build time, along with `OmniboxEverywhere` and AIM.
- **Updater (#578, #632)**: Fixed update checks when macOS App Translocation launches Zan from a temporary location. Added the first pure Pion updater protocol package and tests against the Go implementation.
- **3D cat & website (#571, #588, #629)**: The new 3D cat icon supports native macOS appearances. Try Peek, Boosts, Library, Space themes and Arc import in the interactive homepage tour. Download links now load from R2 before the page appears.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`00a6dc52`) with Pion `434a5cd2`, Invar `c89e6f55` (#637) and `0.5.3 → 0.5.4` `.zdelta` patches (`12.0 MiB` macOS / `21.0 MiB` Windows).

## [0.5.3] - 2026-12-16

### Added & Improved
- **One-click Import from Arc (#505, #518, #524, #531, #532)**: Start from a new tab to bring over Spaces and their icons, pinned tabs, Favorites, bookmarks, settings, Boosts, routing rules, custom search engines and saved passwords. You can opt in to history, preview extensions and follow the import progress.
- **Private windows & Site Controls (#521, #529, #533, #537)**: Open a regular window or a dark Private (Incognito) window from the sidebar when policy allows. Open Site Controls to inspect the connection and TLS certificate, clear data for just that site or uninstall its web app (PWA).
- **Space editing & navigation (#522, #523, #528, #556)**: Rename a Space and choose from 89 icons in the sidebar, Library or Settings. Right-click below the tabs to edit the theme, create a folder, manage Spaces or delete the current Space. Hover over the Space header icon to reveal the collapse arrow, or use Scroll to Bottom to jump to the end of a long tab list.
- **Peek & cross-window dragging (#520, #526, #544, #549)**: Shift-click a link to open Peek at the pointer with its controls in a single 41pt header. Drag a tab out to see a page thumbnail and the destination window’s name, then drop it into another window or back into the original one.
- **Address bar, Library & menus (#527, #530, #558, #561, #566)**: Narrowed the address popover to 360pt and softened its shadow. Added Back beside Library search and removed All Downloads. Menus now follow Arc’s opening and closing timing, with page menus unfolding from the click point. Create New turns from + to × while open, and Reload spins once per press.
- **Toolbar & macOS shortcuts (#562, #564)**: Aligned the sidebar with the Top Address Toolbar and extended the Space theme behind it. On macOS, the traffic lights hide and return with the sidebar. Press `⌘S` to toggle the sidebar and `⇧⌘S` to save the page.
- **Page loading & empty windows (#534, #535, #540, #545, #563)**: Built-in pages wait for their modules before drawing to avoid a blank flash on refresh. The empty-window sidebar stays open and the search card hides under overlays. The address bar creates its suggestion popup on demand, and loading animations run only when a native tab or window icon needs them.
- **Windows input & compact header (#536, #541, #548, #555, #557, #559)**: Move the pointer anywhere along the top edge to reveal the compact header. It keeps its theme on empty pages, and closing the last tab leaves the floating sidebar in front. Shared texture views now receive focus, keyboard events and IME input.
- **Updater (#519, #552)**: Added a Pion updater core with signature verification and delta support. Updates now respect system proxies, resume interrupted downloads with HTTP Range requests and report network failures more clearly.
- **Sunset cat & website (#539, #543, #546, #547)**: Introduced the sunset cat logo on macOS, Windows and the web. The new homepage offers an interactive browser tour and explains that Zan requires no account and includes no AI.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`6f4c77c9`) with Pion `7c524510`, Invar `0c10e05c` and `0.5.2 → 0.5.3` `.zdelta` patches (`11.7 MiB` macOS / `20.9 MiB` Windows).

## [0.5.2] - 2026-12-15

### Added & Improved
- **Full-sidebar Space creation, two-column Library drawer & trackpad Space swipe (#510, #513, #516)**: Added a full-sidebar Create a Space flow with an Emoji and Central Icon picker, Profile selector, live theme preview, and landing transition; introduced a two-column Library drawer (`Downloads`, `Spaces`, `Boosts`, `Archived Tabs`) with live search; added two-finger horizontal trackpad swipe across the sidebar to switch Spaces with live adjacent Space preview, gradient and dot interpolation, and edge rubber-band rebound.
- **Interactive Space theme editor & full-window paper grain (#498, #502, #508)**: Added an interactive Space theme palette editor (1–3 draggable color stops, auto/light/dark mode, preset pages, grain and intensity controls with persistence) and extended Space gradients and refined paper grain continuously across the sidebar, 8 DIP frame border, and empty-tab canvas with zero seam.
- **Full frame border drag & persistent empty-tab command bar (#500, #508, #511, #514)**: Enabled window dragging across the entire 8 DIP frame border (preserving resize grips), kept the command bar centered on empty pages, added zero-query default recommendations (open tabs, Favorites, and Most Visited sites, with incognito-safe filtering), and fixed a macOS shutdown crash when unmounting an empty-tab surface.
- **Unified icon system, footer polish & menu motion (#497, #501, #503, #504, #507, #509)**: Switched all 94 app icons to Central Icons with contextual filled states; aligned top-bar controls with macOS traffic lights; consolidated bottom-left Downloads into the Library button with a hover recent-downloads stack, active progress bar, and relative timestamps (`updatedMs`); replaced the Space indicator with a centered 5-dot stepped sliding carousel; kept footer menus anchored to their buttons across snapshots with Space-tinted rows and unified anchor-unfolding open/close motion across all menus.
- **Idle CPU, GPU, and VRAM reduction (#499, #506)**: Backed off idle watchdog and child responsiveness timers (`-79%` idle wakeups on macOS, eliminating Windows `4.8/s` idle wakeups) and released the Windows Invar VSync compositor on demand when no frames are due (`invar@03dd56db`, bringing hidden-overlay GPU VRAM reclamation to macOS and Windows).

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`a6aee1a5`) with Invar `03dd56db` and `0.5.1 → 0.5.2` `.zdelta` patches (`10.1 MiB` macOS / `16.3 MiB` Windows).

## [0.5.1] - 2026-12-15

### Fixed & Improved
- **Idle CPU, GPU, and memory reduction (#488, #492, #494)**: Switched tab and Peek loading indicators to `ShouldShowLoadingUI()` so idle tabs stay at 0 Hz instead of continuously repainting; disabled speculative background renderer preloading by default and backed off idle watchdog/process probes with immediate action wake-ups; enabled on-demand Windows D3D11 glyph atlas growth (`-60 MiB` startup VRAM), hidden-surface GPU memory reclamation (`clear_visual`) on macOS/Windows, per-window macOS frame pacing, and bounded Apple font caches.
- **Peek dismissal, motion, and Windows rail sync (#491)**: Dismiss Peek pages with `beforeunload` prompts in place without promoting to a full tab; added an opaque themed rounded card backing on the first frame, link-anchored `0.40×` open/close motion with softer `0.68` backdrop dimming, zero-jump closing from the Confirm pill, deferred `beforeunload` promotion guards, and Windows VSync-pumped Peek rail rendering.
- **Split View drag activation (#490)**: Deferred sidebar tab activation until a pointer press resolves to a click so dragging an inactive tab into Split View keeps the current active page undisturbed.
- **Native JSON & infrastructure cleanup (#484, #485, #486, #487, #489, #493)**: Migrated all native UI JSON serialization and snapshot parsing to Pion `std/json` (removing the hand-written `SnapJson` parser and `invar/codec` dependency) and retired Windows flyout `SetWindowPos` and `ReleaseCapture` host workarounds onto first-class Invar embed primitives.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`7e302bb1`) with Pion `c5b127c0` (`pion_rt_trim`, SIMD `std/json` scan, inline `Bytes`, parallel compile speedups) and Invar `9130fe4d` (compact 192B/128B node slabs, interned `Look`/`flex::Style`, off-thread text shaping across macOS/Windows/Linux, and deferred reveal snapshot release), with `0.5.0 → 0.5.1` `.zdelta` patches (`9.3 MiB` macOS / `17.9 MiB` Windows).

## [0.5.0] - 2026-12-14

### Added
- **Site Boosts & Settings manager (#443, #459)**: Customize any website with live color palette, typography, element Zap picker, and custom CSS, plus a dedicated Boosts management page in Settings with a wide CSS editor.
- **Native Split View drag-and-drop & tab tear-off (#456, #470, #476)**: Drag sidebar tabs onto page edges to open Split View via Chromium's native multi-contents drop target, with a floating upright/sideways drag preview card, center highlight to activate, drag-to-swap/unsplit, and drop outside the window to tear off into a new window at the drop point.
- **Collapsed Icon Rail on left or right (#471, #474, #475)**: Switch Sidebar Style between `Expanded` and `Collapsed`, place the 60pt Collapsed rail on the `Left` or `Right` edge, and view paired Split View tabs in a unified vertical pill card (with macOS traffic lights tucked into a top strip when the toolbar is hidden).
- **Optional right-edge Web-App sidebar (#469, #473)**: Enable a native 46pt right-edge Web-App icon rail and keep-alive side panel from Settings (off by default; coexists cleanly with Left or Right Collapsed rails).

### Fixed & Improved
- **Sidebar & Settings polish (#447, #457, #458, #472)**: Smooth landing transitions when dropping tabs into groups, flicker-free Now Playing & tab audio badges across brief audio pauses, aligned Settings add rows with Enter-to-create (no trailing Add buttons) and whole-row clickable Favorites, and warm-mounted Settings for faster reopen.
- **Platform identity & Peek reliability**: Native macOS `zan.icns` app icon, Windows taskbar `AppUserModelID` / relaunch / `Sec-CH-UA` brand identity, Windows Peek rail click-through & flash-free open/close with refined light/dark neutral surfaces, and Windows webpage context-menu child-HWND sync.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`62dc39f8`) with Pion `12911f56` and Invar `491d5c26` (retiring Win32 subclassing & `DWMWA_CLOAK` host workarounds via first-class embed flags and cross-platform pre-show presentation), with `0.4.13 → 0.5.0` `.zdelta` patches (`11.5 MB` macOS / `23.7 MB` Windows).

## [0.4.13] - 2026-12-13

### Added
- **Sidebar Now Playing mini-player (#436)**: Compact background audio card above the sidebar footer showing which background tab and Space are playing, with inline mute/unmute, jump-to-tab, and multi-tab stepping; hides automatically with zero height when silent or viewing the active/Split View tab.
- **Expanding address bar popover (#431)**: Clicking the sidebar URL capsule opens a wider expanding address popover over the page edge for easier reading and editing of long URLs.
- **Windows per-machine `.zdelta` incremental updates (#438)**: Added `zdelta-v1` delta patching for per-machine Program Files installs on Windows (`0.4.12 → 0.4.13` downloads `15.7 MB` instead of `216 MB`, `-92.7%`).

### Performance
- **Windows 0-VBlank atomic popup reveal (#440)**: Upgraded Invar to `e24d441b` and wired `mb_embed_clear_visual` + `mb_embed_present_now_ex(..., NO_DWM_FLUSH)` across overlays, webpage context menus, and hover flyouts — eliminating `DwmFlush()` stalls (`-100%`) and cutting warm Command Bar/Omnibox open latency by `40–49%` on RTX 5080 240Hz.
- **Warm webpage context menu & Omnibox delta sync (#432, #435)**: Added Level-0 warm pooling and pre-estimated bounds for webpage right-click menus (`-32.5%` warm e2e, zero re-attach), kept Omnibox (`Ctrl/Cmd+L`) on delta sync instead of 15 KB full snapshots, and extended warm overlay idle reclaim from 30s to 120s (`-57%` 30s reopen).

### Fixed
- **Settings & popover polish (#437, #439)**: Fixed unintended pointer/hand cursor over blank areas and scrims in Settings, Site Controls, and sidebar context menus; kept Settings open on outside scrim clicks (close via `×` or `Esc`).
- **Windows session recovery test reliability (#434)**: Waited for encrypted session journal flush before crash-recovery test kills.

### Engine
- Rebuilt `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`71034213`) with Pion `075b10fa` and Invar `e24d441b`, with `0.4.12 → 0.4.13` `.zdelta` patches (`8.9 MB` macOS / `15.7 MB` Windows).

## [0.4.12] - 2026-12-13

### Added
- **Essentials (12 cross-Space persistent tabs)**: Upgraded top Favorites into 12 persistent cross-Space Essential tabs with active glow, audio/mute badges, unloaded dimming, and unload/reset/split actions.
- **Site Controls live permissions & native PWA actions**: Toggle per-site permissions (Camera, Microphone, Location, Notifications, Clipboard) and Install/Open PWAs directly from the Site Controls popover.
- **Pinned Tab unload & reset (`Ctrl/Cmd+W`)**: Unload active Pinned Tabs on close instead of deleting them, with one-click reset back to the pinned URL.
- Full Peek motion and native GPU side buttons: opening and closing Peek follows a smooth card-and-backdrop transition from the clicked link, with native Invar side buttons (Close with Esc/Confirm in editable inputs, Expand to full tab with pulse, and Split View drop).
- Sidebar multi-selection: use Cmd/Ctrl-click and Shift-click to select multiple tabs and close, mute, move to another Space, or pair two tabs into Split View in a single action.

### Changed
- **Native GPU Toast alignment & Chromium toast routing**: Routed non-actionable Chromium native toasts (e.g. "Image copied", "Link copied") to Zan's native GPU toast widget with updated dimensions, glow shadow, and durations.

### Fixed
- **Windows right-click & compositor reliability**: Fixed consecutive right-clicks outside the webpage context menu on Windows, fixed Windows loading spinner stalls after hidden-surface detach/reattach (with a real Win32 embed recovery regression gate), and eliminated overlay/flyout first-frame flashes when reopening warm-hidden overlays on Windows and macOS via synchronous `present_now` (`mb_embed_present_now`) presentation, Windows DWM cloaking, and updated Invar (`2cc98003`).

### Engine
- Rebuilt both `darwin-arm64` and `win32-x64` hosts on Chromium `160.0.8195.19` (`ed0b3932`) with Pion `075b10fa` and Invar `2cc98003`, with `0.4.10 → 0.4.12` incremental `.zdelta` patches.

## [0.4.10] - 2026-12-12

### Added
- Preview a web link without leaving the current page. Choose **Open link in Peek** from its context menu, or hold Alt on Windows or Option on macOS while clicking the link.
- On Windows, web pages now use Zan's native context menu. Tab and folder menus in the sidebar can extend over the page.

### Changed
- Zan now reopens your last session by default. Existing startup preferences and managed policies still take precedence. Other profiles restore their tabs when you switch to them.
- Drag the edge of the floating sidebar to resize it without pinning it. The handle appears on hover, and the floating and pinned views share the same width.
- Split View shows paired tabs side by side in the sidebar. Opening and closing tabs moves neighboring rows smoothly.
- The Windows installer now uses Zan's native interface and adjusts its height to fit each step. It installs for all users and starts the browser without administrator privileges.

### Engine
- Rebuilt both hosts on Chromium `160.0.8195.19` with Pion `6e7ad618` and Invar `bc1ecbe1`.

## [0.4.9] - 2026-12-12

### Engine
- Chromium `160.0.8195.19` Stable (`31/31` minimal patches), rebuilt (`0.4.9-m160.0.8195.19`); Invar updated to `bd068994` and Pion to `6e7ad618`.

### Added
- **Live Downloads Progress, Popover & Toast Notifications**: Zan now observes Chromium downloads to show live progress directly on the sidebar foot Downloads button, open a recent downloads popover above it (supporting pause, resume, cancel, open, and reveal in folder), and display start and completion toasts. Verified in automated engine/UI unit tests and 2× Metal offscreen renders on macOS; interactive Windows verification pending on the published `0.4.9` build.
- **Keep Window Open on Last Tab Close**: Closing the last tab in a window now keeps an empty Zan window open instead of closing the window or quitting the browser (shipped with the rebuilt `0.4.9-m160.0.8195.19` engine). Verified in automated engine tests; interactive Windows 11 verification pending on `0.4.9`.
- **Chromium Version in Settings → About**: Settings → About now displays the underlying Chromium version alongside the Zan version. Verified in automated UI/engine tests and offscreen renders.
- **Windows `Program Files` Update Bridge, Safe Legacy Cleanup & `ZANSFX02` Signing Support**: Wired the `Program Files` About update bridge (`MachineInstallerMode`, root updater selection) and non-elevated cleanup of leftover per-user install shortcuts/entries on `Program Files` launch, and added Authenticode signing compatibility for `ZANSFX02` installers. Verified in Go, Node, and C++20 automated tests; interactive Windows 11 upgrade and cleanup will be checked on `0.4.9`.

### Changed
- **Opt-In Windows Floating Sidebar Shared-Texture Compositing (`--zan-win-texture-embed`)**: Behind the opt-in `--zan-win-texture-embed` flag (disabled by default; pinned sidebars and fallback remain on HWND), floating sidebar rendering on Windows uses DXGI shared-texture compositing with fast rounded corners, full pointer/wheel/cursor/sidebar action forwarding, and startup DXGI adapter LUID binding to Chromium's active GPU. Verified in C++20/Pion automated tests and Windows CI embed smoke; physical Windows 11 GPU memory and visual checks under `--zan-win-texture-embed` will be measured on `0.4.9`.
- **Tab Insertion, Close Selection & Back-Without-History Behavior**: Rebuilt engine ships updated tab insertion placement, post-close selection order, and back-navigation handling when a tab has no prior history, plus hiding the host toolbar while displaying a member Profile window. Verified in automated engine tests; interactive verification pending on `0.4.9`.
- **Opaque Palettes & Empty-Query TopSites**: The address/new-tab panel, Command Bar, and Tab Search palettes now render with 100% opaque solid surfaces so underlying pages do not bleed through. On an empty query in the address/new-tab suggestion panel (`Ctrl/Cmd+L`, `Ctrl/Cmd+T`), Zan lists visited TopSites instead of past searches or redundant Switch-to-Tab rows (Command Bar `Cmd/Ctrl+K` continues to list tabs/Spaces/commands, and Tab Search continues to list open and recently closed tabs). Verified in automated UI tests and 2× Metal offscreen renders.
- **Profile-Scoped Top Address Toolbar Preference**: The top address toolbar toggle now persists per regular profile rather than being window-only temporary state; private/incognito windows still toggle only the current window. Verified in automated engine tests.

### Fixed
- **Smooth Web Card Rounded Corners & Soft Shadow on Windows**: Replaced concave path clipping (which quantized to three grey levels under Skia Graphite 4× MSAA) with analytic rounded-rect clipping (`clipRRect`) for smooth anti-aliased corners, and added a soft outer card shadow without tinting page edge pixels or drawing on empty windows. Verified in offline Skia pixel tests at `100%`, `125%`, `150%`, `175%`, and `200%` display scaling; physical 150% Windows 11 display verification pending on `0.4.9`.
- **Windows Compact Header Concave Cutout & Seamless Shadow**: Sliding the compact top header down on Windows now preserves the web card's rounded top corners and continuous shadow under its bottom edge instead of cutting the page square. Verified in offline Skia pixel checks at `100%`, `125%`, `150%`, `175%`, and `200%` display scaling and automated tests; physical Windows 11 verification pending on `0.4.9`.
- **Floating Sidebar Reveal in `F11` Browser Fullscreen**: Rebuilt engine activates edge-hover floating sidebar reveal in `F11` browser fullscreen while distinguishing HTML5 page fullscreen so videos/games stay undisturbed. Verified in automated engine tests; physical Windows 11 `F11` verification pending on `0.4.9`.
- **No Dark-Grey Flash on Tab Switch Transitions**: Fixed `shell_mix_rgba` to interpolate in premultiplied alpha so transitioning between transparent/hover washes and active white tabs no longer flashes dark grey. Verified in automated UI tests and 2× Metal renders.
- **Floating Surface Shadows, Presentation Frame Sync & Settings Resize**: Fixed floating surface shadow sizing on first open and sidebar-width translation (`shell_float_rim`), published floating/docked sidebar presentation in the same layout frame to eliminate first-frame margin jitter, and unified Settings' narrow/wide search box into one `Field` so dragging across `640pt` keeps text and focus. Verified in automated UI/engine tests and 2× Metal renders.
- **No Residual Google New Tab Pages**: Cold startup and new windows now use a hidden empty placeholder instead of creating a visible default Google New Tab entry while preserving explicitly configured startup URLs (including user-configured `chrome://newtab/`), and single-tab `toggleSplit` opens Zan's New Tab overlay instead of `chrome://newtab/`. Verified in automated engine tests.

### Known Issues
- Floating sidebar width still does not follow the pinned sidebar's width and cannot yet be resized by dragging while floating (follow-up stack ready for the next release).
- Windows floating sidebar shared-texture compositing remains opt-in behind `--zan-win-texture-embed` (disabled by default; default floating sidebar still uses HWND).
- Interactive physical Windows 11 checks for the new `0.4.9-m160.0.8195.19` engine (150% DPI corners/shadows, compact header cutout, opt-in `--zan-win-texture-embed` shared-texture floating sidebar and RTX 5080 VRAM baseline, live downloads, `F11` fullscreen reveal, keep-window-open on last tab close, and `Program Files` upgrade/cleanup) will be run on the published `0.4.9` build.

## [0.4.8] - 2026-12-11

### Engine
- Reuses Chromium `160.0.8195.19` Stable (`0.4.7-m160.0.8195.19`); UI, Windows per-machine installer, and Authenticode code signing release.

### Added
- **Windows Per-Machine `Program Files` Installer & Certum Authenticode Code Signing**: `Zan-Setup-0.4.8-win32-x64.exe` now installs per-machine into `C:\Program Files\Zan\Application` (fixed layout instead of `%LOCALAPPDATA%\Programs\Zan`) with UAC elevation. All Zan Windows binaries (`chrome.exe`, `chrome.dll`, `zan_invar_shell.dll`, `zan-updater.exe`, `ZanLauncher.exe`, `Uninstall.exe`, and `Zan-Setup-0.4.8-win32-x64.exe`) use SHA-256 Certum Authenticode signing with an RFC 3161 timestamp, while keeping Microsoft's signature on `d3dcompiler_47.dll`. Verified in automated NSIS/updater/signing tests (`node --test scripts/release/*.test.mjs`) and on a GitHub Actions Windows runner test build of the signing pipeline; physical Windows 11 UAC prompt and 1Password passkey handshake have not yet been verified interactively and will be checked on the published `0.4.8` installer.
- **Sidebar Foot Downloads Button**: Added a one-click Downloads icon button beside Library in the sidebar foot that opens `chrome://downloads`. Verified in automated UI tests and offscreen Metal 2× renders on macOS; not yet tested interactively on Windows.
- **Settings Browsing Data & Privacy Card**: Added a Browsing Data & Privacy card under Settings → General with direct rows for History, Downloads, Bookmarks, and Chromium Privacy Settings, and readable icon tooltips inside the dialog. Verified in automated UI tests and offscreen renders.

### Changed
- **Zen-Style Sidebar Top Row, Two-Action Address Bar & Unified Site Controls Panel**: Removed the bookmark star and pinned extension icons from inside the address bar—leaving only Copy Link and Site Controls so domains remain readable in narrow sidebars—moved pinned extension shortcuts to the top toolbar beside Reload (removing the redundant Extensions layers button), and replaced the Site Settings link with a unified Site Controls popover containing four quick actions (Bookmark, Copy URL, Find in Page, Developer Tools), an Extensions icon grid with `+` to open extension management, a Site Settings row, and a `Secure` / `Not Secure` / `Site Info` / `Internal` status footer. Verified in automated UI tests (`zan_shell 124/124`, surface leak gate `8/8`) and offscreen Metal 2× renders across 240pt and 260pt Light and Dark layouts; live extension-popup anchor placement in Chromium has not yet been tested interactively.

### Fixed
- **Address Panel Ranking, Case-Insensitive Search Deduplication & URL Preview**: Visited sites, bookmarks, and open tabs now rank ahead of generic search suggestions in the address panel, search suggestions that differ only by case (including Unicode case folding) are collapsed to one row, and stepping onto a long URL places the caret at the start so the domain stays visible instead of scrolling to the query tail. Verified in automated UI tests and offscreen Metal 2× renders on macOS; not yet tested interactively on Windows.
- **Settings Search No-Results Contrast**: Settings pages with no search matches remain readable in secondary ink and the no-results magnifier keeps 3:1 contrast. Verified in automated UI contrast checks.

### Known Issues
- Upgrading from `0.4.7` (installed in `%LOCALAPPDATA%\Programs\Zan`) to `0.4.8` (`C:\Program Files\Zan`) requires running `Zan-Setup-0.4.8-win32-x64.exe`; automatic in-app UAC elevation for per-machine Windows updates is still in progress.
- Engine-dependent fixes already merged on `main` (keeping windows open on last tab close, `F11` browser fullscreen floating sidebar reveal, and Windows DXGI shared-texture compositing) are not active on the reused `0.4.7-m160.0.8195.19` engine and will ship in the next engine build. Existing `0.4.7` known issues (region-clipped floating sidebar corners on Windows, `F11` left-edge hover on Windows, and floating sidebar resize) remain unchanged in this release.

## [0.4.7] - 2026-12-11

### Engine
- Chromium `160.0.8195.19` Stable (`26/26` minimal patches), rebuilt; Invar updated to `574cc00b`.

### Fixed
- **Floating Sidebar & Page Frame Padding on Windows**: The floating sidebar now anchors directly to the window frame (4 DIP from the left, top, and bottom edges; 5 DIP in browser fullscreen) while the page card keeps 8 DIP padding on all four sides (0 DIP in browser fullscreen), so the floating sidebar cleanly overlaps the page card instead of sitting inside it. Hovering inside the leftmost 8 DIP of the page no longer falsely opens the floating sidebar. Verified on a physical Windows 11 PC at 150% display scaling (144 DPI) at even and odd window positions (`X=210` and `211`), maximized, and with DevTools docked left, bottom, and right: floating sidebar margins `6/6/6 px` (`4.0 DIP`), zero pixels of page-color bleed along left, top, and bottom edges (checked on 8× corner crops), and `3/3` in-page leftmost-8-DIP probes staying quiet; 100%, 125%, and 175% physical displays were not measured, and macOS was not re-measured.
- **Extra 1 DIP Top Content Separator in Empty Page Frame**: When the top toolbar is hidden and no auxiliary bar is open, Chromium no longer reserves or draws the 1 DIP content separator line above the page frame. Verified on a physical Windows 11 PC at 150% display scaling: in a maximized window the top 12 rows (`y=0..11`) are uniform frame background with no gray separator line and the page card begins at `y=12` (`12/12/12/12 px`, exact `8.0 DIP` on all four sides).
- **Tab Sound Shown Immediately**: Zan now subscribes to Chromium 160's tab audio state change notifications so muting, unmuting, or starting/stopping sound refreshes the sidebar's speaker button and Mute Tab menu item right away instead of waiting for the next unrelated tab change. Verified in automated engine tests (`v036_engine_batch_test.py`) and macOS M160 Gate 0; not yet tried interactively with live audio playback in the running browser on macOS or Windows.
- **Restored Tabs Keep Their Space and Folder**: Each tab's Space and folder membership is recorded in Chromium's native session journal so tabs recovered after an unexpected quit return to the Space and folder they belonged to. Verified in real-browser unexpected-quit recovery on macOS (clean first-write `SIGKILL` followed by relaunch) and automated unit tests; not tried on Windows.
- **Settings Profile Rename Handoff**: Clicking Rename on one profile in Settings while another profile's name is already being edited moves the single rename editor to the newly chosen profile instead of binding one text field to two rows. Verified in automated interface unit tests (`settings_rows_test.pion`); not tried in the running browser.

### Known Issues
- **Floating Sidebar Rounded Corners on Windows**: While page-color bleed along the straight edges is gone, all four rounded corners of the floating sidebar window are still region-clipped without a soft transparent edge; DComp / shared-texture compositing is on a separate track.
- **Floating Sidebar in F11 Browser Fullscreen on Windows**: Moving the pointer to the left screen edge (`x=0..3`) in `F11` browser fullscreen does not open the floating sidebar (reproduced on Windows 11 at 150% scaling in both `0.4.6` and `0.4.7`, whether entering fullscreen with the sidebar docked or collapsed; maximized and ordinary windows work normally).
- **Floating Sidebar Width**: Its width does not follow the pinned sidebar's, and it cannot be resized by dragging its edge while it floats. Still in the works.
- **Tabs After an Unexpected Quit**: Only the first profile opened on a cold start is eligible for automatic recovery; a window of another profile opened while Zan is already running is not restored, nor when Zan is started with addresses on the command line (such as clicking a link in another app on Windows). If Zan quits before the session write completes, usually within about the first ten seconds after starting, automatic recovery may not run.
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.
- **First Key in the Command Bar on Windows**: The `0.4.3` fix is still covered by automated tests only.

## [0.4.6] - 2026-12-11

### Engine
- Chromium `160.0.8195.19` Stable (`23/24` minimal patches), rebuilt.

### Added
- **Local Diagnostics**: Zan records the interface's slow frames on your computer: a frame of the sidebar, a menu, the address panel, the Command Bar, tab search, Settings, the new tab page or a toast whose work took longer than one refresh of the display it is on (60 Hz is assumed when the rate is not known). A record is numbers only: the time, the surface, which of a few fixed actions came just before it (switching tabs, opening a menu, resizing and the like), how long the frame took and how long it had. Records are kept for up to seven days and take at most 4 MiB. Settings → About → Local diagnostics previews an export (how many frames, from which dates, how large) and saves it as one JSON file where you choose. Zan does not upload or send the records or the file, and neither holds addresses, page titles, anything typed or profile names; the file adds the Zan version, the system's version and the display's scale and refresh rate. This release records interface frames only: stalls of the browser's main thread, a GPU or page process that stops responding and crash reports are not recorded yet, and the preview says they are unavailable; they are to come in later releases. What recording costs: three interleaved rounds of scrolling a sidebar of 100 tabs measured −2.6%, −2.8% and +3.9%, no consistent slowdown. Verified in the interface's own tests and offscreen renders on macOS, and in tests of the storage and the export on macOS and on the Windows CI machine; an export has not been made in the running browser on either system.

### Fixed
- **Tabs After an Unexpected Quit**: Opening Zan again after it quit unexpectedly restores the windows and tabs it had, pinned tabs included. After two unexpected quits in a row the second start does not restore by itself and opens a new tab; `Cmd/Ctrl+Shift+T` brings the tabs back. Private windows are not restored. This covers opening Zan again directly; the starts it does not cover are under Known Issues. Tried in the app on macOS, started as a user starts it: the restore, two unexpected quits in a row, and the cold start (median of five on one machine: 376 ms before, 370 ms now). Not tried on Windows.
- **Floating Sidebar Margins**: While the sidebar floats, its content keeps 8 on both sides; it had 8 on the left and 2 on the right, against the edge. The top row's window-drag area no longer reaches over the Back button (measured in offscreen layout). Compared pixel by pixel in offscreen renders on macOS, where the pinned sidebar is unchanged from `0.4.5`; measured as 8 and 8 in real pixels on the Windows CI machine at 100% display scaling, with a candidate build of the interface on an earlier engine. Not verified on a physical Windows display.
- **Tab Audio Button**: An ordinary or pinned tab's row shows its speaker button beside the favicon while the tab is playing or muted, and a muted tab keeps it once its sound has stopped, so that it can be unmuted; the button sat at the end of the row and went away when a muted tab fell silent. Essentials, which are icons only, have no such button. Muting a tab does not select or drag it. Verified in the interface's own tests and offscreen renders on macOS. In the running browser the button shows a change late (Tab Sound Shown Late, under Known Issues).
- **Patch Updates While Zan Is Running, on a Mac**: The updater takes the small patch again when it checks for an update while Zan is running. It was turning the patch down and downloading the full package: a running Chromium on macOS keeps a second link to its own executable, for verifying its code signature, and the updater took the installed app for altered. The fix is in the updater that `0.4.6` installs, so the first update to gain from it is the one after `0.4.6`. Measured in the app on a Mac, with the signed `0.4.3` running and the production update manifest: the updater as shipped fetched the full package, 185,734,160 bytes; the fixed one fetched the patch, 7,559,058 bytes, for the same signed result (downloaded and verified, not installed). Updates after `0.4.6` have not been measured in use. Windows has no such second link; no download was measured there.

### Changed
- **Settings**: Settings keeps its layout (the sidebar with search and three pages, the content pane, the cards of rows) and is redone inside it. Icons are one kind, a line glyph, and the accent color marks state only: a switch that is on, focus, download progress, the profile or Space in use. In the cards of Profiles, Spaces, Folders, Favorites and Extensions a row leads with an avatar or an icon; the profile or Space in use carries a check badge where the word "Active" was; a row's actions (switch, rename, delete, remove, add the current tab) are icon buttons that say what they do in a tip; adding is one band at the foot of the card. Theme is one segmented control. Settings fades in (120 ms) and rises (200 ms) as it opens, and the mark of the selected page slides to the page picked (120 ms); under reduced motion only opacity changes. General has a new Extensions card: a row for each enabled extension that has a toolbar button, with a switch for showing it in the sidebar, and Manage Extensions. In About, Source opens the repository, Open-Source Notices and Report an Issue are new, a download shows a progress bar and a failed check offers Retry. The panel is up to 624 tall where the window leaves it the room (it was 560), and in a narrow window the pages are a strip across the top with the same sliding mark. Rendered offscreen on macOS, with a mock host. The interface's automated tests and the Win32 embed smoke passed on the Windows CI machine. Not verified in the running browser on either system.
- **Extensions Panel and Pinned Extensions**: The Extensions button opens a panel anchored to the button; opening and closing it leaves the address bar and the tab list where they are. When the address bar is in the sidebar, pinned extensions sit in the address row, and when they no longer fit the whole group moves to rows below the address, above the tabs, with the address staying in place; when the native toolbar holds the address bar, they are always in the rows below. Each extension has a pin control, where the browser allows pinning, and a More options button that opens its details page. Verified in the interface's own tests and offscreen renders on macOS; not tested on Windows hardware.
- **Folders**: In the default look a folder's face takes the browser's accent color; tinted Spaces keep theirs. A closed folder that holds the current tab shows three dots on its face, and the current tab stays visible and clickable under it, at the indentation it has in the open folder. Opening and closing a folder takes 300 ms with standard motion (reduced motion is respected), and reversing midway shortens the way back. Verified in the interface's own tests and offscreen renders on macOS, measured against a reference browser there; not tested on Windows hardware.
- **Tab and Folder Context Menus**: A tab's or a folder's context menu opens where it was asked for, at the pointer or, from the keyboard, at the row. A folder has a menu of its own: Add Active Tab (not offered while the current page is blank or the new tab page), and Unpack Folder or Remove Folder; removing a folder that holds saved links says which links will be deleted and can be cancelled. The menus stay inside the sidebar for now. Verified in the interface's own tests and offscreen renders on macOS; not run in the Windows browser.

### Known Issues
- **Tabs After an Unexpected Quit**: Only the first profile opened on a cold start is eligible for automatic recovery: a window of another profile opened while Zan is already running is not restored. Not restored automatically either when Zan is started with addresses on the command line, which is how a link clicked in another app starts it on Windows. If Zan quits before the mark of the unexpected quit has been written to disk, usually within about the first ten seconds after starting, it may not be able to restore automatically. On macOS a link clicked in another app may restore the earlier tabs and open the link in front; this has not been verified on a Mac. Restored tabs do not go back to the Space or folder they were in yet; that fix is approved and waiting to be verified.
- **Floating Sidebar**: Its width does not follow the pinned sidebar's, and it cannot be resized by dragging its edge while it floats. Still in the works.
- **Floating Sidebar Edges and Corners on Windows**: While the sidebar floats, a strip of the page shows along its left and bottom edges, in the page's own color (a dark edge over a dark page): about 4 and 3 physical pixels at 150% display scaling, on a Windows 11 PC, and 2 and 2 at 100%, on the Windows CI machine, measured on the released `0.4.5`; 125% and 175% were not measured. All four rounded corners are jagged: the window's outline is cut to its shape, with no soft edge. The pinned sidebar shows no strip. The fixes for both need the next engine build and are in the works; the corner pairing of `0.4.5` is still to be confirmed on Windows.
- **Tab Sound Shown Late**: When a tab is muted or unmuted, or starts or stops playing, the change takes effect at once, but the tab's speaker button and the Mute Tab item of its menu show it only after the next other change to a tab, such as switching tabs. Chromium 160 reports a tab's sound changes in a notification of their own, and Zan does not take it yet. Reproduced in the real browser on Windows, for the menu item and for the speaker button; expected to be the same on macOS, going by the cause, and not measured there. It comes with Chromium 160, which Zan has been on since `0.4.0`, and is not new in this release. The fix needs the next engine build.
- **Updating From `0.4.5` on a Mac**: The update to `0.4.6` from a `0.4.5` that is running is expected to download the full package, not a patch: this download is chosen by the updater installed with `0.4.5`, which turns the patch down while the browser runs. The update itself installs as usual; this download has not been measured. From `0.4.6` on, a check while Zan is running uses the patch again (Patch Updates While Zan Is Running, on a Mac, under Fixed).
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.
- **First Key in the Command Bar on Windows**: The `0.4.3` fix is still covered by automated tests only.

## [0.4.5] - 2026-12-11

### Engine
- Chromium `160.0.8195.19` Stable (`22/24` minimal patches), rebuilt.

### Fixed
- **Add Profile Crash**: Adding a profile in Settings no longer makes the browser quit (`0.4.0` through `0.4.3`). Tried in the app on macOS on this release's engine, where a new profile is created; not verified on a Windows machine.
- **Internal Checks**: When certain internal checks of Chromium fail, the ones Chromium itself does not yet treat as fatal in release builds, the whole browser no longer quits.
- **Floating Sidebar Corners on Windows**: The floating sidebar's panel and its shadow are given the same corner radius, 12, so that the page does not show through outside the rounded corners. What was tried, on a Windows test machine at 100% display scaling, was the old panel cut to the old shadow's radius of 8; the pairing at 12 that ships is still to be confirmed there, and on a physical display at 150%.
- **Sidebar Menus**: The keyboard focus ring is drawn whole (it was cut down to four corner arcs); separators line up with the menu rows; a menu opened with the mouse no longer highlights its first row, and shows the focus once you move with the keyboard; the tab's context menu can be walked with the arrow keys; in More Spaces the keyboard reaches the Spaces below the visible ones; Escape returns the focus to where the menu was opened from. Checked in the interface's own tests and offscreen renders; not yet exercised in the running Windows browser.
- **Return in an Empty New Tab Panel**: Return with nothing typed, or only spaces (full-width ones too), keeps the new tab address panel open with its field focused; it opened an empty tab and closed the panel.
- **Settings Switches**: A switch that is on is drawn in its full color; it was a pale, greyish wash.

### Changed
- **New Tab Row**: The New Tab row in the sidebar opens the address panel first and adds the tab once a new address is confirmed; it added an empty tab at once.
- **Address Panel**: The floating address panel (address-bar focus, `Cmd+L`, `Cmd+T`) is centered in the browser window and follows its width: about 90% of a narrow window, and at most 750 wide, where it stopped at 640. Its corners are rounder (15, were 12) and its results have a wider margin (16, was 12).
- **About**: The project card in Settings → About lists the License and the Source.

### Known Issues
- **Tabs After an Unexpected Quit**: After the browser quits unexpectedly, the next start does not restore its tabs by itself. A fix is in review.
- **Floating Sidebar**: Its right margin is too small, its width does not follow the pinned sidebar's, and it cannot be resized by dragging its edge while it floats. A fix is in the works for the next release.
- **Floating Sidebar Corners on Windows**: The rounded corners are still jagged.
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.
- **First Key in the Command Bar on Windows**: The `0.4.3` fix is still covered by automated tests only.

## [0.4.3] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), same engine build as `0.4.2`.

### Fixed
- **Reduced Memory Growth After Closing a Window or After the Command Bar Is Reclaimed**: In `0.4.2` memory grew each time a window was closed and each time the Command Bar (`Cmd+T`) was reclaimed after being hidden for about 30 seconds, adding up over a long session. Measured in the released macOS apps, on one machine with one script: opening and closing a window 50 times added about 27 MB in `0.4.2` and about 0.01 MB in `0.4.3`; over 6 reclaims of the idle Command Bar, `0.4.2` grew each time and `0.4.3` showed no continued growth. Not measured on Windows.
- **First Key in the Command Bar on Windows**: A key pressed as soon as the Command Bar becomes active is no longer dropped. Covered by automated tests only; not yet confirmed by hand on a Windows PC.

### Known Issues
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.

## [0.4.2] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), rebuilt: Windows without the separate renderer DLL, macOS with local symbols stripped from the framework.

### Added
- **Update Progress**: Settings → About shows the download's percent with its version and size (or "Downloading…" when the size is not known), then "Preparing update…", in place of a long "Checking…". It takes effect for updates downloaded by a build that has it: the update after `0.4.2`, not the update to it.
- **Windows Identity of the Browser Process**: The browser's own executable carries Zan's product name and icon, with AFK-surf as the company name, in its file properties. Its file name and taskbar grouping do not change.

### Changed
- **Download Size**: The Windows installer is 164.6 MB (240.3 MB in `0.4.1`) and the Windows zip 223.5 MB (331.9 MB); the macOS DMG is 189.5 MB (219.4 MB). From `0.4.1`, the updater normally downloads a 16.8 MB patch on Windows or an 11.0 MB patch on macOS. Versions `0.3.5` through `0.4.0` use the full update archive. Users on older releases can download the current installer.

### Fixed
- **Hover Sidebar on Windows**: The floating sidebar no longer collapses when the pointer is thrown to the screen edge beside it, no longer shifts its content off the window edge at the moment it is pinned, and can be revealed again after it is collapsed from its own button.

### Known Issues
- **Early Keys After `Cmd+T`**: as in `0.4.1`.

## [0.4.1] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), same engine build as `0.4.0`.

### Fixed
- **First Key After `Cmd+T` on macOS**: Once the Command Bar is active, the first character reaches the field even before its first frame (typing `check` entered `heck`).

### Known Issues
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it. On Windows, a key that arrives before the bar's first frame can still be lost even when it is active.
- **Update Status**, **Browser Process Identity on Windows** and **Windows Download Size**: as in `0.4.0`.

## [0.4.0] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches).

### Added
- **Address-Bar Security State**: The address-bar icon reflects the site's live security state.
- **Windows File Identity**: The launcher, updater, and installers carry Zan's name, company, version, and icon in their file properties.

### Fixed
- **Address-Bar Copy URL Button**: The hover copy button copies the current URL.
- **Toast Shadow & Theme**: Toasts get their full soft shadow and follow the light/dark theme of the window they are anchored to.
- **Command Bar Caret**: The caret in `Cmd+T` / `Cmd+L` is as tall as the text, not the whole input row.
- **Settings Search Focus**: Opening Settings at a section (About, from "Check for Updates") no longer lights the search field; opening Settings itself still puts the caret there.
- **Input Method Candidate List on Windows**: Windows input methods can position their candidate list below the line being composed.

### Known Issues
- **Update Status**: While an update downloads, Settings → About shows "Checking…" until it is ready, up to date, or failed.
- **First Key After `Cmd+T`**: The first character typed right after the Command Bar opens can be lost.
- **Browser Process Identity on Windows**: The browser's own executable still shows Chromium's name and icon in its file properties.
- **Windows Download Size**: The installer is 240 MB (161 MB in `0.3.8`) because Chromium 160 ships its renderer a second time as `chrome_renderer.dll`.

## [0.3.8] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **App Menu**: A `...` button at the start of the sidebar's top row on Windows opens the browser's main menu (new tab, reopen closed tab, find, save, history, downloads, bookmarks, extensions, developer tools, settings), with arrow-key navigation. It shows wherever the top row has room for it.

### Changed
- **About Page**: Plain descriptions of Zan and of automatic updates, without build or storage internals; the page fits its dialog, with its last row no longer cut off at the bottom.

### Known Issues
- **First Key After `Cmd+T`**: The first character typed right after the Command Bar opens can be lost (typing `check` enters `heck`).
- Carried over from `0.3.6` on this engine build: the address-bar hover copy button does not copy (use `Cmd/Ctrl+Shift+C`), and a toast may not match its window's theme.

## [0.3.7] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **Inline URL Autocomplete in `Cmd+T` / `Cmd+L`**: Typed prefixes complete to the best matching URL, arrow keys preview a suggestion in the field, a `"Switch to tab"` pill marks open tabs in the field, and Undo/Redo steps through the typed draft.

## [0.3.6] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **Sidebar Entry Points**: Library button at the bottom of the sidebar, a `+` menu to create a Space, Folder, or Tab, and site settings from the address bar.
- **Release Notes**: Dedicated [Release Notes](https://zan-surf.pages.dev/changelog) page, root `CHANGELOG.md`, a What's New link in Settings → About, and design acknowledgments to Arc and Zen Browser.

### Improved
- **Zen 1.25.1b Sidebar Parity**: Adaptive Essentials grid (3×2 with six items), 14pt folder indentation, 2em title fade, hover-revealed Clear controls beside the hairline divider, all-Space bottom switcher, collapsible pinned section, tactile `0.985` row press, and wider shadow clearance around sidebar rows and menus.
- **Window-Centered Command Bar**: `Cmd+T` / `Cmd+L` open a floating bar centered in the window, pointer hover is kept apart from keyboard selection, and arrow keys step through the suggestion list without rebuilding it.
- **Profile Isolation in the Command Bar and Settings**: After switching Profile, Undo no longer brings back the previous Profile's draft, and the Settings filter resets.
- **Sidebar Scale**: Pinned tabs, folders, folder tabs, and saved bookmarks are virtualized together with Today tabs, so mounted rows follow the viewport height, not the tab count.
- **Per-Window Light/Dark Theming**: The sidebar and overlays follow the theme of the window they belong to.
- **Synchronous Embedded-Surface IME Isolation**: Immediate native IME marked-text discard across Profile switches and overlay session transitions on macOS, with thread-shared `HIMC` focus-ownership guarding on Windows.

### Known Issues
- **Address-Bar Copy URL Button**: The hover copy button is visible but does not copy on this engine build; use `Cmd/Ctrl+Shift+C`.
- **Toast Theme**: With windows in different themes, a toast may not match the window it belongs to.

## [0.3.5] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches).

### Changed
- **Cloudflare R2 & `zan-surf.pages.dev` Distribution**: Migrated the download site and update feed to [zan-surf.pages.dev](https://zan-surf.pages.dev) with tag-only GitHub releases (`v0.3.5`). Ships signed and notarized macOS Apple Silicon DMGs (`darwin-arm64.dmg`), SHA-256 verified Windows x64 NSIS installers (`win32-x64.exe`, published in `SHA256SUMS.txt`), and Ed25519-signed update manifests (`latest.json`) whose SHA-256 and size metadata verify downloaded archives and incremental `.zdelta` updates.
- **Release Pipeline Reliability**: Switched R2 bucket state checks to documented GET-only Cloudflare API probing with idempotent retry, CI artifact reuse (`reuse_run_id`), and retried package downloads.

## [0.3.4] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches).

### Added
- **Pure Pion + Invar Native GPU Shell (Default)**: Replaced the legacy React/WebUI shell with native Metal (macOS) and D3D11 (Windows) GPU rendering across the sidebar, floating Command Bar (`Cmd+T` / `Cmd+L` backed by Chromium `AutocompleteController`, and `Cmd+K` for browser commands), Tab Search (`Cmd+Shift+A`), Settings, Space-tinted Toast widget, and Zen-style sidebar right-click context menus.
- **Native Extensions Toolbar & In-App Updater UI**: Pinned MV3 extension actions with live badges and overflow tray, Settings → About Software Update card, sidebar Restart pill, `zan-updater` relaunch handoff, and `Ctrl/Cmd+Shift+C` quick copy current URL.
- **Packaging**: Signed and notarized macOS DMG and Windows NSIS installer (with an optional experimental Pion + Invar single-file Windows setup build).

### Improved
- **100+ Tab Performance & 240Hz Windows**: Virtualized Today tab list, bounded per-site favicon shards, streaming JSON snapshot decoder, warm-parked overlays (`pick_kept`), 240Hz single-leader VSync frame pump, and Windows 11 150% DPI corner-seam and Compact Mode flyout fixes.

### Removed
- **Tab Tear-Off & PWA Install Entry Points**: The drag-out-of-sidebar tear-off and the menu's Install App shipped in `0.3.3`'s WebUI shell; Zan's native shell has no entry point for them yet.

## [0.3.3] - 2026-12-07

### Added
- **Arc Inset Frame & Workspace Controls**: Inset rounded frame, Split View swap/ratio, configurable global shortcuts, tab tear-off, PWA install, Today 12h idle auto-archive with 30-day archive drawer, and redesigned two-column Zan Settings.
- **Passkey & Keychain Support**: Automatic macOS iCloud Keychain Passkey entitlement when present in the provisioning profile, plus Zan Safe Storage keychain support.

### Improved
- **Updater & Stability**: 31× faster `.zdelta` patch application via block caching, buffered writes, and parallel copy/hash; compact `.zdelta` generation with Gear CDC anchors; plus fixes for crash-restart loops and active-tab-close stability.

## [0.3.1] - 2026-12-07

### Added
- **Ed25519-Verified Auto-Updater & Public Download Site**: Cross-platform `zan-updater` with dual-layer incremental `.zdelta` patches and Cloudflare R2 release proxy site.
- **Compact Chrome & Branding**: Default compact chrome, Windows auto-reveal topbar, smooth tab pointer dragging, and Zan UI rebranding across Chromium locales.

## [0.3.0] - 2026-12-07

### Added
- **Initial Chromium 159 Desktop Shell**: Vertical sidebar, Spaces, Favorites, Folders, pinned tabs, Split View, native Arc Peek widget, window-level `Cmd+K` overlay, macOS hardware entitlements, and Windows default-browser registration.
