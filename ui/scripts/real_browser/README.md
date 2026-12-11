# Real Chromium UI gate

The CI gate downloads the archive pinned by version and SHA-256 in
`engine-manifest.json` and starts that browser with the UI library built by the
same job. Changes to the engine manifest, the native shell packages or this
gate exercise both real desktops. Release packaging runs the same checks on the unpacked app
and installed Windows executable before upload. Publishing a reused run checks
that both packaging jobs passed both real-browser steps.

The first step runs the profile, tab and navigation cases (three minutes including
setup). In the same job, `--suite layout` reuses Python and the same browser and
library for the toolbar and sidebar cases (two minutes). It checks saved preferences
across a restart, a single toggle in fullscreen, and separate profile choices in
a shared window. Each case reports its duration and the first failure stops the run.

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
