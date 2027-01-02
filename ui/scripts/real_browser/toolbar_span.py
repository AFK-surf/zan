"""Exercise the spanning top toolbar against its real window and page viewport."""
from dataclasses import dataclass
import json
import mmap
from pathlib import Path
import sys

import layout
from tabs import find_many
from window_actions import drag_window

TOOLBAR = ("Top Address Toolbar", "ToolBar")
TOGGLE = ("Toggle Sidebar", "Button")
MENU = ("Zan Menu", "Button")
BACK = ("Back", "Button")
ADDRESS = ("Address Bar", "Button")
RIGHT = (("Copy Link", "Button"), ("Split View", "Button"), ("Site Controls", "Button"))
POSITION_TOLERANCE = 2
TOP_TOOLBAR_FRAME_GAP = 8
LEGACY_ENGINE = "0.6.16-m159.0.8154.113"


@dataclass(frozen=True)
class Sample:
    viewport_width: int
    back_x: float
    toggles: tuple
    menus: tuple = ()


def host_supports_toolbar_span(exe, *, platform=None):
    """Look for the host's snapshot field in the Chromium binary."""
    exe = Path(exe)
    if (platform or sys.platform) == "darwin":
        binary = (exe.parents[1] / "Frameworks" / "Chromium Framework.framework"
                  / "Chromium Framework")
    else:
        dll = exe.with_name("chrome.dll")
        binary = dll if dll.is_file() else exe
    with binary.open("rb") as stream:
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as mapping:
            return mapping.find(b"sidebarEdgeX") != -1


def allows_legacy_span(version, exe, *, platform=None):
    return version == LEGACY_ENGINE and not host_supports_toolbar_span(exe, platform=platform)


def spanning_mode(toolbar_x, toolbar_width, window_width, *, allow_legacy):
    # Windows native and CDP rectangles can differ by the invisible resize border.
    spans = abs(toolbar_x) <= 16 and abs(toolbar_width - window_width) <= 24
    if not spans and not allow_legacy:
        raise AssertionError("Expected spansWindow=true with a left-docked sidebar and visible top toolbar")
    return spans


def assert_glide(samples, anchor, *, windows=False):
    """Check sampled geometry without assuming a minimum capture rate."""
    controls = [(TOGGLE[0], anchor.toggles, [s.toggles for s in samples])]
    if windows:
        controls.append((MENU[0], anchor.menus, [s.menus for s in samples]))
    for label, expected, positions in controls:
        if len(expected) != 1 or any(
            len(points) != 1
            or any(abs(a - b) > POSITION_TOLERANCE for a, b in zip(points[0], expected[0]))
            for points in positions
        ):
            raise AssertionError(f"{label} moved, disappeared, or had a duplicate during the transition")
    positions = [s.back_x for s in samples]
    direction = 1 if samples[-1].viewport_width < samples[0].viewport_width else -1
    if ((positions[-1] - positions[0]) * direction <= POSITION_TOLERANCE
            or abs(samples[-1].viewport_width - samples[0].viewport_width) <= 64):
        raise AssertionError(f"Expected sidebar motion and corresponding navigation travel: {samples}")
    if any((b - a) * direction < -POSITION_TOLERANCE for a, b in zip(positions, positions[1:])):
        raise AssertionError(f"Back reversed during a sidebar transition: {positions}")


def toolbar_dip(rect, bar, scale):
    x, y, width, height = rect
    return (x - bar[0]) / scale, (y - bar[1]) / scale, width / scale, height / scale


def assert_expanded_back(expanded, collapsed, restored):
    # The viewport excludes the 8 DIP seam between the sidebar and the page.
    for sample in (expanded, restored):
        expected = collapsed.viewport_width - sample.viewport_width + TOP_TOOLBAR_FRAME_GAP
        if abs(sample.back_x - expected) > POSITION_TOLERANCE:
            raise AssertionError(f"Expanded Back should align at {expected:g} DIP, got {sample.back_x:g}")


def _rect(desktop, node):
    if sys.platform == "darwin":
        return desktop.bounds(node)
    r = node.rectangle()
    return r.left, r.top, r.width(), r.height()


def _on_toolbar(control, bar):
    x, y, w, h = control
    bx, by, bw, bh = bar
    return bx <= x + w / 2 < bx + bw and by <= y + h / 2 < by + bh


