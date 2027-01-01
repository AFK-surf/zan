"""Measure a hidden-toolbar flyout against its real HWND client rectangle."""
import argparse
import ctypes
from ctypes import wintypes
import json
from pathlib import Path
import subprocess
import tempfile
import time

try:
    from PIL import ImageGrab
except ImportError:
    ImageGrab = None

try:
    import win32api
    import win32con as K
    import win32gui as G
    import win32process
except ImportError:
    win32api = K = G = win32process = None

INITIAL_WINDOW_POS = (35, 35)
INITIAL_WINDOW_SIZE = (930, 660)
INITIAL_WINDOW_RECT = (35, 35, 965, 695)
INITIAL_PAGE_RGB = (35, 155, 129)
INITIAL_PROBE = (690, 330)
MIN_TOP_WINDOW_WIDTH = 200
MIN_TOP_WINDOW_HEIGHT = 200
COLORS = {'W': (255, 255, 255), 'D': (32, 38, 45), 'R': (211, 24, 53)}

args = None
user = None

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


def _safe_call(fn, *fn_args, default=None):
    try:
        return fn(*fn_args)
    except Exception:
        return default


def is_main_chrome_window(hwnd, pid, *, get_class, get_pid, is_visible, is_iconic, get_rect,
                          min_width=MIN_TOP_WINDOW_WIDTH, min_height=MIN_TOP_WINDOW_HEIGHT):
    """Return window area if hwnd is a visible, non-minimized main Chrome_WidgetWin_1 for pid."""
    try:
        if not is_visible(hwnd):
            return None
        if is_iconic(hwnd):
            return None
        if get_class(hwnd) != 'Chrome_WidgetWin_1':
            return None
        if get_pid(hwnd) != pid:
            return None
        left, top, right, bottom = get_rect(hwnd)
    except Exception:
        return None
    width, height = right - left, bottom - top
    if width < min_width or height < min_height:
        return None
    return width * height


def find_top_window(pid, *, enum_windows=None, get_class=None, get_pid=None,
                    is_visible=None, is_iconic=None, get_rect=None,
                    min_width=MIN_TOP_WINDOW_WIDTH, min_height=MIN_TOP_WINDOW_HEIGHT):
    enum_windows = enum_windows or windows
    get_class = get_class or G.GetClassName
    get_pid = get_pid or (lambda h: win32process.GetWindowThreadProcessId(h)[1])
    is_visible = is_visible or G.IsWindowVisible
    is_iconic = is_iconic or G.IsIconic
    get_rect = get_rect or G.GetWindowRect
    best_hwnd = None
    best_area = -1
    for hwnd in enum_windows():
        area = is_main_chrome_window(
            hwnd, pid,
            get_class=get_class, get_pid=get_pid,
            is_visible=is_visible, is_iconic=is_iconic, get_rect=get_rect,
            min_width=min_width, min_height=min_height,
        )
        if area is not None and area > best_area:
            best_area = area
            best_hwnd = hwnd
    return best_hwnd


def bring_window_front(hwnd, *, target_pos=INITIAL_WINDOW_POS, target_size=INITIAL_WINDOW_SIZE,
                       show_window=None, set_window_pos=None, bring_to_top=None,
                       set_foreground=None, sw_restore=None, hwnd_top=None, swp_flags=None):
    show_window = show_window or G.ShowWindow
    set_window_pos = set_window_pos or G.SetWindowPos
    bring_to_top = bring_to_top or G.BringWindowToTop
    set_foreground = set_foreground or G.SetForegroundWindow
    if sw_restore is None:
        sw_restore = K.SW_RESTORE
    if hwnd_top is None:
        hwnd_top = K.HWND_TOP
    if swp_flags is None:
        swp_flags = K.SWP_FRAMECHANGED | K.SWP_SHOWWINDOW
    _safe_call(show_window, hwnd, sw_restore)
    set_window_pos(hwnd, hwnd_top, target_pos[0], target_pos[1],
                   target_size[0], target_size[1], swp_flags)
    _safe_call(bring_to_top, hwnd)
    _safe_call(set_foreground, hwnd)


