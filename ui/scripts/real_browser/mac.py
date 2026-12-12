"""Locate an element in Zan's native AX tree and send input to its PID."""
import ApplicationServices as AX
import Quartz as Q
import time


def attr(node, name):
    error, value = AX.AXUIElementCopyAttributeValue(node, name, None)
    return value if error == 0 else None


class DesktopInput:
    def __init__(self, pid):
        if not AX.AXIsProcessTrusted():
            raise RuntimeError("The macOS runner lacks Accessibility permission")
        self.pid = pid
        self.app = AX.AXUIElementCreateApplication(pid)
        AX.AXUIElementSetMessagingTimeout(self.app, 1.0)
        AX.AXUIElementSetAttributeValue(self.app, "AXEnhancedUserInterface", True)

    def focused_address(self):
        window = attr(self.app, "AXFocusedWindow")
        if not window or not attr(self.app, "AXFrontmost"):
            return None
        fields = self.find("Address Bar", roots=[window], role="AXTextField")
        if len(fields) > 1:
            raise RuntimeError("Ambiguous address field in focused window")
        if fields and attr(fields[0], "AXFocused"):
            value = self.field_value(fields[0])
            if (attr(self.app, "AXFocusedWindow") == window and attr(self.app, "AXFrontmost")
                    and attr(fields[0], "AXFocused")):
                return window, value

    def nodes(self, roots):
        stack = list(roots)
        visited = set()
        while stack:
            node = stack.pop()
            if node in visited:
                continue
            visited.add(node)
            role = attr(node, "AXRole")
            if role in ("AXWebArea", "AXMenuBar"):
                continue
            if role == "AXApplication":
                # AXWindows can return the application itself. Walk only our root,
                # never match its caption, and let visited break the self-cycle.
                if node == self.app and node in roots:
                    stack.extend(attr(node, "AXChildren") or [])
                continue
            yield node, role
            stack.extend(attr(node, "AXChildren") or [])

    def find(self, label, *, roots=None, role=None):
        if roots is None:
            roots = attr(self.app, "AXWindows") or []
        return [node for node, kind in self.nodes(roots)
                if (role is None or kind == role)
                and label in (attr(node, "AXTitle"), attr(node, "AXDescription"))]

    def window_titles(self):
        return [attr(node, "AXTitle") or ""
                for node, role in self.nodes(attr(self.app, "AXWindows") or []) if role == "AXWindow"]

    def tab_buttons(self):
        # A window caption may repeat the active tab title. Only count sidebar buttons.
        return [(attr(node, "AXDescription") or attr(node, "AXTitle") or "", node)
                for node, role in self.nodes(self.find("Tabs")) if role == "AXButton"]

    @staticmethod
    def field_value(node):
        return attr(node, "AXValue")

    def click(self, node):
        error = AX.AXUIElementPerformAction(node, "AXPress")
        if error:
            raise RuntimeError(f"Native AXPress failed: {error}")

    @staticmethod
    def row_point(node, height_fraction=.5):
        ok_point, point = AX.AXValueGetValue(attr(node, "AXPosition"), AX.kAXValueCGPointType, None)
        ok_size, size = AX.AXValueGetValue(attr(node, "AXSize"), AX.kAXValueCGSizeType, None)
        if not (ok_point and ok_size and size.width > 0 and size.height > 0):
            raise RuntimeError("Cannot locate the native tab row")
        return point.x + size.width * .4, point.y + size.height * height_fraction

    def require_own_point(self, position):
        error, hit = AX.AXUIElementCopyElementAtPosition(AX.AXUIElementCreateSystemWide(), *position, None)
        if error or not hit or AX.AXUIElementGetPid(hit, None) != (0, self.pid):
            raise RuntimeError(f"Test browser does not own point {position}")

    def context_menu(self, node):
        center = self.row_point(node)
        self.require_own_point(center)
        for kind in (Q.kCGEventMouseMoved, Q.kCGEventRightMouseDown, Q.kCGEventRightMouseUp):
            event = Q.CGEventCreateMouseEvent(None, kind, center, Q.kCGMouseButtonRight)
            Q.CGEventPost(Q.kCGHIDEventTap, event)

    def drag(self, start, end):
        self.require_own_point(start)
        self.require_own_point(end)
        def send(kind, pos):
            event = Q.CGEventCreateMouseEvent(None, kind, pos, Q.kCGMouseButtonLeft)
            Q.CGEventPost(Q.kCGHIDEventTap, event)
        send(Q.kCGEventMouseMoved, start)
        send(Q.kCGEventLeftMouseDown, start)
        try:
            for i in range(1, 9):
                time.sleep(.025)
                send(Q.kCGEventLeftMouseDragged, tuple(a + (b - a) * i / 8 for a, b in zip(start, end)))
        finally:
            send(Q.kCGEventLeftMouseUp, end)

    def fill(self, node, value):
        # Native fields expose the same AXValue setter used by VoiceOver.
        error = AX.AXUIElementSetAttributeValue(node, "AXValue", value)
        if error:
            raise RuntimeError(f"Setting the native text field failed: {error}")

    def key(self, code, flags=0, text=None):
        for down in (True, False):
            event = Q.CGEventCreateKeyboardEvent(None, code, down)
            Q.CGEventSetFlags(event, flags)
            if text:
                Q.CGEventKeyboardSetUnicodeString(event, len(text), text)
            Q.CGEventPostToPid(self.pid, event)

    def native_address_visible(self):
        for node in self.find("Address and search bar"):
            if attr(node, "AXRole") not in ("AXTextField", "AXComboBox") or attr(node, "AXHidden"):
                continue
            size = attr(node, "AXSize")
            if size is not None:
                ok, bounds = AX.AXValueGetValue(size, AX.kAXValueTypeCGSize, None)
                if ok and bounds.width > 0 and bounds.height > 0:
                    return True
        return False

    def fullscreen_focus(self):
        window = attr(self.app, "AXFocusedWindow")
        if (window and attr(self.app, "AXFrontmost") and window == attr(self.app, "AXMainWindow")
                and attr(window, "AXFullScreen") and AX.AXUIElementGetPid(window, None) == (0, self.pid)):
            return window

    def settings_item(self):
        bar = attr(self.app, "AXMenuBar")
        matches = []
        for top in attr(bar, "AXChildren") or []:
            for menu in attr(top, "AXChildren") or []:
                for item in attr(menu, "AXChildren") or []:
                    if attr(item, "AXTitle") in ("Settings…", "Settings...", "Settings"):
                        matches.append((top, menu, item))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one application Settings menu item, found {len(matches)}")
        top, menu, item = matches[0]
        if any(AX.AXUIElementGetPid(node, None) != (0, self.pid) for node in (top, item)):
            raise RuntimeError("Settings menu does not belong to the browser")
        return top, menu, item

    def fullscreen_settings(self, browser, until):
        window = until("focused fullscreen browser window", self.fullscreen_focus, browser.proc)
        top, _, item = self.settings_item()
        self.click(top)
        if not attr(item, "AXEnabled"):
            raise RuntimeError("Application Settings menu item is disabled")
        self.click(item)
        return window

    def restored_settings(self, browser, until, window, bounds, expected):
        from layout import wait_stable

        # CDP can report the previous state while AppKit is still changing Spaces.
        def ready():
            rect = bounds()
            if (rect["windowState"] == expected and rect.get("width", 0) > 0 and rect.get("height", 0) > 0
                    and AX.AXUIElementGetPid(window, None) == (0, self.pid)
                    and attr(window, "AXFullScreen") is False and attr(self.app, "AXFrontmost")
                    and attr(self.app, "AXMainWindow") == window == attr(self.app, "AXFocusedWindow")):
                return rect

        stable = wait_stable(browser, until, "original window restored and focused after fullscreen", ready)

        def choice():
            top, menu, item = self.settings_item()
            if (attr(top, "AXRole") != "AXMenuBarItem" or attr(menu, "AXRole") != "AXMenu"
                    or AX.AXUIElementGetPid(menu, None) != (0, self.pid) or attr(item, "AXRole") != "AXMenuItem"
                    or any(attr(node, "AXHidden") or not attr(node, "AXEnabled") for node in (top, item))
                    or ready() != stable):
                raise RuntimeError("Settings menu unavailable or original window changed after fullscreen")
            return top, menu, item

        top, menu, item = choice()
        self.click(top)

        def visible_settings():
            visible = attr(menu, "AXVisibleChildren")
            if choice() != (top, menu, item):
                raise RuntimeError("Application Settings menu item changed before activation")
            return visible is None or item in visible

        until("visible Settings in the open application menu", visible_settings, browser.proc)
        self.click(item)

    def exit_fullscreen(self, browser, until, window, bounds):
        from layout import wait_stable

        def ready():
            if self.find("Filter Settings") or self.find("Close Settings") or self.fullscreen_focus() != window:
                return None
            rect = bounds()
            if rect["windowState"] == "fullscreen" and rect.get("width", 0) > 0 and rect.get("height", 0) > 0:
                return rect

        def usable(node):
            return (not attr(node, "AXHidden") and attr(node, "AXEnabled")
                    and AX.AXUIElementGetPid(node, None) == (0, self.pid))

        def entries(view):
            for menu in attr(view, "AXChildren") or []:
                if attr(menu, "AXRole") != "AXMenu":
                    continue
                visible = attr(menu, "AXVisibleChildren")
                for item in attr(menu, "AXChildren") or []:
                    if attr(item, "AXRole") == "AXMenuItem":
                        yield item, visible is None or item in visible

        # Chromium updates the title when AppKit validates View. The alternate
        # shortcut has the same selector, so never dispatch by shortcut alone.
        def exit_choice():
            matches = [item for item, visible in entries(view)
                       if visible and not attr(item, "AXHidden") and attr(item, "AXTitle") == "Exit Full Screen"]
            if len(matches) == 1 and usable(matches[0]):
                # Revealing the menu bar can change the fullscreen content bounds.
                current = ready()
                if current is not None:
                    return matches[0], current

        def view_menus():
            bar = attr(self.app, "AXMenuBar")
            return [top for top in attr(bar, "AXChildren") or []
                    if attr(top, "AXRole") == "AXMenuBarItem" and attr(top, "AXTitle") == "View"
                    and not attr(top, "AXHidden")]

        try:
            rect = wait_stable(browser, until, "Settings closed and original fullscreen window refocused", ready)
            views = view_menus()
            if len(views) != 1 or not usable(views[0]) or ready() != rect:
                raise RuntimeError(f"Expected one enabled View menu in the original window, found {len(views)}")
            view, = views
            self.click(view)
            choice = wait_stable(browser, until, "one enabled Exit Full Screen in View", exit_choice)
        finally:
            # Capture both variants before pressing, including when the later CDP wait fails.
            try:
                keys = ("AXTitle", "AXMenuItemCmdChar", "AXMenuItemCmdModifiers", "AXEnabled", "AXHidden")
                items = [{**{k: attr(node, k) for k in keys}, "visible": visible,
                          "pid": AX.AXUIElementGetPid(node, None)} for top in view_menus()
                         for node, visible in entries(top) if "Full Screen" in (attr(node, "AXTitle") or "")]
                print("Fullscreen exit:", "frontmost", attr(self.app, "AXFrontmost"),
                      "original focused", attr(self.app, "AXFocusedWindow") == window,
                      "original main", attr(self.app, "AXMainWindow") == window,
                      "fullscreen", attr(window, "AXFullScreen"), "View items", items, flush=True)
            except Exception as detail:
                print(f"Could not inspect fullscreen menu: {detail}", flush=True)
        if view_menus() != [view] or not usable(view) or exit_choice() != choice:
            raise RuntimeError("Fullscreen menu or focused window changed before exit")
        self.click(choice[0])

    def fullscreen(self):
        self.key(3, Q.kCGEventFlagMaskControl | Q.kCGEventFlagMaskCommand)  # Ctrl+Cmd+F

    def settings(self):
        self.key(43, Q.kCGEventFlagMaskCommand)

    def quit_browser(self):
        from AppKit import NSRunningApplication

        app = NSRunningApplication.runningApplicationWithProcessIdentifier_(self.pid)
        if app is None or not app.terminate():
            raise RuntimeError("macOS rejected the normal termination request for the fixture browser")

    def text(self, value):
        self.key(0, Q.kCGEventFlagMaskCommand)
        for character in value:
            self.key(0, text=character)
