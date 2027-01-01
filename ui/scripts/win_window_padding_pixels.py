"""Measure a hidden-toolbar flyout against its real HWND client rectangle."""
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


def wait_stable(read, *, predicate=None, settle_s=0.08, timeout=8, label='state'):
    """Wait until read() satisfies predicate and stays identical across two polls."""
    end = time.monotonic() + timeout
    prev = None
    last = None
    while time.monotonic() < end:
        cur = read()
        last = cur
        ok = (cur is not None) if predicate is None else bool(predicate(cur))
        if ok:
            if prev is not None and cur == prev:
                return cur
            prev = cur
        else:
            prev = None
        time.sleep(settle_s)
    raise AssertionError(f'Timed out waiting for stable {label}; last={last!r}')


def windows(parent=None):
    result = []
    if parent:
        G.EnumChildWindows(parent, lambda h, _: result.append(h), None)
    else:
        G.EnumWindows(lambda h, _: result.append(h), None)
    return [h for h in result if G.IsWindowVisible(h)]


def client_bounds(top):
    left, top_y = G.ClientToScreen(top, (0, 0))
    _, _, cw, ch = G.GetClientRect(top)
    client_right, client_bottom = G.ClientToScreen(top, (cw, ch))
    return left, top_y, client_right, client_bottom


def find_sidebar(top):
    return next((h for h in windows(top) if G.GetClassName(h).lower() == 'mbui'
                 and G.GetWindowRect(h)[2] - G.GetWindowRect(h)[0] > 100), None)


def find_page_rect(top, probe):
    pages = [G.GetWindowRect(h) for h in windows(top)
             if G.GetClassName(h) == 'Chrome_RenderWidgetHostHWND']
    matches = [box for box in pages if box[0] <= probe[0] < box[2] and box[1] <= probe[1] < box[3]]
    return matches[0] if len(matches) == 1 else None


