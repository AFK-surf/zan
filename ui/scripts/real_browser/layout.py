"""Observe the native layout switches through Chromium's page and profile store."""
import json
import sys
import time
from urllib.parse import quote

from tabs import find_control, find_many
from userdata import read
import window_actions

TOOLBAR = "Top Address Toolbar: "
HOVER = "Expand Sidebar on Hover: "


def switch_value(browser, until, prefix, on, off, expected=None):
    wanted = None if expected is None else (on if expected else off)
    specs = ((prefix + on, "Switch"), (prefix + off, "Switch"))

    def unique():
        found = find_many(browser.desktop, specs)
        labels = [value for value in (on, off) for _ in found[(prefix + value, "Switch")]]
        if len(labels) == 1 and (wanted is None or labels[0] == wanted):
            return labels[0]

    return until("exactly one " + prefix + (wanted or f"{on} or {off}"), unique, browser.proc) == on


def probe_url(title):
    return "data:text/html," + quote(f"<title>{title}</title>", safe="")


def _match_probe_target(targets, title, expected_url):
    pages = [t for t in targets if t["type"] == "page" and t["title"] == title]
    if len(pages) != 1:
        raise AssertionError(f"Expected one launch page for {title!r}, found {len(pages)}")
    page, = pages
    if page["url"] != expected_url:
        raise AssertionError(f"Wrong launch URL for {title!r}: {page['url']}")
    return page["targetId"]


def probe_target(browser, targets=None, timeout=5.0, *, clock=time.monotonic, sleep=time.sleep):
    title = browser.launch_title
    expected_url = probe_url(title)
    if targets is not None:
        return _match_probe_target(targets, title, expected_url)

    proc = getattr(browser, "proc", None)

    def check_alive():
        if proc is not None and proc.poll() is not None:
            raise RuntimeError(
                f"Browser exited ({proc.returncode}) waiting for launch page {title!r}"
            )

    deadline = clock() + timeout
    step = 0.025
    while True:
        check_alive()
        current = browser.cdp("Target.getTargets")["targetInfos"]
        check_alive()
        pages = [t for t in current if t["type"] == "page" and t["title"] == title]
        if len(pages) > 1:
            raise AssertionError(f"Expected one launch page for {title!r}, found {len(pages)}")
        if len(pages) == 1:
            page, = pages
            if page["url"] != expected_url:
                raise AssertionError(f"Wrong launch URL for {title!r}: {page['url']}")
            return page["targetId"]
        now = clock()
        if now >= deadline:
            raise AssertionError(f"Expected one launch page for {title!r}, found 0")
        sleep(min(step, deadline - now))
        step = min(step * 1.5, 0.1)
        check_alive()
        if clock() >= deadline:
            raise AssertionError(f"Expected one launch page for {title!r}, found 0")


def viewport(browser, expected=None):
    target = probe_target(browser)
    session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    try:
        def document():
            current = browser.cdp("Runtime.evaluate", session=session, returnByValue=True,
                                  expression="[document.title, location.href, document.visibilityState]")
            title = browser.launch_title
            if current["result"].get("value") != [title, probe_url(title), "visible"]:
                raise AssertionError(f"Expected visible launch document for {title!r}, found {current}")
            frame = browser.cdp("Page.getFrameTree", session=session)["frameTree"]["frame"]
            return target, frame["loaderId"]

        page = document()
        if not page[1] or (expected is not None and page != expected):
            raise AssertionError(f"Expected document {expected}, found {page}")
        height = browser.cdp("Page.getLayoutMetrics", session=session)["cssLayoutViewport"]["clientHeight"]
        if document() != page:
            raise AssertionError("Page reloaded while measuring the viewport")
        return page, height
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)


def window_bounds(browser, target=None):
    if target is None:
        target = probe_target(browser)
    return browser.cdp("Browser.getWindowForTarget", targetId=target)["bounds"]


def open_layout(browser):
    browser.open_settings()
    browser.fill("Filter Settings", "Toolbar")


def change(browser, until):
    open_layout(browser)
    hover = not switch_value(browser, until, HOVER, "On", "Off")
    browser.click(HOVER + ("Off" if hover else "On"), control_type="Switch")
    switch_value(browser, until, HOVER, "On", "Off", hover)
    browser.check("hover preference changed")
    shown = not switch_value(browser, until, TOOLBAR, "Shown", "Hidden")
    page, before = viewport(browser)
    browser.click(TOOLBAR + ("Hidden" if shown else "Shown"), control_type="Switch")
    toolbar(browser, until, shown)
    def resized():
        _, height = viewport(browser, page)
        return height if (height < before if shown else height > before) else None
    after = until("page gained or lost toolbar height", resized, browser.proc)
    bounds = window_bounds(browser, page[0])
    browser.check(f"top toolbar visible={shown}, viewport {before} -> {after}, bounds={bounds}")
    return hover, shown, after, bounds


