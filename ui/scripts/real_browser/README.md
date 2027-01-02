# Real Chromium UI gate

For a standard run, one desktop job per platform verifies the candidate by
artifact ID and SHA-256 for the current workflow attempt. CI pairs the UI with
the pinned engine. Release runs unpack the macOS app or install the Windows
Setup, then uninstall on Windows after the layout checks.

Each desktop runs these steps in order, with a 480-second limit including setup
and cleanup (see [timing checks](../../../.github/scripts/browser_desktops.py)).

1. Prepare the browser and run `--suite profiles`. Each step has up to 180 seconds.
   The combined limit is 180 seconds, or 240 for Windows release runs.
2. Run the multi-selection probe in CI.
3. Run `--suite sidebar`, then `--suite layout`, each within 120 seconds.
4. In CI, verify the separate trace artifact and run `--suite profiles` with
   that library in a fresh process. The trace suite has 120 seconds.

Publishing reuses the exact signed artifacts from a successful release attempt
with passing suite and wall-clock checks on both platforms.

Without `--suite`, `profiles.py` runs profiles then sidebar and stops on
the first failure. Use `--suite profiles` for recovery, search, windows,
tabs, Profiles and the Node navigation smoke. Run `--suite layout`
separately to check saved toolbar and sidebar preferences across a restart,
one toggle in fullscreen, separate profile choices in a shared window, and the
spanning address toolbar. Each layout case reports its duration.

Run just the toolbar check with `profiles.py --suite layout --layout-case toolbar_span`.
Use `--ui` to pair the current library with the pinned host. To test a development
host, run `node engine/scripts/sync-engine.mjs --dev` and pass the synced app or
executable via `--exe`, along with the current library. The fixture drives one
collapse and expansion. It samples the native toggle and Back button and uses
the real page viewport to measure the sidebar's space. It also checks that a
drag from the toolbar moves the OS window and restores its original bounds.
The pinned 0.6.16 host uses the existing toolbar gap for the drag and logs a
skip of the spanning-only assertions, including when an installed app is
passed via `--exe`. Both layout and CI resolve compatibility from the manifest
and the actual Chromium binary. A spanning host must pass the same geometry
checks when the supplied manifest still pins 0.6.16. The motion check verifies
anchored controls, monotonic Back positions and settled geometry at any
accessibility polling rate.

Use `--suite sidebar` for sidebar actions alone. It uses a separate temporary
directory for two launches so the retained Profile windows cannot contribute
duplicate sidebar controls.

On the first launch, the sidebar suite opens the Windows menu pages, pins an
extension, saves a Favorite, exercises folder disclosure and switches Spaces.
After restart it verifies the saved IDs, deletes one Space in Settings, opens the
other's menu from its icon in the sidebar's foot while the window shows another Space (its
Delete Space asked in the window's confirmation dialog and cancelled, the window staying where
it was), then deletes it from its sidebar menu through the same dialog, deletes one folder
in Settings (its row asking in place: cancelled once, then confirmed) and another from its
sidebar menu through the same dialog (cancelled while it holds nothing and again once it is
given a subfolder, then confirmed), opens the pinned popup and unpins it, then reopens and
removes the Favorite.
A final disk read verifies removal after shutdown.

Run from the repository root with the dependencies in `requirements.txt`.
Pass `--ui` to `profiles.py` for the CI engine layout, or `--exe` for an
installed candidate. The suite uses an empty temporary user-data directory.
Every launch closes the same way, and looks for crash dumps last, two seconds
after the browser has exited so that its crash handler has finished too. A fault
while closing fails a passing run and is only printed after a failing one. The
directory is deleted at the end, retrying for up to ten seconds while the
browser's children or another process still hold a file, then naming what
remains and who holds it.
It locates controls using macOS Accessibility or Windows UI Automation.
CDP uses a local ephemeral port to prepare test tabs, observe them and close the browser.
The tab checks use native drag and menu actions to reorder, pin, unpin, close
and restore a tab. On both silent and playing pages, Mute must update the
speaker and the reopened menu on the same tab before any tab switch.
The speaker gets two seconds from the Mute action, including menu dismissal.
The menu gets two seconds from reopening. The silent page also checks mute
and unmute across confirmed tab switches. The shell
receives ordinary native input. Chromium's Local State supplies the persistent
profile IDs and names. Chromium's built-in version page reports the active profile path.
Every launch must have a live Crashpad handler reporting the isolated database. These tests require a desktop with input permission.

The recovery case uses its own directory and two local, uncached pages. After
both navigations reach the session journal, it kills only its browser process,
waits for its children to exit, then starts the same browser without a URL or
DevTools. Each page needs one native tab button. Before activation, a deferred
background tab can show its exact loopback address instead of its title. Click
that row and then switch back, verifying each selection in the native window
title. Both tabs must end with their real titles and make fresh requests.