def grab_settled_frame(probe, rgb, x, y, b, inset, *, settle_s=0.08, timeout=4):
    """Wait for DWM to present two identical frames with probe==rgb across all sampled regions."""
    end = time.monotonic() + timeout
    prev_sig = None
    last_probe = None
    while time.monotonic() < end:
        ctypes.windll.dwmapi.DwmFlush()
        frame = ImageGrab.grab().convert('RGB')
        probe_px = frame.getpixel(probe)
        last_probe = probe_px
        if probe_px == rgb:
            sig = (
                tuple(frame.getpixel((x - off, b - dy)) for dy in range(45, 77) for off in (1, 2, 3)),
                tuple(frame.getpixel((x - depth, b - along))
                      for depth in range(1, inset + 1) for along in range(45, 77)),
                tuple(frame.getpixel((x + along, y - depth))
                      for depth in range(1, inset + 1) for along in range(45, 77)),
                tuple(frame.getpixel((x + along, b - 1 + depth))
                      for depth in range(1, inset + 1) for along in range(45, 77)),
                tuple(frame.getpixel((x + n, b - 45 - m)) for m in range(32) for n in range(2)),
                tuple(frame.getpixel((x + 45 + m, b - 1 - n)) for m in range(32) for n in range(2)),
            )
            if prev_sig is not None and sig == prev_sig:
                return frame
            prev_sig = sig
        else:
            prev_sig = None
        time.sleep(settle_s)
    raise AssertionError(f'Timed out waiting for settled DWM frame (probe={last_probe!r}, expected={rgb!r})')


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
    left, top_y, client_right, client_bottom = client_bounds(top)
    for offset in (6, 3, 8, 2, 1):
        win32api.SetCursorPos((left + offset, top_y + 185))
        deadline = time.monotonic() + 0.5
        while time.monotonic() < deadline:
            if find_sidebar(top):
                break
            time.sleep(.05)
        if find_sidebar(top):
            break
    child = wait(lambda: find_sidebar(top))
    x, y, r, b = wait_stable(
        lambda: G.GetWindowRect(child),
        predicate=lambda box: box[2] - box[0] > 100,
        label=f'{label} flyout open',
    )
    win32api.SetCursorPos((x + 36, y + 142))
    x, y, r, b = wait_stable(
        lambda: G.GetWindowRect(child),
        predicate=lambda box: box[2] - box[0] > 100,
        label=f'{label} flyout hover',
    )
    rect = wait_stable(
        lambda: find_page_rect(top, probe),
        predicate=lambda box: box is not None and box[0] > left and box[1] > top_y
                              and client_right > box[2] and client_bottom > box[3],
        label=f'{label} page rect',
    )
    dpi = user.GetDpiForWindow(child)
    scale = dpi / 96
    inset = round(4 * scale)
    measured = (x-left, y-top_y, client_bottom-b)
    if args.project:
        # The artifact is the released browser with only its existing sidebar
        # HWND repositioned. Its page and compositor shadow remain the release's.
        assert dpi == 96 and measured != (inset,) * 3, (dpi, measured)
        ctypes.windll.dwmapi.DwmFlush()
        before = ImageGrab.grab().convert('RGB')
        before.save(args.output / (label + '-baseline.png'))
        cx, cy, width, height = map(int, subprocess.check_output(
            [str(args.project.resolve()), str(client_bottom - top_y), '240', '0', '4'], text=True).split())
        px, py = G.ScreenToClient(G.GetParent(child), (left + cx, top_y + cy))
        dh = height - (b - y)
        G.SetWindowPos(child, 0, px, py, width, height,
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
    x, y, r, b = wait_stable(
        lambda: G.GetWindowRect(child),
        predicate=lambda box: (box[0] - left, box[1] - top_y, client_bottom - box[3]) == (inset,) * 3,
        label=f'{label} projected panel rect',
    )
    assert (x-left, y-top_y, client_bottom-b) == (inset,) * 3, (label, measured, (x,y,r,b))
    page_gaps = (rect[0]-left, rect[1]-top_y, client_right-rect[2], client_bottom-rect[3])
    if not args.project:
        assert page_gaps == (round(8 * scale),) * 4, (label, page_gaps, dpi)
    frame = grab_settled_frame(probe, rgb, x, y, b, inset)
    frame.save(args.output / (label + '-candidate.png'))
    left_band = [(x + n, b - 45 - m) for m in range(32) for n in range(2)]
    bottom_band = [(x + 45 + m, b - 1 - n) for m in range(32) for n in range(2)]
    sample = frame.getpixel((x + 5, b - 40))
    if args.project:
        # Independent interior control in the known released light theme.
        assert sample == (237, 234, 229), (label, sample)
    assert frame.getpixel(probe) == rgb and all(
        frame.getpixel(p) == sample for p in left_band + bottom_band), (label, sample)
    win32api.SetCursorPos(probe)
    wait(lambda: find_sidebar(top) is None, timeout=8)
    return dict(background=label, dpi=dpi, page=rect, panel=[x,y,r,b],
                client=[left,top_y,client_right,client_bottom], page_gaps=page_gaps,
                baseline_gaps=measured, inset_px=inset, sample=sample)


def format_diagnostics(results):
    return [
        dict(background=row['background'], panel=row['panel'], page=row['page'],
             page_gaps=row['page_gaps'], client=row['client'])
        for row in results
    ]


def check_frame_ring(results, output):
    from PIL import Image
    images = []
    for row in results:
        with Image.open(output / (row['background'] + '-candidate.png')) as image:
            images.append(image.convert('RGB'))
    # Sample the entire thickness of the three window-facing gutters. Keep
    # outside the rounded arcs, cursor and buttons, just like the inner bands.
    for depth in range(1, results[0]['inset_px'] + 1):
        for along in range(45, 77):
            for edge in ('leading', 'top', 'bottom'):
                colors_at_edge = []
                for row, image in zip(results, images):
                    x, y, _, b = row['panel']
                    points = {'leading': (x-depth,b-along), 'top': (x+along,y-depth),
                              'bottom': (x+along,b-1+depth)}
                    colors_at_edge.append(image.getpixel(points[edge]))
                assert all(max(channel)-min(channel) <= 2 for channel in zip(*colors_at_edge)), (
                    'page visible in frame', edge, depth, along, colors_at_edge, format_diagnostics(results))


def check_straight_edge_exterior(results, output):
    from PIL import Image
    # Compare identical physical positions across the three page colors.
    # A normal frame shadow can darken toward the panel, even at full opacity.
    samples = []
    for row in results:
        x, _, _, bottom = row['panel']
        with Image.open(output / (row['background'] + '-candidate.png')) as frame:
            samples.append([[frame.getpixel((x - offset, bottom - dy))[:3]
                             for offset in (1, 2, 3)] for dy in range(45, 77)])
    for dy, scanlines in enumerate(zip(*samples), start=45):
        for channel in range(3):
            values = [line[0][channel] for line in scanlines]
            assert max(values) - min(values) <= 2, (
                'page color outside sidebar', dy, channel, values,
                [line[0] for line in scanlines], format_diagnostics(results))
        for row, (edge, near, far) in zip(results, scanlines):
            # Extrapolate the local shadow gradient for one more pixel. Allow
            # 12 RGB levels for compositor rounding and curvature of the falloff.
            assert all(abs(e - (2 * n - f)) <= 12 for e, n, f in zip(edge, near, far)), (
                'discontinuous frame shadow', row['background'], dy, edge, near, far,
                format_diagnostics(results))


with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile:
    browser = subprocess.Popen([str(args.engine.resolve()), '--user-data-dir=' + profile,
        '--no-first-run', '--zan-no-onboarding', '--no-default-browser-check', '--disable-background-networking',
        '--window-position=35,35', '--window-size=930,660', page.as_uri()])
    try:
        top = wait(lambda: next((h for h in windows() if G.GetClassName(h) == 'Chrome_WidgetWin_1'
            and win32process.GetWindowThreadProcessId(h)[1] == browser.pid), None), 40)
        probe = (690, 330)
        wait(lambda: ImageGrab.grab().getpixel(probe)[:3] == (35,155,129), 30)
        if G.GetWindowRect(top) != (35, 35, 965, 695):
            G.SetWindowPos(top, 0, 35, 35, 930, 660, K.SWP_NOZORDER | K.SWP_FRAMECHANGED)
        wait_stable(
            lambda: (client_bounds(top), find_page_rect(top, probe)),
            predicate=lambda pair: pair[1] is not None
                                   and pair[1][0] > pair[0][0] and pair[1][1] > pair[0][1]
                                   and pair[0][2] > pair[1][2] and pair[0][3] > pair[1][3],
            timeout=15,
            label='initial window layout',
        )
        click(probe)
        keys(K.VK_CONTROL, K.VK_SHIFT, ord('S'))
        wait(lambda: find_sidebar(top) is None, timeout=8)
        wait_stable(
            lambda: (client_bounds(top), find_page_rect(top, probe)),
            predicate=lambda pair: pair[1] is not None
                                   and pair[1][0] > pair[0][0] and pair[1][1] > pair[0][1]
                                   and pair[0][2] > pair[1][2] and pair[0][3] > pair[1][3]
                                   and ImageGrab.grab().getpixel((pair[0][0] + 1, pair[0][3] - 45))[:3] != (35, 155, 129),
            timeout=10,
            label='collapsed sidebar layout',
        )
        results = [capture(top, probe, label, rgb) for label, rgb in colors.items()]
        assert len({tuple(row['sample']) for row in results}) == 1
        check_straight_edge_exterior(results, args.output)
        check_frame_ring(results, args.output)
        summary = dict(mode='projected 0.4.5' if args.project else 'integrated engine', results=results)
        (args.output/'pixels.json').write_text(json.dumps(summary, indent=2))
        print(summary)
    finally:
        if browser.poll() is None:
            subprocess.run(['taskkill', '/PID', str(browser.pid), '/T', '/F'], capture_output=True)
        browser.wait(timeout=10)
