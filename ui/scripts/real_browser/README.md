# Real Chromium UI gate

The CI gate downloads the archive pinned by version and SHA-256 in
`engine-manifest.json` and starts that browser with the UI library built by the
same job. Changes to the engine manifest, the native shell packages or this
gate exercise both real desktops. Release packaging runs the same checks on the unpacked app
and installed Windows executable before upload. Publishing a reused run checks
that both packaging jobs passed their real-browser step.

Run from the repository root with the dependencies in `requirements.txt`.
Pass `--ui` to `profiles.py` for the CI engine layout, or `--exe` for an
installed candidate. The suite uses an empty temporary user-data directory.
It locates controls using macOS Accessibility or Windows UI Automation.
CDP uses a local ephemeral port for observations and clean shutdown. The shell
receives ordinary native input. Chromium's Local State supplies the persistent
profile IDs and names. Chromium's built-in version page reports the active profile path.
Every launch must have a live Crashpad handler reporting the isolated database. These tests require a desktop with input permission.

## Source call sites and native reachability

`source.tsv` accounts for each Pion host dispatch, intent emission, concrete menu command, command-palette choice and reference to a host-calling helper. Run `python3 ui/scripts/real_browser/inventory.py` to see current file and line locations. Stable keys use the source file, enclosing declaration, callback or gesture, branch, call expression and occurrence. Possible method sets propagate through named helpers, local callbacks and ShellIntent dispatch arms. The scanner rejects indirect RPC method expressions it cannot classify.

Each source record names one tested input or the reason for an exemption. CI compares the complete site key, methods and exemption with the PR base. On the introducing PR only sites already present in its base can receive a historical exemption. Case bindings also check the source control label, gesture, observed method and uniqueness of its receipt. A newly discovered input needs its own receipt. A source record identifies a code location. Dynamic population and reachability of controls additionally require native fixtures.

`runtime.tsv` records the mounted controls for the sidebar, app menu, tab menu, Profile settings, editing a newly created non-default Profile, delete confirmation, two virtualized tab viewports and the independent new-tab page. Each action starts from a fresh mount. A right-click and a drag have explicit fixtures. The transition from editing the secondary Profile straight to editing Home is reported unenumerated because the current UI reuses a mounted Field. Remaining settings categories, additional menu states, keyboard paths and other drag destinations still need real cases.

The instrumented library records only the surface and method name after native input. The four Profile actions require this receipt and the normal process, dump and persistence assertions. CI checks the marker is absent in the production library. Packaged release checks use the production library.
