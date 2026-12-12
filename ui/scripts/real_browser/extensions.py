"""Exercise the native extension tray and a real, permission-free action popup."""
import json
import re
import sys
from urllib.parse import urlparse

NAME = "Zan extension fixture"
ACTION = "Open fixture popup"
MARKER = "Extension action content"
MAC_SIDEBAR_WIDTH = 320


def prepare_sidebar(profile):
    # Leave room beside macOS's caption buttons for a pinned action. Only
    # seed the empty fixture once, never rewrite Chromium's saved preferences.
    if sys.platform == "darwin":
        default = profile / "Default"
        default.mkdir()
        (default / "Preferences").write_text(json.dumps({
            "vertical_tabs": {"uncollapsed_width": MAC_SIDEBAR_WIDTH},
        }), encoding="utf8")


def check_sidebar(browser, until):
    """Measure the pinned slot, ignoring Chromium's own Reload button."""
    if sys.platform != "darwin":
        return None
    from mac import attr
    desktop = browser.desktop
    candidates = {}

    def buttons(label, sidebar):
        matches = desktop.find(label, roots=[sidebar])
        candidates[label] = [attr(node, "AXRole") for node in matches]
        rects = [desktop.bounds(node) for node in matches if attr(node, "AXRole") == "AXButton"]
        if rects:
            candidates[label] = rects
        return rects

    def measure():
        candidates.clear()
        sidebars = desktop.find("Sidebar")
        candidates["Sidebar"] = [attr(node, "AXRole") for node in sidebars]
        if len(sidebars) != 1:
            return None
        sidebar = sidebars[0]
        candidates["Sidebar"] = desktop.bounds(sidebar)
        reloads = buttons("Reload", sidebar)
        actions = buttons(ACTION, sidebar)
        if len(reloads) == len(actions) == 1:
            return candidates["Sidebar"], reloads[0], actions[0]

    try:
        sidebar, reload, action = until("sidebar Reload and pinned extension buttons", measure, browser.proc)
    finally:
        print("macOS AX candidates:", candidates, flush=True)
    edge = sidebar[0] + sidebar[2]
    after_reload = reload[0] + reload[2]
    if (edge - after_reload < 32 or action[0] < after_reload or action[0] + action[2] > edge
            or not reload[1] <= action[1] + action[3] / 2 <= reload[1] + reload[3]):
        raise AssertionError("Pinned extension does not fit after Reload")
    return sidebar[2]


def fixture(directory):
    directory.mkdir()
    (directory / "manifest.json").write_text(json.dumps({
        "manifest_version": 3, "name": NAME, "version": "1.0",
        "action": {"default_title": ACTION, "default_popup": "fixture.html"},
    }), encoding="utf8")
    (directory / "fixture.html").write_text('<p id="fixture">' + MARKER + '</p>', encoding="utf8")


def button(browser, title, until):
    def unique():
        matches = browser.desktop.find(title)
        if sys.platform == "win32":
            matches = [el for el in matches if el.element_info.control_type == "Button"]
        else:
            from mac import attr
            matches = [el for el in matches if attr(el, "AXRole") == "AXButton"]
        if len(matches) > 1:
            raise RuntimeError(f"Ambiguous native extension button {title}")
        return matches[0] if matches else None
    return until(title, unique, browser.proc)


def press(browser, title, until):
    control = button(browser, title, until)
    if sys.platform == "win32":
        control.iface_invoke.Invoke()
    else:
        browser.desktop.click(control)


def popup_action(browser, label, until):
    target_id = None
    state = {}

    def popup():
        # Also track the original popup by ID while it closes, even if its URL changes.
        matches = [t for t in browser.cdp("Target.getTargets")["targetInfos"]
                   if t["targetId"] == target_id or re.fullmatch(r"chrome-extension://[a-p]{32}/fixture\.html", t["url"])]
        state["targets"] = [t["targetId"] for t in matches]
        return matches[0] if matches else None

    def ready():
        result = browser.cdp("Runtime.evaluate", session=session, returnByValue=True, expression="""({
            visibility: document.visibilityState, focus: document.hasFocus(),
            marker: document.querySelector('#fixture')?.textContent
        })""")
        doc = result["result"].get("value") or {}
        state["document"] = doc
        return doc.get("visibility") == "visible" and doc.get("focus") is True and doc.get("marker") == MARKER

    try:
        if popup():
            raise AssertionError("Extension popup was open before the native click")
        press(browser, label, until)
        target = until("real extension popup document", popup, browser.proc)
        target_id = target["targetId"]
        session = browser.cdp("Target.attachToTarget", targetId=target_id, flatten=True)["sessionId"]
        until("visible focused extension popup with fixture text", ready, browser.proc)
        browser.cdp("Target.detachFromTarget", sessionId=session)
        if sys.platform == "win32":
            browser.desktop.shortcut("{ESC}")  # Checks foreground PID before sending.
        else:
            from mac import attr
            if not attr(browser.desktop.app, "AXFrontmost"):
                raise RuntimeError("Zan must own keyboard focus")
            browser.desktop.key(53)
        until("native popup dismissed", lambda: not popup(), browser.proc)
        return urlparse(target["url"]).hostname
    except Exception:
        print("Extension popup", label, target_id, state, flush=True)
        raise


def open_panel(browser, until):
    # The address field shows its actions only while the sidebar is hovered.
    if sys.platform == "darwin":
        return browser.desktop.open_site_controls(until, browser.proc)
    browser.desktop.hover(browser.control("Address Bar"))
    press(browser, "Site Controls", until)


def toggle_pin(browser, until, expected):
    open_panel(browser, until)
    browser.desktop.right_click(button(browser, NAME, until))
    press(browser, "Dismiss Site Controls", until)
    until("Site Controls closed", lambda: not browser.desktop.find(NAME), browser.proc)
    browser.settings()
    browser.fill("Filter Settings", "Extensions")
    browser.control("Pin " + NAME + " in the sidebar: " + expected)
    browser.click("Close Settings")


def pin(browser, until):
    open_panel(browser, until)
    extension = popup_action(browser, NAME, until)
    toggle_pin(browser, until, "On")
    width = check_sidebar(browser, until)
    browser.control(ACTION)
    browser.check("permission-free extension pinned from its panel")
    return extension, width


def verify_and_unpin(browser, pinned, until):
    extension, width = pinned
    if check_sidebar(browser, until) != width:
        raise AssertionError("The sidebar width changed across restart")
    # A cold launch with only Chromium's saved toolbar preference produces this button.
    if popup_action(browser, ACTION, until) != extension:
        raise AssertionError("Pinned action opened a different extension after restart")
    toggle_pin(browser, until, "Off")
    until("unpinned toolbar action disappears", lambda: not browser.desktop.find(ACTION), browser.proc)
    browser.check("persistent extension popup and unpin")
