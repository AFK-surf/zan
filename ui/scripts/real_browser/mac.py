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
