from pathlib import Path
from ctypes import wintypes as W
import ctypes as C
import json
import os
import struct
import subprocess
import time

from PIL import ImageGrab
import win32api
import win32con as K
import win32gui as G
import win32process

user = C.windll.user32
gdi = C.windll.gdi32
user.SetProcessDpiAwarenessContext(C.c_void_p(-4))
gdi.CreateRectRgn.restype = W.HANDLE
user.SetWindowRgn.argtypes = [W.HWND, W.HANDLE, W.BOOL]
user.GetWindowRgn.argtypes = [W.HWND, W.HANDLE]
gdi.GetRegionData.argtypes = [W.HANDLE, W.DWORD, C.c_void_p]
gdi.DeleteObject.argtypes = [W.HANDLE]
out = Path("evidence")
out.mkdir(exist_ok=True)
exe, = Path("portable").rglob("chrome.exe")
page = Path("probe.html").resolve()
page.write_text("""<title>Zan pixel probe</title><body style="background:#239b81">
<script>onkeydown = e => {if (e.key === "w" || e.key === "d" || e.key === "r")
document.body.style.background = e.key === "w" ? "#ffffff" : e.key === "r" ? "#d31835" : "#20262d";};</script>""")

# Match the production region at 150% independently of the runner's desktop DPI.
gdi.CreateRoundRectRgn.restype = W.HANDLE
gdi.PtInRegion.argtypes = [W.HANDLE, C.c_int, C.c_int]
ref = gdi.CreateRoundRectRgn(0, 0, 349, 400, 36, 36)
try:
    spans = []
    for y in range(19):
        row = [x for x in range(348) if gdi.PtInRegion(ref, x, y)]
        spans.append([min(row), max(row) + 1])
    (out / "gdi-348px-at-144dpi.json").write_text(json.dumps(spans))
finally:
    gdi.DeleteObject(ref)

# Test Invar's documented hardware choices and WARP with the same BGRA flags and feature levels.
levels = (W.DWORD * 3)(0xb000, 0xa100, 0xa000)
device_probe = {}
for label, driver, flags in [("hardware_video", 1, 0x820), ("hardware", 1, 0x20), ("warp", 5, 0x20)]:
    device, context, level = C.c_void_p(), C.c_void_p(), W.DWORD()
    hr = C.windll.d3d11.D3D11CreateDevice(None, driver, None, flags, levels, 3, 7,
                                          C.byref(device), C.byref(level), C.byref(context))
    device_probe[label] = {"hr": f"{hr & 0xffffffff:08x}", "level": hex(level.value)}
    if device.value:
        # IDXGIDevice::GetAdapter -> IDXGIAdapter::GetDesc. Use the adapter
        # the device actually selected, including the default HARDWARE path
        # when the host implements that path in software.
        from uuid import UUID
        convention = C.WINFUNCTYPE
        def method(obj, slot, *types):
            vt = C.cast(obj, C.POINTER(C.POINTER(C.c_void_p))).contents
            return convention(C.c_long, C.c_void_p, *types)(vt[slot])
        class Desc(C.Structure):
            _fields_ = [('name', C.c_wchar * 128), ('ids', W.DWORD * 4),
                        ('memory', C.c_size_t * 3), ('luid', W.DWORD * 2)]
        iid = C.create_string_buffer(UUID("54ec77fa-1377-44e6-8c32-88fd5f44c84c").bytes_le)
        dxgi, adapter, desc = C.c_void_p(), C.c_void_p(), Desc()
        if method(device, 0, C.c_void_p, C.POINTER(C.c_void_p))(device, iid, C.byref(dxgi)) == 0:
            if method(dxgi, 7, C.POINTER(C.c_void_p))(dxgi, C.byref(adapter)) == 0:
                if method(adapter, 8, C.c_void_p)(adapter, C.byref(desc)) == 0:
                    device_probe[label].update(adapter=desc.name, vendor=hex(desc.ids[0]), device=hex(desc.ids[1]))
                method(adapter, 2)(adapter)
            method(dxgi, 2)(dxgi)
    for ptr in [context, device]:
        if ptr.value:
            vtable = C.cast(ptr, C.POINTER(C.POINTER(C.c_void_p))).contents
            C.WINFUNCTYPE(W.ULONG, C.c_void_p)(vtable[2])(ptr)
(out / "d3d11-probe.json").write_text(json.dumps(device_probe))