def verify_disk(profile, hover, shown, until):
    path = profile / "Default" / "Preferences"
    prefs = json.loads(until("readable Preferences after shutdown", lambda: read(path)))
    actual = prefs.get("vertical_tabs", {}).get("expand_on_hover")
    if actual is not hover:
        raise AssertionError(f"Persisted expand_on_hover={actual}, expected {hover}")
    actual = prefs.get("zan", {}).get("top_toolbar_visible")
    if actual is not shown:
        raise AssertionError(f"Persisted top_toolbar_visible={actual}, expected {shown}")


def verify_restart(browser, until, hover, shown, height, expected_bounds=None):
    open_layout(browser)
    switch_value(browser, until, HOVER, "On", "Off", hover)
    toolbar(browser, until, shown)
    last = {"height": None, "bounds": None}

    def matched():
        page, current_height = viewport(browser)
        current_bounds = window_bounds(browser, page[0])
        last["height"] = current_height
        last["bounds"] = current_bounds
        if current_height != height:
            return False
        if expected_bounds is not None and (
                current_bounds.get("width") != expected_bounds.get("width")
                or current_bounds.get("height") != expected_bounds.get("height")):
            return False
        return True

    try:
        until("restarted viewport and window bounds match before shutdown", matched, browser.proc)
    except RuntimeError as error:
        raise AssertionError(
            f"After restart viewport={last['height']} (bounds={last['bounds']}), "
            f"before shutdown viewport={height} (bounds={expected_bounds})"
        ) from error
    browser.check("both layout settings survived restart")


def restart_case(start, profile, until):
    with start() as browser:
        hover, shown, height, bounds = change(browser, until)
    verify_disk(profile, hover, shown, until)
    # The original launch page can be restored alongside the new command-line tab.
    with start(title="Layout restart probe") as browser:
        verify_restart(browser, until, hover, shown, height, bounds)


def toolbar(browser, until, shown):
    switch_value(browser, until, TOOLBAR, "Shown", "Hidden", shown)


def wait_stable(browser, until, description, observe, *, settle=.5):
    # Ignore the brief loss of controls and intermediate bounds during a window transition.
    previous, since = None, None

    def settled():
        nonlocal previous, since
        value = observe()
        now = time.monotonic()
        if value is None or value != previous:
            previous, since = value, now
            return False
        return now - since >= settle

    until(description, settled, browser.proc)
    return previous


def native_toolbar(browser, until, shown):
    browser.click("Close Settings", control_type="Button")
    batch_find = getattr(type(browser.desktop), "find_many", None)
    views_visible_fn = getattr(type(browser.desktop), "views_address_visible", None)

    def visible():
        if callable(batch_find) and callable(views_visible_fn):
            specs = [("Close Settings", None), ("Top Address Toolbar", "ToolBar")]
            if not shown:
                specs.append(("Address Bar Host", None))
            found = find_many(browser.desktop, specs)
            if found[("Close Settings", None)]:
                return None
            # Only the sidebar has an Address Bar Host. Search all windows because a member can take focus.
            if not shown and not found[("Address Bar Host", None)]:
                return None
            toolbar_visible = (
                True
                if found[("Top Address Toolbar", "ToolBar")]
                else bool(views_visible_fn(browser.desktop))
            )
            return True if toolbar_visible == shown else None
        if browser.desktop.find("Close Settings"):
            return None
        # Only the sidebar has an Address Bar Host. Search all windows because a member can take focus.
        if not shown and not browser.desktop.find("Address Bar Host"):
            return None
        return True if browser.desktop.native_address_visible() == shown else None

    wait_stable(browser, until, f"native top address toolbar visible={shown}", visible, settle=.25)


def set_toolbar(browser, until, shown):
    if switch_value(browser, until, TOOLBAR, "Shown", "Hidden") != shown:
        browser.click(TOOLBAR + ("Hidden" if shown else "Shown"), control_type="Switch")
    toolbar(browser, until, shown)
    native_toolbar(browser, until, shown)


