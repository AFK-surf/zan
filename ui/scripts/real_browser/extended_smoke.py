"""Scheduled desktop interactions. Each case owns its browser and profile."""
import itertools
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
        b.desktop.context_menu(b.control("Partner", control_type="TabItem"))
        tabs.choose(b, wait, action)

    toggle("Add Split View")
    wait("two visible narrower pages", lambda: all(0 < w < width for w in widths()), b.proc)
    toggle("Exit Split View")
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
            fatal = [m for m in _DRM_FATAL_LOG_MARKERS if m in log_text]
            if fatal:
                raise AssertionError(f"System Playback fatal degradation ({msg}): matched {fatal}")
            if sys.platform == "win32" and not win_drm_webview_created(log_text):
                raise AssertionError(
                    f"System Playback degraded ({msg}) without WebView2 creation log in browser log"
                )
            if sys.platform == "win32" and not retried and win_drm_webview_created(log_text):
                raise _ColdStartRetry(msg)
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
            print(f"[system_playback] cold-start timeout after web view made ({retry_exc}); retrying once", flush=True)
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


def run(exe, lib, launch, wait, seed_compact_spaces, *, flyout_drag=True):
    failed = []
    start = time.monotonic()
    cases = [split, flyout_split, tearoff, mru, undo, peek, little_zan, downloads, theme, system_playback]
    if not flyout_drag:
        # The pinned 0.6.0 hosts drop a drag once the flyout it started in has closed (#1488, #1502).
        cases.remove(flyout_split)
        print("SKIP flyout_split: the pinned host predates 0.6.1", flush=True)
    with search_provider() as (base, _, _):
        for case in cases:
            name = case.__name__
            print(f"::group::Extended {name}", flush=True)
            try:
                with scratch("zan-extended-") as profile:
                    if case is theme:
                        seed_compact_spaces(profile)
                    launch_kwargs = {"stderr_path": profile / "browser-stderr.log"} if case is system_playback else {}
                    with launch(exe, profile, lib, title="Origin", **launch_kwargs) as b:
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
