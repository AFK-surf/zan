"""Capture the shipped browser with this checkout's UI DLL on the CI desktop."""
from contextlib import closing
import ctypes
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

from PIL import Image, ImageChops, ImageDraw, ImageGrab
import websocket
import win32api
import win32con as K
import win32gui as G
import win32process


USER = ctypes.windll.user32
USER.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
OUTPUT = Path("ui/out/browser-pixels")
PAGE_WHITE = (255, 255, 255)
PAGE_DARK = (32, 38, 45)


def wait(description, observe, timeout=6):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = observe()
        if result:
            return result
        time.sleep(.08)
    raise RuntimeError(f"Timed out waiting for {description}")


def browser_adapter(profile):
    endpoint = profile / "DevToolsActivePort"
    wait("browser GPU diagnostics", endpoint.is_file)
    port, path = endpoint.read_text().splitlines()[:2]
    with closing(websocket.create_connection(f"ws://127.0.0.1:{port}{path}",
                                             timeout=6, suppress_origin=True)) as ws:
        ws.send(json.dumps({"id": 1, "method": "SystemInfo.getInfo"}))
        gpu = json.loads(ws.recv())["result"]["gpu"]
    return {"renderer": gpu["auxAttributes"]["glRenderer"], "devices": gpu["devices"]}


def keys(*codes):
    for code in codes:
        win32api.keybd_event(code, 0, 0, 0)
    for code in reversed(codes):
        win32api.keybd_event(code, 0, K.KEYEVENTF_KEYUP, 0)


def click(point):
    win32api.SetCursorPos(point)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTDOWN, 0, 0)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTUP, 0, 0)


def windows(pid, parent=None, classname=None):
    found = []

    def visit(hwnd, _):
        if (G.IsWindowVisible(hwnd) and win32process.GetWindowThreadProcessId(hwnd)[1] == pid
                and (classname is None or G.GetClassName(hwnd) == classname)):
            found.append(hwnd)

    if parent is None:
        G.EnumWindows(visit, None)
    else:
        G.EnumChildWindows(parent, visit, None)
    return found


def screen():
    return ImageGrab.grab().convert("RGB")


def focus_color(rgb):
    red, green, blue = rgb
    return blue > 190 and blue - red > 110 and green - red > 35


def focus_ring(image):
    # The keyboard focus color is the native blue accent. A closed ring has
    # an interior disconnected from the exterior.
    boundary = set()
    for y in range(image.height):
        for x in range(image.width):
            if focus_color(image.getpixel((x, y))):
                boundary.add((x, y))
    # Flood from the exterior. A closed ring leaves a row-sized enclosed
    # area; even a one-pixel break joins that area to the exterior.
    exterior = Image.new("L", (image.width + 2, image.height + 2))
    for x, y in boundary:
        exterior.putpixel((x+1, y+1), 255)
    ImageDraw.floodfill(exterior, (0, 0), 127)
    for y in range(1, image.height+1):
        if sum(exterior.getpixel((x, y)) == 0 for x in range(1, image.width+1)) > .65 * image.width:
            return True
    return False


