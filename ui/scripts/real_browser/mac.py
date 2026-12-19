"""Locate an element in Zan's native AX tree and send input to its PID."""
import ApplicationServices as AX
import Quartz as Q
import time

import frame_intervals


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

    def focus(self):
        if attr(self.app, "AXFrontmost") and attr(self.app, "AXFocusedWindow"):
            return True
        from AppKit import NSApplicationActivateIgnoringOtherApps, NSRunningApplication

        app = NSRunningApplication.runningApplicationWithProcessIdentifier_(self.pid)
        if app is not None:
            app.activateWithOptions_(NSApplicationActivateIgnoringOtherApps)
        AX.AXUIElementSetAttributeValue(self.app, "AXFrontmost", True)
        windows = attr(self.app, "AXWindows") or []
        if windows:
            AX.AXUIElementPerformAction(windows[0], "AXRaise")
        return bool(attr(self.app, "AXFrontmost") and attr(self.app, "AXFocusedWindow"))

    def diagnostics(self):
        focused = attr(self.app, "AXFocusedWindow")
        frontmost = attr(self.app, "AXFrontmost")
        roots = [focused] if focused else (attr(self.app, "AXWindows") or [])
        sidebars = self.find("Sidebar", roots=roots, role="AXGroup")
        if not sidebars:
            sidebars = self.find("Sidebar", roots=roots)
        sidebar_labels = [attr(node, "AXDescription") or attr(node, "AXTitle") or ""
                          for node, role in self.nodes(sidebars) if role == "AXButton"]
        return dict(frontmost=bool(frontmost), focused_window=bool(focused),
                    focused_title=attr(focused, "AXTitle") if focused else None,
                    windows=self.window_titles(),
                    sidebar_roles=[attr(node, "AXRole") for node in sidebars],
                    sidebar_buttons=sidebar_labels)

    def sidebar_buttons(self, label):
        window = attr(self.app, "AXFocusedWindow")
        if not window or not attr(self.app, "AXFrontmost"):
            return []
        groups = self.find("Sidebar", roots=[window], role="AXGroup")
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in focused window")
        buttons = self.find(label, roots=groups, role="AXButton")
        return buttons if attr(self.app, "AXFocusedWindow") == window and attr(self.app, "AXFrontmost") else []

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

    def rename_profile_names(self):
        prefix = "Rename Profile "
        names = []
        for node, kind in self.nodes(attr(self.app, "AXWindows") or []):
            if kind != "AXButton" or attr(node, "AXHidden"):
                continue
            for label in (attr(node, "AXTitle"), attr(node, "AXDescription")):
                if isinstance(label, str) and label.startswith(prefix):
                    names.append(label[len(prefix):])
                    break
        return names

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
    def bounds(node):
        point_ok, point = AX.AXValueGetValue(attr(node, "AXPosition"), AX.kAXValueCGPointType, None)
        size_ok, size = AX.AXValueGetValue(attr(node, "AXSize"), AX.kAXValueCGSizeType, None)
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

    def drag(self, start, end, *, steps=8):
        self.require_own_point(start)
        self.require_own_point(end)
        def send(kind, pos):
            event = Q.CGEventCreateMouseEvent(None, kind, pos, Q.kCGMouseButtonLeft)
            Q.CGEventPost(Q.kCGHIDEventTap, event)
        began = frame_intervals.boundary()
        send(Q.kCGEventMouseMoved, start)
        send(Q.kCGEventLeftMouseDown, start)
        try:
            for i in range(1, steps + 1):
                time.sleep(.025)
                send(Q.kCGEventLeftMouseDragged, tuple(a + (b - a) * i / steps for a, b in zip(start, end)))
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
        for node, role in self.nodes(attr(self.app, "AXWindows") or []):
            if role not in labels or labels[role] not in (attr(node, "AXTitle"), attr(node, "AXDescription")):
                continue
            if attr(node, "AXHidden"):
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

    def center(self, node):
        x, y, width, height = self.bounds(node)
        return x + width / 2, y + height / 2

    def open_site_controls(self, until, proc):
        # Popup target destruction can precede the native window handing focus back.
        # Observe each move before sending the next, even if the cursor started on the field.
        last = dict(window=None, frontmost=None, position=None, hit=None, candidates={})
        path = []
        owner = entered = None
        address_sizes = last["addressSizes"] = []

        def focused():
            window = attr(self.app, "AXFocusedWindow")
            main = attr(self.app, "AXMainWindow")
            pid = AX.AXUIElementGetPid(window, None) if window else None
            last.update(window=window and hash(window), main=main and hash(main),
                        pid=pid, frontmost=attr(self.app, "AXFrontmost"))
            if (window and window == main and pid == (0, self.pid) and last["frontmost"]
                    and attr(window, "AXRole") == "AXWindow"):
                if not owner or window == owner:
                    return window
            if owner:
                raise RuntimeError("Lost main window focus during sidebar hover")

        def check_hit(position, window, address):
            last["hitWindow"] = None
            hit = self.require_own_point(position, last)
            # The content can be a native container. Inside the sidebar the hit
            # must be the address button itself or one of its descendants.
            seen = set()
            matched = address is None
            while hit and hit not in seen:
                seen.add(hit)
                role = attr(hit, "AXRole")
                if role == "AXWindow":
                    last["hitWindow"] = hash(hit)
                    return matched and hit == window
                if hit == address:
                    matched = True
                parent_window = attr(hit, "AXWindow")
                if parent_window:
                    last["hitWindow"] = hash(parent_window)
                    if parent_window != window:
                        return False
                    if matched:
                        return True
                hit = attr(hit, "AXParent")
            return False

        def advance():
            nonlocal owner, entered
            point = Q.CGEventGetLocation(Q.CGEventCreate(None))
            position = last["position"] = (point.x, point.y)
            window = focused()
            if not window:
                return
            sidebars = self.find("Sidebar")
            counts = last["candidates"] = {"Sidebar": len(sidebars)}
            if len(sidebars) != 1 or self.find("Sidebar", roots=[window]) != sidebars:
                return
            addresses = self.find("Address Bar", roots=sidebars, role="AXButton")
            counts["Address Bar"] = len(addresses)
            if len(addresses) != 1 or self.find("Address Bar", roots=[window], role="AXButton") != addresses:
                return
            address, = addresses
            if entered is not None and address != entered:
                raise RuntimeError("Address Bar changed during hover")
            sx, sy, sw, sh = last["sidebar"] = self.bounds(sidebars[0])
            x, y, w, h = last["address"] = self.bounds(address)
            edge = sx + sw
            wx, wy, ww, wh = last["bounds"] = self.bounds(window)
            # Cross from the content centre, away from the top bar. The
            # address shrinks from the right when its actions appear.
            content = ((edge + wx + ww) / 2, wy + wh / 2)
            # After entering, move within the same button even when it has
            # already narrowed. An enter event alone does not set pointed_in.
            target = (x + w / (4 if len(path) == 1 else 3), y + h / 2)

            def on_path(point, button):
                px, py = point
                if not (wx < px < wx + ww and wy < py < wy + wh):
                    return False
                if button is None:
                    return px > edge and check_hit(point, window, None)
                return (sx < px < edge and sy < py < sy + sh and x < px < x + w and y < py < y + h
                        and check_hit(point, window, button))

            if path:
                if any(abs(a - b) > 1 for a, b in zip(position, path[-1])):
                    return
                if not on_path(position, address if len(path) >= 2 else None):
                    return
            if len(address_sizes) == len(path):
                address_sizes.append((w, h))
            if len(path) < 3:
                dest = last["destination"] = target if path else content
                if len(path) == 2 and abs(dest[0] - position[0]) <= 1:
                    raise RuntimeError("No distinct movement inside Address Bar")
                if not on_path(dest, address if path else None) or focused() != window:
                    return
                owner = window
                if len(path) == 1:
                    entered = address
                path.append(dest)
                event = Q.CGEventCreateMouseEvent(None, Q.kCGEventMouseMoved, dest, Q.kCGMouseButtonLeft)
                Q.CGEventPost(Q.kCGHIDEventTap, event)
                return

            controls = self.find("Site Controls", roots=sidebars, role="AXButton")
            counts["Site Controls"] = [attr(node, "AXEnabled") for node in controls]
            if len(controls) == 1 and counts["Site Controls"][0] and focused() == owner:
                return controls[0]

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
            print("Site Controls hover", path, last, flush=True)
            raise

    def right_click(self, node):
        self.mouse(self.center(node), Q.kCGMouseButtonRight, Q.kCGEventRightMouseDown, Q.kCGEventRightMouseUp)

    def settings_panel(self, roles):
        window = attr(self.app, "AXFocusedWindow")
        if not window or not attr(self.app, "AXFrontmost"):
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
        for node, kind in self.nodes([panel]):
            if kind not in ("AXButton", "AXGroup", "AXTextField") or attr(node, "AXHidden"):
                continue
            role = "Edit" if kind == "AXTextField" else kind[2:]
            label = attr(node, "AXDescription")
            if roles.get(label) != role:
                label = attr(node, "AXTitle")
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
        if attr(self.app, "AXFocusedWindow") == window and attr(self.app, "AXFrontmost"):
            return window, items, focus, value

    def pointer_click(self, node):
        self.mouse(self.center(node), Q.kCGMouseButtonLeft, Q.kCGEventLeftMouseDown, Q.kCGEventLeftMouseUp)

    def tab(self):
        self.key(48)

    def enter(self, node, timeout=5.0):
        # A native click makes the field the AppKit first responder for Return. The click goes through the HID tap and
        # Return to the PID: no order between the two, so Return waits until the field says it holds the focus.
        if not attr(node, "AXFocused"):
            self.pointer_click(node)
            deadline = time.monotonic() + timeout
            while not attr(node, "AXFocused"):
                if time.monotonic() > deadline:
                    raise RuntimeError("Field never took focus before Return")
                time.sleep(.025)
        self.key(36)
