"""Native sidebar actions against a real browser. CDP supplies fixtures and independent observations."""
import sys
import time

_MAC_ROLES = {
    "Button": "AXButton",
    "TabItem": "AXRadioButton",
    "Switch": "AXCheckBox",
    "Edit": "AXTextField",
    "MenuItem": "AXMenuItem",
    "Group": "AXGroup",
}
_WIN_CONTROL_TYPES = {"Switch": "Button"}


def find_control(desktop, label, control_type, **kwargs):
    if sys.platform == "darwin":
        return desktop.find(label, role=_MAC_ROLES[control_type], **kwargs)
    return desktop.find(label, control_type=_WIN_CONTROL_TYPES.get(control_type, control_type), **kwargs)


def menu_item(browser, until, action):
    # The local menu can move into a separate popup while it opens. Reacquire
    # the single action across all windows after the handoff, including Dismiss.
    previous = None

    def settled():
        nonlocal previous
        items = find_control(browser.desktop, action, "Button")
        point = browser.desktop.row_point(items[0]) if len(items) == 1 else None
        stable = point is not None and point == previous
        previous = point
        return items[0] if stable else None

    return until(action, settled, browser.proc)


def _row_bounds_signature(desktop, node):
    return desktop.row_point(node, 0.0), desktop.row_point(node, 1.0)


def settled_tab_rows(browser, until, titles, *, pinned, min_stable_s=0.12, clock=time.monotonic):
    wanted = tuple(titles)
    previous = None
    stable_since = None

    def settled():
        nonlocal previous, stable_since
        if hasattr(browser.desktop, "focus") and not browser.desktop.focus():
            previous = stable_since = None
            return None
        buttons = browser.desktop.tab_buttons()
        dividers = [node for label, node in buttons if label == "New Tab"]
        if len(dividers) != 1:
            previous = stable_since = None
            return None
        new_tab_y = browser.desktop.row_point(dividers[0])[1]
        found = {}
        signature = []
        for title in wanted:
            rows = [node for label, node in buttons if label == title]
            if len(rows) != 1:
                previous = stable_since = None
                return None
            top_pt, bot_pt = _row_bounds_signature(browser.desktop, rows[0])
            if (pinned and bot_pt[1] >= new_tab_y) or (not pinned and top_pt[1] <= new_tab_y):
                previous = stable_since = None
                return None
            found[title] = rows[0]
            signature.append((top_pt, bot_pt))
        sig = tuple(signature)
        now = clock()
        if sig == previous:
            if stable_since is not None and now - stable_since >= min_stable_s:
                return found
        else:
            previous = sig
            stable_since = now
        return None

    section = "pinned" if pinned else "unpinned"
    return until(f"{', '.join(wanted)} settled in {section} tabs", settled, browser.proc)


def settled_tab_row(browser, until, title, *, pinned, min_stable_s=0.12, clock=time.monotonic):
    return settled_tab_rows(
        browser, until, (title,), pinned=pinned, min_stable_s=min_stable_s, clock=clock
    )[title]


def choose(browser, until, action, seconds=15):
    return invoke(browser, until, action, menu_item(browser, until, action), seconds)


def invoke(browser, until, action, item, seconds=15):
    deadline = time.monotonic() + seconds
    if sys.platform == "win32":
        from win_uia import invoke_control
        invoke_control(lambda: menu_item(browser, until, action), initial=item)
    else:
        browser.desktop.click(item)
    until("tab menu dismissed after " + action,
          lambda: not browser.desktop.find("Dismiss Context Menu")
          and not browser.desktop.find("Sidebar Context Menu"),
          browser.proc, deadline - time.monotonic())
    return deadline


def check_same_tab(browser, until, title):
    browser.desktop.context_menu(browser.control(title, control_type="TabItem"))
    deadline = choose(browser, until, "Mute Tab", seconds=2)
    # No tab switch, navigation or CDP command between Mute and both observations.
    speaker = wait_for_unmute(browser.desktop, title, deadline)
    row, = find_control(browser.desktop, title, "TabItem")
    deadline = time.monotonic() + 2
    browser.desktop.context_menu(row)
    menu = wait_for_unmute(browser.desktop, "Tab", deadline)
    require_muted(title, menu, speaker)

    # The initial menu may have been the local copy. Recheck both controls
    # after Dismiss settles in the popup, before closing it or touching CDP.
    dismiss = menu_item(browser, until, "Dismiss Context Menu")
    speaker, _ = mute_state(browser.desktop, title)
    menu, _ = mute_state(browser.desktop, "Tab")
    require_muted(title, menu, speaker)
    invoke(browser, until, "Dismiss Context Menu", dismiss)
    browser.check("native mute on " + title)
    print(f"Same-tab mute: menu={menu!r}, speaker={speaker!r}", flush=True)


def require_muted(title, menu, speaker):
    if (menu, speaker) != ("Unmute Tab", "Unmute " + title):
        raise AssertionError(f"Expected both controls to offer Unmute on the same tab: menu={menu!r}, speaker={speaker!r}")


def mute_state(desktop, subject):
    expected, old = "Unmute " + subject, "Mute " + subject
    matches = find_control(desktop, expected, "Button")
    if find_control(desktop, old, "Button"):
        return (old + " and " + expected if matches else old), None
    if len(matches) != 1:
        return ("ambiguous" if matches else "absent"), None
    return expected, matches[0]


def wait_for_unmute(desktop, subject, deadline):
    previous = None
    state = "timed out"
    while time.monotonic() < deadline:
        state, item = mute_state(desktop, subject)
        if item is None:
            previous = None
        else:
            point = desktop.row_point(item) if subject == "Tab" else None
            if point == previous:
                return state if time.monotonic() <= deadline else "late " + state
            previous = point
            state = "moving " + state
        time.sleep(max(0, min(.025, deadline - time.monotonic())))
    return state


