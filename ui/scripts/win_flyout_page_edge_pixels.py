"""Measure physical desktop pixels. Without --project, verify the actual engine's layout."""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import subprocess
import tempfile
import time

from PIL import ImageGrab
import win32api
import win32con as K
import win32gui as G
import win32process

parser = argparse.ArgumentParser()
parser.add_argument('engine', type=Path)
parser.add_argument('output', type=Path)
parser.add_argument('--project', type=Path, help='0.4.5 baseline + compiled candidate layout')
args = parser.parse_args()
args.output.mkdir(exist_ok=True, parents=True)
user = ctypes.windll.user32
user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
page = args.output.resolve() / 'page.html'
colors = {'W': (255, 255, 255), 'D': (32, 38, 45), 'R': (211, 24, 53)}
page.write_text('<body style="background:#239b81"><script>onkeydown=e=>{const c=' +
                json.dumps({k.lower(): 'rgb(%d,%d,%d)' % v for k, v in colors.items()}) +
                ';if(c[e.key]) document.body.style.background=c[e.key]}</script>')

def wait(find, timeout=8):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        value = find()
        if value:
            return value
        time.sleep(.06)
    raise AssertionError('Timed out waiting for ' + find.__name__)

def windows(parent=None):
    result = []
    if parent:
        G.EnumChildWindows(parent, lambda h, _: result.append(h), None)
    else:
        G.EnumWindows(lambda h, _: result.append(h), None)
    return [h for h in result if G.IsWindowVisible(h)]

def keys(*codes):
    for key in codes:
        win32api.keybd_event(key, 0, 0, 0)
    for key in reversed(codes):
        win32api.keybd_event(key, 0, K.KEYEVENTF_KEYUP, 0)

def click(point):
    win32api.SetCursorPos(point)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTDOWN, 0, 0)
    win32api.mouse_event(K.MOUSEEVENTF_LEFTUP, 0, 0)

def capture(top, probe, label, rgb):
    click(probe)
    keys(ord(label))
    wait(lambda: ImageGrab.grab().getpixel(probe)[:3] == rgb)
    left, top_y = G.ClientToScreen(top, (0, 0))
    def sidebar():
        return next((h for h in windows(top) if G.GetClassName(h).lower() == 'mbui'
                     and G.GetWindowRect(h)[2] - G.GetWindowRect(h)[0] > 100), None)
    for offset in (6, 3, 8, 2, 1):
        win32api.SetCursorPos((left + offset, top_y + 185))
        time.sleep(.35)
        if sidebar():
            break
    child = wait(sidebar)
    x, y, r, b = G.GetWindowRect(child)
    win32api.SetCursorPos((x + 36, y + 142))
    time.sleep(.4)
    x, y, r, b = G.GetWindowRect(child)
    pages = [G.GetWindowRect(h) for h in windows(top)
             if G.GetClassName(h) == 'Chrome_RenderWidgetHostHWND']
    rect, = [box for box in pages if box[0] <= probe[0] < box[2] and box[1] <= probe[1] < box[3]]
    dpi = user.GetDpiForWindow(child)
    if args.project:
        # This control also proves that a runner silently using another engine
        # or an already corrected baseline cannot falsely pass the pixel gate.
        assert dpi == 96 and (x - rect[0], rect[3] - b) == (2, 2), (dpi, rect, (x,y,r,b))
        before = ImageGrab.grab().convert('RGB')
        before.save(args.output / (label + '-baseline.png'))
        dx, dy, dw, dh = map(int, subprocess.check_output(
            [str(args.project.resolve()), *map(str, (x,y,r,b,*rect))], text=True).split())
        px, py = G.ScreenToClient(G.GetParent(child), (x, y))
        G.SetWindowPos(child, 0, px + dx, py + dy, r - x + dw, b - y + dh,
                       K.SWP_NOZORDER | K.SWP_NOACTIVATE)
        # The released engine does not regenerate its region after this
        # external placement. Extend its actual HRGN by the height delta.
        gdi = ctypes.windll.gdi32
        gdi.CreateRectRgn.restype = wintypes.HANDLE
        gdi.CombineRgn.argtypes = [wintypes.HANDLE] * 3 + [ctypes.c_int]
        gdi.OffsetRgn.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_int]
        gdi.DeleteObject.argtypes = [wintypes.HANDLE]
        user.GetWindowRgn.argtypes = [wintypes.HWND, wintypes.HANDLE]
        user.SetWindowRgn.argtypes = [wintypes.HWND, wintypes.HANDLE, wintypes.BOOL]
        region = gdi.CreateRectRgn(0, 0, 0, 0)
        shifted = gdi.CreateRectRgn(0, 0, 0, 0)
        try:
            assert user.GetWindowRgn(child, region) == 3
            assert gdi.CombineRgn(shifted, region, region, K.RGN_COPY)
            assert gdi.OffsetRgn(shifted, 0, dh)
            assert gdi.CombineRgn(region, region, shifted, K.RGN_OR)
            if not user.SetWindowRgn(child, region, True):
                raise OSError('SetWindowRgn failed')
            region = None  # SetWindowRgn transferred ownership.
        finally:
            gdi.DeleteObject(shifted)
            if region:
                gdi.DeleteObject(region)
        ctypes.windll.dwmapi.DwmFlush()
        time.sleep(.18)
    x, y, r, b = G.GetWindowRect(child)
    # Independently require native alignment and actual painted straight edges.
    # The Chromium page HWND is transparent and by itself proves only geometry.
    assert (x - rect[0], rect[3] - b) == (0, 0), (label, (x,y,r,b), rect)
    frame = ImageGrab.grab().convert('RGB')
    frame.save(args.output / (label + '-candidate.png'))
    left_band = [(x + n, b - 45 - m) for m in range(32) for n in range(2)]
    bottom_band = [(x + 45 + m, b - 1 - n) for m in range(32) for n in range(2)]
    sample = frame.getpixel((x + 5, b - 40))
    if args.project:
        # Independent interior control in the known released light theme.
        assert sample == (237, 234, 229), (label, sample)
    assert frame.getpixel(probe) == rgb and all(
        frame.getpixel(p) == sample for p in left_band + bottom_band), (label, sample)
    if args.project:
        assert all(before.getpixel(p) != sample for p in left_band + bottom_band), label
    win32api.SetCursorPos(probe)
    time.sleep(.8)
    return dict(background=label, dpi=dpi, page=rect, panel=[x,y,r,b], left_gap=0, bottom_gap=0,
                sample=sample, edge_pixels=len(left_band + bottom_band))