def read_region(hwnd):
    rgn = gdi.CreateRectRgn(0, 0, 0, 0)
    try:
        kind = user.GetWindowRgn(hwnd, rgn)
        if kind == 0:
            return {"kind": kind}
        size = gdi.GetRegionData(rgn, 0, None)
        data = C.create_string_buffer(size)
        if not size or gdi.GetRegionData(rgn, size, data) != size:
            raise RuntimeError("Cannot read region rectangles")
        header, _, count, _ = struct.unpack_from("<4I", data)
        return {"kind": kind, "bounds": struct.unpack_from("<4i", data, 16),
                "rects": list(struct.iter_unpack("<4i", data.raw[header:header + 16*count]))}
    finally:
        gdi.DeleteObject(rgn)

def info(hwnd):
    frame = W.RECT()
    hr = C.windll.dwmapi.DwmGetWindowAttribute(W.HWND(hwnd), 9, C.byref(frame), C.sizeof(frame))
    return {"hwnd": hwnd, "parent": G.GetParent(hwnd), "class": G.GetClassName(hwnd),
            "visible": bool(G.IsWindowVisible(hwnd)), "bounds": G.GetWindowRect(hwnd),
            "dpi": user.GetDpiForWindow(hwnd), "region": read_region(hwnd),
            "dwm_frame": [frame.left, frame.top, frame.right, frame.bottom] if hr == 0 else None}

def owned_windows(pid):
    tops = []
    G.EnumWindows(lambda h, _: tops.append(h) if win32process.GetWindowThreadProcessId(h)[1] == pid else None, None)
    return tops

def descendants(hwnd):
    children = []
    G.EnumChildWindows(hwnd, lambda h, _: children.append(h), None)
    return children

def save(label, pid):
    windows = []
    for top in owned_windows(pid):
        if G.IsWindowVisible(top):
            for h in [top, *descendants(top)]:
                windows.append(info(h))
    shot = ImageGrab.grab().convert("RGB")
    shot.save(out / (label + ".png"))
    (out / (label + ".json")).write_text(json.dumps(
        {"windows": windows, "desktop": shot.size, "foreground": G.GetForegroundWindow(),
         "cursor": win32api.GetCursorPos()}, indent=2))
    return shot

def keys(*codes):
    for code in codes:
        win32api.keybd_event(code, 0, 0, 0)
    for code in reversed(codes):
        win32api.keybd_event(code, 0, K.KEYEVENTF_KEYUP, 0)

def click(point):
    win32api.SetCursorPos(point)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTDOWN, 0, 0)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTUP, 0, 0)

def shaped_sidebar(hwnd):
    for h in descendants(hwnd):
        if G.IsWindowVisible(h) and G.GetClassName(h).lower().startswith("mbui") and read_region(h)["kind"] == 3:
            return h
    return None

