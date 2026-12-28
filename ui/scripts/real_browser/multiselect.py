"""Standalone native multi-selection check. Run from Zan's root on an isolated desktop."""
import argparse
import sys
import time
from pathlib import Path

from win_uia import is_transient_uia_error

TITLES = tuple("Zan selection " + key for key in "ABCDE")
MENU = "Sidebar Context Menu"
CLOSE = "Close 3 Tabs"


def require(ok, message):
    if not ok:
        raise AssertionError(message)


def click(driver, window, node, point, modifier=None, right=False):
    """Never leave a button or modifier held, even on focus loss or failed dispatch."""
    driver.clean()
    driver.guard(window, node, point)
    driver.move(point)
    driver.guard(window, node, point, check_node=False)
    try:
        if modifier:
            driver.key(modifier, True)
        driver.guard(window, node, point, check_node=False)
        try:
            driver.button(point, right, True, modifier)
        finally:
            driver.button(point, right, False, modifier)
        if modifier:
            # A native readback while the key is still down: Invar samples held
            # modifiers on pointer-down, not just the flags in the mouse packet.
            driver.guard(window, node, point, check_node=False)
    finally:
        if modifier:
            driver.key(modifier, False)


class Mac:
    def __init__(self, desktop):
        from mac import AX, Q, attr
        self.d, self.ax, self.q, self.attr = desktop, AX, Q, attr
        self.keys = {"primary": (55, Q.kCGEventFlagMaskCommand), "shift": (56, Q.kCGEventFlagMaskShift)}

    def focus(self):
        w = self.attr(self.d.app, "AXFocusedWindow")
        if w and self.attr(self.d.app, "AXFrontmost") and self.ax.AXUIElementGetPid(w, None) == (0, self.d.pid):
            return w

    def scope(self, window, label):
        groups = self.d.find(label)
        return groups[0] if len(groups) == 1 and self.d.find(label, roots=[window]) == groups else None

    def before_menu(self):
        self.before = set(self.attr(self.d.app, "AXWindows") or [])

    def menu_window(self, original, focused):
        if focused == original:
            return True
        parent = self.attr(focused, "AXParent")
        if parent == original:
            return True
        if parent != self.d.app:
            return False
        # A key panel may expose only AXApplication as parent. Require a new,
        # unique window over the original main window, never a prior sibling.
        current = set(self.attr(self.d.app, "AXWindows") or [])
        return (original in self.before and current == self.before | {focused} and focused not in self.before
                and self.attr(self.d.app, "AXMainWindow") == original)

    def actions(self, menu):
        return self.d.find(CLOSE, roots=[menu], role="AXButton")

    def guard(self, window, node, point, *, check_node=True):
        ax = self.ax
        error, hit = ax.AXUIElementCopyElementAtPosition(ax.AXUIElementCreateSystemWide(), *point, None)
        require(not error and hit and ax.AXUIElementGetPid(hit, None) == (0, self.d.pid), "Foreign AX hit")
        wx, wy, ww, wh = self.d.bounds(window)
        px, py = point
        require(wx <= px <= wx + ww and wy <= py <= wy + wh, "Point outside window bounds")
        require(self.focus() == window and (not check_node or self.attr(node, "AXEnabled")),
                "AX focus or enabled button changed")

    def clean(self):
        q = self.q
        mask = (q.kCGEventFlagMaskCommand | q.kCGEventFlagMaskControl
                | q.kCGEventFlagMaskShift | q.kCGEventFlagMaskAlternate)
        require(not (q.CGEventSourceFlagsState(q.kCGEventSourceStateCombinedSessionState) & mask), "Modifier held")

    def post(self, event, flags=0):
        self.q.CGEventSetFlags(event, flags)
        self.q.CGEventPost(self.q.kCGHIDEventTap, event)

    def key(self, name, down):
        code, flag = self.keys[name]
        self.post(self.q.CGEventCreateKeyboardEvent(None, code, down), flag if down else 0)

    def move(self, point):
        q = self.q
        self.post(q.CGEventCreateMouseEvent(None, q.kCGEventMouseMoved, point, q.kCGMouseButtonLeft))

    def button(self, point, right, down, modifier):
        q = self.q
        pair = ((q.kCGEventRightMouseDown, q.kCGEventRightMouseUp) if right
                else (q.kCGEventLeftMouseDown, q.kCGEventLeftMouseUp))
        event = q.CGEventCreateMouseEvent(None, pair[0 if down else 1], point,
                                         q.kCGMouseButtonRight if right else q.kCGMouseButtonLeft)
        self.post(event, self.keys[modifier][1] if modifier else 0)


