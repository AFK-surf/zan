"""Verify normal and private window creation using native menu input and test-only cookies."""
import sys

from userdata import settle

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


def drag_window(browser, until, target, point, *, scale=1):
    """Drag from a native screen point and restore the original window bounds."""
    from layout import window_bounds
    original = browser.cdp("Browser.getWindowForTarget", targetId=target)
    bounds = original["bounds"]
    if bounds["windowState"] != "normal":
        raise AssertionError(f"Expected a movable browser window, got {bounds}")
    dx, dy = 44, 28
    end = (point[0] + round(dx * scale), point[1] + round(dy * scale))
    last_bounds = None

    def moved():
        nonlocal last_bounds
        current = window_bounds(browser, target)
        last_bounds = current
        actual = (current["left"] - bounds["left"], current["top"] - bounds["top"])
        if abs(actual[0] - dx) <= 2 and abs(actual[1] - dy) <= 2:
            if (current["width"], current["height"]) != (bounds["width"], bounds["height"]):
                raise AssertionError(f"Dragging the toolbar resized the browser: {bounds} -> {current}")
            return actual

    keys = ("left", "top", "width", "height")

    def restore():
        browser.cdp("Browser.setWindowBounds", windowId=original["windowId"],
                    bounds={key: bounds[key] for key in keys})

        def restored():
            current = window_bounds(browser, target)
            return (current.get("windowState") == bounds["windowState"]
                    and all(abs(current[key] - bounds[key]) <= 2 for key in keys))

        until("native window restored", restored, browser.proc, seconds=3)

    failed = True
    try:
        browser.desktop.drag(point, end)
        try:
            actual = until(f"native window moved by ({dx}, {dy})", moved, browser.proc, seconds=3)
        except RuntimeError as error:
            raise RuntimeError(
                f"{error}\nDrag point={point}, end={end}, bounds={bounds}, last_bounds={last_bounds}"
            ) from error
        failed = False
        return actual
    finally:
        settle(failed, restore)
