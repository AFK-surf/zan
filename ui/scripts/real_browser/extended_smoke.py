"""Scheduled desktop interactions. Stateless cases share a browser session with deterministic reset."""
from contextlib import ExitStack
import itertools
import json
import os
from pathlib import Path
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
    folder.mkdir(exist_ok=True)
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


_PERMISSION_ALLOW_LABELS = ("Allow",)
_PERMISSION_BLOCK_LABELS = ("Block", "Don't allow", "Never allow")
_PERMISSION_DISMISS_LABEL = "Dismiss"
_PERMISSION_COOLDOWN_S = 0.65
_PERMISSION_MAC_HOVER_SETTLE_S = 0.06
_PERMISSION_ZAN_GPU_MIN_APP_VERSION = (0, 6, 14)
_REPO_ROOT = Path(__file__).resolve().parents[3]
_ACTIVE_MANIFEST_PATH = None
_APP_VERSION_RE = re.compile(r"([0-9]+)\.([0-9]+)\.([0-9]+)(?:[-+][0-9A-Za-z.-]+)?", re.ASCII)


class SmokeFailure(AssertionError):
    """Explicit failure raised by real-browser smoke assertions."""


def parse_app_version(version_str):
    """Parse major.minor.patch integers from a strict appVersion string (fail-closed)."""
    if not isinstance(version_str, str):
        raise SmokeFailure(f"Invalid appVersion (expected str): {version_str!r}")
    match = _APP_VERSION_RE.fullmatch(version_str)
    if not match:
        raise SmokeFailure(f"Unparseable appVersion: {version_str!r}")
    return tuple(int(part) for part in match.groups())


def read_manifest_app_version(manifest_path=None):
    """Read and parse appVersion from engine-manifest.json (fail-closed)."""
    effective = manifest_path if manifest_path is not None else _ACTIVE_MANIFEST_PATH
    path = Path(effective) if effective is not None else (_REPO_ROOT / "engine-manifest.json")
    if not path.is_file():
        raise SmokeFailure(f"Manifest file not found: {path}")
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
        raise SmokeFailure(f"Failed to read manifest {path}: {exc}") from exc
    if not isinstance(data, dict) or "appVersion" not in data:
        raise SmokeFailure(f"Manifest {path} missing valid appVersion")
    return parse_app_version(data["appVersion"])


def expected_permission_prompt_mode(*, manifest_path=None, env=None):
    """Return required permission prompt mode ('zan-gpu' for appVersion >= 0.6.14, else None).

    Always validates the manifest first (fail-closed), then applies any
    ZAN_REQUIRE_PERMISSION_PROMPT_MODE tightening ('zan-gpu', case-insensitive).
    Any other non-empty env value fails closed with SmokeFailure.
    """
    app_version = read_manifest_app_version(manifest_path=manifest_path)
    env_map = os.environ if env is None else env
    raw_override = env_map.get("ZAN_REQUIRE_PERMISSION_PROMPT_MODE")
    if raw_override is not None:
        if not isinstance(raw_override, str):
            raise SmokeFailure(
                f"Invalid ZAN_REQUIRE_PERMISSION_PROMPT_MODE={raw_override!r}: expected 'zan-gpu' or empty"
            )
        override = raw_override.strip().lower()
        if override:
            if override == "zan-gpu":
                return "zan-gpu"
            raise SmokeFailure(
                f"Invalid ZAN_REQUIRE_PERMISSION_PROMPT_MODE={raw_override!r}: "
                "only 'zan-gpu' is allowed (relaxing permission prompt enforcement is forbidden)"
            )
    if app_version >= _PERMISSION_ZAN_GPU_MIN_APP_VERSION:
        return "zan-gpu"
    return None


def assert_permission_prompt_mode(prompt, expected_mode):
    """Reject silent fallback to native bubble when zan-gpu mode is required."""
    actual = prompt["mode"]
    if expected_mode == "zan-gpu" and actual != "zan-gpu":
        raise SmokeFailure(
            f"expected mode=zan-gpu for appVersion>=0.6.14, got mode={actual} "
            "(silent fallback to native bubble is forbidden)"
        )
    if expected_mode is not None and actual != expected_mode:
        raise SmokeFailure(f"expected mode={expected_mode}, got mode={actual}")