def collect_window_diagnostics(top, pid, browser_poll, actual_rgb, *,
                               enum_windows=None, get_class=None, get_title=None,
                               get_pid=None, get_rect=None, get_foreground=None):
    enum_windows = enum_windows or windows
    get_class = get_class or G.GetClassName
    get_title = get_title or G.GetWindowText
    get_pid = get_pid or (lambda h: win32process.GetWindowThreadProcessId(h)[1])
    get_rect = get_rect or G.GetWindowRect
    get_foreground = get_foreground or G.GetForegroundWindow
    top_rect = _safe_call(get_rect, top) if top is not None else None
    fg_hwnd = _safe_call(get_foreground)
    fg_class = _safe_call(get_class, fg_hwnd) if fg_hwnd else None
    fg_title = _safe_call(get_title, fg_hwnd) if fg_hwnd else None
    pid_windows = []
    for hwnd in _safe_call(enum_windows, default=[]) or []:
        if _safe_call(get_pid, hwnd) == pid:
            pid_windows.append((
                hwnd,
                _safe_call(get_class, hwnd),
                _safe_call(get_title, hwnd),
                _safe_call(get_rect, hwnd),
            ))
    return dict(
        top_rect=top_rect,
        fg_hwnd=fg_hwnd,
        fg_class=fg_class,
        fg_title=fg_title,
        actual_rgb=actual_rgb,
        browser_rc=_safe_call(browser_poll),
        pid_windows=pid_windows,
    )


def _save_timeout_screenshot(frame, output_dir, grab_screen):
    out_path = Path(output_dir) / 'initial-timeout.png'
    shot = frame if frame is not None else _safe_call(grab_screen)
    if shot is not None:
        _safe_call(shot.save, out_path)
    return out_path


def wait_for_top_window(pid, output_dir, *, browser_poll, find_top=None, grab_screen=None,
                        enum_windows=None, get_class=None, get_title=None,
                        get_pid=None, get_rect=None, get_foreground=None,
                        timeout=40, poll_interval=0.06,
                        monotonic=time.monotonic, sleep=time.sleep):
    find_top = find_top or (lambda: find_top_window(pid))
    grab_screen = grab_screen or ImageGrab.grab
    end = monotonic() + timeout
    while monotonic() < end:
        rc = browser_poll()
        if rc is not None:
            shot_path = _save_timeout_screenshot(None, output_dir, grab_screen)
            diag = collect_window_diagnostics(
                None, pid, lambda: rc, None,
                enum_windows=enum_windows, get_class=get_class, get_title=get_title,
                get_pid=get_pid, get_rect=get_rect, get_foreground=get_foreground,
            )
            raise AssertionError(
                f'Browser exited before main window appeared (saved={shot_path}): {diag!r}'
            )
        top = find_top()
        if top:
            return top
        sleep(poll_interval)
    shot_path = _save_timeout_screenshot(None, output_dir, grab_screen)
    diag = collect_window_diagnostics(
        None, pid, browser_poll, None,
        enum_windows=enum_windows, get_class=get_class, get_title=get_title,
        get_pid=get_pid, get_rect=get_rect, get_foreground=get_foreground,
    )
    raise AssertionError(
        f'Timed out waiting for visible Chrome_WidgetWin_1 window (saved={shot_path}): {diag!r}'
    )


def wait_for_initial_paint(top, pid, probe, expected_rgb, output_dir, *, browser_poll,
                           grab_screen=None, bring_front=None, get_rect=None,
                           get_foreground=None, get_class=None, get_title=None,
                           get_pid=None, enum_windows=None,
                           target_rect=INITIAL_WINDOW_RECT,
                           timeout=30, poll_interval=0.06, reassert_interval=0.5,
                           monotonic=time.monotonic, sleep=time.sleep):
    grab_screen = grab_screen or ImageGrab.grab
    bring_front = bring_front or bring_window_front
    get_rect = get_rect or G.GetWindowRect
    get_foreground = get_foreground or G.GetForegroundWindow

    def fail_with_diag(reason, frame, actual_rgb, rc_override=None):
        shot_path = _save_timeout_screenshot(frame, output_dir, grab_screen)
        poll_fn = (lambda: rc_override) if rc_override is not None else browser_poll
        diag = collect_window_diagnostics(
            top, pid, poll_fn, actual_rgb,
            enum_windows=enum_windows, get_class=get_class, get_title=get_title,
            get_pid=get_pid, get_rect=get_rect, get_foreground=get_foreground,
        )
        raise AssertionError(
            f'{reason} (expected={expected_rgb!r}, probe={probe!r}, saved={shot_path}): {diag!r}'
        )

    rc = browser_poll()
    if rc is not None:
        fail_with_diag('Browser exited before initial window bring-front', None, None, rc)

    bring_front(top)
    last_reassert = monotonic()
    last_frame = None
    last_rgb = None
    end = monotonic() + timeout
    while monotonic() < end:
        rc = browser_poll()
        if rc is not None:
            fail_with_diag('Browser exited while waiting for initial page paint', last_frame, last_rgb, rc)
        frame = grab_screen()
        last_frame = frame
        actual_rgb = frame.getpixel(probe)[:3]
        last_rgb = actual_rgb
        if actual_rgb == expected_rgb:
            return actual_rgb
        now = monotonic()
        if now - last_reassert >= reassert_interval:
            rect = _safe_call(get_rect, top)
            fg = _safe_call(get_foreground)
            if rect != target_rect or fg != top:
                bring_front(top)
                last_reassert = now
        sleep(poll_interval)

    fail_with_diag('Timed out waiting for initial page paint', last_frame, last_rgb)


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


