"""Locate an element in Zan's native AX tree and send input to its PID."""
from itertools import count

import ApplicationServices as AX
try:
    import CoreFoundation as _CF
except ImportError:
    _CF = None
import Quartz as Q
import time

import frame_intervals

_DRAG_EVENT_NUMBERS = count(1)
_AX_VALUE_TYPE_ID = getattr(AX, "AXValueGetTypeID", lambda: None)()
_AX_VALUE_ERROR_TYPE = getattr(AX, "kAXValueTypeAXError", getattr(AX, "kAXValueAXErrorType", 5))


def _clean_ax_value(value):
    if value is None:
        return None
    if _CF is not None and _AX_VALUE_TYPE_ID is not None:
        try:
            if _CF.CFGetTypeID(value) == _AX_VALUE_TYPE_ID and AX.AXValueGetType(value) == _AX_VALUE_ERROR_TYPE:
                return None
        except (TypeError, ValueError):
            pass
    return value


def attr(node, name):
    error, value = AX.AXUIElementCopyAttributeValue(node, name, None)
    return value if error == 0 else None


def attrs(node, names):
    error, values = AX.AXUIElementCopyMultipleAttributeValues(node, names, 0, None)
    if error != 0 or values is None or len(values) != len(names):
        return (None,) * len(names)
    return tuple(_clean_ax_value(value) for value in values)