def classify_permission_prompt(found_buttons, *, from_chrome_fallback=False):
    """Classify visible permission prompt buttons from a single popup window."""
    def pick_unique(labels):
        for label in labels:
            matches = found_buttons.get(label) or ()
            if len(matches) > 1:
                raise RuntimeError(f"Ambiguous permission prompt button: {label}")
            if len(matches) == 1:
                return matches[0]
        return None

    allow_btn = pick_unique(_PERMISSION_ALLOW_LABELS)
    block_btn = pick_unique(_PERMISSION_BLOCK_LABELS)
    if allow_btn is None or block_btn is None:
        return None
    dismiss_matches = found_buttons.get(_PERMISSION_DISMISS_LABEL) or ()
    if not from_chrome_fallback and dismiss_matches:
        if not found_buttons.get("Block"):
            return None
        return {"mode": "zan-gpu", "allow": allow_btn, "block": block_btn}
    return {"mode": "chrome-fallback", "allow": allow_btn, "block": block_btn}


def classify_permission_prompt_windows(window_entries):
    """Classify per-window button maps without mixing controls across windows.

    Each entry is ``(window_id, found_buttons, from_chrome_fallback)``.
    Returns the unique matched prompt dict (with ``window`` key) or ``None``.
    """
    matched = []
    for window_id, found_buttons, from_chrome_fallback in window_entries:
        prompt = classify_permission_prompt(
            found_buttons, from_chrome_fallback=from_chrome_fallback
        )
        if prompt is not None:
            matched.append({**prompt, "window": window_id})
    if len(matched) > 1:
        modes = [item["mode"] for item in matched]
        raise RuntimeError(
            f"Ambiguous permission prompts across {len(matched)} windows: {modes}"
        )
    return matched[0] if matched else None


def require_matching_permission_prompt(initial_prompt, current_prompt, action):
    """Verify a re-queried prompt still matches initial mode and window before clicking."""
    if current_prompt is None:
        return None
    if current_prompt["mode"] != initial_prompt["mode"]:
        raise AssertionError(
            f"Permission prompt mode changed before click: "
            f"initial={initial_prompt['mode']!r}, current={current_prompt['mode']!r}"
        )
    if current_prompt["window"] != initial_prompt["window"]:
        raise AssertionError(
            f"Permission prompt window changed before click: "
            f"initial={initial_prompt['window']!r}, current={current_prompt['window']!r}"
        )
    btn = current_prompt.get(action)
    if btn is None:
        raise AssertionError(
            f"Permission prompt ({current_prompt['mode']}) lost {action!r} button before click"
        )
    return btn


def assert_permission_unsettled_before_click(perm, result, origin_label):
    """Fail if Notification permission already changed/settled before any OS click."""
    if perm != "default" or result is not None:
        raise AssertionError(
            f"Permission settled before any OS click ({origin_label}): "
            f"permission={perm!r}, result={result!r}"
        )


def _find_win_chrome_permission_windows(b, *, exclude_hwnds=()):
    if sys.platform != "win32":
        return []
    import win32gui
    import win32process
    from pywinauto import controls, uia_element_info

    excluded = set(exclude_hwnds)
    wanted = set(_PERMISSION_ALLOW_LABELS) | set(_PERMISSION_BLOCK_LABELS)
    popups = []

    def collect(hwnd, _):
        try:
            if (hwnd not in excluded
                    and win32gui.IsWindowVisible(hwnd)
                    and win32process.GetWindowThreadProcessId(hwnd)[1] == b.proc.pid
                    and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1"
                    and win32gui.GetWindow(hwnd, 4)):
                popups.append(hwnd)
        except Exception:
            pass

    win32gui.EnumWindows(collect, None)
    entries = []
    for hwnd in popups:
        found = {label: [] for label in wanted}
        try:
            root = controls.uiawrapper.UIAWrapper(uia_element_info.UIAElementInfo(hwnd))
            for el in root.descendants(control_type="Button"):
                name = el.element_info.name
                if name not in wanted or not el.is_visible():
                    continue
                rect = el.rectangle()
                if rect.width() > 0 and rect.height() > 0:
                    found[name].append(el)
        except Exception:
            continue
        entries.append((hwnd, found, True))
    return entries