def check_corner_controls(results, output):
    # 96 DPI release projection. The 12-DIP curve has page-colored pixels
    # outside its arc and solid card pixels inside. Smoothing belongs to #212.
    from PIL import Image
    outside = []
    for row in results:
        x, _, _, bottom = row['panel']
        with Image.open(output / (row['background'] + '-candidate.png')) as image:
            frame = image.convert('RGB')
        for dx, dy in ((5, 5), (6, 6)):
            assert frame.getpixel((x + dx, bottom - 1 - dy)) == tuple(row['sample']), row
        outside.append(frame.getpixel((x + 2, bottom - 1 - 4)))
    assert len(set(outside)) == len(results), outside


with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile:
    browser = subprocess.Popen([str(args.engine.resolve()), '--user-data-dir=' + profile,
        '--no-first-run', '--no-default-browser-check', '--disable-background-networking',
        '--window-position=28,28', '--window-size=880,620', page.as_uri()])
    try:
        top = wait(lambda: next((h for h in windows() if G.GetClassName(h) == 'Chrome_WidgetWin_1'
            and win32process.GetWindowThreadProcessId(h)[1] == browser.pid), None), 40)
        G.SetWindowPos(top, 0, 35, 35, 930, 660, K.SWP_NOZORDER)
        probe = (690, 330)
        wait(lambda: ImageGrab.grab().getpixel(probe)[:3] == (35,155,129), 30)
        click(probe)
        keys(K.VK_CONTROL, K.VK_SHIFT, ord('S'))
        time.sleep(.9)
        results = [capture(top, probe, label, rgb) for label, rgb in colors.items()]
        assert len({tuple(row['sample']) for row in results}) == 1
        if args.project:
            check_corner_controls(results, args.output)
        summary = dict(mode='projected 0.4.5' if args.project else 'integrated engine', results=results)
        (args.output/'pixels.json').write_text(json.dumps(summary, indent=2))
        print(summary)
    finally:
        if browser.poll() is None:
            subprocess.run(['taskkill', '/PID', str(browser.pid), '/T', '/F'], capture_output=True)
        browser.wait(timeout=10)
