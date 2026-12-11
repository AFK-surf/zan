"""Drive the OS cursor on the published build and capture its desktop."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time

from profiles import launch, until

WIN = sys.platform == "win32"
OUT = Path("pointer-evidence")
if WIN:
    from windows import DesktopInput  # Initializes physical-pixel DPI awareness.
    from PIL import ImageGrab
    from pywinauto import mouse
    import win32api
    import win32gui
else:
    import Quartz as Q
    import ApplicationServices as AX
    from mac import attr

def cursor():
    if WIN:
        return tuple(win32gui.GetCursorPos())
    point = Q.CGEventGetLocation(Q.CGEventCreate(None))
    return round(point.x), round(point.y)

def move(x, y):
    point = (int(x), int(y))
    if WIN:
        mouse.move(coords=point)
    else:
        Q.CGEventPost(Q.kCGHIDEventTap, Q.CGEventCreateMouseEvent(None, Q.kCGEventMouseMoved, point, 0))
    time.sleep(.055)
    return cursor()

def shot(name):
    dest = OUT / (name + ".png")
    if WIN:
        ImageGrab.grab().save(dest)
    else:
        subprocess.run(["screencapture", "-x", "-C", str(dest)], check=True)
    print("SCREEN", name, "cursor", cursor(), flush=True)

def bounds(browser):
    if WIN:
        roots = browser.desktop.desktop.windows(process=browser.proc.pid, class_name="Chrome_WidgetWin_1")
        rect = max((w.rectangle() for w in roots), key=lambda r:r.width()*r.height())
        return rect.left, rect.top, rect.width(), rect.height()
    opts = Q.kCGWindowListOptionOnScreenOnly | Q.kCGWindowListExcludeDesktopElements
    wins = [w["kCGWindowBounds"] for w in Q.CGWindowListCopyWindowInfo(opts, 0)
            if w.get("kCGWindowOwnerPID") == browser.proc.pid and w.get("kCGWindowLayer") == 0]
    r = max(wins, key=lambda v:v["Width"]*v["Height"])
    return tuple(int(r[k]) for k in ("X","Y","Width","Height"))

def visible_menu(browser):
    return bool(browser.desktop.find("Zan Menu"))

def sweep(browser, name):
    left, top, width, height = bounds(browser)
    cx, y = left + width//2, top + height//2
    move(cx, y)
    time.sleep(.85)
    shot(name + "-before")
    print("BEFORE", name, "window", (left,top,width,height), "menu", visible_menu(browser))
    # Cross the leading strip in physical steps, then dwell at 3, 1 and 0 pixels.
    for offset in (96, 48, 24, 12, 8, 5, 3, 1, 0):
        actual = move(left + offset, y)
        if offset <= 3:
            time.sleep(.55)
        print("POINTER", name, "requested", left+offset, y, "actual", actual, "menu", visible_menu(browser))
    time.sleep(1.2)
    shot(name + "-edge")
    seen = browser.desktop.find("Zan Menu")
    if seen:
        browser.desktop.click(seen[0])
        time.sleep(.45)
        shot(name + "-menu")
        opened = bool(browser.desktop.find("Settings"))
        print("MENU", name, "settings item", opened)
        if opened:
            if WIN:
                browser.desktop.shortcut("{ESC}")
            else:
                browser.desktop.key(53)
        return opened
    print("MENU", name, "no accessible button")
    return False

def run(browser):
    browser.settings()
    browser.fill("Filter Settings", "Toolbar")
    if browser.desktop.find("Expand Sidebar on Hover: Off"):
        browser.click("Expand Sidebar on Hover: Off")
    browser.control("Expand Sidebar on Hover: On")
    # Match the failing case: toolbar shown, hover explicitly enabled.
    if browser.desktop.find("Top Address Toolbar: Hidden"):
        browser.click("Top Address Toolbar: Hidden")
    browser.control("Top Address Toolbar: Shown")
    browser.click("Close Settings")
    page, = [t for t in browser.cdp("Target.getTargets")["targetInfos"] if t["type"]=="page"]
    def win():
        return browser.cdp("Browser.getWindowForTarget", targetId=page["targetId"])
    original = win()
    shot("windowed-pinned")
    browser.click("Toggle Sidebar")
    normal = sweep(browser, "windowed-collapsed")
    if not normal:
        raise RuntimeError("Ordinary collapsed window failed the menu-click control")
    # Keep the same collapsed state on both sides of the fullscreen transition.
    left, top, width, height = bounds(browser)
    move(left + width//2, top + height//2)
    until("sidebar retracted before fullscreen", lambda: not visible_menu(browser), browser.proc)
    shot("retracted-before-fullscreen")
    if WIN:
        browser.desktop.fullscreen()
    else:
        # Set only the window fixture through CDP. The hover input below moves the HID cursor.
        browser.cdp("Browser.setWindowBounds", windowId=original["windowId"], bounds={"windowState":"fullscreen"})
    until("fullscreen window", lambda:win()["bounds"]["windowState"]=="fullscreen",browser.proc)
    time.sleep(1)
    print("FULLSCREEN",win(),bounds(browser))
    full = sweep(browser, "fullscreen")
    print("RESULT",json.dumps(dict(windowed_menu_click=normal, fullscreen_menu_click=full)))
    browser.check("after system pointer comparison")

exe, = list(Path("package").rglob("chrome.exe" if WIN else "Zan.app/Contents/MacOS/Chromium"))
with tempfile.TemporaryDirectory(prefix="zan-pointer-") as d:
    try:
        with launch(exe.resolve(), Path(d), None, title="Zan pointer test",
                    body="<main style='margin:25vh auto;text-align:center;font:24px sans-serif'>Zan fullscreen pointer test</main>") as browser:
            try:
                run(browser)
            finally:
                shot("final-desktop")
    except Exception:
        shot("diagnostic-failure")
        raise