def fullscreen_case(start, profile, until):
    with start() as browser:
        open_layout(browser)
        set_toolbar(browser, until, True)
        if sys.platform == "win32":
            open_layout(browser)
            if not switch_value(browser, until, HOVER, "On", "Off"):
                browser.click(HOVER + "Off", control_type="Switch")
            switch_value(browser, until, HOVER, "On", "Off", True)
            browser.click("Close Settings", control_type="Button")
        target = probe_target(browser)

        def bounds():
            return browser.cdp("Browser.getWindowForTarget", targetId=target)["bounds"]

        def wait_window(expected):
            def at_destination():
                window = bounds()
                return window if window["windowState"] == expected else None
            wait_stable(browser, until, "stable window in " + expected, at_destination)

        previous = bounds()["windowState"]
        if previous == "fullscreen":
            raise AssertionError("Expected a windowed browser before entering fullscreen")
        stage = "enter fullscreen"
        try:
            browser.desktop.fullscreen()
            wait_window("fullscreen")
            stage = "open native Settings in fullscreen"
            print("Fullscreen Settings entry", bounds(), flush=True)
            window = browser.desktop.fullscreen_settings(browser, until)
            stage = "filter fullscreen Settings"
            browser.fill("Filter Settings", "Toolbar")
            toolbar(browser, until, True)
            stage = "hide the toolbar once"
            browser.click(TOOLBAR + "Shown", control_type="Switch")
            toolbar(browser, until, False)
            browser.click("Close Settings", control_type="Button")
            stage = "exit fullscreen"
            if sys.platform == "darwin":
                browser.desktop.exit_fullscreen(browser, until, window, bounds)
                stage = "open Settings in the restored window"
                browser.desktop.restored_settings(browser, until, window, bounds, previous)
                stage = "verify the restored window"
                browser.fill("Filter Settings", "Toolbar")
            else:
                browser.desktop.fullscreen()
                wait_window(previous)
                stage = "verify the restored window"
                open_layout(browser)
            toolbar(browser, until, False)
            native_toolbar(browser, until, False)
            browser.check("one fullscreen toggle kept toolbar hidden after exit")
        except Exception as error:
            print(f"Fullscreen stage {stage} failed: {error}", flush=True)
            try:
                desktop = browser.desktop
                labels = ("Create New", "Zan Menu", "Settings", "Filter Settings",
                          TOOLBAR + "Shown", TOOLBAR + "Hidden", HOVER + "On", HOVER + "Off")
                print("Fullscreen failure:", stage, bounds(), "focused fullscreen:", bool(desktop.fullscreen_focus()),
                      "native address:", desktop.native_address_visible(),
                      {label: len(desktop.find(label)) for label in labels}, flush=True)
            except Exception as detail:
                print(f"Could not inspect fullscreen controls: {detail}", flush=True)
            raise


def private_right_pref_ignored_case(start, profile, until):
    """When `--disable-zan-rail-in-place` is active, a stored
    `sidebar_side=\"right\"` pref must NOT force the top toolbar visible or
    place the sidebar on the right in a newly opened Private/Incognito window."""
    prefs_dir = profile / "Default"
    prefs_dir.mkdir(parents=True, exist_ok=True)
    (prefs_dir / "Preferences").write_text(
        json.dumps({"zan": {"top_toolbar_visible": False, "sidebar_side": "right"}}),
        encoding="utf-8",
    )
    with start(
        title="Private right-pref probe",
        extra_args=["--disable-zan-rail-in-place"],
    ) as browser:
        def pages():
            targets = browser.cdp("Target.getTargets")["targetInfos"]
            return {t["targetId"] for t in targets if t["type"] == "page"}

        def window_id(target):
            return browser.cdp("Browser.getWindowForTarget", targetId=target)["windowId"]

        original = probe_target(browser)
        before = pages()
        window_actions.new_window(browser.desktop, private=True)
        private_target, = until(
            "private window page target",
            lambda: pages() - before,
            browser.proc,
        )
        if window_id(private_target) == window_id(original):
            raise AssertionError("Expected private window to open in a separate browser window")

        def private_left_and_toolbar_hidden():
            if browser.desktop.native_address_visible():
                return None
            return True if browser.desktop.sidebar_on_left() is True else None

        wait_stable(
            browser,
            until,
            "private window keeps top toolbar hidden and sidebar on left",
            private_left_and_toolbar_hidden,
            settle=.25,
        )
        browser.check("private window ignores stored right-side pref when --disable-zan-rail-in-place is set")
        browser.cdp("Target.closeTarget", targetId=private_target)
        until("private window closed", lambda: pages() == before, browser.proc)
        browser.cdp("Target.activateTarget", targetId=original)