def exercise(browser, until, *, allow_legacy):
    layout.open_layout(browser)
    if layout.switch_value(browser, until, layout.HOVER, "On", "Off"):
        browser.click(layout.HOVER + "On", control_type="Switch")
        layout.switch_value(browser, until, layout.HOVER, "On", "Off", False)
    layout.set_toolbar(browser, until, True)

    target = layout.probe_target(browser)
    bounds = layout.window_bounds(browser, target)
    desktop = browser.desktop
    windows = sys.platform == "win32"
    scale = desktop.browser_window_metrics()[1] if windows else 1
    session = browser.cdp("Target.attachToTarget", targetId=target, flatten=True)["sessionId"]
    motion_controls = (TOOLBAR, TOGGLE, BACK, MENU) if windows else (TOOLBAR, TOGGLE, BACK)

    def observe(*, drag_controls=False):
        specs = (*motion_controls, ADDRESS, *RIGHT) if drag_controls else motion_controls
        nodes = find_many(desktop, specs)
        if len(nodes[TOOLBAR]) != 1:
            return None
        bar = _rect(desktop, nodes[TOOLBAR][0])
        rects = {spec: [_rect(desktop, node) for node in nodes[spec]]
                 for spec in specs if spec != TOOLBAR}
        nav = [r for r in rects[BACK] if _on_toolbar(r, bar)]
        if len(nav) != 1:
            return None
        viewport = browser.cdp("Page.getLayoutMetrics", session=session)["cssLayoutViewport"]
        toggles = tuple(toolbar_dip(rect, bar, scale)[:2] for rect in rects[TOGGLE])
        menus = tuple(toolbar_dip(rect, bar, scale)[:2] for rect in rects.get(MENU, ()))
        sample = Sample(viewport["clientWidth"], toolbar_dip(nav[0], bar, scale)[0], toggles, menus)
        return sample, bar, nav[0], rects

    try:
        expanded, bar, _, _ = layout.wait_stable(browser, until, "expanded sidebar and toolbar", observe, settle=.25)
        spans = spanning_mode(bar[0] / scale - bounds["left"], bar[2] / scale, bounds["width"],
                              allow_legacy=allow_legacy)
        print(json.dumps({
            "case": "toolbar_span", "spansWindow": spans, "source": "native toolbar bounds",
            "sidebarEdgeX_assertions": "run" if spans else "skip",
            "reason": None if spans else "pinned 0.6.16 legacy host has no spanning toolbar",
        }), flush=True)
        if len(expanded.toggles) != 1:
            raise AssertionError(f"Expected one sidebar toggle in the expanded window: {expanded}")
        previous = expanded

        for phase in ("collapse", "expand"):
            samples = [previous]

            def transitioned():
                observed = observe()
                if observed is None:
                    return None
                sample, current_bar, _, _ = observed
                if spans:
                    spanning_mode(current_bar[0] / scale - bounds["left"],
                                  current_bar[2] / scale, bounds["width"], allow_legacy=False)
                samples.append(sample)
                if phase == "collapse":
                    return observed if sample.viewport_width - expanded.viewport_width > 64 else None
                return observed if abs(sample.viewport_width - expanded.viewport_width) <= POSITION_TOLERANCE else None

            browser.click(TOGGLE[0], control_type=TOGGLE[1], invoke=True)
            stable = layout.wait_stable(browser, until, f"sidebar {phase} viewport and toolbar",
                                        transitioned, settle=.25)
            sample = stable[0]
            summary = {"case": "toolbar_span", "phase": phase,
                       "viewport_width": [previous.viewport_width, sample.viewport_width],
                       "back_x": [previous.back_x, sample.back_x]}
            if spans:
                summary["toggle_xy"] = sample.toggles
                if windows:
                    summary["zan_menu_xy"] = sample.menus
                try:
                    assert_glide(samples, expanded, windows=windows)
                except AssertionError:
                    print(json.dumps({**summary, "samples": [s.__dict__ for s in samples]}), flush=True)
                    raise
            if phase == "collapse":
                collapsed = sample
                if spans:
                    collapsed_toggle, = stable[3][TOGGLE]
                    x, _, width, _ = toolbar_dip(collapsed_toggle, stable[1], scale)
                    if abs(collapsed.back_x - (x + width)) > POSITION_TOLERANCE:
                        raise AssertionError(
                            f"Collapsed Back should dock at {x + width:g} DIP, got {collapsed.back_x:g}"
                        )
            print(json.dumps(summary), flush=True)
            previous = sample

        _, bar, back, rects = until("settled toolbar drag controls", lambda: observe(drag_controls=True),
                                   browser.proc)
        if spans:
            assert_expanded_back(expanded, collapsed, sample)
            toggle, = rects[TOGGLE]
            gap_left, gap_right = toggle[0] + toggle[2], back[0]
        else:
            address, = [r for r in rects[ADDRESS] if _on_toolbar(r, bar)]
            gap_left = address[0] + address[2]
            gap_right = min(r[0] for spec in RIGHT for r in rects[spec] if _on_toolbar(r, bar))
        if gap_right - gap_left < 16 * scale:
            raise AssertionError(f"Expected empty toolbar drag band, got [{gap_left}, {gap_right}]")
        point = (round((gap_left + gap_right) / 2), round(bar[1] + bar[3] / 2))
        delta = drag_window(browser, until, target, point, scale=scale)
        print(json.dumps({"case": "toolbar_span", "drag_delta_dip": delta, "restored": True}), flush=True)
        browser.check("toolbar span and native window drag")
    finally:
        browser.cdp("Target.detachFromTarget", sessionId=session)
