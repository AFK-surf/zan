"""Windows input via the native mbui window's UIA controls, as in the pixel smoke."""
from ctypes import c_void_p, windll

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

    def find(self, label):
        return [el for root in self.roots() for el in root.descendants(title=label)
                if el.is_visible() and el.rectangle().width() > 0 and el.rectangle().height() > 0]

    def click(self, el):
        rect = el.rectangle()
        hit = win32gui.WindowFromPoint((rect.mid_point().x, rect.mid_point().y))
        if win32process.GetWindowThreadProcessId(hit)[1] != self.pid:
            raise RuntimeError("Control is obscured by another process")
        el.click_input()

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

    def reveal_sidebar(self):
        self.require_focus()
        hwnd = win32gui.GetForegroundWindow()
        left, top, right, bottom = win32gui.GetWindowRect(hwnd)
        mid_y = (top + bottom) // 2
        mouse.move(coords=((left + right) // 2, mid_y))
        mouse.move(coords=(left + 1, mid_y))

    def fullscreen(self):
        self.shortcut("{F11}")

    def require_focus(self):
        if win32process.GetWindowThreadProcessId(win32gui.GetForegroundWindow())[1] != self.pid:
            raise RuntimeError("Zan must own keyboard focus")

    def shortcut(self, combo):
        self.require_focus()
        keyboard.send_keys(combo, vk_packet=False)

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
