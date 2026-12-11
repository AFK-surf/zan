"""Locate an element in Zan's native AX tree and send input to its PID."""
import ApplicationServices as AX
import Quartz as Q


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

    def enter(self, node):
        # AXValue changes the model, while a native mouse click also assigns
        # the AppKit first responder that receives Return.
        point_ok, point = AX.AXValueGetValue(attr(node, "AXPosition"), AX.kAXValueCGPointType, None)
        size_ok, size = AX.AXValueGetValue(attr(node, "AXSize"), AX.kAXValueCGSizeType, None)
        if not (point_ok and size_ok and size.width > 0 and size.height > 0):
            raise RuntimeError("Cannot locate the Space name field")
        center = (point.x + size.width / 2, point.y + size.height / 2)
        error, hit = AX.AXUIElementCopyElementAtPosition(AX.AXUIElementCreateSystemWide(), *center, None)
        if error or not hit or AX.AXUIElementGetPid(hit, None) != (0, self.pid):
            raise RuntimeError("Another window obscures the Space name field")
        for kind in (Q.kCGEventLeftMouseDown, Q.kCGEventLeftMouseUp):
            event = Q.CGEventCreateMouseEvent(None, kind, center, Q.kCGMouseButtonLeft)
            Q.CGEventPost(Q.kCGHIDEventTap, event)
        self.key(36)