def _resolve_ax_owner_window(node, owner_window, *, read_node):
    """Resolve the owning AXWindow for ``node``, walking AXParent when AXWindow is absent."""
    if owner_window is not None:
        return owner_window
    cur = node
    seen = {cur}
    for _ in range(32):
        info = read_node(cur)
        role = info[0]
        cur_win = info[4]
        parent = info[5] if len(info) > 5 else None
        if cur_win is not None:
            return cur_win
        if cur != node and role == "AXWindow":
            return cur
        if parent is None or parent in seen:
            return None
        seen.add(parent)
        cur = parent
    return None


def collect_ax_window_buttons(win, wanted_labels, *, read_node):
    """Collect AXButton controls owned directly by ``win``, skipping nested child AXWindows."""
    wanted = set(wanted_labels)
    found = {label: [] for label in wanted_labels}
    stack = [win]
    visited = set()
    while stack:
        node = stack.pop()
        if node in visited:
            continue
        visited.add(node)
        info = read_node(node)
        role, children, title, desc, owner_window = info[:5]
        if role in ("AXWebArea", "AXMenuBar", "AXApplication"):
            continue
        if node != win and role == "AXWindow":
            continue
        if role == "AXButton":
            matched = []
            for label in (title, desc):
                if label in wanted and label not in matched:
                    matched.append(label)
            if matched:
                resolved_owner = _resolve_ax_owner_window(
                    node, owner_window, read_node=read_node
                )
                if resolved_owner is None or resolved_owner == win:
                    for label in matched:
                        found[label].append(node)
        if children:
            stack.extend(children)
    return found


def _find_permission_prompt(b):
    labels = (*_PERMISSION_ALLOW_LABELS, *_PERMISSION_BLOCK_LABELS, _PERMISSION_DISMISS_LABEL)
    entries = []
    if sys.platform == "darwin":
        from mac import attr, attrs
        read_node = lambda node: attrs(
            node, ("AXRole", "AXChildren", "AXTitle", "AXDescription", "AXWindow", "AXParent")
        )
        for win in attr(b.desktop.app, "AXWindows") or ():
            found = collect_ax_window_buttons(win, labels, read_node=read_node)
            entries.append((win, found, False))
        return classify_permission_prompt_windows(entries)

    if sys.platform == "win32":
        specs = tuple((label, "Button") for label in labels)
        by_hwnd = {}
        root_entries_fn = getattr(b.desktop, "_root_entries", None)
        if callable(root_entries_fn):
            for top_hwnd, root in root_entries_fn():
                raw = b.desktop.find_many(specs, within=root)
                bucket = by_hwnd.setdefault(top_hwnd, {label: [] for label in labels})
                for label in labels:
                    bucket[label].extend(raw.get((label, "Button"), []))
            for top_hwnd, found in by_hwnd.items():
                entries.append((top_hwnd, found, False))
            entries.extend(_find_win_chrome_permission_windows(b, exclude_hwnds=by_hwnd.keys()))
        else:
            raw = tabs.find_many(b.desktop, specs)
            found = {label: raw.get((label, "Button"), []) for label in labels}
            entries.append(("desktop", found, False))
        return classify_permission_prompt_windows(entries)

    raw = tabs.find_many(b.desktop, tuple((label, "Button") for label in labels))
    found = {label: raw.get((label, "Button"), []) for label in labels}
    return classify_permission_prompt_windows([("desktop", found, False)])


def _click_permission_button(b, node):
    if sys.platform == "darwin":
        from mac import Q
        point = b.desktop.center(node)
        # Move pointer into the card button and wait >=3 frames at 60Hz so macOS
        # ZanPromptWidget's pointer gate clears ignoresMouseEvents before click.
        move = Q.CGEventCreateMouseEvent(None, Q.kCGEventMouseMoved, point, Q.kCGMouseButtonLeft)
        Q.CGEventPost(Q.kCGHIDEventTap, move)
        time.sleep(_PERMISSION_MAC_HOVER_SETTLE_S)
        b.desktop.pointer_click(node)
    else:
        b.desktop.click(node)


