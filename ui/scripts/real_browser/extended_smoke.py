"""Scheduled desktop interactions. Each case owns its browser and profile."""
import itertools
import json
import re
import sys
import time
import traceback

from address_search import search_provider
import atc_routing
import layout
import tabs
from userdata import read, scratch


def targets(b):
    return b.cdp("Target.getTargets")["targetInfos"]


def attach(b, target):
    return b.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]


def evaluate(b, session, expression):
    return b.cdp("Runtime.evaluate", session=session, expression=expression,
                 returnByValue=True)["result"]["value"]


def new_tab(b, wait, title):
    target = b.cdp("Target.createTarget", url=layout.probe_url(title))["targetId"]
    session = attach(b, target)
    wait(title + " active", lambda: evaluate(b, session, "document.title") == title
         and evaluate(b, session, "!document.hidden"), b.proc)
    tabs.settled_tab_row(b, wait, title, pinned=False)
    return target, session


def split(b, wait, base):
    first = attach(b, layout.probe_target(b))
    _, second = new_tab(b, wait, "Partner")
    width = evaluate(b, second, "innerWidth")

    def widths():
        return [evaluate(b, s, "document.hidden ? 0 : innerWidth") for s in (first, second)]

    def toggle(action, *, split_with=None):
        tabs.open_tab_context_menu(b, wait, "Partner", pinned=False, split_with=split_with)
        tabs.choose(b, wait, action)

    toggle("Add Split View")
    wait("two visible narrower pages", lambda: all(0 < w < width for w in widths()), b.proc)
    toggle("Exit Split View", split_with="Origin")
    wait("one full-width page", lambda: sorted(widths()) == [0, width], b.proc)


def pointer():
    """Raw pointer input for a drag that is held across waits: hover, press, drag_to, release."""
    if sys.platform == "darwin":
        from mac import Q
        def send(kind):
            return lambda point: Q.CGEventPost(Q.kCGHIDEventTap, Q.CGEventCreateMouseEvent(
                None, kind, point, Q.kCGMouseButtonLeft))
        return (send(Q.kCGEventMouseMoved), send(Q.kCGEventLeftMouseDown),
                send(Q.kCGEventLeftMouseDragged), send(Q.kCGEventLeftMouseUp))
    from pywinauto import mouse
    move = lambda point: mouse.move(coords=point)
    return move, lambda point: mouse.press(coords=point), move, lambda point: mouse.release(coords=point)


def _control_rect(desktop, node):
    if sys.platform == "darwin":
        return desktop.bounds(node)
    rect = node.rectangle()
    return rect.left, rect.top, rect.width(), rect.height()


def _assert_visible_in_window(desktop, node, bounds, label):
    x, y, width, height = _control_rect(desktop, node)
    if width <= 0 or height <= 0:
        raise AssertionError(f"{label} has degenerate size {width}x{height}")
    win_left, win_top = bounds["left"], bounds["top"]
    win_right, win_bottom = win_left + bounds["width"], win_top + bounds["height"]
    cx, cy = x + width / 2.0, y + height / 2.0
    if not (win_left <= cx <= win_right and win_top <= cy <= win_bottom):
        raise AssertionError(
            f"{label} center ({cx:.1f}, {cy:.1f}) outside window bounds {bounds}"
        )


def _toggle_sidebar_shortcut(b):
    b.desktop.focus()
    if sys.platform == "darwin":
        from mac import Q
        _send_chord(b, 1, Q.kCGEventFlagMaskCommand, "^+s")
    else:
        _send_chord(b, 1, 0, "^+s")