def capture_settings(pid, popup, snap, data):
    # Find the live tab buttons via the same UI Automation tree exposed to
    # assistive technology. Click their actual screen bounds as a user would.
    import comtypes.client
    comtypes.client.GetModule("UIAutomationCore.dll")
    from comtypes.gen import UIAutomationClient as UIA

    automation = comtypes.client.CreateObject(UIA.CUIAutomation, interface=UIA.IUIAutomation)
    keys(K.VK_CONTROL, 0xBC)
    hwnd = wait("Settings", popup)
    child = wait("Settings UI child", lambda: windows(pid, hwnd, "mbui"))[0]
    root = automation.ElementFromHandle(child)
    bounds = G.GetWindowRect(child)
    previous = None
    for tab in ("General", "Shortcuts", "About"):
        by_name = automation.CreatePropertyCondition(UIA.UIA_NamePropertyId, tab)
        by_role = automation.CreatePropertyCondition(UIA.UIA_ControlTypePropertyId,
                                                      UIA.UIA_ButtonControlTypeId)
        condition = automation.CreateAndCondition(by_name, by_role)
        button = wait(tab + " button", lambda: root.FindFirst(UIA.TreeScope_Descendants, condition))
        rect = button.CurrentBoundingRectangle
        click(((rect.left + rect.right)//2, (rect.top + rect.bottom)//2))
        time.sleep(.4)
        im = snap("settings-" + tab.lower()).crop(bounds)
        # On a solid test page, locate the modal face by contrast against
        # its surrounding scrim. No fixed card size, radius or theme color.
        w, h = im.size
        gray = im.convert("L")
        surround = gray.getpixel((6, h//2))
        mask = gray.point(lambda level: 255 if abs(level-surround) > 40 else 0)
        # The window frame may cross the same column as the card. Only
        # measure the connected face surrounding the central page content.
        seed = next(((x, h//2) for x in range(w//3, 2*w//3)
                     if mask.getpixel((x, h//2))), None)
        if seed is None:
            raise RuntimeError("Missing Settings face on " + tab)
        ImageDraw.floodfill(mask, seed, 128)
        face = mask.point(lambda level: 255 if level == 128 else 0)
        l, t, right, bottom = face.getbbox()
        r, b = right - 1, bottom - 1
        corners = []
        for xx, dx in ((l, 1), (r, -1)):
            for yy, dy in ((t, 1), (b, -1)):
                # The same corner must show its exterior and its interior.
                depth = min(r-l, b-t)//8
                corners.append(not face.getpixel((xx-dx*2, yy-dy*2))
                               and any(face.getpixel((xx+dx*i, yy+dy*i))
                                       for i in range(1, depth)))
        nav_inside = (l <= rect.left-bounds[0] < rect.right-bounds[0] <= r+1 and
                      t <= rect.top-bounds[1] < rect.bottom-bounds[1] <= b+1)
        inside = l > 6 and t > 6 and r < w-7 and b < h-7
        content = im.crop(((l+r)//2, (3*t+b)//4, r-5, b-5))
        changed = (previous is None or previous.size != content.size or
                   sum(ImageChops.difference(previous, content).convert("L").histogram()[16:]) > 100)
        previous = content
        data.setdefault("settingsGeometry", {})[tab] = {
            "cardBounds": [l, t, r+1, b+1], "surfaceSize": [w, h],
            "visibleCorners": [bool(value) for value in corners],
            "navigationInside": nav_inside, "pageContentChanged": changed,
        }
        data["checks"]["settings" + tab] = "PASS" if inside and all(corners) and nav_inside and changed else "FAIL"


def run():
    started = time.monotonic()
    manifest = json.loads(Path("engine-manifest.json").read_text())
    exe, = (Path(".engine") / manifest["engineVersion"] / "win32-x64").rglob("chrome.exe")
    dll = Path("ui/out/zan_invar_shell.dll").resolve(strict=True)
    OUTPUT.mkdir(parents=True, exist_ok=True)
    data = {"platform": "Windows CI / WARP / 96 DPI", "engine": manifest["engineVersion"],
            "engineArchiveSha256": manifest["artifacts"]["win32-x64"]["sha256"],
            "dllSha256": hashlib.sha256(dll.read_bytes()).hexdigest(), "checks": {}}
    checks = data["checks"]
    with tempfile.TemporaryDirectory(dir=os.environ["RUNNER_TEMP"], ignore_cleanup_errors=True) as temp:
        profile = Path(temp, "profile")
        page = Path(temp, "colors.html")
        page.write_text('<title>Pixel smoke</title><body style="background:#20262d">'
                        '<script>onkeydown=e=>{if(e.key==="w"||e.key==="d")'
                        'document.body.style.background=e.key==="w"?"white":"#20262d"}</script>')
        proc = subprocess.Popen([str(exe.resolve()), "--no-first-run", "--no-default-browser-check",
                                 "--disable-background-networking", "--use-angle=d3d11-warp",
                                 "--ignore-gpu-blocklist", "--remote-debugging-port=0", "--lang=en-US", "--window-size=910,650",
                                 "--window-position=25,25", "--user-data-dir=" + str(profile),
                                 "--zan-invar-lib=" + str(dll), page.as_uri()])
        try:
            def browser_window():
                if proc.poll() is not None:
                    raise RuntimeError(f"Browser exited with {proc.returncode}")
                return windows(proc.pid, classname="Chrome_WidgetWin_1")

            top = wait("real browser", browser_window, 30)[0]
            G.SetWindowPos(top, K.HWND_TOP, 25, 25, 920, 650, K.SWP_SHOWWINDOW)
            dpi = USER.GetDpiForWindow(top)
            data["dpi"] = dpi
            data["browserAdapter"] = browser_adapter(profile)
            data["inputMethods"] = {
                "docked": "startup",
                "flyout": "Ctrl+Shift+S then mouse hover",
                "main-menu": "mouse click",
                "main-menu-keyboard": "Down, then Up to wrap",
                "toast": "Ctrl+Shift+C",
                "ctrl-t": "Ctrl+T",
                "settings": "Ctrl+, then mouse click on each UI Automation tab button",
            }
            if "Microsoft Basic Render Driver" not in data["browserAdapter"]["renderer"]:
                raise RuntimeError(f"Expected ANGLE WARP, got {data['browserAdapter']['renderer']}")
            if dpi != 96:
                raise RuntimeError(f"Expected 96 DPI, observed {dpi}")
            x, y = G.ClientToScreen(top, (0, 0))
            _, _, client_w, client_h = G.GetClientRect(top)
            viewport = (x, y, x + client_w, y + client_h)
            page_point = (x + 650, y + 300)
            wait("dark test page", lambda: screen().getpixel(page_point) == PAGE_DARK, 25)
            wait("docked sidebar", lambda: windows(proc.pid, top, "mbui"))
            process = win32api.OpenProcess(K.PROCESS_QUERY_INFORMATION | K.PROCESS_VM_READ, False, proc.pid)
            try:
                loaded = [Path(win32process.GetModuleFileNameEx(process, m))
                          for m in win32process.EnumProcessModules(process)]
                if dll not in loaded:
                    raise RuntimeError("Browser did not load this job's UI DLL")
            finally:
                process.Close()

            def snap(name):
                im = screen()
                im.crop(viewport).save(OUTPUT / (name + ".png"))
                return im

            def show_flyout():
                win32api.SetCursorPos((x + 2, y + 175))
                def at_rest():
                    for hwnd in windows(proc.pid, top, "mbui"):
                        l, t, r, b = G.GetWindowRect(hwnd)
                        if l >= x + 6 and t > y and r - l >= 190 and b - t > 300:
                            return hwnd
                child = wait("settled hover sidebar", at_rest)
                rect = G.GetWindowRect(child)
                win32api.SetCursorPos((rect[0] + 32, rect[1] + 120))
                time.sleep(.4)
                return rect

            snap("docked")
            click(page_point)
            keys(K.VK_CONTROL, K.VK_SHIFT, ord("S"))
            time.sleep(.6)
            samples = []
            for name, key, color in (("white", "W", PAGE_WHITE), ("dark", "D", PAGE_DARK)):
                click(page_point)
                keys(ord(key))
                wait(name + " page", lambda: screen().getpixel(page_point) == color)
                rect = show_flyout()
                l, t, r, b = rect
                samples.append(snap("flyout-" + name).crop((r - 12, t, r, t + 12)))
                if name == "white":
                    win32api.SetCursorPos(page_point)
                    time.sleep(.55)
            # A partial pixel changes less than the page (223 red-channel
            # levels) and more than the opaque card (zero). The shadow alone
            # transmits over 80% in this corner on the pinned M160 engine.
            white, dark = samples
            positions = [(u, v) for v in range(12) for u in range(12)]
            deltas = [white.getpixel(p)[0] - dark.getpixel(p)[0] for p in positions]
            aa = sum(22 < delta < 156 for delta in deltas)
            exposed = sum(white.getpixel(p) == PAGE_WHITE and dark.getpixel(p) == PAGE_DARK
                          for p in positions)
            data["intermediateCornerPixelsOf144"] = aa
            data["unshadowedPagePixelsOf144"] = exposed
            if max(deltas) < 175 or min(deltas) < -3 or min(deltas) > 3:
                raise RuntimeError("Missing independent page and opaque card pixels in corner")
            # The first engine containing #211 must have zero exposed page pixels.
            # Pin the old exception to its verified bytes, never to a moving release.
            old_engine = data["engineArchiveSha256"] == (
                "74974b975c7979158c860da6863d036aea04d2fa1b50086e14a515860c315118")
            checks["flyoutShadow"] = ("PASS" if exposed == 0 else
                                      "XFAIL" if old_engine and exposed <= 19 else "FAIL")
            # The opaque HRGN also remains the intended fallback after #211.
            # Remove the software-corner expectation when #212 ships the alpha path.
            checks["flyoutAntialias"] = "PASS" if aa >= 3 else "XFAIL" if aa == 0 else "FAIL"
            if checks["flyoutAntialias"] == "XFAIL":
                print("::warning::Known binary flyout clip on the opaque host (#212).")

            click((l + 23, t + 20))
            time.sleep(.35)
            menu = snap("main-menu")
            # Sample the popup ground just above its first row.
            face = menu.getpixel((l + 32, t + 42))
            checks["menuPanel"] = "PASS" if min(face) > 210 and max(face)-min(face) < 5 else "FAIL"
            keys(K.VK_DOWN)
            time.sleep(.2)
            focused = snap("main-menu-keyboard")
            checks["menuFocusRing"] = "PASS" if focus_ring(focused.crop((l+8,t+38,r-8,t+116))) else "FAIL"
            # Up from the first row wraps to the last row. Measure the
            # uninterrupted panel ground between each row's ring and its rim.
            keys(K.VK_UP)
            time.sleep(.2)
            last = snap("main-menu-keyboard-last")
            mid = (l + r) // 2
            def active_stroke(image):
                return [yy for yy in range(t, b)
                        if focus_color(image.getpixel((mid, yy)))
                        and image.getpixel((mid, yy)) != menu.getpixel((mid, yy))]

            first_row, last_row = active_stroke(focused), active_stroke(last)
            menu_padding = []
            if first_row and last_row and min(last_row) > max(first_row):
                for yy, step in ((min(first_row)-1, -1), (max(last_row)+1, 1)):
                    count = 0
                    while t <= yy < b and menu.getpixel((mid, yy)) == face:
                        count += 1
                        yy += step
                    menu_padding.append(count)
            data["menuVerticalPaddingPx"] = menu_padding
            checks["menuVerticalPadding"] = ("PASS" if menu_padding and min(menu_padding) > 0
                                             and abs(menu_padding[0]-menu_padding[1]) <= 1 else "FAIL")
            keys(K.VK_ESCAPE)
            win32api.SetCursorPos(page_point)
            time.sleep(.6)
            click(page_point)

            def popup():
                return next((h for h in windows(proc.pid, classname="Chrome_WidgetWin_1")
                             if h != top and windows(proc.pid, h, "mbui")), None)

            bare_page = screen()
            keys(K.VK_CONTROL, K.VK_SHIFT, ord("C"))
            toast = wait("copy URL toast", popup)
            time.sleep(.16)
            a, c, d, f = G.GetWindowRect(toast)
            im = snap("toast")
            toast_y = c + (f-c)*3//5
            # The native window includes transparent shadow padding. Subtract
            # the underlying frame: its light right border is visible through it.
            bright = [xx for xx in range(a, d)
                      if bare_page.getpixel((xx, toast_y)) == PAGE_DARK
                      and min(im.getpixel((xx, toast_y))) > 190]
            padding = [min(bright)-a, d-1-max(bright)] if bright else []
            data["toastPaddingPx"] = padding
            checks["toastHorizontalPadding"] = ("PASS" if padding and min(padding) > 5
                                                and abs(padding[0]-padding[1]) <= 1 else "FAIL")
            wait("toast dismissal", lambda: not popup(), 8)
            keys(K.VK_CONTROL, ord("T"))
            overlay = wait("Ctrl+T panel", popup)
            a,c,d,f = G.GetWindowRect(overlay)
            time.sleep(.35)
            im = snap("ctrl-t")
            checks["commandPanel"] = ("PASS" if min(im.getpixel(((a+d)//2,(c+f)//2))) > 180
                and im.getpixel((a+20,(c+f)//2)) == PAGE_DARK else "FAIL")
            keys(K.VK_ESCAPE)
            wait("command panel dismissal", lambda: not popup())
            capture_settings(proc.pid, popup, snap, data)
        finally:
            data["seconds"] = round(time.monotonic()-started, 2)
            (OUTPUT / "checks.json").write_text(json.dumps(data, indent=2))
            print(json.dumps(data))
            if proc.poll() is None:
                for hwnd in windows(proc.pid, classname="Chrome_WidgetWin_1"):
                    G.PostMessage(hwnd, K.WM_CLOSE, 0, 0)
                try:
                    proc.wait(timeout=4)
                except subprocess.TimeoutExpired:
                    proc.terminate()
                    proc.wait(timeout=4)
    if "FAIL" in checks.values():
        raise SystemExit("Pixel assertions failed: " + str(checks))


if __name__ == "__main__":
    run()