class Windows:
    def __init__(self, desktop):
        import win32api, win32con, win32gui, win32process
        self.d, self.api, self.c, self.gui = desktop, win32api, win32con, win32gui
        self.pid = lambda h: win32process.GetWindowThreadProcessId(h)[1]
        self.keys = {"primary": win32con.VK_CONTROL, "shift": win32con.VK_SHIFT}
        self._node_meta = {}

    def remember(self, node, label, control_type="Button"):
        meta = getattr(self, "_node_meta", None)
        if meta is None:
            meta = {}
            self._node_meta = meta
        meta[id(node)] = (label, control_type)

    @staticmethod
    def _rect_contains(rect, point):
        px, py = point
        return rect.left <= px <= rect.right and rect.top <= py <= rect.bottom

    def _node_label_and_type(self, node):
        meta = getattr(self, "_node_meta", None)
        if meta and id(node) in meta:
            return meta[id(node)]
        try:
            info = getattr(node, "element_info", None)
            if info is not None:
                return getattr(info, "name", None), getattr(info, "control_type", None)
        except Exception as error:
            if not is_transient_uia_error(error):
                raise
        return None, None

    def _re_resolve_stale_node(self, window, node, point):
        label, want_type = self._node_label_and_type(node)
        foreground_roots = getattr(self.d, "foreground_roots", None)
        if not label or foreground_roots is None:
            return None
        for attempt in range(3):
            try:
                matches = []
                for root in foreground_roots(window):
                    for el in root.descendants(title=label):
                        info = getattr(el, "element_info", None)
                        el_type = getattr(info, "control_type", None) if info is not None else None
                        if want_type is not None and el_type is not None and el_type != want_type:
                            continue
                        if not el.is_visible():
                            continue
                        if self._rect_contains(el.rectangle(), point):
                            matches.append(el)
                return matches[0] if len(matches) == 1 else None
            except Exception as error:
                if not is_transient_uia_error(error) or attempt == 2:
                    return None
                time.sleep(.05)
        return None

    def _node_enabled(self, window, node, point):
        try:
            return bool(node.is_enabled())
        except Exception as error:
            if not is_transient_uia_error(error):
                raise
            fresh = self._re_resolve_stale_node(window, node, point)
            if fresh is None:
                return False
            try:
                return bool(fresh.is_enabled())
            except Exception as retry_error:
                if is_transient_uia_error(retry_error):
                    return False
                raise

    def focus(self):
        w = self.gui.GetForegroundWindow()
        if w and self.pid(w) == self.d.pid:
            return w

    def scope(self, window, label):
        groups = self.d.find(label)
        if len(groups) == 1 and any(groups[0] in root.descendants(title=label)
                                    for root in self.d.foreground_roots(window)):
            return groups[0]

    def menu_window(self, original, focused):
        return focused == original or self.gui.GetWindow(focused, self.c.GW_OWNER) == original

    def actions(self, menu):
        return [item for item in menu.descendants(title=CLOSE, control_type="Button") if item.is_visible()]

    def guard(self, window, node, point, *, check_node=True):
        h = self.gui.WindowFromPoint(point)
        require(h and self.pid(h) == self.d.pid and (h == window or self.gui.IsChild(window, h)), "Foreign HWND")
        require(self.focus() == window, "UIA focus or button changed")
        if check_node:
            require(self._node_enabled(window, node, point), "UIA focus or button changed")

    def clean(self):
        for key in (*self.keys.values(), self.c.VK_MENU, self.c.VK_LWIN, self.c.VK_RWIN):
            require(not (self.api.GetAsyncKeyState(key) & 0x8000), "Modifier held")

    def key(self, name, down):
        self.api.keybd_event(self.keys[name], 0, 0 if down else self.c.KEYEVENTF_KEYUP, 0)

    def move(self, point):
        self.api.SetCursorPos(point)

    def button(self, point, right, down, modifier):
        require(not down or self.api.GetCursorPos() == point, "Pointer moved")
        flag = "MOUSEEVENTF_" + ("RIGHT" if right else "LEFT") + ("DOWN" if down else "UP")
        self.api.mouse_event(getattr(self.c, flag), 0, 0, 0, 0)