## Standalone tab multi-selection probe

Only run this probe on an isolated interactive desktop with a build that
supports sidebar multi-selection. It sends real mouse and keyboard input.
Use the dependencies above and the pinned engine. From the repository root,
pass the candidate library to override the packaged one, or omit `--ui` if
the app already contains the feature.

```sh
python3 ui/scripts/real_browser/multiselect.py --exe "/path/to/Zan.app" --ui ui/out/libzan_remote.dylib
```

```powershell
python ui/scripts/real_browser/multiselect.py --exe "C:\Program Files\Zan\Application\chrome.exe" --ui ui/out/zan_remote.dll
```

The probe opens five local pages in a fresh profile. In sidebar order it
displays row 1, clicks row 2 with Command or Ctrl, Shift-clicks row 4, then
right-clicks row 3 and chooses **Close 3 Tabs**. The first page must stay
visible throughout. Rows 1 and 5 must keep their target IDs, titles, URLs
and relative order. The menu must disappear and shutdown must succeed.

The real probe is separate from the default suites; CI's desktop browser
jobs run it against the built browser.

## Mounted actions and browser receipts

`runtime.tsv` lists actions observed by the Pion test on fresh native mounts. The columns are status, fixture, role/name, occurrence, gesture and ordered direct methods. `local` means no request in that fixture. Historical gaps are not coverage. CI compares existing gaps with the base commit and checks the entire mounted inventory against the table on both desktop platforms.

The production library runs all tab, Profile, restart and desktop checks. A separate test library records surface, phase and method in the action trace. A single extra launch exercises the receipt cases and local Settings controls. A `case_` row needs a matching input on the specified surface and the exact direct method sequence. A matching prefix is provisional. After the UI result, the reader rechecks the entire segment from the original offset before another input, or after browser shutdown for the final input. Replies and other surfaces cannot satisfy it. CI checks the trace marker is absent from the production binary. Packaged runs reject instrumented libraries.

These checks measure mounted scenarios. They do not enumerate source sites, every native gesture or every dynamic branch.

The drag receipt moves inactive Row 2 before Row 1, requires exactly `moveTab` and checks that Row 1 stays visible. The two navigation receipts cover Address Bar opening the command overlay and Reload sending a command. Both paths require a unique button inside the foreground window's Sidebar group. After focus moves to the native address field, the test types the loopback URL once and requires the exact value in the same focused window before Return. The original tab must show the server's title, then a fresh response at the same URL after Reload. Each action accepts only titles issued for requests received after its dispatch boundary, immediately before Return or the Reload click. Earlier responses arriving late do not count. Production checks run after search and window checks. Tracing reuses the single Profile launch.

In CI, the same trace launch filters Settings by Chromium after sidebar navigation and before Profile creation. It presses each Browsing Data & Privacy row and Close Settings once. Each row must dismiss Settings and load its own Chromium document in the original window. The test closes only that new tab and checks the original tab, URL and title. Close Settings must leave the page set unchanged. The mounted Tester checks the four command arguments in memory. Action traces still contain only the surface, phase and method.

In the first Settings panel, native pointer clicks select Shortcuts, About and General. The visible content cards must change in the original foreground window while the filter keeps focus. The test then presses Tab to move focus off the filter, clicks the unfocused filter, types Chromium, checks the exact value and filtered result, then clicks Clear and requires the empty focused field, no Clear button and restored Appearance card. The page set and native trace must stay unchanged. These five local actions produce no receipts.


## Frame progress and crash evidence

The macOS trace launch spreads the existing Row 2 drag over 48 moves at 25 ms
intervals. The native frame log numbers sidebar lease returns in monotonic
microseconds only in that build. From mouse down through the observed reorder,
at least two distinct samples from one sidebar are required. A gap of 1 s or
more, including either edge, fails. This measures the frame pipeline, not
physical scanout. The gate prints timing and diagnostic counts before failing.
Any slot shortage overlapping the drag fails, including one reported later.
Outside the drag, a shortage lasting at least one second or two reports on
one surface within one second fail. Isolated shorter reports remain in the
log. Encoding, image binding, resize and restart failures fail every launch,
including the recovery and Node navigation checks.

Windows CI keeps only the failed fixture's Crashpad dumps and JSON summaries in
`browser-crashes-win32-x64-<suite>-<attempt>` for three days. The summary includes
exception code and thread when the minidump contains an exception stream.
Release dry runs collect the same way for installed candidates. Artifacts are
public. Use only synthetic profiles and fixtures. No collection runs for
successful checks.