def _run_self_test():
    class FakeImage:
        def __init__(self, rgb):
            self.rgb = rgb
        def getpixel(self, _probe):
            return self.rgb
        def save(self, path):
            Path(path).write_bytes(b'PNG-SELFTEST')

    # 1. find_top_window filters invisible, iconic, tiny, wrong-class, wrong-pid windows and picks largest.
    win_table = {
        10: ('Chrome_WidgetWin_1', 42, False, False, (0, 0, 930, 660), 'hidden'),
        11: ('Chrome_WidgetWin_1', 42, True, True, (-32000, -32000, -31840, -31972), 'iconic'),
        12: ('Chrome_WidgetWin_1', 42, True, False, (0, 0, 0, 0), 'zero'),
        13: ('Chrome_WidgetWin_1', 42, True, False, (0, 0, 120, 120), 'tiny'),
        14: ('ConsoleWindowClass', 42, True, False, (0, 0, 1000, 800), 'console'),
        15: ('Chrome_WidgetWin_1', 99, True, False, (0, 0, 1200, 900), 'other-pid'),
        16: ('Chrome_WidgetWin_1', 42, True, False, (10, 10, 310, 260), 'popup'),
        17: ('Chrome_WidgetWin_1', 42, True, False, (35, 35, 965, 695), 'main'),
    }
    picked = find_top_window(
        42,
        enum_windows=lambda: list(win_table.keys()),
        get_class=lambda h: win_table[h][0],
        get_pid=lambda h: win_table[h][1],
        is_visible=lambda h: win_table[h][2],
        is_iconic=lambda h: win_table[h][3],
        get_rect=lambda h: win_table[h][4],
    )
    assert picked == 17, f'expected main window 17, got {picked!r}'

    # 1b. bring_window_front invokes ShowWindow + SetWindowPos(HWND_TOP) + SetForegroundWindow and tolerates fg lock error.
    bf_calls = []
    bring_window_front(
        17,
        show_window=lambda h, cmd: bf_calls.append(('show', h, cmd)),
        set_window_pos=lambda h, after, x, y, w, ht, fl: bf_calls.append(('pos', h, after, x, y, w, ht, fl)),
        bring_to_top=lambda h: bf_calls.append(('top', h)),
        set_foreground=lambda _h: (_ for _ in ()).throw(PermissionError('fg lock')),
        sw_restore=9, hwnd_top=0, swp_flags=0x0060,
    )
    assert bf_calls == [
        ('show', 17, 9),
        ('pos', 17, 0, 35, 35, 930, 660, 0x0060),
        ('top', 17),
    ], f'unexpected bring_window_front calls: {bf_calls!r}'

    # 2. bring_window_front runs BEFORE first grab_screen, and re-asserts on drift/occlusion until paint matches.
    with tempfile.TemporaryDirectory() as tmp:
        events = []
        clock = [0.0]
        state = {'rect': (0, 0, 800, 600), 'fg': 999, 'calls': 0}

        def fake_bring(hwnd):
            events.append(('bring', hwnd))
            state['rect'] = INITIAL_WINDOW_RECT
            state['fg'] = hwnd

        def fake_grab():
            events.append(('grab', state['calls']))
            state['calls'] += 1
            if state['calls'] == 1:
                state['fg'] = 999  # Simulate runner window stealing foreground once.
                return FakeImage((0, 0, 0))
            if state['calls'] == 2:
                return FakeImage((10, 10, 10))
            return FakeImage(INITIAL_PAGE_RGB)

        def fake_sleep(dt):
            clock[0] += dt

        got = wait_for_initial_paint(
            17, 42, INITIAL_PROBE, INITIAL_PAGE_RGB, Path(tmp),
            browser_poll=lambda: None,
            grab_screen=fake_grab,
            bring_front=fake_bring,
            get_rect=lambda _h: state['rect'],
            get_foreground=lambda: state['fg'],
            get_class=lambda h: win_table.get(h, ('Other', 0, True, False, (0, 0, 1, 1), 'other'))[0],
            get_title=lambda h: win_table.get(h, ('Other', 0, True, False, (0, 0, 1, 1), 'other'))[5],
            get_pid=lambda h: win_table.get(h, ('Other', 0, True, False, (0, 0, 1, 1), 'other'))[1],
            enum_windows=lambda: [16, 17],
            timeout=5.0, poll_interval=0.3, reassert_interval=0.25,
            monotonic=lambda: clock[0], sleep=fake_sleep,
        )
        assert got == INITIAL_PAGE_RGB, got
        assert events[0] == ('bring', 17), f'bring_front must precede grab_screen: {events!r}'
        assert events.count(('bring', 17)) >= 2, f'expected foreground re-assert: {events!r}'
        assert not (Path(tmp) / 'initial-timeout.png').exists()

    # 3. Timeout saves initial-timeout.png and reports full window/foreground/pixel/pid diagnostics.
    with tempfile.TemporaryDirectory() as tmp:
        clock = [0.0]
        try:
            wait_for_initial_paint(
                17, 42, INITIAL_PROBE, INITIAL_PAGE_RGB, Path(tmp),
                browser_poll=lambda: None,
                grab_screen=lambda: FakeImage((12, 34, 56)),
                bring_front=lambda _h: None,
                get_rect=lambda _h: (50, 60, 980, 720),
                get_foreground=lambda: 14,
                get_class=lambda h: win_table[h][0],
                get_title=lambda h: win_table[h][5],
                get_pid=lambda h: win_table[h][1],
                enum_windows=lambda: [14, 16, 17],
                timeout=0.5, poll_interval=0.2, reassert_interval=10.0,
                monotonic=lambda: clock[0], sleep=lambda dt: clock.__setitem__(0, clock[0] + dt),
            )
        except AssertionError as exc:
            msg = str(exc)
            for needle in ('top_rect', '(50, 60, 980, 720)', 'fg_hwnd', '14',
                           'ConsoleWindowClass', 'console', 'actual_rgb', '(12, 34, 56)',
                           'browser_rc', 'None', 'pid_windows', 'initial-timeout.png'):
                assert needle in msg, f'missing {needle!r} in {msg!r}'
            assert (Path(tmp) / 'initial-timeout.png').read_bytes() == b'PNG-SELFTEST'
        else:
            raise AssertionError('expected timeout AssertionError')

    # 4. Early browser exit fails fast without waiting for timeout and writes initial-timeout.png.
    with tempfile.TemporaryDirectory() as tmp:
        slept = []
        try:
            wait_for_initial_paint(
                17, 42, INITIAL_PROBE, INITIAL_PAGE_RGB, Path(tmp),
                browser_poll=lambda: -1073741819,
                grab_screen=lambda: FakeImage((0, 0, 0)),
                bring_front=lambda _h: None,
                get_rect=lambda _h: INITIAL_WINDOW_RECT,
                get_foreground=lambda: 17,
                get_class=lambda h: win_table[h][0],
                get_title=lambda h: win_table[h][5],
                get_pid=lambda h: win_table[h][1],
                enum_windows=lambda: [17],
                timeout=30.0, poll_interval=0.1,
                sleep=lambda dt: slept.append(dt),
            )
        except AssertionError as exc:
            assert '-1073741819' in str(exc), str(exc)
            assert slept == [], f'expected fail-fast with 0 sleeps, got {slept!r}'
            assert (Path(tmp) / 'initial-timeout.png').read_bytes() == b'PNG-SELFTEST'
        else:
            raise AssertionError('expected fail-fast AssertionError')

    print('win_window_padding_pixels --self-test: PASS', flush=True)