def _exercise_permission_prompt(b, wait, url, *, action, expected, origin_label, manifest_path=None):
    tid = b.cdp("Target.createTarget", url=url)["targetId"]
    session = attach(b, tid)
    wait(
        f"permission fixture ready ({origin_label})",
        lambda: evaluate(
            b,
            session,
            "document.readyState === 'complete' && document.title === 'Address Bar Page 2' && !document.hidden",
        ),
        b.proc,
    )
    initial = evaluate(b, session, "Notification.permission")
    if initial != "default":
        raise AssertionError(
            f"Expected initial Notification.permission === 'default' on {origin_label}, got {initial!r}"
        )
    evaluate(
        b,
        session,
        """(() => {
            window.__perm_clicked = false;
            window.__perm_result = null;
            window.__perm_btn_ready = false;
            document.body.innerHTML =
                '<button id="perm-btn" style="position:fixed;left:20px;top:20px;width:240px;height:80px;font-size:20px">Request</button>';
            document.getElementById('perm-btn').addEventListener('click', () => {
                window.__perm_clicked = true;
                Notification.requestPermission().then((res) => { window.__perm_result = res; });
            });
            requestAnimationFrame(() => requestAnimationFrame(() => { window.__perm_btn_ready = true; }));
            return true;
        })()""",
    )
    btn_center = wait(
        f"permission trigger button laid out ({origin_label})",
        lambda: evaluate(
            b,
            session,
            """(() => {
                if (!window.__perm_btn_ready) return null;
                const btn = document.getElementById('perm-btn');
                if (!btn) return null;
                const r = btn.getBoundingClientRect();
                if (!(r.width > 0 && r.height > 0)) return null;
                return [Math.round(r.left + r.width / 2), Math.round(r.top + r.height / 2)];
            })()""",
        ),
        b.proc,
    )
    b.desktop.focus()
    last_dispatch = 0.0
    dispatch_attempts = 0
    max_dispatch_attempts = 8

    def trigger_clicked():
        nonlocal last_dispatch, dispatch_attempts
        if evaluate(b, session, "Boolean(window.__perm_clicked)"):
            return True
        now = time.monotonic()
        if (
            dispatch_attempts < max_dispatch_attempts
            and (dispatch_attempts == 0 or now - last_dispatch >= 0.3)
            and evaluate(b, session, "Notification.permission") == "default"
        ):
            if dispatch_attempts > 0:
                b.desktop.focus()
            for event in ("mousePressed", "mouseReleased"):
                b.cdp(
                    "Input.dispatchMouseEvent",
                    session=session,
                    type=event,
                    x=btn_center[0],
                    y=btn_center[1],
                    button="left",
                    clickCount=1,
                )
            last_dispatch = time.monotonic()
            dispatch_attempts += 1
        return evaluate(b, session, "Boolean(window.__perm_clicked)")

    wait(
        f"permission button click handled ({origin_label})",
        trigger_clicked,
        b.proc,
    )
    prompt = wait(
        f"permission prompt visible ({origin_label})",
        lambda: _find_permission_prompt(b),
        b.proc,
        seconds=10,
    )
    expected_mode = expected_permission_prompt_mode(manifest_path=manifest_path)
    assert_permission_prompt_mode(prompt, expected_mode)
    if prompt["mode"] == "zan-gpu" and prompt["block"] is None:
        raise AssertionError("Zan GPU permission card must expose both Block and Allow buttons")
    if prompt[action] is None:
        raise AssertionError(f"Permission prompt ({prompt['mode']}) missing {action!r} button")
    print(
        f"permission_prompt: origin={origin_label} action={action} mode={prompt['mode']} "
        f"has_block={prompt['block'] is not None}",
        flush=True,
    )

    # Respect ZanPromptWidget S1 cooldown (500ms) and Chromium InputEventActivationProtector.
    time.sleep(_PERMISSION_COOLDOWN_S)
    assert_permission_unsettled_before_click(
        evaluate(b, session, "Notification.permission"),
        evaluate(b, session, "window.__perm_result"),
        origin_label,
    )

    last_click = 0.0
    attempts = 0
    max_attempts = 1 if prompt["mode"] == "zan-gpu" else 3

    def resolved():
        nonlocal last_click, attempts
        now = time.monotonic()
        if attempts == 0 or (attempts < max_attempts and now - last_click >= _PERMISSION_COOLDOWN_S + 0.15):
            current = _find_permission_prompt(b)
            btn = require_matching_permission_prompt(prompt, current, action)
            if btn is not None:
                _click_permission_button(b, btn)
                last_click = time.monotonic()
                attempts += 1
            elif attempts == 0:
                raise AssertionError(
                    f"Permission prompt ({prompt['mode']}) disappeared before first OS click ({origin_label})"
                )
        if attempts == 0:
            return False
        perm = evaluate(b, session, "Notification.permission")
        res = evaluate(b, session, "window.__perm_result")
        return perm == expected and res == expected

    wait(f"Notification.permission === {expected!r} ({origin_label})", resolved, b.proc, seconds=10)
    if prompt["mode"] == "zan-gpu" and attempts != 1:
        raise AssertionError(
            f"Zan GPU permission prompt ({origin_label}) required {attempts} clicks; expected first click to succeed"
        )
    wait(
        f"permission prompt closed ({origin_label})",
        lambda: _find_permission_prompt(b) is None,
        b.proc,
        seconds=10,
    )
    b.cdp("Target.closeTarget", targetId=tid)
    wait(
        f"permission tab closed ({origin_label})",
        lambda: all(t["targetId"] != tid for t in targets(b)),
        b.proc,
    )
    print(
        f"permission_prompt: ok origin={origin_label} action={action} "
        f"mode={prompt['mode']} attempts={attempts} result={expected}",
        flush=True,
    )


