"""Observe the native layout switches through Chromium's page and profile store."""
import json
import sys

TOOLBAR = "Top Address Toolbar: "
HOVER = "Expand Sidebar on Hover: "


def switch_value(browser, prefix, on, off):
    labels = [value for value in (on, off) if browser.desktop.find(prefix + value)]
    if len(labels) != 1:
        raise AssertionError(f"Expected one {prefix}switch, found {labels}")
    return labels[0] == on


def viewport(browser):
    targets = browser.cdp("Target.getTargets")["targetInfos"]
    target, = [t for t in targets if t["type"] == "page" and t["title"] == "Profile smoke"]
    session = browser.cdp("Target.attachToTarget", targetId=target["targetId"], flatten=True)["sessionId"]
    try:
        return browser.cdp("Page.getLayoutMetrics", session=session)["cssLayoutViewport"]["clientHeight"]
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)


def open_layout(browser):
    browser.settings()
    browser.fill("Filter Settings", "Toolbar")


def change(browser, until):
    open_layout(browser)
    hover = not switch_value(browser, HOVER, "On", "Off")
    browser.click(HOVER + ("Off" if hover else "On"))
    browser.control(HOVER + ("On" if hover else "Off"))
    browser.check("hover preference changed")
    shown = not switch_value(browser, TOOLBAR, "Shown", "Hidden")
    before = viewport(browser)
    browser.click(TOOLBAR + ("Hidden" if shown else "Shown"))
    browser.control(TOOLBAR + ("Shown" if shown else "Hidden"))
    def resized():
        height = viewport(browser)
        return height if (height < before if shown else height > before) else None
    after = until("page gained or lost toolbar height", resized, browser.proc)
    browser.check(f"top toolbar visible={shown}, viewport {before} -> {after}")
    return hover, shown, after


def verify_disk(profile, hover):
    prefs = json.loads((profile / "Default" / "Preferences").read_text(encoding="utf8"))
    actual = prefs.get("vertical_tabs", {}).get("expand_on_hover")
    if actual is not hover:
        raise AssertionError(f"Persisted expand_on_hover={actual}, expected {hover}")


def verify_restart(browser, hover, shown, height):
    open_layout(browser)
    browser.control(HOVER + ("On" if hover else "Off"))
    actual = switch_value(browser, TOOLBAR, "Shown", "Hidden")
    current_height = viewport(browser)
    if (actual, current_height) != (shown, height):
        raise AssertionError(f"After restart toolbar visible={actual}, viewport={current_height}; "
                             f"before shutdown visible={shown}, viewport={height}")
    browser.check("both layout settings survived restart")


def restart_case(start, profile, until):
    with start() as browser:
        hover, shown, height = change(browser, until)
    verify_disk(profile, hover)
    with start() as browser:
        verify_restart(browser, hover, shown, height)


def toolbar(browser, shown):
    browser.control(TOOLBAR + ("Shown" if shown else "Hidden"))


def native_toolbar(browser, until, shown):
    browser.click("Close Settings")
    until(f"Chromium native address field visible={shown}",
          lambda: browser.desktop.native_address_visible() == shown, browser.proc)
    open_layout(browser)


def set_toolbar(browser, until, shown):
    if switch_value(browser, TOOLBAR, "Shown", "Hidden") != shown:
        browser.click(TOOLBAR + ("Hidden" if shown else "Shown"))
    toolbar(browser, shown)
    native_toolbar(browser, until, shown)


def fullscreen_case(start, profile, until):
    with start() as browser:
        open_layout(browser)
        set_toolbar(browser, until, True)
        browser.click("Close Settings")
        page, = [t for t in browser.cdp("Target.getTargets")["targetInfos"]
                 if t["type"] == "page" and t["title"] == "Profile smoke"]
        def state():
            return browser.cdp("Browser.getWindowForTarget", targetId=page["targetId"])["bounds"]["windowState"]
        previous = state()
        browser.desktop.fullscreen()
        until("Chromium entered fullscreen", lambda: state() == "fullscreen", browser.proc)
        if sys.platform == "win32":
            browser.desktop.reveal_sidebar()
            open_layout(browser)
        else:
            browser.desktop.settings()
            browser.fill("Filter Settings", "Toolbar")
        toolbar(browser, True)
        browser.click(TOOLBAR + "Shown")
        toolbar(browser, False)
        browser.click("Close Settings")
        browser.desktop.fullscreen()
        until("original window state restored", lambda: state() == previous, browser.proc)
        open_layout(browser)
        toolbar(browser, False)
        native_toolbar(browser, until, False)
        browser.check("one fullscreen toggle kept toolbar hidden after exit")
