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

    def native_address_visible(self):
        return any(attr(node, "AXRole") in ("AXTextField", "AXComboBox")
                   for node in self.find("Address and search bar"))

    def fullscreen(self):
        bar = attr(self.app, "AXMenuBar")
        view, = [item for item in attr(bar, "AXChildren") if attr(item, "AXTitle") == "View"]
        self.click(view)
        menu, = attr(view, "AXChildren")
        items = attr(menu, "AXChildren")
        matches = [item for item in items if attr(item, "AXTitle") in
                   ("Enter Full Screen", "Exit Full Screen") and attr(item, "AXEnabled")]
        if len(matches) != 1:
            raise RuntimeError(f"Expected a fullscreen command in View: {[attr(item, 'AXTitle') for item in items]}")
        self.click(matches[0])

    def settings(self):
        self.key(43, Q.kCGEventFlagMaskCommand)

    def text(self, value):
        self.key(0, Q.kCGEventFlagMaskCommand)
        for character in value:
            self.key(0, text=character)
