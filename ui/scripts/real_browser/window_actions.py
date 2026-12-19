"""Verify normal and private window creation using native menu input and test-only cookies."""
import sys

URL = "http://127.0.0.1/"
COOKIE = "zan_window_fixture"


def new_window(desktop, private):
    if sys.platform == "win32":
        # The Windows Zan menu has no New Window or New Private Window item.
        desktop.shortcut("^+n" if private else "^n")
        return
    from mac import attr
    bar = attr(desktop.app, "AXMenuBar")
    file_menu, = [item for item in attr(bar, "AXChildren") if attr(item, "AXTitle") == "File"]
    desktop.click(file_menu)
    menu, = attr(file_menu, "AXChildren")
    labels = ("New Private Window", "New Incognito Window") if private else ("New Window",)
    item, = [child for child in attr(menu, "AXChildren") if attr(child, "AXTitle") in labels]
    desktop.click(item)


def exercise(browser, until):
    def pages():
        targets = browser.cdp("Target.getTargets")["targetInfos"]
        return {t["targetId"] for t in targets if t["type"] == "page"}
    def window(target):
        return browser.cdp("Browser.getWindowForTarget", targetId=target)["windowId"]
    def attach(target):
        return browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    def write(session, value):
        browser.cdp("Network.setCookie", session=session, url=URL, name=COOKIE, value=value)
    def read(session):
        cookies = browser.cdp("Network.getCookies", session=session, urls=[URL])["cookies"]
        return [c["value"] for c in cookies if c["name"] == COOKIE]

    original, = pages()
    source = attach(original)
    write(source, "regular")
    if read(source) != ["regular"]:
        raise AssertionError("Regular Profile fixture cookie was not stored")
    for private in (False, True):
        before = pages()
        new_window(browser.desktop, private)
        target, = until("one additional page from the native window command", lambda: pages() - before, browser.proc)
        if window(original) == window(target):
            raise AssertionError("The native command created a tab in the original window")
        session = attach(target)
        expected = [] if private else ["regular"]
        observed = read(session)
        if observed != expected:
            raise AssertionError(f"private={private}, new window cookies {observed}, expected {expected}")
        if private:
            write(session, "private")
            if read(session) != ["private"] or read(source) != ["regular"]:
                raise AssertionError("The private and normal windows share fixture cookies")
        browser.check("native private window" if private else "native regular window")
        browser.cdp("Target.closeTarget", targetId=target)
        until("original window remains", lambda: pages() == before, browser.proc)
        browser.cdp("Target.activateTarget", targetId=original)
    browser.cdp("Target.detachFromTarget", sessionId=source)