def main():
    global args, user
    parser = argparse.ArgumentParser()
    parser.add_argument('engine', type=Path, nargs='?')
    parser.add_argument('output', type=Path, nargs='?')
    parser.add_argument('--project', type=Path, help='0.4.5 baseline + compiled candidate layout')
    parser.add_argument('--self-test', action='store_true', help='Run offline helper self-tests')
    args = parser.parse_args()
    if args.self_test:
        _run_self_test()
        return
    if args.engine is None or args.output is None:
        parser.error('engine and output are required unless --self-test is set')

    args.output.mkdir(exist_ok=True, parents=True)
    user = ctypes.windll.user32
    user.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    page = args.output.resolve() / 'page.html'
    page.write_text('<body style="background:#239b81"><script>onkeydown=e=>{const c=' +
                    json.dumps({k.lower(): 'rgb(%d,%d,%d)' % v for k, v in COLORS.items()}) +
                    ';if(c[e.key]) document.body.style.background=c[e.key]}</script>')

    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as profile:
        browser = subprocess.Popen([str(args.engine.resolve()), '--user-data-dir=' + profile,
            '--no-first-run', '--zan-no-onboarding', '--no-default-browser-check', '--disable-background-networking',
            '--window-position=35,35', '--window-size=930,660', page.as_uri()])
        try:
            top = wait_for_top_window(browser.pid, args.output, browser_poll=browser.poll, timeout=40)
            probe = INITIAL_PROBE
            wait_for_initial_paint(
                top, browser.pid, probe, INITIAL_PAGE_RGB, args.output,
                browser_poll=browser.poll, timeout=30,
            )
            if G.GetWindowRect(top) != INITIAL_WINDOW_RECT:
                bring_window_front(top)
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
            results = [capture(top, probe, label, rgb) for label, rgb in COLORS.items()]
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


if __name__ == '__main__':
    main()