def permission_prompt(b, wait, base, *, manifest_path=None):
    # Exercise real Notification.requestPermission() end-to-end on two distinct secure
    # loopback origins: 127.0.0.1 (Allow -> granted) and localhost (Block -> denied).
    _exercise_permission_prompt(
        b, wait, base + "page2", action="allow", expected="granted",
        origin_label="127.0.0.1", manifest_path=manifest_path,
    )
    localhost_base = base.replace("http://127.0.0.1:", "http://localhost:", 1)
    _exercise_permission_prompt(
        b, wait, localhost_base + "page2", action="block", expected="denied",
        origin_label="localhost", manifest_path=manifest_path,
    )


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


# Group A: 12 single-launch cases that share one browser session with deterministic
# between-case reset. Order invariants:
# - flyout_split MUST run before tearoff (shrinks window to width=760) and
#   custom_shortcuts (rebinds Toggle Sidebar from Cmd+S / Ctrl+Shift+S to Shift+Cmd/Ctrl+Y).
# - custom_shortcuts MUST run last in Group A.
_SHARED_CASES = (
    split,
    mru,
    undo,
    peek,
    little_zan,
    downloads,
    super_copy,
    mini_player,
    permission_prompt,
    flyout_split,
    tearoff,
    custom_shortcuts,
)


def _rect_bounds(bounds):
    return {k: int(bounds[k]) for k in ("left", "top", "width", "height") if k in bounds}


def _print_diagnostics(b):
    try:
        diag = f"{b.desktop.diagnostics()} {[(t['type'], t['title']) for t in targets(b)]}"
        print(diag.encode("ascii", "backslashreplace").decode("ascii"), flush=True)
    except Exception as diag_err:
        print(f"Diagnostics failed: {type(diag_err).__name__}: {diag_err}", flush=True)


def _reset_shared_session(b, wait, origin_window_id, initial_bounds):
    expected_url = layout.probe_url("Origin")
    page_targets = [t for t in targets(b) if t["type"] == "page"]
    origin_pages = []
    for t in page_targets:
        tid = t["targetId"]
        wid = b.cdp("Browser.getWindowForTarget", targetId=tid)["windowId"]
        if wid != origin_window_id:
            b.cdp("Target.closeTarget", targetId=tid)
        else:
            origin_pages.append(t)
    if not origin_pages:
        raise RuntimeError(f"Origin window {origin_window_id} has no remaining page targets")

    kept = next(
        (t for t in origin_pages if t["url"] == expected_url or t["title"] == "Origin"),
        origin_pages[0],
    )
    kept_id = kept["targetId"]
    for t in origin_pages:
        if t["targetId"] != kept_id:
            b.cdp("Target.closeTarget", targetId=t["targetId"])

    b.cdp("Target.activateTarget", targetId=kept_id)
    session = attach(b, kept_id)
    try:
        try:
            evaluate(b, session, "window.__zan_reset_stale = 1; true")
        except KeyError:
            pass
        b.cdp("Page.navigate", session=session, url=expected_url)

        current_bounds = _rect_bounds(
            b.cdp("Browser.getWindowBounds", windowId=origin_window_id)["bounds"]
        )
        bounds_changed = current_bounds != initial_bounds
        if bounds_changed:
            b.cdp("Browser.setWindowBounds", windowId=origin_window_id, bounds=initial_bounds)

        closed_extra_ids = set()

        def ready():
            pages = [t for t in targets(b) if t["type"] == "page"]
            if len(pages) != 1 or pages[0]["targetId"] != kept_id:
                # Closing the last real tab of a detached window inserts Zan's empty
                # placeholder tab; closing that placeholder closes the secondary window.
                for extra in pages:
                    etid = extra["targetId"]
                    if etid == kept_id or etid in closed_extra_ids:
                        continue
                    try:
                        ewid = b.cdp("Browser.getWindowForTarget", targetId=etid)["windowId"]
                        if ewid != origin_window_id:
                            b.cdp("Target.closeTarget", targetId=etid)
                            closed_extra_ids.add(etid)
                    except KeyError:
                        pass
                return False
            if pages[0]["url"] != expected_url or pages[0]["title"] != "Origin":
                return False
            try:
                if not evaluate(
                    b,
                    session,
                    "!window.__zan_reset_stale && document.title === 'Origin' && !document.hidden",
                ):
                    return False
            except KeyError:
                return False
            if not b.desktop.find("Tabs"):
                return False
            if bounds_changed:
                cur = _rect_bounds(
                    b.cdp("Browser.getWindowBounds", windowId=origin_window_id)["bounds"]
                )
                if any(abs(cur.get(k, 0) - v) > 2 for k, v in initial_bounds.items()):
                    return False
            return True

        wait("shared session reset to single Origin tab", ready, b.proc)
    finally:
        try:
            b.cdp("Target.detachFromTarget", sessionId=session)
        except Exception:
            pass


