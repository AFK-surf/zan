"""Exercise the local Settings controls in the first Chromium overlay."""


# The card names come from surface_card_node, not from the persistent tab buttons.
GENERAL = "Appearance"
SHORTCUTS = "Navigation and tabs"
ABOUT = "Software Update"
FILTER = "Filter Settings"
BROWSING = "Browsing Data & Privacy"
GROUPS = {GENERAL, SHORTCUTS, ABOUT}
ROLES = {**dict.fromkeys(GROUPS | {BROWSING, "Commands and workspace", "Sidebar & Toolbar"}, "Group"), FILTER: "Edit",
         **dict.fromkeys(("Shortcuts", "About", "General", "Clear", "Open History", "What's New"), "Button")}


def exercise(browser, until, unchanged):
    desktop = browser.desktop
    owner = None

    def expect(stage, card, *, focused=None, value=""):
        def ready():
            snapshot = desktop.settings_panel(ROLES)
            if not snapshot:
                return
            window, items, focus, text = snapshot
            if owner is not None and window != owner:
                raise AssertionError("Settings changed native window")
            controls = {}
            for label, node in items:
                if label in controls:
                    raise AssertionError("Duplicate Settings control " + label)
                controls[label] = node
            expected = set() if value else {card}
            if controls.keys() & GROUPS != expected or (card != ABOUT and "What's New" in controls):
                return
            if card != SHORTCUTS and "Commands and workspace" in controls:
                return
            if card != GENERAL and controls.keys() & {BROWSING, "Open History", "Sidebar & Toolbar"}:
                return
            if FILTER not in controls or text != value or ("Clear" in controls) != bool(value):
                return
            if focused is not None and focus != focused:
                return
            if value and ("Sidebar & Toolbar" in controls or not {BROWSING, "Open History"} <= controls.keys()):
                return
            return window, controls

        unchanged()
        return until("Settings " + stage, ready, browser.proc)

    # General initially autofocuses the filter, and clicking tab buttons keeps that focus.
    owner, controls = expect("opened", GENERAL)
    for label, group in (("Shortcuts", SHORTCUTS), ("About", ABOUT), ("General", GENERAL)):
        desktop.pointer_click(controls[label])
        _, controls = expect(label, group, focused=True)
    desktop.tab()
    _, controls = expect("unfocused filter", GENERAL, focused=False)
    desktop.pointer_click(controls[FILTER])
    expect("field focus", GENERAL, focused=True)
    desktop.text("Chromium")
    _, controls = expect("exact filter", GENERAL, focused=True, value="Chromium")
    desktop.pointer_click(controls["Clear"])
    expect("cleared and restored", GENERAL, focused=True)
    unchanged()