def check_audible(browser, until):
    title = "Audible mute fixture"
    target = browser.cdp("Target.createTarget", url="data:text/html,<title>Preparing%20audio</title>")["targetId"]
    browser.control("Preparing audio", control_type="TabItem")
    session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    result = browser.cdp("Runtime.evaluate", session=session, userGesture=True, awaitPromise=True, returnByValue=True,
                         expression="""(async () => {
                             const ctx = window.audio = new AudioContext();
                             const osc = window.osc = ctx.createOscillator(), gain = ctx.createGain();
                             gain.gain.value = 0.12;
                             osc.connect(gain).connect(ctx.destination);
                             osc.start(); await ctx.resume(); return ctx.state;
                         })()""")
    if result["result"].get("value") != "running":
        raise AssertionError(f"Fixture audio could not start: {result}")
    # Publish the final title once AudioContext is running; browser.control("Mute " + title)
    # below still waits for Chromium's live speaker indicator to appear.
    browser.cdp("Runtime.evaluate", session=session, expression="document.title = 'Audible mute fixture'")
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.control("Mute " + title, control_type="Button")
    check_same_tab(browser, until, title)
    browser.cdp("Target.closeTarget", targetId=target)


def check_tabs(browser, until):
    def targets():
        return {t["targetId"]: t["url"] for t in browser.cdp("Target.getTargets")["targetInfos"]
                if t["type"] == "page"}

    control = "Profile smoke"
    browser.control(control, control_type="TabItem")
    baseline, = targets()
    check_audible(browser, until)
    until("only control tab after audio fixture", lambda: set(targets()) == {baseline}, browser.proc)
    title = "Tab actions fixture"
    url = "data:text/html,<title>Tab%20actions%20fixture</title>"
    target = browser.cdp("Target.createTarget", url=url)["targetId"]
    browser.control(title, control_type="TabItem")
    committed = targets()[target]

    def menu(row):
        browser.desktop.context_menu(browser.control(row, control_type="TabItem"))

    def row_y(label):
        return browser.desktop.row_point(browser.control(label, control_type="TabItem"))[1]

    rows = settled_tab_rows(browser, until, (title, control), pinned=False)
    upper, lower = sorted((control, title), key=lambda label: browser.desktop.row_point(rows[label])[1])
    start = browser.desktop.row_point(rows[lower])
    end = browser.desktop.row_point(rows[upper], .15)
    if sys.platform == "darwin":
        browser.desktop.drag(start, end, steps=16)
    else:
        browser.desktop.drag(start, end)
    until("drag changed the order of both tab rows", lambda: row_y(lower) < row_y(upper), browser.proc)
    if set(targets()) != {baseline, target}:
        raise AssertionError("Tab identities changed on drag")
    browser.check("tabs reordered")
    for pinned, action in ((False, "Pin Tab"), (True, "Unpin Tab")):
        browser.desktop.context_menu(settled_tab_row(browser, until, title, pinned=pinned))
        choose(browser, until, action)
    browser.desktop.context_menu(settled_tab_row(browser, until, title, pinned=False))
    menu_item(browser, until, "Pin Tab")
    browser.check("tab pinned then unpinned")
    choose(browser, until, "Close Tab")
    until("only control tab remains", lambda: set(targets()) == {baseline}, browser.proc)
    browser.check("tab closed")
    menu(control)
    choose(browser, until, "Reopen Closed Tab")
    browser.control(title, control_type="TabItem")

    def restored():
        current = targets()
        if baseline in current and len(current) == 2:
            return next((key for key, url in current.items() if key != baseline and url == committed), None)

    restored_id = until("closed URL restored alongside the retained tab", restored, browser.proc)
    browser.check("tab restored")

    # This fixture has no audio. Even here muting must surface a speaker and
    # update the menu before a tab switch can trigger a fresh snapshot.
    check_same_tab(browser, until, title)
    session = browser.cdp("Target.attachToTarget", targetId=restored_id, flatten=True)["sessionId"]

    def visible():
        result = browser.cdp("Runtime.evaluate", session=session, expression="document.visibilityState")
        return result["result"].get("value")

    for expected in ("Unmute Tab", "Mute Tab"):
        browser.click(control, control_type="TabItem")
        until("fixture hidden", lambda: visible() == "hidden", browser.proc)
        if sys.platform == "win32":
            until(
                "UIA SelectionItem.IsSelected reflects active control tab",
                lambda: (
                    bool(browser.control(control, control_type="TabItem").iface_selection_item.CurrentIsSelected)
                    and not bool(browser.control(title, control_type="TabItem").iface_selection_item.CurrentIsSelected)
                ),
                browser.proc,
            )
        browser.click(title, control_type="TabItem")
        until("fixture visible", lambda: visible() == "visible", browser.proc)
        if sys.platform == "win32":
            until(
                "UIA SelectionItem.IsSelected reflects active fixture tab",
                lambda: (
                    bool(browser.control(title, control_type="TabItem").iface_selection_item.CurrentIsSelected)
                    and not bool(browser.control(control, control_type="TabItem").iface_selection_item.CurrentIsSelected)
                ),
                browser.proc,
            )
        menu(title)
        if expected == "Unmute Tab":
            choose(browser, until, expected)
        else:
            menu_item(browser, until, expected)
            choose(browser, until, "Dismiss Context Menu")
    browser.cdp("Target.detachFromTarget", sessionId=session)
    browser.cdp("Target.closeTarget", targetId=restored_id)
    until("only control tab after restore fixture", lambda: set(targets()) == {baseline}, browser.proc)
    browser.check("mute and unmute survived tab switches")