def _guard_hidden_topbar_flyout(b, wait, widths, hover, shown):
    # Regression guard for #1854: with the Top Address Toolbar hidden and the sidebar
    # collapsed (0-DIP, railInPlace=false), hovering the left window edge twice in a row
    # must fly out a laid-out sidebar (non-zero bounds inside the window and hit-testable
    # split tab rows, not an empty shadow box), then restore docked sidebar and toolbar state.
    collapsed_before = sum(widths())
    _toggle_sidebar_shortcut(b)
    wait("sidebar restored before hidden-topbar hover guard", shown, b.proc)
    docked_width = layout.wait_stable(
        b,
        wait,
        "page width returned to docked width before hidden-topbar hover guard",
        lambda: w if shown() and 0 < (w := sum(widths())) < collapsed_before else None,
    )

    layout.open_layout(b)
    initial_toolbar = layout.switch_value(b, wait, layout.TOOLBAR, "Shown", "Hidden")
    layout.set_toolbar(b, wait, False)

    bounds = layout.window_bounds(b)
    left, y = bounds["left"], bounds["top"] + bounds["height"] // 2
    on_page = (left + bounds["width"] * 5 // 8, y)
    away = itertools.cycle((on_page, (on_page[0] + 2, on_page[1] + 1)))

    hover(on_page)
    b.click("Toggle Sidebar", control_type="Button", invoke=True)
    wait("sidebar collapsed with hidden top toolbar", lambda: not shown(), b.proc)
    layout.wait_stable(
        b,
        wait,
        "page width stabilized with hidden top toolbar and collapsed sidebar",
        lambda: w if (hover(next(away)) or True) and (w := sum(widths())) > docked_width else None,
    )

    edge = itertools.cycle((left + dx, y) for dx in (2, 5, 9, 12))
    for cycle in (1, 2):
        wait(
            f"hidden-topbar hover {cycle} flies sidebar out",
            lambda: hover(next(edge)) or shown(),
            b.proc,
        )
        rows = tabs.settled_tab_rows(
            b,
            wait,
            ("Origin", "Partner"),
            pinned=False,
            predicate=lambda found: tabs.is_split_pair(b.desktop, found["Origin"], found["Partner"]),
        )
        tabs_nodes = b.desktop.find("Tabs")
        if not tabs_nodes:
            raise AssertionError(f"Hidden-topbar flyout {cycle} missing Tabs container")
        _assert_visible_in_window(b.desktop, tabs_nodes[0], bounds, f"Hidden-topbar flyout {cycle} Tabs")
        for title in ("Origin", "Partner"):
            row = rows[title]
            _assert_visible_in_window(b.desktop, row, bounds, f"Hidden-topbar flyout {cycle} tab {title}")
            b.desktop.require_own_point(tuple(map(round, b.desktop.row_point(row))))
        if cycle == 1:
            wait(
                "hidden-topbar flyout 1 closes when pointer returns to page",
                lambda: hover(next(away)) or not shown(),
                b.proc,
            )

    b.click("Toggle Sidebar", control_type="Button", invoke=True)
    layout.wait_stable(
        b,
        wait,
        "sidebar stays docked at docked width after hidden-topbar restore",
        lambda: w if (hover(next(away)) or True) and shown() and abs((w := sum(widths())) - docked_width) <= 2 else None,
        settle=.25,
    )
    if initial_toolbar:
        layout.open_layout(b)
        layout.set_toolbar(b, wait, True)


def flyout_split(b, wait, base):
    # With the sidebar collapsed, hovering the window's edge flies it out over the page. A tab
    # dragged out of it closes the flyout under the held drag; dropped on the page's far edge it
    # must still split the view.
    first = attach(b, layout.probe_target(b))
    _, second = new_tab(b, wait, "Partner")
    docked = evaluate(b, second, "innerWidth")
    bounds = layout.window_bounds(b)
    left, y = bounds["left"], bounds["top"] + bounds["height"] // 2
    on_page = (left + bounds["width"] * 5 // 8, y)
    drop = (left + bounds["width"] - 80, y)
    hover, press, drag_to, release = pointer()
    shown = lambda: bool(b.desktop.find("Tabs"))

    hover(on_page)
    b.click("Toggle Sidebar", control_type="Button", invoke=True)
    wait("sidebar collapsed", lambda: not shown(), b.proc)
    full = layout.wait_stable(b, wait, "page width with the sidebar collapsed",
                              lambda: w if (w := evaluate(b, second, "innerWidth")) > docked else None)

    def widths():
        return [evaluate(b, s, "document.hidden ? 0 : innerWidth") for s in (first, second)]

    # The edge strip is a few pixels wide and starts at the window's visible edge, which on
    # Windows lies inside the reported bounds (the invisible resize border): sweep both.
    edge = itertools.cycle((left + dx, y) for dx in (2, 5, 9, 12))
    wait("hovering the window edge flies the sidebar out", lambda: hover(next(edge)) or shown(), b.proc)
    row = tabs.settled_tab_row(b, wait, "Origin", pinned=False)
    start = tuple(map(round, b.desktop.row_point(row)))
    b.desktop.require_own_point(start)
    hover(start)
    press(start)
    try:
        for i in range(1, 13):
            time.sleep(.025)
            drag_to(tuple(round(a + (c - a) * i / 12) for a, c in zip(start, on_page)))
        held = itertools.cycle((on_page, (on_page[0] + 2, on_page[1] + 1)))
        wait("flyout closes under the held drag", lambda: drag_to(next(held)) or not shown(), b.proc)
        for i in range(1, 7):
            time.sleep(.025)
            drag_to(tuple(round(a + (c - a) * i / 6) for a, c in zip(on_page, drop)))
    finally:
        release(drop)
    wait("two visible narrower pages", lambda: all(0 < w < full for w in widths()), b.proc)
    _guard_hidden_topbar_flyout(b, wait, widths, hover, shown)


def tearoff(b, wait, base):
    original = layout.probe_target(b)
    target, _ = new_tab(b, wait, "Detach")

    def window(tid):
        return b.cdp("Browser.getWindowForTarget", targetId=tid)["windowId"]

    source = window(original)
    if window(target) != source:
        raise AssertionError("Expected two tabs in the same browser window")
    # Reserve desktop space for an outside drop, even on the 1024px runner.
    b.cdp("Browser.setWindowBounds", windowId=source, bounds={"left": 0, "width": 760})
    wait("room for drop", lambda: (r := layout.window_bounds(b))["left"] + r["width"] < 880, b.proc)
    row = tabs.settled_tab_row(b, wait, "Detach", pinned=False)
    start = b.desktop.row_point(row)
    b.desktop.require_own_point(start)
    end = (950, start[1])
    hover, press, drag_to, release = pointer()
    hover(start)
    press(start)
    try:
        for i in range(1, 13):
            drag_to((round(start[0] + (950 - start[0]) * i / 12), start[1]))
    finally:
        release(end)
    wait("detached page in its own window", lambda: window(original) == source
         and window(target) != source, b.proc)


def mru(b, wait, base):
    first = attach(b, layout.probe_target(b))
    _, previous = new_tab(b, wait, "Previous")
    _, last = new_tab(b, wait, "Last")
    # From the last tab, a simple forward cycle would select the first.
    if sys.platform == "darwin":
        from mac import Q
        def control(down):
            event = Q.CGEventCreateKeyboardEvent(None, 59, down)
            Q.CGEventSetFlags(event, Q.kCGEventFlagMaskControl if down else 0)
            Q.CGEventPostToPid(b.proc.pid, event)
        control(True)
        try:
            b.desktop.key(48, Q.kCGEventFlagMaskControl)
        finally:
            control(False)
    else:
        b.desktop.shortcut("^{TAB}")
    wait("Ctrl+Tab activates previous page", lambda: [
        evaluate(b, s, "document.hidden") for s in (first, previous, last)
    ] == [True, False, True], b.proc)


def undo(b, wait, base):
    # Clear Today is the tab-close operation that offers a toast action.
    original = layout.probe_target(b)
    origin = attach(b, original)
    url = base + "page2"
    tid = b.cdp("Target.createTarget", url=url)["targetId"]
    row = tabs.settled_tab_row(b, wait, "Address Bar Page 2", pinned=False)
    # Clear Today preserves the active tab. Keep the HTTP fixture in the background.
    b.cdp("Target.activateTarget", targetId=original)
    wait("original active", lambda: evaluate(b, origin, "!document.hidden"), b.proc)
    point = b.desktop.row_point(row)
    b.desktop.require_own_point(point)
    if sys.platform == "darwin":
        from mac import Q
        b.desktop.mouse(point, Q.kCGMouseButtonLeft, Q.kCGEventMouseMoved)
    else:
        from pywinauto import mouse
        mouse.move(coords=point)
    b.click("Clear Today tabs", control_type="Button", invoke=True)
    wait("fixture tab removed", lambda: all(t["targetId"] != tid for t in targets(b)), b.proc)
    b.click("Undo", control_type="Button", invoke=True)
    wait("restored URL", lambda: any(t["type"] == "page" and t["url"] == url
                                    for t in targets(b)), b.proc)
    tabs.settled_tab_row(b, wait, "Address Bar Page 2", pinned=False)


def escape(b):
    if sys.platform == "darwin":
        b.desktop.key(53)
    else:
        b.desktop.shortcut("{ESC}")


def preview(b, wait, base, *, little):
    session = attach(b, layout.probe_target(b))
    url = base + "page3"
    evaluate(b, session, f"""document.body.innerHTML =
        '<a style="display:block;height:100vh" href="{url}">Preview</a>'""")
    button = "right" if little else "left"
    for event in ("mousePressed", "mouseReleased"):
        b.cdp("Input.dispatchMouseEvent", session=session, type=event, x=40, y=40,
              button=button, clickCount=1, modifiers=0 if little else 8)
    if little:
        # The macOS native menu exposes a menu item, the Windows page menu a button.
        role = "MenuItem" if sys.platform == "darwin" else "Button"
        b.click("Open with Little Zan", control_type=role, invoke=True)
        b.control("Copy URL", control_type="Button")
    child = wait("preview loaded", lambda: next((t["targetId"] for t in targets(b)
                 if t["url"] == url and t["title"] == "Address Bar Page 3"), None), b.proc)
    # A separate Little Zan window may fully occlude the original on Windows.
    if not little:
        wait("original page still visible", lambda: evaluate(b, session, "!document.hidden"), b.proc)
    escape(b)
    wait("preview closed", lambda: all(t["targetId"] != child for t in targets(b))
         and evaluate(b, session, "document.hasFocus()"), b.proc)


def peek(b, wait, base):
    preview(b, wait, base, little=False)


def little_zan(b, wait, base):
    preview(b, wait, base, little=True)


def find_download_row(desktop, filename, *, platform=None):
    """Find the unique completed download row button in Library matching `filename + ', '`."""
    plat = platform or sys.platform
    prefix = filename + ", "
    if plat == "darwin":
        from mac import attr
        matches = [
            node for node, role, (title, desc) in desktop.walk(
                attr(desktop.app, "AXWindows"), ("AXTitle", "AXDescription"))
            if role == "AXButton" and (desc or title or "").startswith(prefix)
        ]
    else:
        matches = [
            el for root in desktop.roots()
            for el in root.descendants(control_type="Button")
            if el.is_visible() and (el.window_text() or "").startswith(prefix)
        ]
    if len(matches) > 1:
        raise RuntimeError(f"Ambiguous download row for {filename}: found {len(matches)}")
    return matches[0] if matches else None


def downloads(b, wait, base):
    folder = b.profile / "downloads"
    folder.mkdir()
    b.cdp("Browser.setDownloadBehavior", behavior="allow", downloadPath=str(folder))
    target = layout.probe_target(b)
    session = attach(b, target)
    b.cdp("Page.navigate", session=session, url=base + "drop_target")
    wait("drop target page ready",
         lambda: evaluate(b, session, "document.title") == "Drop Target"
         and evaluate(b, session, "!document.hidden"), b.proc)
    name = "zan-fixture.txt"
    evaluate(b, session, f"""(() => {{
        const a = document.createElement('a');
        a.href = URL.createObjectURL(new Blob(['fixture'], {{type:'text/plain'}}));
        a.download = '{name}';
        a.click();
        return true;
    }})()""")
    wait("download complete", lambda: (folder / name).is_file(), b.proc)
    b.click("Library", control_type="Button", invoke=True)
    b.control("Search Library", control_type="Edit")
    row = wait("download row in Library", lambda: find_download_row(b.desktop, name), b.proc)

    # Exercise native OS download file drag-out (#1602/#1608) from the Library row in the
    # left sidebar into the real HTML5 file drop zone on the visible web page, and assert
    # the drop target receives the exact filename and file contents via OS drag delivery.
    bounds = layout.window_bounds(b, target)
    start = tuple(map(round, b.desktop.row_point(row)))
    b.desktop.require_own_point(start)
    drop_x = bounds["left"] + bounds["width"] * 5 // 8
    drop_y = max(bounds["top"] + 120, min(start[1], bounds["top"] + bounds["height"] - 80))
    end = (drop_x, drop_y)
    hover, press, drag_to, release = pointer()
    hover(start)
    press(start)
    try:
        for i in range(1, 13):
            time.sleep(0.025)
            drag_to((
                round(start[0] + (end[0] - start[0]) * i / 12),
                round(start[1] + (end[1] - start[1]) * i / 12),
            ))
        # Hold the drag over the drop target until the page's dragover handler has
        # acknowledged the OS file drag (preventDefault), so release(end) cannot
        # race ahead of async file-probe / AppKit drag-session startup and open the
        # dropped file in a new tab instead of firing the page's drop handler.
        held = itertools.cycle((end, (end[0] + 1, end[1])))
        wait("drop target saw dragover",
             lambda: drag_to(next(held)) or evaluate(b, session, "Boolean(window.__dragover)"),
             b.proc)
    finally:
        release(end)
    dropped = wait(
        "OS file drop delivered to drop target page",
        lambda: evaluate(b, session, "window.__dropped"),
        b.proc,
    )
    if dropped != {"name": name, "text": "fixture"}:
        raise AssertionError(f"Unexpected file drop payload: {dropped!r}")
    b.click("Library", control_type="Button", invoke=True)
    wait("Library closed after download drag-out",
         lambda: not b.desktop.find("Search Library"), b.proc)


def shortcut_labels(platform=None):
    """Accessible button labels for Toggle Sidebar before/after rebinding to Shift+Cmd/Ctrl+Y."""
    plat = platform or sys.platform
    if plat == "darwin":
        return "Toggle Sidebar: ⌘ S", "Toggle Sidebar: ⇧ ⌘ Y"
    return "Toggle Sidebar: Ctrl Shift S", "Toggle Sidebar: Ctrl Shift Y"


def _send_chord(b, mac_keycode, mac_flags, win_combo):
    if sys.platform == "darwin":
        from mac import Q
        b.desktop.key(mac_keycode, mac_flags)
        # AppKit does not deliver keyUp for Cmd-modified chords and relies on flagsChanged
        # releasing modifiers to commit recorded shortcuts (settings_shortcuts.pion).
        release_mods = Q.CGEventCreate(None)
        Q.CGEventSetType(release_mods, Q.kCGEventFlagsChanged)
        Q.CGEventSetFlags(release_mods, 0)
        Q.CGEventPostToPid(b.proc.pid, release_mods)
    else:
        b.desktop.shortcut(win_combo)


def custom_shortcuts(b, wait, base):
    # Rebind Toggle Sidebar in Settings -> Shortcuts (#1596), then verify in the real
    # browser window that the displaced default chord no longer toggles the sidebar while
    # the new custom chord collapses and restores it.
    default_label, custom_label = shortcut_labels()
    if sys.platform == "darwin":
        from mac import Q
        mac_custom_flags = Q.kCGEventFlagMaskCommand | Q.kCGEventFlagMaskShift
        mac_default_flags = Q.kCGEventFlagMaskCommand
    else:
        mac_custom_flags = 0
        mac_default_flags = 0

    session = attach(b, layout.probe_target(b))
    b.cdp("Page.navigate", session=session, url=base + "input_tab")
    wait("input barrier page focused",
         lambda: evaluate(b, session, "document.title") == "TabFocusTarget"
         and evaluate(b, session, "document.activeElement && document.activeElement.id === 'box'"),
         b.proc)

    b.open_settings()
    b.click("Shortcuts", control_type="Button", invoke=True)
    b.fill("Filter Settings", "Toggle Sidebar")
    b.click(default_label, control_type="Button", invoke=True)
    b.control("Toggle Sidebar: Press shortcut", control_type="Button")
    _send_chord(b, 16, mac_custom_flags, "^+y")
    b.control(custom_label, control_type="Button")
    escape(b)
    wait("Settings closed after shortcut rebind",
         lambda: not b.desktop.find("Filter Settings"), b.proc)

    shown = lambda: bool(b.desktop.find("Tabs"))
    wait("sidebar visible before custom shortcut check", shown, b.proc)
    evaluate(b, session, "document.getElementById('box').value = ''; document.getElementById('box').focus(); true")
    b.desktop.focus()
    # Send displaced old default shortcut (Cmd+S / Ctrl+Shift+S) followed immediately by a
    # plain character on the same OS keyboard queue as a deterministic barrier (no sleep).
    _send_chord(b, 1, mac_default_flags, "^+s")
    if sys.platform == "darwin":
        b.desktop.key(6)  # 'z'
    else:
        b.desktop.shortcut("z")
    wait("same-queue barrier key processed after displaced shortcut",
         lambda: "z" in (evaluate(b, session, "document.getElementById('box').value") or ""),
         b.proc)
    if not shown():
        raise AssertionError("Displaced default Toggle Sidebar shortcut unexpectedly collapsed sidebar")
    # New custom shortcut (Shift+Cmd+Y / Ctrl+Shift+Y) must collapse and restore sidebar.
    _send_chord(b, 16, mac_custom_flags, "^+y")
    wait("sidebar collapsed by custom shortcut", lambda: not shown(), b.proc)
    _send_chord(b, 16, mac_custom_flags, "^+y")
    wait("sidebar restored by custom shortcut", shown, b.proc)


def read_auto_archive_pref(profile):
    raw = read(profile / "Default" / "Preferences")
    if not raw:
        return None
    data = json.loads(raw)
    zan_prefs = data.get("zan")
    if isinstance(zan_prefs, dict):
        return zan_prefs.get("auto_archive_tabs_after")
    return None


def auto_archive(b, wait, base, *, restart=False):
    # Verify Settings -> General -> Auto-Archive Tabs (#1599) end-to-end persistence across
    # restart. Note: kAutoArchiveStartupDelaySeconds (60s) and minimum threshold 12h are
    # hardcoded in zan_auto_archive_policy.h with no test override, so eligibility/exemption
    # timing is covered by auto_archive_policy_test.cc while real_browser verifies the live
    # Settings -> host pref -> snapshot -> restart round-trip and fail-open behavior on active tabs.
    b.open_settings()
    b.fill("Filter Settings", "Auto-Archive")
    if not restart:
        b.control("Archive Inactive Tabs: Off", control_type="Button")
        b.click("Archive Inactive Tabs: Off", control_type="Button", invoke=True)
        b.click("After 12 hours", control_type="Button", invoke=True)
        b.control("Archive Inactive Tabs: After 12 hours", control_type="Button")
    else:
        b.control("Archive Inactive Tabs: After 12 hours", control_type="Button")
    escape(b)
    wait("Settings closed after auto-archive check",
         lambda: not b.desktop.find("Filter Settings"), b.proc)


def _clipboard_io():
    if sys.platform == "darwin":
        from AppKit import NSPasteboard, NSPasteboardTypeString

        def write_text(value):
            pb = NSPasteboard.generalPasteboard()
            pb.clearContents()
            pb.setString_forType_(value, NSPasteboardTypeString)

        def read_text():
            pb = NSPasteboard.generalPasteboard()
            val = pb.stringForType_(NSPasteboardTypeString)
            return str(val) if val is not None else ""

        return write_text, read_text

    import win32clipboard

    def _with_clipboard(fn):
        for _ in range(10):
            try:
                win32clipboard.OpenClipboard()
                try:
                    return fn()
                finally:
                    win32clipboard.CloseClipboard()
            except Exception:
                time.sleep(0.02)
        return None

    def write_text(value):
        def _do():
            win32clipboard.EmptyClipboard()
            win32clipboard.SetClipboardText(value, win32clipboard.CF_UNICODETEXT)
        _with_clipboard(_do)

    def read_text():
        def _do():
            if not win32clipboard.IsClipboardFormatAvailable(win32clipboard.CF_UNICODETEXT):
                return ""
            return win32clipboard.GetClipboardData(win32clipboard.CF_UNICODETEXT)
        val = _with_clipboard(_do)
        return val if isinstance(val, str) else ""

    return write_text, read_text


def wait_clipboard_text(read_text, expected, wait, proc, *, seconds=10):
    return wait(
        f"clipboard updated to {expected!r}",
        lambda: read_text() == expected,
        proc,
        seconds=seconds,
    )


def super_copy(b, wait, base):
    # Open a local HTTP page with tracking parameters + real query params + fragment (#1594),
    # trigger Super Copy (Cmd+Shift+C / Ctrl+Shift+C), and assert system clipboard stripped
    # tracking params while preserving non-tracking query params and fragment.
    tracked_url = (
        base
        + "page2?keep=1&utm_source=newsletter&utm_medium=email&fbclid=fb123&gclid=g456&page=2#sec"
    )
    expected_url = base + "page2?keep=1&page=2#sec"
    tid = b.cdp("Target.createTarget", url=tracked_url)["targetId"]
    session = attach(b, tid)
    wait("tracked page loaded and visible",
         lambda: evaluate(b, session, "document.title") == "Address Bar Page 2"
         and evaluate(b, session, "!document.hidden"), b.proc)
    write_clip, read_clip = _clipboard_io()
    write_clip("zan-super-copy-sentinel")
    b.desktop.focus()
    if sys.platform == "darwin":
        from mac import Q
        _send_chord(b, 8, Q.kCGEventFlagMaskCommand | Q.kCGEventFlagMaskShift, "^+c")
    else:
        _send_chord(b, 8, 0, "^+c")
    wait_clipboard_text(read_clip, expected_url, wait, b.proc)


def mini_player(b, wait, base):
    # Load a local HTTP page with a >=5s <audio> clip (#1598), start playback, switch away so
    # the sidebar Now Playing mini player appears, click Pause/Play, and assert page media
    # `paused` state and button label both toggle cleanly.
    origin = layout.probe_target(b)
    origin_session = attach(b, origin)
    media_tid = b.cdp("Target.createTarget", url=base + "media")["targetId"]
    media_session = attach(b, media_tid)
    wait("media page ready",
         lambda: evaluate(b, media_session, "document.title") == "Mini Player Media"
         and evaluate(b, media_session, "Boolean(document.getElementById('player'))"), b.proc)
    play_res = b.cdp(
        "Runtime.evaluate",
        session=media_session,
        userGesture=True,
        awaitPromise=True,
        returnByValue=True,
        expression="(async () => { const a = document.getElementById('player'); await a.play(); return !a.paused; })()",
    )
    if not play_res["result"].get("value"):
        raise AssertionError(f"Media fixture failed to start playback: {play_res}")
    wait("media playback advancing",
         lambda: evaluate(b, media_session, "!document.getElementById('player').paused && document.getElementById('player').currentTime > 0"),
         b.proc)

    b.cdp("Target.activateTarget", targetId=origin)
    wait("origin active while media plays in background",
         lambda: evaluate(b, origin_session, "!document.hidden"), b.proc)
    b.control("Pause Now Playing", control_type="Button")
    b.click("Pause Now Playing", control_type="Button", invoke=True)
    wait("mini player paused background media",
         lambda: evaluate(b, media_session, "document.getElementById('player').paused") is True
         and len(tabs.find_control(b.desktop, "Play Now Playing", "Button")) == 1,
         b.proc)
    b.click("Play Now Playing", control_type="Button", invoke=True)
    wait("mini player resumed background media",
         lambda: evaluate(b, media_session, "document.getElementById('player').paused") is False
         and len(tabs.find_control(b.desktop, "Pause Now Playing", "Button")) == 1,
         b.proc)
    b.cdp("Target.closeTarget", targetId=media_tid)
    wait("media tab closed", lambda: all(t["targetId"] != media_tid for t in targets(b)), b.proc)


def theme(b, wait, base, *, restart=False):
    b.open_settings()
    b.fill("Filter Settings", "Spaces")
    b.click("Edit Theme of Space S0", control_type="Button", invoke=True)
    # A fresh fixture has a single color. Reopen the same editor after a full
    # restart and check the extra color handle without touching the theme again.
    b.control("Color 1")
    if not restart:
        if b.desktop.find("Color 2"):
            raise AssertionError("Expected a one-color theme before editing")
        b.click("Add Color", control_type="Button", invoke=True)
    b.control("Color 2")
    escape(b)
    wait("theme editor closed", lambda: not b.desktop.find("Color 2"), b.proc)


_DRM_FAILURE_TOASTS = (
    "System Playback failed. Using standard mode.",
    "System Playback stopped. Using standard mode.",
)
_DRM_FATAL_LOG_MARKERS = (
    "could not be made",
    "0x80004005",
    "told -1",
    "webview2 environment creation failed",
    "webview2environment10 unavailable",
    "[zan-drm-webview] init failed",
)
_DRM_LOG_AUDIT_NEEDLES = ("view ", "webview2", "slow open_ms", "[zan-drm-webview]")
_DRM_LOG_DIAG_NEEDLES = (
    "view ",
    "webview2",
    "slow open_ms",
    "[zan-drm-webview]",
    "could not be made",
    "0x80004005",
    "told ",
    "drm",
    "fail",
    "error",
)


def win_drm_webview_fatal(log_text):
    lower = log_text.lower()
    matched = [m for m in _DRM_FATAL_LOG_MARKERS if m in lower]
    for ln in lower.splitlines():
        if "[zan-drm-webview] opened" in ln:
            m = re.search(r"\berror=(-?\d+)", ln)
            if m and m.group(1) != "0":
                matched.append("opened error!=0")
                break
    return matched


def win_drm_webview_created(log_text):
    lower = log_text.lower()
    if "web view made" in lower:
        return True
    return any("[zan-drm-webview] opened" in ln and "error=0" in ln for ln in lower.splitlines())


def win_drm_webview_activated(log_text):
    lower = log_text.lower()
    if "web view made" in lower and "told 1" in lower:
        return True
    lines = lower.splitlines()
    opened_ok = any("[zan-drm-webview] opened" in ln and "error=0" in ln for ln in lines)
    loaded_ok = any("[zan-drm-webview] loaded" in ln and "error=0" in ln for ln in lines)
    return opened_ok and loaded_ok


def _read_drm_log_lines(stderr_path):
    if stderr_path is None or not stderr_path.is_file():
        return []
    return stderr_path.read_text(encoding="utf-8", errors="replace").splitlines()


def _print_drm_log_lines(stderr_path, needles, prefix, limit=80):
    lines = _read_drm_log_lines(stderr_path)
    matched = [ln for ln in lines if any(n in ln.lower() for n in needles)]
    print(f"[{prefix}] total_lines={len(lines)} matched={len(matched)}", flush=True)
    for ln in matched[:limit]:
        print(f"[{prefix}] {ln}", flush=True)
    return lines


def _find_drm_failure_toast(b):
    for msg in _DRM_FAILURE_TOASTS:
        if b.desktop.find(msg):
            return msg
    return None


def _assert_no_drm_failure_toast(b):
    msg = _find_drm_failure_toast(b)
    if msg is not None:
        raise AssertionError(f"System Playback degraded: {msg}")


def system_playback(b, wait, base):
    # Navigating to a default dedicated streaming domain (kDefaultDedicatedStreamingDomains)
    # must enter and hold System Playback without degrading or stalling on the switching curtain.
    # Use /robots.txt on the same real HTTPS host so Azure software-GPU runners finish
    # NavigationCompleted well within kDrmActivationTimeoutSec instead of timing out on homepage media.
    stderr_path = getattr(b, "stderr_path", None)
    target = b.cdp("Target.createTarget", url="https://www.netflix.com/robots.txt")["targetId"]
    retried = False

    class _ColdStartRetry(Exception):
        pass

    def active_badge():
        msg = _find_drm_failure_toast(b)
        if msg is not None:
            log_text = "\n".join(_read_drm_log_lines(stderr_path)).lower()
            fatal = win_drm_webview_fatal(log_text)
            if fatal:
                raise AssertionError(f"System Playback fatal degradation ({msg}): matched {fatal}")
            if sys.platform == "win32" and not retried:
                raise _ColdStartRetry(msg)
            if sys.platform == "win32" and not win_drm_webview_created(log_text):
                raise AssertionError(
                    f"System Playback degraded ({msg}) without WebView2 creation log in browser log"
                )
            raise AssertionError(f"System Playback degraded: {msg}")
        badges = tabs.find_control(b.desktop, "Using System Playback", "Button")
        if len(badges) == 1 and not b.desktop.find("Switching to System Playback"):
            return badges[0]
        return None

    try:
        try:
            wait("System Playback active", active_badge, b.proc, seconds=30)
        except _ColdStartRetry as retry_exc:
            retried = True
            print(f"[system_playback] non-fatal cold-start degradation ({retry_exc}); retrying once", flush=True)
            _print_drm_log_lines(stderr_path, _DRM_LOG_AUDIT_NEEDLES, "drm-cold-retry")
            b.click("Retry", control_type="Button", invoke=True)
            wait("degraded toast dismissed after Retry",
                 lambda: _find_drm_failure_toast(b) is None, b.proc, seconds=10)
            wait("System Playback active (warm retry)", active_badge, b.proc, seconds=30)

        if sys.platform == "win32":
            wait("Windows WebView2 activation log",
                 lambda: win_drm_webview_activated("\n".join(_read_drm_log_lines(stderr_path))),
                 b.proc, seconds=5)
            log_text = "\n".join(_read_drm_log_lines(stderr_path)).lower()
            for marker in ("could not be made", "0x80004005"):
                if marker in log_text:
                    raise AssertionError(f"System Playback log contains forbidden error marker: {marker}")
        _print_drm_log_lines(stderr_path, _DRM_LOG_AUDIT_NEEDLES, "drm-audit")

        b.click("Using System Playback", control_type="Button", invoke=True)
        tabs.menu_item(b, wait, "Switch Back to Normal")
        _assert_no_drm_failure_toast(b)
        b.click("Switch Back to Normal", control_type="Button", invoke=True)

        def exited_system_playback():
            _assert_no_drm_failure_toast(b)
            return (not tabs.find_control(b.desktop, "Using System Playback", "Button")
                    and not b.desktop.find("Switching to System Playback"))

        wait("exited System Playback cleanly", exited_system_playback, b.proc)
        session = attach(b, target)
        wait("page visible in Chromium after switch back",
             lambda: evaluate(b, session, "!document.hidden"), b.proc)
        b.cdp("Target.closeTarget", targetId=target)
        wait("streaming tab closed", lambda: all(t["targetId"] != target for t in targets(b)), b.proc)
    except Exception:
        _print_drm_log_lines(stderr_path, _DRM_LOG_DIAG_NEEDLES, "drm-diag")
        raise


def run(exe, lib, launch, wait, seed_compact_spaces):
    failed = []
    start = time.monotonic()
    cases = [
        split,
        flyout_split,
        tearoff,
        mru,
        undo,
        peek,
        little_zan,
        downloads,
        custom_shortcuts,
        auto_archive,
        super_copy,
        mini_player,
        theme,
        system_playback,
    ]
    with search_provider() as (base, _, _):
        for case in cases:
            name = case.__name__
            print(f"::group::Extended {name}", flush=True)
            try:
                with scratch("zan-extended-") as profile:
                    if case is theme:
                        seed_compact_spaces(profile)
                    launch_kwargs = (
                        {"stderr_path": profile / "browser-stderr.log", "reap_stale_crashpad": True}
                        if case is system_playback
                        else {}
                    )
                    with launch(exe, profile, lib, title="Origin", **launch_kwargs) as b:
                        try:
                            case(b, wait, base)
                        except Exception:
                            diag = f"{b.desktop.diagnostics()} {[(t['type'], t['title']) for t in targets(b)]}"
                            print(diag.encode("ascii", "backslashreplace").decode("ascii"), flush=True)
                            raise
                        b.check(name)
                    if case is theme:
                        with launch(exe, profile, lib, title="Restart") as b:
                            theme(b, wait, base, restart=True)
                            b.check("theme restart")
                    if case is auto_archive:
                        wait("auto-archive pref persisted on disk",
                             lambda: read_auto_archive_pref(profile) == "12h", None, seconds=5)
                        with launch(exe, profile, lib, title="Restart") as b:
                            auto_archive(b, wait, base, restart=True)
                            b.check("auto_archive restart")
                print(f"PASS {name}", flush=True)
            except Exception:
                traceback.print_exc()
                failed.append(name)
            finally:
                print("::endgroup::", flush=True)

        print("::group::Extended atc_routing", flush=True)
        try:
            atc_routing.run_atc_routing(exe, lib, wait, base)
            print("PASS atc_routing", flush=True)
        except Exception:
            traceback.print_exc()
            failed.append("atc_routing")
        finally:
            print("::endgroup::", flush=True)
    if failed:
        raise RuntimeError("Extended smoke failures: " + ", ".join(failed))
    print(f"Extended smoke passed in {time.monotonic() - start:.1f}s")