def _run_shared_group(exe, lib, launch, wait, base, failed):
    stack = None
    b = None
    origin_window_id = None
    initial_bounds = None

    def close_session(exc_info=None):
        nonlocal stack, b, origin_window_id, initial_bounds
        if stack is not None:
            old_stack = stack
            stack = None
            b = None
            origin_window_id = None
            initial_bounds = None
            if exc_info is not None:
                try:
                    old_stack.__exit__(*exc_info)
                except Exception:
                    traceback.print_exc()
            else:
                old_stack.close()

    def ensure_session():
        nonlocal stack, b, origin_window_id, initial_bounds
        if b is not None:
            return
        new_stack = ExitStack()
        try:
            profile = new_stack.enter_context(scratch("zan-extended-"))
            browser = new_stack.enter_context(launch(exe, profile, lib, title="Origin"))
            origin_tid = layout.probe_target(browser)
            origin_window_id = browser.cdp(
                "Browser.getWindowForTarget", targetId=origin_tid
            )["windowId"]
            initial_bounds = _rect_bounds(
                browser.cdp("Browser.getWindowBounds", windowId=origin_window_id)["bounds"]
            )
        except Exception:
            exc_info = sys.exc_info()
            try:
                new_stack.__exit__(*exc_info)
            except Exception:
                traceback.print_exc()
            raise
        stack = new_stack
        b = browser

    try:
        for idx, case in enumerate(_SHARED_CASES):
            name = case.__name__
            print(f"::group::Extended {name}", flush=True)
            case_exc = None
            try:
                ensure_session()
                try:
                    case(b, wait, base)
                    b.check(name)
                except Exception:
                    _print_diagnostics(b)
                    raise
                print(f"PASS {name}", flush=True)
            except Exception:
                case_exc = sys.exc_info()
                traceback.print_exc()
                failed.append(name)
            finally:
                if case_exc is not None:
                    close_session(case_exc)
                elif idx + 1 < len(_SHARED_CASES):
                    try:
                        _reset_shared_session(b, wait, origin_window_id, initial_bounds)
                    except Exception:
                        reset_exc = sys.exc_info()
                        print(
                            f"Shared session reset failed after {name}; restarting clean browser",
                            flush=True,
                        )
                        _print_diagnostics(b)
                        traceback.print_exc()
                        failed.append(f"{name} (reset)")
                        close_session(reset_exc)
                print("::endgroup::", flush=True)
    finally:
        try:
            close_session()
        except Exception:
            traceback.print_exc()
            failed.append("shared_session_close")


