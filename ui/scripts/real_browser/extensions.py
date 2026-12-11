"""Exercise the native extension tray and a real, permission-free action popup."""
import json
import re
import sys
from urllib.parse import urlparse

NAME = "Zan extension fixture"
ACTION = "Open fixture popup"
MARKER = "Extension action content"


def fixture(directory):
    directory.mkdir()
    (directory / "manifest.json").write_text(json.dumps({
        "manifest_version": 3, "name": NAME, "version": "1.0",
        "action": {"default_title": ACTION, "default_popup": "fixture.html"},
    }), encoding="utf8")
    (directory / "fixture.html").write_text('<p id="fixture">' + MARKER + '</p>', encoding="utf8")


def press(browser, title, until):
    def button():
        matches = browser.desktop.find(title)
        if sys.platform == "win32":
            matches = [el for el in matches if el.element_info.control_type == "Button"]
        else:
            from mac import attr
            matches = [el for el in matches if attr(el, "AXRole") == "AXButton"]
        if len(matches) > 1:
            raise RuntimeError(f"Ambiguous native extension button {title}")
        return matches[0] if matches else None
    control = until(title, button, browser.proc)
    if sys.platform == "win32":
        control.iface_invoke.Invoke()
    else:
        browser.desktop.click(control)


def popup_action(browser, label, until):
    def popup():
        return next((target for target in browser.cdp("Target.getTargets")["targetInfos"]
                     if re.fullmatch(r"chrome-extension://[a-p]{32}/fixture\.html", target["url"])), None)
    if popup():
        raise AssertionError("Extension popup was open before the native click")
    press(browser, label, until)
    target = until("real extension popup document", popup, browser.proc)
    session = browser.cdp("Target.attachToTarget", targetId=target["targetId"], flatten=True)["sessionId"]
    def loaded():
        result = browser.cdp("Runtime.evaluate", session=session, returnByValue=True,
                             expression="document.querySelector('#fixture')?.textContent")
        return result["result"].get("value") == MARKER
    until("popup fixture text", loaded, browser.proc)
    browser.cdp("Target.detachFromTarget", sessionId=session)
    if sys.platform == "win32":
        browser.desktop.shortcut("{ESC}")
    else:
        browser.desktop.key(53)
    until("native popup dismissed", lambda: not popup(), browser.proc)
    return urlparse(target["url"]).hostname


def pin(browser, until):
    press(browser, "Extensions", until)
    extension = popup_action(browser, NAME, until)
    press(browser, "Extensions", until)
    press(browser, "Pin " + NAME, until)
    browser.control("Unpin " + NAME)
    press(browser, "Extensions", until)
    browser.control(ACTION)
    browser.check("permission-free extension pinned from its panel")
    return extension


def verify_and_unpin(browser, extension, until):
    # A cold launch with only Chromium's saved toolbar preference produces this button.
    if popup_action(browser, ACTION, until) != extension:
        raise AssertionError("Pinned action opened a different extension after restart")
    press(browser, "Extensions", until)
    press(browser, "Unpin " + NAME, until)
    browser.control("Pin " + NAME)
    press(browser, "Extensions", until)
    until("unpinned toolbar action disappears", lambda: not browser.desktop.find(ACTION), browser.proc)
    browser.check("persistent extension popup and unpin")
