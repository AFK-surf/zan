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

    def find(self, label):
        matches = []
        stack = list(attr(self.app, "AXWindows") or [])
        visited = set()
        while stack:
            node = stack.pop()
            if node in visited:
                continue
            visited.add(node)
            if attr(node, "AXRole") in ("AXWebArea", "AXMenuBar", "AXApplication"):
                continue
            if label in (attr(node, "AXTitle"), attr(node, "AXDescription")):
                matches.append(node)
            stack.extend(attr(node, "AXChildren") or [])
        return matches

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

    def text(self, value):
        self.key(0, Q.kCGEventFlagMaskCommand)
        for character in value:
            self.key(0, text=character)