def _run_standalone_auto_archive(exe, lib, launch, wait, base, failed):
    print("::group::Extended auto_archive", flush=True)
    try:
        with scratch("zan-extended-") as profile:
            with launch(exe, profile, lib, title="Origin") as b:
                try:
                    auto_archive(b, wait, base)
                    b.check("auto_archive")
                except Exception:
                    _print_diagnostics(b)
                    raise
            wait(
                "auto-archive pref persisted on disk",
                lambda: read_auto_archive_pref(profile) == "12h",
                None,
                seconds=5,
            )
            with launch(exe, profile, lib, title="Restart") as b:
                try:
                    auto_archive(b, wait, base, restart=True)
                    b.check("auto_archive restart")
                except Exception:
                    _print_diagnostics(b)
                    raise
        print("PASS auto_archive", flush=True)
    except Exception:
        traceback.print_exc()
        failed.append("auto_archive")
    finally:
        print("::endgroup::", flush=True)


def _run_standalone_theme(exe, lib, launch, wait, seed_compact_spaces, base, failed):
    print("::group::Extended theme", flush=True)
    try:
        with scratch("zan-extended-") as profile:
            seed_compact_spaces(profile)
            with launch(exe, profile, lib, title="Origin") as b:
                try:
                    theme(b, wait, base)
                    b.check("theme")
                except Exception:
                    _print_diagnostics(b)
                    raise
            with launch(exe, profile, lib, title="Restart") as b:
                try:
                    theme(b, wait, base, restart=True)
                    b.check("theme restart")
                except Exception:
                    _print_diagnostics(b)
                    raise
        print("PASS theme", flush=True)
    except Exception:
        traceback.print_exc()
        failed.append("theme")
    finally:
        print("::endgroup::", flush=True)


def _run_restart_group(exe, lib, launch, wait, seed_compact_spaces, base, failed):
    # Group B: auto_archive + theme share 1 restart pair (2 launches instead of 4).
    # auto_archive closes Settings cleanly (verifies Filter Settings gone), whereas theme
    # only verifies Color 2 gone, so auto_archive MUST run before theme on both launches.
    # Neither case is marked done until Launch #2 closes cleanly; any shared-session failure
    # isolates the sibling case onto a fresh profile instead of reusing a dirty/crashed one.
    auto_archive_done = False
    theme_done = False
    run_auto_archive_standalone = False
    run_theme_standalone = False

    profile_stack = ExitStack()
    profile_exc = None
    try:
        profile = profile_stack.enter_context(scratch("zan-extended-"))
        seed_compact_spaces(profile)

        launch1_stack = ExitStack()
        launch1_exc = None
        auto_archive_l1_ok = False
        try:
            b = launch1_stack.enter_context(launch(exe, profile, lib, title="Origin"))

            print("::group::Extended auto_archive", flush=True)
            try:
                try:
                    auto_archive(b, wait, base)
                    b.check("auto_archive")
                    auto_archive_l1_ok = True
                except Exception:
                    _print_diagnostics(b)
                    raise
            except Exception:
                launch1_exc = sys.exc_info()
                profile_exc = launch1_exc
                traceback.print_exc()
                failed.append("auto_archive")
                run_theme_standalone = True
            finally:
                print("::endgroup::", flush=True)

            if auto_archive_l1_ok:
                print("::group::Extended theme", flush=True)
                try:
                    try:
                        theme(b, wait, base)
                        b.check("theme")
                    except Exception:
                        _print_diagnostics(b)
                        raise
                except Exception:
                    launch1_exc = sys.exc_info()
                    profile_exc = launch1_exc
                    traceback.print_exc()
                    failed.append("theme")
                    run_auto_archive_standalone = True
                finally:
                    print("::endgroup::", flush=True)
        finally:
            if launch1_exc is not None:
                try:
                    launch1_stack.__exit__(*launch1_exc)
                except Exception:
                    traceback.print_exc()
            else:
                launch1_stack.close()

        if not run_theme_standalone and not run_auto_archive_standalone:
            auto_archive_pref_ok = False
            print("::group::Extended auto_archive (pref persist)", flush=True)
            try:
                wait(
                    "auto-archive pref persisted on disk",
                    lambda: read_auto_archive_pref(profile) == "12h",
                    None,
                    seconds=5,
                )
                auto_archive_pref_ok = True
            except Exception:
                profile_exc = sys.exc_info()
                traceback.print_exc()
                failed.append("auto_archive")
            finally:
                print("::endgroup::", flush=True)

            launch2_stack = ExitStack()
            launch2_exc = None
            auto_archive_l2_ok = False
            theme_l2_ok = False
            try:
                b = launch2_stack.enter_context(launch(exe, profile, lib, title="Restart"))

                if auto_archive_pref_ok:
                    print("::group::Extended auto_archive (restart)", flush=True)
                    try:
                        try:
                            auto_archive(b, wait, base, restart=True)
                            b.check("auto_archive restart")
                            auto_archive_l2_ok = True
                        except Exception:
                            _print_diagnostics(b)
                            raise
                    except Exception:
                        launch2_exc = sys.exc_info()
                        profile_exc = launch2_exc
                        traceback.print_exc()
                        failed.append("auto_archive")
                        run_theme_standalone = True
                    finally:
                        print("::endgroup::", flush=True)

                if not run_theme_standalone:
                    print("::group::Extended theme (restart)", flush=True)
                    try:
                        try:
                            theme(b, wait, base, restart=True)
                            b.check("theme restart")
                            theme_l2_ok = True
                        except Exception:
                            _print_diagnostics(b)
                            raise
                    except Exception:
                        launch2_exc = sys.exc_info()
                        profile_exc = launch2_exc
                        traceback.print_exc()
                        failed.append("theme")
                    finally:
                        print("::endgroup::", flush=True)
            finally:
                if launch2_exc is not None:
                    try:
                        launch2_stack.__exit__(*launch2_exc)
                    except Exception:
                        traceback.print_exc()
                else:
                    launch2_stack.close()

            if auto_archive_l2_ok:
                auto_archive_done = True
                print("PASS auto_archive", flush=True)
            if theme_l2_ok:
                theme_done = True
                print("PASS theme", flush=True)
    except Exception:
        profile_exc = sys.exc_info()
        traceback.print_exc()
        if not auto_archive_done and not run_auto_archive_standalone and "auto_archive" not in failed:
            failed.append("auto_archive")
        if not theme_done and not run_theme_standalone and "theme" not in failed:
            failed.append("theme")
    finally:
        if profile_exc is not None:
            try:
                profile_stack.__exit__(*profile_exc)
            except Exception:
                traceback.print_exc()
        else:
            try:
                profile_stack.close()
            except Exception:
                traceback.print_exc()
                failed.append("restart_group_cleanup")

    if run_auto_archive_standalone:
        _run_standalone_auto_archive(exe, lib, launch, wait, base, failed)
    if run_theme_standalone:
        _run_standalone_theme(exe, lib, launch, wait, seed_compact_spaces, base, failed)


