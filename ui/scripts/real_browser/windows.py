"""Windows input via the native mbui window's UIA controls, as in the pixel smoke."""
from ctypes import c_void_p, windll
from _ctypes import COMError
import time

windll.user32.SetProcessDpiAwarenessContext(c_void_p(-4))

from pywinauto import Desktop, keyboard, mouse
import win32gui
import win32process


class DesktopInput:
    def __init__(self, pid):
        self.pid = pid
        self.desktop = Desktop(backend="uia")

    def roots(self):
        handles = []

        def collect(hwnd, _):
            if (win32gui.IsWindowVisible(hwnd)
                    and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid):
                if win32gui.GetClassName(hwnd) == "mbui":
                    handles.append(hwnd)

        def top(hwnd, _):
            if (win32gui.IsWindowVisible(hwnd)
                    and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid):
                collect(hwnd, None)
                win32gui.EnumChildWindows(hwnd, collect, None)
        win32gui.EnumWindows(top, None)
        return [self.desktop.window(handle=h).wrapper_object() for h in handles]

    def foreground_roots(self, window):
        return [root for root in self.roots()
                if window and (window == root.handle or win32gui.IsChild(window, root.handle))]

    def sidebar_buttons(self, label):
        window = win32gui.GetForegroundWindow()
        groups = [el for root in self.foreground_roots(window)
                  for el in root.descendants(title="Sidebar", control_type="Group") if el.is_visible()]
        if len(groups) > 1:
            raise RuntimeError("Ambiguous sidebar in foreground window")
        buttons = self.find(label, within=groups[0], buttons_only=True) if groups else []
        return buttons if win32gui.GetForegroundWindow() == window else []

    def focused_address(self):
        window = win32gui.GetForegroundWindow()
        try:
            fields = [el for root in self.foreground_roots(window)
                      for el in root.descendants(title="Address Bar", control_type="Edit")
                      if el.is_visible() and el.rectangle().width() > 0 and el.rectangle().height() > 0]
            if len(fields) > 1:
                raise RuntimeError("Ambiguous address field in foreground window")
            if fields and fields[0].element_info.element.CurrentHasKeyboardFocus:
                value = self.field_value(fields[0])
                if win32gui.GetForegroundWindow() == window and fields[0].element_info.element.CurrentHasKeyboardFocus:
                    return window, value
        except COMError as error:
            if error.hresult != -2147220991:
                raise

    def settings_panel(self, roles):
        window = win32gui.GetForegroundWindow()
        try:
            panels = [el for root in self.foreground_roots(window)
                      for el in root.descendants(title="Settings", control_type="Window") if el.is_visible()]
            if len(panels) != 1:
                return
            panel = panels[0]
            items = []
            focus = value = None
            for el in panel.descendants():
                role = el.element_info.control_type
                label = el.element_info.name
                if roles.get(label) != role or not el.is_visible():
                    continue
                rect = el.rectangle()
                if rect.width() <= 0 or rect.height() <= 0:
                    continue
                items.append((label, el))
                if role == "Edit":
                    focus = el.element_info.element.CurrentHasKeyboardFocus
                    value = self.field_value(el)
            if win32gui.GetForegroundWindow() == window:
                return window, items, focus, value
        except COMError as error:
            if error.hresult != -2147220991:
                raise

    def find(self, label, *, within=None, buttons_only=False):
        # Closing a native menu can invalidate its UIA provider between the
        # enumeration and bounds query. Require a fresh complete enumeration.
        for attempt in range(3):
            try:
                roots = self.roots() if within is None else [within]
                return [el for root in roots for el in root.descendants(title=label)
                        if (not buttons_only or el.element_info.control_type == "Button")
                        and el.is_visible() and el.rectangle().width() > 0 and el.rectangle().height() > 0]
            except COMError as error:
                if error.hresult != -2147220991 or attempt == 2:
                    raise
                time.sleep(.05)

    def require_own_point(self, point):
        if win32process.GetWindowThreadProcessId(win32gui.WindowFromPoint(point))[1] != self.pid:
            raise RuntimeError("Control is obscured by another process")

    def center(self, el):
        point = el.rectangle().mid_point()
        self.require_own_point((point.x, point.y))
        return point.x, point.y

    def hover(self, el):
        mouse.move(coords=self.center(el))

    def click(self, el, button="left"):
        self.center(el)
        el.click_input(button=button)

    pointer_click = click

    @staticmethod
    def row_point(el, height_fraction=.5):
        rect = el.rectangle()
        return int(rect.left + rect.width() * .4), int(rect.top + rect.height() * height_fraction)

    def drag(self, start, end):
        self.require_own_point(start)
        self.require_own_point(end)
        mouse.press(coords=start)
        try:
            for i in range(1, 9):
                time.sleep(.025)
                mouse.move(coords=tuple(round(a + (b - a) * i / 8) for a, b in zip(start, end)))
        finally:
            mouse.release(coords=end)

    def context_menu(self, el):
        self.click(el, button="right")

    right_click = context_menu

    def native_address_visible(self):
        windows = self.desktop.windows(process=self.pid, class_name="Chrome_WidgetWin_1",
                                       visible_only=True)
        for window in windows:
            for field in window.descendants(title="Address and search bar", control_type="Edit"):
                bounds = field.rectangle()
                if bounds.width() <= 0 or bounds.height() <= 0:
                    continue
                center = bounds.mid_point()
                hit = self.desktop.from_point(center.x, center.y)
                while hit is not None and hit.process_id() == self.pid:
                    if hit == field:
                        return True
                    hit = hit.parent()
        return False

    def fullscreen_focus(self):
        hwnd = win32gui.GetForegroundWindow()
        return bool(hwnd and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid
                    and win32gui.GetClassName(hwnd) == "Chrome_WidgetWin_1")

    def fullscreen_settings(self, browser, until):
        until("foreground fullscreen browser window", self.fullscreen_focus, browser.proc)
        hwnd = win32gui.GetForegroundWindow()
        _, _, width, height = win32gui.GetClientRect(hwnd)
        for x in (width // 2, 1):
            point = win32gui.ClientToScreen(hwnd, (x, height // 2))
            self.require_focus()
            if win32process.GetWindowThreadProcessId(win32gui.WindowFromPoint(point))[1] != self.pid:
                raise RuntimeError("Fullscreen sidebar trigger is obscured")
            mouse.move(coords=point)
        browser.click("Zan Menu")
        browser.click("Settings")

    def fullscreen(self):
        self.shortcut("{F11}")

    def require_focus(self):
        if win32process.GetWindowThreadProcessId(win32gui.GetForegroundWindow())[1] != self.pid:
            raise RuntimeError("Zan must own keyboard focus")

    def shortcut(self, combo):
        self.require_focus()
        keyboard.send_keys(combo, vk_packet=False)

    def window_titles(self):
        titles = []

        def collect(hwnd, _):
            if win32gui.IsWindowVisible(hwnd) and win32process.GetWindowThreadProcessId(hwnd)[1] == self.pid:
                titles.append(win32gui.GetWindowText(hwnd))

        win32gui.EnumWindows(collect, None)
        return titles

    def tab_buttons(self):
        return [(el.window_text(), el) for group in self.find("Tabs")
                for el in group.descendants(control_type="Button")
                if el.is_visible() and el.rectangle().width() > 0 and el.rectangle().height() > 0]

    def quit_browser(self):
        self.shortcut("%{F4}")

    def text(self, value):
        self.shortcut("^a")
        self.require_focus()
        # Text input must preserve case. The virtual-key path maps a and A to
        # the same VK without pressing Shift. Keep shortcuts on virtual keys.
        keyboard.send_keys(value, vk_packet=True, with_spaces=True)

    @staticmethod
    def field_value(el):
        return el.iface_value.CurrentValue

    def labels(self):
        return [el.window_text() for root in self.roots() for el in root.descendants()
                if el.is_visible() and el.window_text()]

    def fill(self, el, value):
        self.click(el)
        self.text(value)

    def tab(self):
        self.shortcut("{TAB}")

    def enter(self, control, timeout=5.0):
        # Enter goes to whatever holds the keyboard focus: the field first, or Enter is lost or sent elsewhere.
        if not control.element_info.element.CurrentHasKeyboardFocus:
            self.click(control)
            deadline = time.monotonic() + timeout
            while not control.element_info.element.CurrentHasKeyboardFocus:
                if time.monotonic() > deadline:
                    raise RuntimeError("Field never took keyboard focus before Enter")
                time.sleep(.025)
        self.shortcut("{ENTER}")


if __name__ == "__main__":
    import json
    import sys

    desktop = DesktopInput(int(sys.argv[1]))
    tab_title = sys.argv[2]
    # Scope navigation to the native surface that owns the expected tab. Its
    # window caption can lag the row and a renderer document may repeat it.
    roots = [root for root in desktop.roots()
             if not tab_title or root.descendants(title=tab_title)]
    if tab_title and len(roots) > 1:
        sys.exit(6)
    if len(sys.argv) == 4:
        button, = [el for root in roots for el in root.descendants(title=sys.argv[3], control_type="Button")
                   if el.is_visible()]
        desktop.click(button)
    else:
        print(json.dumps([el.window_text() for root in roots for el in root.descendants()
                          if el.is_visible() and el.window_text()]))
