"""Scheduled desktop interactions. Each case owns its browser and profile."""
import sys
import time
import traceback

from address_search import search_provider
import layout
import tabs
from userdata import scratch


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

    def toggle(action):
        b.desktop.context_menu(b.control("Partner", control_type="Button"))
        tabs.choose(b, wait, action)

    toggle("Add Split View")
    wait("two visible narrower pages", lambda: all(0 < w < width for w in widths()), b.proc)
    toggle("Exit Split View")
    wait("one full-width page", lambda: sorted(widths()) == [0, width], b.proc)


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
    if sys.platform == "darwin":
        from mac import Q
        def send(kind, point):
            Q.CGEventPost(Q.kCGHIDEventTap,
                          Q.CGEventCreateMouseEvent(None, kind, point, Q.kCGMouseButtonLeft))
        send(Q.kCGEventMouseMoved, start)
        send(Q.kCGEventLeftMouseDown, start)
        move = lambda point: send(Q.kCGEventLeftMouseDragged, point)
        release = lambda: send(Q.kCGEventLeftMouseUp, end)
    else:
        from pywinauto import mouse
        mouse.press(coords=start)
        move = lambda point: mouse.move(coords=point)
        release = lambda: mouse.release(coords=end)
    try:
        for i in range(1, 13):
            move((round(start[0] + (950 - start[0]) * i / 12), start[1]))
    finally:
        release()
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


def downloads(b, wait, base):
    folder = b.profile / "downloads"
    folder.mkdir()
    b.cdp("Browser.setDownloadBehavior", behavior="allow", downloadPath=str(folder))
    session = attach(b, layout.probe_target(b))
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

    def listed():
        if sys.platform == "darwin":
            from mac import attr
            labels = (desc or title or "" for _, role, (title, desc) in b.desktop.walk(
                attr(b.desktop.app, "AXWindows"), ("AXTitle", "AXDescription")) if role == "AXButton")
        else:
            labels = (el.window_text() for root in b.desktop.roots()
                      for el in root.descendants(control_type="Button") if el.is_visible())
        return any(label.startswith(name + ", ") for label in labels)

    wait("download row in Library", listed, b.proc)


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


def run(exe, lib, launch, wait, seed_compact_spaces):
    failed = []
    start = time.monotonic()
    with search_provider() as (base, _, _):
        for case in (split, tearoff, mru, undo, peek, little_zan, downloads, theme):
            name = case.__name__
            print(f"::group::Extended {name}", flush=True)
            try:
                with scratch("zan-extended-") as profile:
                    if case is theme:
                        seed_compact_spaces(profile)
                    with launch(exe, profile, lib, title="Origin") as b:
                        try:
                            case(b, wait, base)
                        except Exception:
                            print(b.desktop.diagnostics(), [(t["type"], t["title"]) for t in targets(b)])
                            raise
                        b.check(name)
                    if case is theme:
                        with launch(exe, profile, lib, title="Restart") as b:
                            theme(b, wait, base, restart=True)
                            b.check("theme restart")
                print(f"PASS {name}", flush=True)
            except Exception:
                traceback.print_exc()
                failed.append(name)
            finally:
                print("::endgroup::", flush=True)
    if failed:
        raise RuntimeError("Extended smoke failures: " + ", ".join(failed))
    print(f"Extended smoke passed in {time.monotonic() - start:.1f}s")