def _run_system_playback(exe, lib, launch, wait, base, failed):
    print("::group::Extended system_playback", flush=True)
    try:
        with scratch("zan-extended-") as profile:
            launch_kwargs = {
                "stderr_path": profile / "browser-stderr.log",
                "reap_stale_crashpad": True,
            }
            with launch(exe, profile, lib, title="Origin", **launch_kwargs) as b:
                try:
                    system_playback(b, wait, base)
                except Exception:
                    _print_diagnostics(b)
                    raise
                b.check("system_playback")
        print("PASS system_playback", flush=True)
    except Exception:
        traceback.print_exc()
        failed.append("system_playback")
    finally:
        print("::endgroup::", flush=True)


def run(exe, lib, launch, wait, seed_compact_spaces, *, manifest_path=None):
    global _ACTIVE_MANIFEST_PATH
    previous_manifest = _ACTIVE_MANIFEST_PATH
    _ACTIVE_MANIFEST_PATH = Path(manifest_path) if manifest_path is not None else None
    failed = []
    start = time.monotonic()
    try:
        with search_provider() as (base, _, _):
            _run_shared_group(exe, lib, launch, wait, base, failed)
            _run_restart_group(exe, lib, launch, wait, seed_compact_spaces, base, failed)
            _run_system_playback(exe, lib, launch, wait, base, failed)

            print("::group::Extended atc_routing", flush=True)
            try:
                atc_routing.run_atc_routing(exe, lib, wait, base)
                print("PASS atc_routing", flush=True)
            except Exception:
                traceback.print_exc()
                failed.append("atc_routing")
            finally:
                print("::endgroup::", flush=True)
    finally:
        _ACTIVE_MANIFEST_PATH = previous_manifest
    if failed:
        raise RuntimeError("Extended smoke failures: " + ", ".join(failed))
    print(f"Extended smoke passed in {time.monotonic() - start:.1f}s")