def rows(desktop):
    found = [(desktop.row_point(node), label, node) for label, node in desktop.tab_buttons() if label in TITLES]
    require(len(set(name for _, name, _ in found)) == len(found), "Duplicate fixture rows")
    require(len({p[1] for p, _, _ in found}) == len(found), "Overlapping fixture rows")
    return {label: (node, point) for point, label, node in sorted(found, key=lambda item: item[0][1])}


def pages(browser):
    return {t["targetId"]: (t["title"], t["url"]) for t in browser.cdp("Target.getTargets")["targetInfos"]
            if t["type"] == "page"}


def check(browser, driver, until, probe_url):
    desktop, proc = browser.desktop, browser.proc

    def launch_page():
        targets = pages(browser)
        if list(targets.values()) == [(TITLES[0], probe_url(TITLES[0]))]:
            return next(iter(targets))

    host = until("one committed launch target", launch_page, proc)
    ids = {TITLES[0]: host}
    for name in TITLES[1:]:
        ids[name] = browser.cdp("Target.createTarget", url=probe_url(name), background=True)["targetId"]
    expected = {tid: (name, probe_url(name)) for name, tid in ids.items()}
    require(len(expected) == 5, "Expected five distinct page targets")
    until("five committed fixture pages", lambda: pages(browser) == expected, proc)
    window = until("foreground Tabs group", lambda: (w := driver.focus()) and driver.scope(w, "Tabs") and w, proc)

    def menu_dismissed():
        return not desktop.find(MENU) and not desktop.find("Dismiss Context Menu")

    def stable_rows(names, *, after_close=False):
        previous = None

        def sample():
            nonlocal previous
            try:
                if driver.focus() != window or not driver.scope(window, "Tabs"):
                    previous = None
                    return
                visible = rows(desktop)
                if after_close and not menu_dismissed():
                    previous = None
                    return
            except Exception as error:
                if sys.platform == "win32" and is_transient_uia_error(error):
                    previous = None
                    return
                raise
            if hasattr(driver, "remember"):
                for label, (node, _) in visible.items():
                    driver.remember(node, label, "TabItem")
            points = [(name, point) for name, (_, point) in visible.items()]
            stable = points == previous and set(visible) == set(names)
            previous = points
            return visible if stable else None

        return until("stable native rows " + str(names), sample, proc)

    initial = stable_rows(TITLES)
    order = list(initial)
    print("Sidebar order and target IDs", [(name, ids[name]) for name in order], flush=True)
    click(driver, window, *initial[order[0]])
    session = browser.cdp("Target.attachToTarget", targetId=ids[order[0]], flatten=True)["sessionId"]

    def evaluate(expression):
        response = browser.cdp("Runtime.evaluate", session=session, expression=expression, returnByValue=True)
        require("exceptionDetails" not in response, f"Page observation failed: {response!r}")
        return response["result"].get("value")

    def retained(stage, targets):
        actual = pages(browser)
        require(actual == targets, f"{stage}: unexpected page IDs, titles or URLs: {actual!r}")
        state = evaluate("[document.visibilityState, window.hiddenCount, document.title, location.href]")
        require(state == ["visible", 0, order[0], probe_url(order[0])], f"{stage}: active page changed {state!r}")
        print(stage, "visible", ids[order[0]], "hidden events", state[1], flush=True)

    try:
        until("first row visible", lambda: evaluate("document.visibilityState") == "visible", proc)
        evaluate("window.hiddenCount = 0; document.addEventListener('visibilitychange', () => {"
                 " if (document.hidden) window.hiddenCount++; })")
        retained("before selection", expected)
        # First toggle includes the displayed page. Shift replaces that selection
        # with rows 2..4. Right-click the interior row, not either endpoint.
        for index, modifier in ((1, "primary"), (3, "shift"), (2, None)):
            current = stable_rows(order)
            require(list(current) == order and not desktop.find(MENU), "Rows moved or menu already open")
            if modifier is None and isinstance(driver, Mac):
                driver.before_menu()
            print(modifier or "right click", order[index], current[order[index]][1], flush=True)
            click(driver, window, *current[order[index]], modifier=modifier, right=modifier is None)
            retained(modifier or "right click", expected)

        def menu_action():
            try:
                focused = driver.focus()
                menu = (focused and driver.menu_window(window, focused) and driver.scope(window, "Tabs")
                        and driver.scope(focused, MENU))
                actions = driver.actions(menu) if menu else []
                item = actions[0] if len(actions) == 1 else None
                if item and hasattr(driver, "remember"):
                    driver.remember(item, CLOSE, "Button")
                return (focused, item, desktop.row_point(item)) if item else None
            except Exception as error:
                if sys.platform == "win32" and is_transient_uia_error(error):
                    return None
                raise

        previous = None

        def ready():
            nonlocal previous
            key = menu_action()
            if not key or key != previous:
                previous = key
                return
            # The local menu can hand off to a native popup during the page
            # check. Let the new owner settle within the original deadline.
            retained("batch menu", expected)
            if menu_action() == key:
                return key
            previous = None

        owner, action, point = until(CLOSE + " in the native menu", ready, proc)
        print(CLOSE, point, "in", "original window" if owner == window else "popup", flush=True)
        click(driver, owner, action, point)
        keep = [order[0], order[-1]]
        survivors = {ids[name]: expected[ids[name]] for name in keep}
        until("exact original unselected targets", lambda: pages(browser) == survivors, proc)
        require(list(stable_rows(keep, after_close=True)) == keep, "Surviving rows reordered")
        retained("batch close", survivors)
        require(menu_dismissed(), "Context menu or dismiss button returned after batch close")
        browser.check("native multi-selection and batch close")
        print("Retained in order", [(name, ids[name]) for name in keep], flush=True)
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)


def run(exe, lib):
    from profiles import launch, scratch, until
    from layout import probe_url
    with scratch("zan-multiselect-") as profile:
        with launch(exe.resolve(strict=True), profile, lib, title=TITLES[0]) as browser:
            driver = (Mac if sys.platform == "darwin" else Windows)(browser.desktop)
            check(browser, driver, until, probe_url)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True, help="Zan.app or the browser executable")
    parser.add_argument("--ui", type=Path, help="Candidate UI library, if not packaged")
    args = parser.parse_args()
    if sys.platform not in ("darwin", "win32"):
        parser.error("Requires a macOS or Windows interactive desktop")
    from profiles import mac_executable
    exe = mac_executable(args.exe) if args.exe.suffix == ".app" else args.exe
    lib = args.ui.resolve(strict=True) if args.ui else None
    import mac_candidate, win_candidate
    candidate_ctx = win_candidate.candidate if sys.platform == "win32" else mac_candidate.candidate
    with candidate_ctx(exe.resolve(strict=True), lib) as (exe, lib):
        run(exe, lib)


if __name__ == "__main__":
    main()