class DesktopInput:
    def __init__(self, pid):
        if not AX.AXIsProcessTrusted():
            raise RuntimeError("The macOS runner lacks Accessibility permission")
        self.pid = pid
        self.app = AX.AXUIElementCreateApplication(pid)
        AX.AXUIElementSetMessagingTimeout(self.app, 1.0)

    def focus(self):
        frontmost, focused = attrs(self.app, ("AXFrontmost", "AXFocusedWindow"))
        if frontmost and focused:
            return True
        from AppKit import NSApplicationActivateIgnoringOtherApps, NSRunningApplication

        app = NSRunningApplication.runningApplicationWithProcessIdentifier_(self.pid)
        if app is not None:
            app.activateWithOptions_(NSApplicationActivateIgnoringOtherApps)
        AX.AXUIElementSetAttributeValue(self.app, "AXFrontmost", True)
        windows = attr(self.app, "AXWindows") or []
        if windows:
            AX.AXUIElementPerformAction(windows[0], "AXRaise")
        frontmost, focused = attrs(self.app, ("AXFrontmost", "AXFocusedWindow"))
        return bool(frontmost and focused)

    def diagnostics(self):
        focused, frontmost, windows = attrs(self.app, ("AXFocusedWindow", "AXFrontmost", "AXWindows"))
        roots = [focused] if focused else (windows or [])
        sidebars = self.find("Sidebar", roots=roots, role="AXGroup")
        if not sidebars:
            sidebars = self.find("Sidebar", roots=roots)
        sidebar_labels = [desc or title or ""
                          for _node, role, (desc, title) in self.walk(sidebars, ("AXDescription", "AXTitle"))
                          if role == "AXButton"]
        sidebar_tabs = [desc or title or ""
                        for _node, role, (desc, title) in self.walk(sidebars, ("AXDescription", "AXTitle"))
                        if role == "AXRadioButton"]
        focused_buttons = [desc or title or ""
                           for _node, role, (desc, title) in self.walk([focused], ("AXDescription", "AXTitle"))
                           if role == "AXButton"] if focused and not sidebars else []
        return dict(frontmost=bool(frontmost), focused_window=bool(focused),
                    focused_title=attr(focused, "AXTitle") if focused else None,
                    windows=self.window_titles(),
                    sidebar_roles=[attr(node, "AXRole") for node in sidebars],
                    sidebar_buttons=sidebar_labels,
                    sidebar_tabs=sidebar_tabs,
                    focused_buttons=focused_buttons)

    def sidebar_buttons(self, label):
        window, frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if not window or not frontmost:
            return []
        groups = self.find("Sidebar", roots=[window], role="AXGroup")
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in focused window")
        buttons = self.find(label, roots=groups, role="AXButton")
        after_window, after_frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        return buttons if after_window == window and after_frontmost else []

    def sidebar_tabs(self, label):
        window, frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if not window or not frontmost:
            return []
        groups = self.find("Sidebar", roots=[window], role="AXGroup")
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in focused window")
        tabs = self.find(label, roots=groups, role="AXRadioButton")
        after_window, after_frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        return tabs if after_window == window and after_frontmost else []

    def sidebar_on_left(self):
        window, frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if not window or not frontmost:
            return None
        groups = self.find("Sidebar", roots=[window], role="AXGroup")
        if len(groups) != 1:
            return None
        try:
            win_x, _, win_w, _ = self.bounds(window)
            sb_x, _, sb_w, _ = self.bounds(groups[0])
        except RuntimeError:
            return None
        after_window, after_frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if after_window != window or not after_frontmost:
            return None
        return (sb_x + sb_w * .5) < (win_x + win_w * .5)

    def focused_address(self):
        window, frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if not window or not frontmost:
            return None
        fields = self.find("Address Bar", roots=[window], role="AXTextField")
        if len(fields) > 1:
            raise RuntimeError("Ambiguous address field in focused window")
        if fields and attr(fields[0], "AXFocused"):
            value = self.field_value(fields[0])
            after_window, after_frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
            if after_window == window and after_frontmost and attr(fields[0], "AXFocused"):
                return window, value

    def walk(self, roots, extra=()):
        names = ("AXRole", "AXChildren", *extra)
        stack = list(roots)
        visited = set()
        while stack:
            node = stack.pop()
            if node in visited:
                continue
            visited.add(node)
            values = attrs(node, names)
            role, children, rest = values[0], values[1], values[2:]
            if role in ("AXWebArea", "AXMenuBar"):
                continue
            if role == "AXApplication":
                # AXWindows can return the application itself. Walk only our root,
                # never match its caption, and let visited break the self-cycle.
                if node == self.app and node in roots:
                    stack.extend(children or [])
                continue
            yield node, role, rest
            stack.extend(children or [])

    def nodes(self, roots):
        for node, role, _rest in self.walk(roots):
            yield node, role

    def find_many(self, specs, *, roots=None):
        spec_list = list(dict.fromkeys(specs))
        if not spec_list:
            return {}
        by_label = {}
        for spec in spec_list:
            label, _ = spec
            by_label.setdefault(label, []).append(spec)
        if roots is None:
            roots = attr(self.app, "AXWindows") or []
        results = {spec: [] for spec in spec_list}
        for node, kind, (title, desc) in self.walk(roots, ("AXTitle", "AXDescription")):
            matched = []
            for label in (title, desc):
                if label is None:
                    continue
                for spec in by_label.get(label, ()):
                    if (spec[1] is None or spec[1] == kind) and spec not in matched:
                        matched.append(spec)
            for spec in matched:
                results[spec].append(node)
        return results

    def find(self, label, *, roots=None, role=None):
        if roots is None:
            roots = attr(self.app, "AXWindows") or []
        return [node for node, kind, (title, desc) in self.walk(roots, ("AXTitle", "AXDescription"))
                if (role is None or kind == role) and label in (title, desc)]

    def rename_profile_names(self):
        prefix = "Rename Profile "
        names = []
        for _node, kind, (hidden, title, desc) in self.walk(
            attr(self.app, "AXWindows") or [], ("AXHidden", "AXTitle", "AXDescription")
        ):
            if kind != "AXButton" or hidden:
                continue
            for label in (title, desc):
                if isinstance(label, str) and label.startswith(prefix):
                    names.append(label[len(prefix):])
                    break
        return names

    def window_titles(self):
        return [title or ""
                for _node, role, (title,) in self.walk(attr(self.app, "AXWindows") or [], ("AXTitle",))
                if role == "AXWindow"]

    def tab_buttons(self):
        # A window caption may repeat the active tab title. Only count sidebar tab/button rows.
        return [(desc or title or "", node)
                for node, role, (desc, title) in self.walk(self.find("Tabs"), ("AXDescription", "AXTitle"))
                if role in ("AXButton", "AXRadioButton")]

    @staticmethod
    def field_value(node):
        return attr(node, "AXValue")

    def click(self, node):
        error = AX.AXUIElementPerformAction(node, "AXPress")
        if error:
            raise RuntimeError(f"Native AXPress failed: {error}")

    @staticmethod
    def bounds(node):
        pos, size_val = attrs(node, ("AXPosition", "AXSize"))
        point_ok, point = (AX.AXValueGetValue(pos, AX.kAXValueCGPointType, None)
                           if pos is not None else (False, None))
        size_ok, size = (AX.AXValueGetValue(size_val, AX.kAXValueCGSizeType, None)
                         if size_val is not None else (False, None))
        if not (point_ok and size_ok and size.width > 0 and size.height > 0):
            raise RuntimeError("Cannot locate the native control")
        return point.x, point.y, size.width, size.height

    def row_point(self, node, height_fraction=.5):
        x, y, width, height = self.bounds(node)
        return x + width * .4, y + height * height_fraction

    def require_own_point(self, position, last=None):
        error, hit = AX.AXUIElementCopyElementAtPosition(AX.AXUIElementCreateSystemWide(), *position, None)
        pid = AX.AXUIElementGetPid(hit, None) if not error and hit else None
        if last is not None:
            last["hit"] = (position, error, pid, attr(hit, "AXRole") if pid else None)
        if pid != (0, self.pid):
            raise RuntimeError(f"Test browser does not own point {position}")
        return hit

    def mouse(self, position, button, *events):
        self.require_own_point(position)
        for kind in events:
            event = Q.CGEventCreateMouseEvent(None, kind, position, button)
            Q.CGEventPost(Q.kCGHIDEventTap, event)

    def context_menu(self, node):
        self.mouse(self.row_point(node), Q.kCGMouseButtonRight,
                   Q.kCGEventMouseMoved, Q.kCGEventRightMouseDown, Q.kCGEventRightMouseUp)

    def context_menu_at(self, position):
        self.mouse(position, Q.kCGMouseButtonRight,
                   Q.kCGEventMouseMoved, Q.kCGEventRightMouseDown, Q.kCGEventRightMouseUp)

    def drag(self, start, end, *, steps=8, sleep=time.sleep):
        # Rounding the two AX points independently can change the displacement.
        displacement = tuple(round(b - a) for a, b in zip(start, end))
        start = tuple(map(round, start))
        end = tuple(a + d for a, d in zip(start, displacement))
        self.require_own_point(start)
        self.require_own_point(end)
        source = Q.CGEventSourceCreate(Q.kCGEventSourceStateHIDSystemState)
        event_number = next(_DRAG_EVENT_NUMBERS)

        def send(kind, pos, delta=None):
            event = Q.CGEventCreateMouseEvent(source, kind, pos, Q.kCGMouseButtonLeft)
            if kind != Q.kCGEventMouseMoved:
                Q.CGEventSetIntegerValueField(event, Q.kCGMouseEventNumber, event_number)
                Q.CGEventSetIntegerValueField(event, Q.kCGMouseEventClickState, 1)
            if delta is not None:
                Q.CGEventSetIntegerValueField(event, Q.kCGMouseEventDeltaX, delta[0])
                Q.CGEventSetIntegerValueField(event, Q.kCGMouseEventDeltaY, delta[1])
            Q.CGEventPost(Q.kCGHIDEventTap, event)

        began = frame_intervals.boundary()
        send(Q.kCGEventMouseMoved, start)
        sleep(.025)
        send(Q.kCGEventLeftMouseDown, start)
        try:
            # Give AppKit time to hand the mouse-down to WindowServer.
            sleep(.05)
            previous = start
            for i in range(1, steps + 1):
                pos = tuple(a + round(d * i / steps) for a, d in zip(start, displacement))
                delta = tuple(b - a for a, b in zip(previous, pos))
                send(Q.kCGEventLeftMouseDragged, pos, delta)
                previous = pos
                if i < steps:
                    sleep(.025)
            sleep(.05)
        finally:
            send(Q.kCGEventLeftMouseUp, end)
        return began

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
        labels = {"AXToolbar": "Top Address Toolbar",
                  "AXTextField": "Address and search bar", "AXComboBox": "Address and search bar"}
        for _node, role, (title, desc, hidden, size) in self.walk(
            attr(self.app, "AXWindows") or [], ("AXTitle", "AXDescription", "AXHidden", "AXSize")
        ):
            if role not in labels or labels[role] not in (title, desc):
                continue
            if hidden:
                continue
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

    def center(self, node):
        x, y, width, height = self.bounds(node)
        return x + width / 2, y + height / 2

    def open_site_controls(self, until, proc):
        last = dict(window=None, frontmost=None, hovered=False, candidates={})
        owner = None
        moved_to_content = False

        def focused():
            window, main, frontmost = attrs(self.app, ("AXFocusedWindow", "AXMainWindow", "AXFrontmost"))
            pid = AX.AXUIElementGetPid(window, None) if window else None
            last.update(window=window and hash(window), main=main and hash(main),
                        pid=pid, frontmost=bool(frontmost))
            if (window and window == main and pid == (0, self.pid) and frontmost
                    and attr(window, "AXRole") == "AXWindow"):
                return window
            return None

        def send_move(point):
            event = Q.CGEventCreateMouseEvent(None, Q.kCGEventMouseMoved, point, Q.kCGMouseButtonLeft)
            Q.CGEventPost(Q.kCGHIDEventTap, event)

        def advance():
            nonlocal owner, moved_to_content
            window = focused()
            if not window:
                self.focus()
                return None
            owner = window
            sidebars = self.find("Sidebar", roots=[window], role="AXGroup")
            counts = last["candidates"] = {"Sidebar": len(sidebars)}
            if len(sidebars) != 1:
                return None
            sidebar = sidebars[0]
            controls = self.find("Site Controls", roots=[sidebar], role="AXButton")
            enabled = [bool(attr(node, "AXEnabled")) for node in controls]
            counts["Site Controls"] = enabled
            if len(controls) > 1:
                raise RuntimeError("Ambiguous native extension button Site Controls")
            if len(controls) == 1 and enabled[0]:
                return controls[0]
            addresses = self.find("Address Bar", roots=[sidebar], role="AXButton")
            counts["Address Bar"] = len(addresses)
            if len(addresses) != 1:
                return None
            sx, sy, sw, sh = last["sidebar"] = self.bounds(sidebar)
            x, y, w, h = last["address"] = self.bounds(addresses[0])
            wx, wy, ww, wh = last["bounds"] = self.bounds(window)
            if not moved_to_content:
                content = ((sx + sw + wx + ww) / 2, wy + wh / 2)
                last["content"] = content
                send_move(content)
                moved_to_content = True
                return None
            hover_step = last.get("hover_steps", 0)
            target = (x + w / (4 if hover_step % 2 == 0 else 3), y + h / 2)
            last["target"] = target
            last["hover_steps"] = hover_step + 1
            send_move(target)
            last["hovered"] = True
            return None

        try:
            self.click(until("focused sidebar and enabled Site Controls", advance, proc))
        except Exception:
            # Include other roles and controls outside the sidebar for diagnosis only.
            window = owner or attr(self.app, "AXFocusedWindow")
            if window:
                sidebars = self.find("Sidebar", roots=[window])
                for scope, roots in (("windowRoles", [window]), ("sidebarRoles", sidebars)):
                    roles = last[scope] = {"Address Bar": [], "Copy Current URL": [], "Site Controls": []}
                    for node, role in self.nodes(roots):
                        for label in {attr(node, "AXTitle"), attr(node, "AXDescription")}:
                            if label in roles:
                                roles[label].append(role)
            print("Site Controls hover", last, flush=True)
            raise

    def right_click(self, node):
        self.mouse(self.center(node), Q.kCGMouseButtonRight, Q.kCGEventRightMouseDown, Q.kCGEventRightMouseUp)

    def settings_panel(self, roles):
        window, frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if not window or not frontmost:
            return
        panels = self.find("Settings", roots=[window], role="AXGroup")
        if len(panels) != 1:
            return
        panel = panels[0]
        try:
            x, y, w, h = self.bounds(panel)
        except (RuntimeError, TypeError):
            return
        items = []
        focus = value = None
        for node, kind, (hidden, desc, title) in self.walk([panel], ("AXHidden", "AXDescription", "AXTitle")):
            if kind not in ("AXButton", "AXGroup", "AXTextField") or hidden:
                continue
            role = "Edit" if kind == "AXTextField" else kind[2:]
            label = desc
            if roles.get(label) != role:
                label = title
            if roles.get(label) != role:
                continue
            try:
                a, b, width, height = self.bounds(node)
            except (RuntimeError, TypeError):
                continue
            if a >= x + w or b >= y + h or a + width <= x or b + height <= y:
                continue
            items.append((label, node))
            if role == "Edit":
                focus = attr(node, "AXFocused")
                # Invar returns nil for an empty value. Never coerce an AX read failure to "".
                error, value = AX.AXUIElementCopyAttributeValue(node, "AXValue", None)
                if error == AX.kAXErrorNoValue:
                    value = ""
                elif error:
                    return
        after_window, after_frontmost = attrs(self.app, ("AXFocusedWindow", "AXFrontmost"))
        if after_window == window and after_frontmost:
            return window, items, focus, value

    def pointer_click(self, node):
        self.mouse(self.center(node), Q.kCGMouseButtonLeft, Q.kCGEventLeftMouseDown, Q.kCGEventLeftMouseUp)

    def tab(self):
        self.key(48)

    def enter(self, node, timeout=5.0):
        # A native click makes the field the AppKit first responder for Return. The click goes through the HID tap and
        # Return to the PID: no order between the two, so Return waits until AppKit reports this field as focused
        # (AXFocused on an Invar node only reflects Invar's surface focus, not AppKit's window.firstResponder).
        def holds_focus():
            return bool(attr(node, "AXFocused")) and attr(self.app, "AXFocusedUIElement") == node
        if not holds_focus():
            self.pointer_click(node)
            deadline = time.monotonic() + timeout
            while not holds_focus():
                if time.monotonic() > deadline:
                    raise RuntimeError("Field never took focus before Return")
                time.sleep(.025)
        self.key(36)