def capture(scale):
    prefix = "scale-" + scale + "-"
    browser = subprocess.Popen([str(exe.resolve()), "--no-first-run", "--no-default-browser-check",
        "--disable-background-networking", "--window-position=28,28", "--window-size=880,620",

        "--user-data-dir=" + str(Path(os.environ["RUNNER_TEMP"], prefix + "profile")), page.as_uri()])
    try:
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            tops = [h for h in owned_windows(browser.pid) if G.IsWindowVisible(h) and G.GetClassName(h) == "Chrome_WidgetWin_1"]
            desktop = ImageGrab.grab().convert("RGB")
            if tops and desktop.getpixel((680, 330)) == (35, 155, 129):
                break
            if browser.poll() is not None:
                raise RuntimeError(f"Browser exited with {browser.returncode}")
            time.sleep(.35)
        else:
            raise RuntimeError("No desktop probe pixels")
        top = tops[0]
        G.SetWindowPos(top, 0, 35, 35, 930, 660, K.SWP_NOZORDER)
        time.sleep(.55)
        page_point = (690, 330)
        click(page_point)
        time.sleep(.25)
        save(prefix + "docked", browser.pid)
        keys(K.VK_CONTROL, K.VK_SHIFT, ord("S"))
        time.sleep(.85)
        left, upper = G.ClientToScreen(top, (0, 0))
        for background, key, rgb in [("white", "W", (255,255,255)), ("dark", "D", (32,38,45)), ("red", "R", (211,24,53))]:
            click(page_point)
            keys(ord(key))
            time.sleep(.85)
            shot = save(prefix + background + "-closed", browser.pid)
            if shot.getpixel(page_point) != rgb or shaped_sidebar(top):
                raise RuntimeError("Unexpected closed state or page color")
            edge_y = upper + 185
            for x in [left + dx for dx in (6, 3, 8, 10, 2, 12, 1)]:
                win32api.SetCursorPos((x, edge_y))
                time.sleep(.38)
                child = shaped_sidebar(top)
                if child:
                    break
            if not child:
                raise RuntimeError(f"No shaped flyout at client edge {left}")
            # The cursor stays on the shown card after the hover animation.
            cr = G.GetWindowRect(child)
            win32api.SetCursorPos((cr[0]+32, cr[1]+120))
            time.sleep(.5)
            save(prefix + background + "-open", browser.pid)
            if shaped_sidebar(top) != child:
                raise RuntimeError("Flyout did not remain open")
            if background == "red":
                # Shift only the child relative to the native shadow and webpage.
                page_windows = [G.GetWindowRect(h) for h in descendants(top)
                                if G.GetClassName(h) == "Chrome_RenderWidgetHostHWND" and G.IsWindowVisible(h)]
                pages = [rect for rect in page_windows if rect[0] <= cr[0] and rect[3] >= cr[3] and rect[2] > cr[2]]
                if pages:
                    page_bounds = min(pages, key=lambda rect: abs(cr[0]-rect[0])+abs(rect[3]-cr[3]))
                    print("native child / page / dpi", cr, page_bounds, user.GetDpiForWindow(child), flush=True)
                    parent = G.GetParent(child)
                    px, py = G.ScreenToClient(parent, (cr[0], cr[1]))
                    dx, dy = page_bounds[0]-cr[0], page_bounds[3]-cr[3]
                    try:
                        G.SetWindowPos(child, 0, px+dx, py+dy, 0, 0,
                                       K.SWP_NOSIZE | K.SWP_NOZORDER | K.SWP_NOACTIVATE)
                        time.sleep(.15)
                        save(prefix + "red-align-child", browser.pid)
                    finally:
                        G.SetWindowPos(child, 0, px, py, 0, 0,
                                       K.SWP_NOSIZE | K.SWP_NOZORDER | K.SWP_NOACTIVATE)
            if scale == "1":
                # Temporary OS-only A/B: keep the application and its shadow
                # as shipped, give the child the 8 DIP settled shadow radius.
                # Save and restore the original region, including its hit shape.
                original = gdi.CreateRectRgn(0, 0, 0, 0)
                if user.GetWindowRgn(child, original) != 3:
                    gdi.DeleteObject(original)
                    raise RuntimeError("Original rounded region missing")
                width, height = cr[2]-cr[0], cr[3]-cr[1]
                smaller = gdi.CreateRoundRectRgn(0, 0, width+1, height+1, 16, 16)
                if not user.SetWindowRgn(child, smaller, True):
                    gdi.DeleteObject(original)
                    gdi.DeleteObject(smaller)
                    raise RuntimeError("Cannot install diagnostic region")
                try:
                    C.windll.dwmapi.DwmFlush()
                    time.sleep(.15)
                    save(prefix + background + "-matched-radius-8", browser.pid)
                finally:
                    if not user.SetWindowRgn(child, original, True):
                        gdi.DeleteObject(original)
                        raise RuntimeError("Cannot restore production region")
            # Diagnostic ablation only: expose the surfaces immediately behind the child.
            G.ShowWindow(child, K.SW_HIDE)
            C.windll.dwmapi.DwmFlush()
            save(prefix + background + "-hidden-child", browser.pid)
            G.ShowWindow(child, K.SW_SHOWNA)
            if background == "dark":
                click((cr[0]+23, cr[1]+20))
                time.sleep(.28)
                save(prefix + "menu", browser.pid)
                keys(K.VK_ESCAPE)
            win32api.SetCursorPos(page_point)
            time.sleep(.8)
        click(page_point)
        keys(K.VK_CONTROL, K.VK_SHIFT, ord("C"))
        time.sleep(.32)
        save(prefix + "toast", browser.pid)
        time.sleep(2.5)
        keys(K.VK_CONTROL, ord("T"))
        time.sleep(.48)
        save(prefix + "ctrl-t", browser.pid)
        # Dye only the top-level non-client border for a causal pixel control.
        # This runs after the ordinary captures. Give the request to the browser
        # frame (not the child). The short-lived process owns this temporary state.
        keys(K.VK_ESCAPE)
        click(page_point)
        time.sleep(.6)
        save(prefix + "outer-before-color", browser.pid)
        tint = W.DWORD(0x00d000e0)
        hr = C.windll.dwmapi.DwmSetWindowAttribute(W.HWND(top), 34, C.byref(tint), C.sizeof(tint))
        (out / (prefix + "outer-color-result.json")).write_text(json.dumps({"hr": hr}))
        C.windll.dwmapi.DwmFlush()
        time.sleep(.3)
        save(prefix + "outer-after-color", browser.pid)
    except Exception:
        save(prefix + "failure", browser.pid)
        raise
    finally:
        if browser.poll() is None:
            browser.terminate()
            browser.wait(timeout=5)

errors = []
for scale in ("system",):
    try:
        capture(scale)
    except Exception as ex:
        print(f"Scale {scale}: {ex}", flush=True)
        errors.append(str(ex))
if errors:
    raise RuntimeError(errors)
