#!/usr/bin/env python3
"""Write the icon pack package (ui/deps/icon_pack, gitignored) that ui/packages/shell_ui and installer/ui draw from.

    python3 ui/scripts/gen_icon_pack.py OUT_DIR OUTLINED_DIR FILLED_DIR  # Central Icons, from the unpacked npm packages
    python3 ui/scripts/gen_icon_pack.py --sfsymbols OUT_DIR SF_JSON      # Apple SF Symbols, macOS build host only
    (the empty pack, invar's own icons, is ui/scripts/icon_pack_empty/, copied by ui/scripts/deps-icons.sh)

Adapted from AFK-surf/farview tools/gen_icon_pack.py (MIT). Only the names in ui/scripts/icon_map.txt (or
ui/scripts/icon_map_sf.txt) are generated: neither set may be redistributed as standalone icons, so the generated
source must never be committed. ui/scripts/deps-icons.sh calls this; see its header.
"""
import json
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOLERANCE = 0.025  # largest control-point distance from the chord, in 24-unit grid units (as invar's gen_icons.py)

# Optical alignment envelope on the 24x24 icon grid (preserving constant physical stroke width).
OPTICAL_FRAME_MIN = 2.0
OPTICAL_FRAME_MAX = 22.0
OPTICAL_MAX_SPAN = OPTICAL_FRAME_MAX - OPTICAL_FRAME_MIN  # 20.0
OPTICAL_HULL_MAX_OUTLINED = 18.6
OPTICAL_HULL_MAX_FILLED = 18.4
OPTICAL_FLOOR_MAX = 16.0
OPTICAL_SCALE_MIN = 0.83
OPTICAL_SCALE_MAX = 1.16

# Uniform global scale applied to SF Symbols extracted at 20pt before optical frame clamping:
# calibrated so the 8-icon baseline (plus, close, chevron-left, arrow-left, refresh, panel-left, search, trash)
# matches Central Icons' 18.0 median max_dim on the 24x24 grid within <= 5% while preserving relative proportions.
SF_GLOBAL_SCALE = 0.96
SF_WEIGHTS = ("light", "regular", "medium", "semibold")


def read_sf_map():
    rows = []
    for line in (ROOT / "ui/scripts/icon_map_sf.txt").read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].split()
        if line:
            name, sym, style = line
            if style not in ("outlined", "filled"):
                raise SystemExit(f"icon_map_sf.txt: {name}: style must be outlined or filled")
            rows.append((name, sym, style))
    return rows


def read_map():
    rows = []
    for line in (ROOT / "ui/scripts/icon_map.txt").read_text(encoding="utf-8").splitlines():
        line = line.split("#", 1)[0].split()
        if line:
            name, comp, style = line
            if style not in ("outlined", "filled"):
                raise SystemExit(f"icon_map.txt: {name}: style must be outlined or filled")
            rows.append((name, comp, style))
    per_style = {}
    for _, comp, style in rows:
        per_style.setdefault(style, set()).add(comp)
    for style, comps in per_style.items():
        if len(comps) > 300:
            raise SystemExit(f"icon_map.txt: {len(comps)} {style} icons, the license allows at most 300 per style")
    return rows


# ---- SVG geometry -------------------------------------------------------------------------------------------------

def dist_to_segment(p, a, b):
    ax, ay = a
    bx, by = b
    px, py = p
    dx, dy = bx - ax, by - ay
    n = dx * dx + dy * dy
    if n == 0:
        return math.hypot(px - ax, py - ay)
    t = max(0.0, min(1.0, ((px - ax) * dx + (py - ay) * dy) / n))
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))


def split_cubic(a, b, c, d):
    def mid(p, q):
        return ((p[0] + q[0]) / 2, (p[1] + q[1]) / 2)
    ab, bc, cd = mid(a, b), mid(b, c), mid(c, d)
    abc, bcd = mid(ab, bc), mid(bc, cd)
    m = mid(abc, bcd)
    return (a, ab, abc, m), (m, bcd, cd, d)


class Outlines:
    def __init__(self):
        self.done = []
        self.points = []

    def move(self, p):
        self.end(False)
        self.points = [p]

    def line(self, p):
        p = (round(p[0], 4), round(p[1], 4))
        if not self.points or p != self.points[-1]:
            self.points.append(p)

    def cubic(self, a, b, c, d):
        if max(dist_to_segment(b, a, d), dist_to_segment(c, a, d)) <= TOLERANCE:
            self.line(d)
        else:
            h1, h2 = split_cubic(a, b, c, d)
            self.cubic(*h1)
            self.cubic(*h2)

    def end(self, closed):
        pts = self.points
        if closed and len(pts) > 1 and pts[-1] == pts[0]:
            pts = pts[:-1]
        if len(pts) >= (3 if closed else 2):
            self.done.append((pts, closed))
        self.points = []


def arc_to_cubics(p0, rx, ry, phi, large, sweep, p1):
    """SVG elliptical arc (endpoint form) as cubic Béziers (SVG 1.1 appendix F.6)."""
    if p0 == p1:
        return []
    if rx == 0 or ry == 0:
        return [(p0, p0, p1, p1)]
    rx, ry = abs(rx), abs(ry)
    cphi, sphi = math.cos(math.radians(phi)), math.sin(math.radians(phi))
    dx, dy = (p0[0] - p1[0]) / 2, (p0[1] - p1[1]) / 2
    x1p, y1p = cphi * dx + sphi * dy, -sphi * dx + cphi * dy
    lam = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry)
    if lam > 1:
        rx, ry = rx * math.sqrt(lam), ry * math.sqrt(lam)
    num = rx * rx * ry * ry - rx * rx * y1p * y1p - ry * ry * x1p * x1p
    den = rx * rx * y1p * y1p + ry * ry * x1p * x1p
    coef = math.sqrt(max(0.0, num / den)) if den else 0.0
    if large == sweep:
        coef = -coef
    cxp, cyp = coef * rx * y1p / ry, -coef * ry * x1p / rx
    cx = cphi * cxp - sphi * cyp + (p0[0] + p1[0]) / 2
    cy = sphi * cxp + cphi * cyp + (p0[1] + p1[1]) / 2

    def ang(ux, uy, vx, vy):
        a = math.atan2(ux * vy - uy * vx, ux * vx + uy * vy)
        return a

    t1 = ang(1, 0, (x1p - cxp) / rx, (y1p - cyp) / ry)
    dt = ang((x1p - cxp) / rx, (y1p - cyp) / ry, (-x1p - cxp) / rx, (-y1p - cyp) / ry)
    if not sweep and dt > 0:
        dt -= 2 * math.pi
    elif sweep and dt < 0:
        dt += 2 * math.pi
    n = max(1, int(math.ceil(abs(dt) / (math.pi / 2) - 1e-9)))
    step = dt / n
    k = 4 / 3 * math.tan(step / 4)
    out = []

    def pt(t):
        x, y = rx * math.cos(t), ry * math.sin(t)
        return (cphi * x - sphi * y + cx, sphi * x + cphi * y + cy)

    def deriv(t):
        x, y = -rx * math.sin(t), ry * math.cos(t)
        return (cphi * x - sphi * y, sphi * x + cphi * y)

    t = t1
    start = p0
    for i in range(n):
        t2 = t + step
        end = p1 if i == n - 1 else pt(t2)
        d1, d2 = deriv(t), deriv(t2)
        out.append((start, (start[0] + k * d1[0], start[1] + k * d1[1]), (end[0] - k * d2[0], end[1] - k * d2[1]), end))
        start, t = end, t2
    return out


TOKEN = re.compile(r"[MmLlHhVvCcSsQqTtAaZz]|[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?")


def parse_path(d, pen):
    toks = TOKEN.findall(d)
    i = 0
    cmd = None
    cur = (0.0, 0.0)
    start = (0.0, 0.0)
    last_ctrl = None
    last_cmd = None

    def num():
        nonlocal i
        v = float(toks[i])
        i += 1
        return v

    def flag():
        # Arc flags may be packed without separators ("a1 1 0 011 1"): take one digit.
        nonlocal i
        t = toks[i]
        if len(t) > 1 and t[0] in "01":
            toks[i] = t[1:]
            return t[0] == "1"
        i += 1
        return float(t) != 0

    while i < len(toks):
        if re.match(r"[A-Za-z]", toks[i]):
            cmd = toks[i]
            i += 1
            if cmd in "Zz":
                pen.end(True)
                cur = start
                last_ctrl, last_cmd = None, "Z"
                continue
        rel = cmd.islower()
        c = cmd.upper()
        ox, oy = cur if rel else (0.0, 0.0)
        if c == "M":
            p = (ox + num(), oy + num())
            pen.move(p)
            pen.line(p)
            cur = start = p
            cmd = "l" if rel else "L"
            last_ctrl = None
        elif c == "L":
            p = (ox + num(), oy + num())
            pen.line(p)
            cur, last_ctrl = p, None
        elif c == "H":
            p = ((cur[0] if rel else 0.0) + num(), cur[1])
            pen.line(p)
            cur, last_ctrl = p, None
        elif c == "V":
            p = (cur[0], (cur[1] if rel else 0.0) + num())
            pen.line(p)
            cur, last_ctrl = p, None
        elif c == "C":
            b = (ox + num(), oy + num())
            cc = (ox + num(), oy + num())
            p = (ox + num(), oy + num())
            pen.cubic(cur, b, cc, p)
            cur, last_ctrl = p, cc
        elif c == "S":
            b = (2 * cur[0] - last_ctrl[0], 2 * cur[1] - last_ctrl[1]) if last_cmd in ("C", "S") and last_ctrl else cur
            cc = (ox + num(), oy + num())
            p = (ox + num(), oy + num())
            pen.cubic(cur, b, cc, p)
            cur, last_ctrl = p, cc
        elif c in ("Q", "T"):
            if c == "Q":
                q = (ox + num(), oy + num())
            else:
                q = (2 * cur[0] - last_ctrl[0], 2 * cur[1] - last_ctrl[1]) if last_cmd in ("Q", "T") and last_ctrl else cur
            p = (ox + num(), oy + num())
            b = (cur[0] + 2 / 3 * (q[0] - cur[0]), cur[1] + 2 / 3 * (q[1] - cur[1]))
            cc = (p[0] + 2 / 3 * (q[0] - p[0]), p[1] + 2 / 3 * (q[1] - p[1]))
            pen.cubic(cur, b, cc, p)
            cur, last_ctrl = p, q
        elif c == "A":
            rx, ry, phi = num(), num(), num()
            large, sweep = flag(), flag()
            p = (ox + num(), oy + num())
            for seg in arc_to_cubics(cur, rx, ry, phi, large, sweep, p):
                pen.cubic(*seg)
            cur, last_ctrl = p, None
        else:
            raise ValueError(f"unsupported path command {cmd}")
        last_cmd = c
    pen.end(False)
    return pen.done


def circle_path(cx, cy, r):
    return f"M{cx - r} {cy}A{r} {r} 0 1 0 {cx + r} {cy}A{r} {r} 0 1 0 {cx - r} {cy}Z"


# ---- Optical alignment (24x24 grid) ---------------------------------------------------------------------------------

def _poly_area_centroid(pts):
    n = len(pts)
    if n < 3:
        return 0.0, 12.0, 12.0
    a2 = cx = cy = 0.0
    for i in range(n):
        x0, y0 = pts[i]
        x1, y1 = pts[(i + 1) % n]
        cross = x0 * y1 - x1 * y0
        a2 += cross
        cx += (x0 + x1) * cross
        cy += (y0 + y1) * cross
    if abs(a2) < 1e-9:
        return 0.0, 12.0, 12.0
    return 0.5 * a2, cx / (3.0 * a2), cy / (3.0 * a2)


def _point_in_poly(p, pts):
    x, y = p
    inside = False
    n = len(pts)
    j = n - 1
    for i in range(n):
        xi, yi = pts[i]
        xj, yj = pts[j]
        if ((yi > y) != (yj > y)) and (x < (xj - xi) * (y - yi) / (yj - yi + 1e-18) + xi):
            inside = not inside
        j = i
    return inside


def _convex_hull_area(points):
    pts = sorted(set((round(x, 4), round(y, 4)) for x, y in points))
    if len(pts) < 3:
        return 0.0

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    lower = []
    for p in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    upper = []
    for p in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    area, _, _ = _poly_area_centroid(lower[:-1] + upper[:-1])
    return abs(area)


def measure_layers(layers):
    """Analytical inked bounding box, convex-hull optical diameter, and ink-mass centroid on the 24x24 grid."""
    min_x = min_y = 1e9
    max_x = max_y = -1e9
    hull_pts = []
    total_w = sum_cx = sum_cy = 0.0
    for outlines, fill, stroke, even_odd, rel in layers:
        pad = rel if stroke else 0.0
        diag = pad * 0.70710678
        for pts, _ in outlines:
            for x, y in pts:
                min_x = min(min_x, x - pad)
                min_y = min(min_y, y - pad)
                max_x = max(max_x, x + pad)
                max_y = max(max_y, y + pad)
                if pad > 0.0:
                    hull_pts.extend((
                        (x - pad, y), (x + pad, y), (x, y - pad), (x, y + pad),
                        (x - diag, y - diag), (x + diag, y - diag), (x - diag, y + diag), (x + diag, y + diag),
                    ))
                else:
                    hull_pts.append((x, y))
        if fill:
            if even_odd and len(outlines) > 1:
                polys = [(pts, *_poly_area_centroid(pts)) for pts, _ in outlines if len(pts) >= 3]
                for i, (pts, sa, pcx, pcy) in enumerate(polys):
                    depth = sum(1 for j, (other, _, _, _) in enumerate(polys) if i != j and _point_in_poly(pts[0], other))
                    a = (1.0 if depth % 2 == 0 else -1.0) * abs(sa)
                    total_w += a
                    sum_cx += a * pcx
                    sum_cy += a * pcy
            else:
                layer_w = layer_cx = layer_cy = 0.0
                abs_w = abs_cx = abs_cy = 0.0
                for pts, _ in outlines:
                    sa, pcx, pcy = _poly_area_centroid(pts)
                    layer_w += sa
                    layer_cx += sa * pcx
                    layer_cy += sa * pcy
                    aa = abs(sa)
                    abs_w += aa
                    abs_cx += aa * pcx
                    abs_cy += aa * pcy
                if abs(layer_w) > 1e-6:
                    sign = 1.0 if layer_w > 0.0 else -1.0
                    total_w += sign * layer_w
                    sum_cx += sign * layer_cx
                    sum_cy += sign * layer_cy
                elif abs_w > 1e-6:
                    total_w += abs_w
                    sum_cx += abs_cx
                    sum_cy += abs_cy
        if stroke:
            sw = 2.0 * rel
            for pts, closed in outlines:
                n = len(pts)
                segs = n if closed else n - 1
                for i in range(segs):
                    x0, y0 = pts[i]
                    x1, y1 = pts[(i + 1) % n]
                    a = math.hypot(x1 - x0, y1 - y0) * sw
                    total_w += a
                    sum_cx += a * (x0 + x1) * 0.5
                    sum_cy += a * (y0 + y1) * 0.5
    w = max(0.0, max_x - min_x)
    h = max(0.0, max_y - min_y)
    cx = (min_x + max_x) * 0.5
    cy = (min_y + max_y) * 0.5
    mass_cx = sum_cx / total_w if total_w > 1e-6 else cx
    mass_cy = sum_cy / total_w if total_w > 1e-6 else cy
    return {
        "min_x": min_x, "min_y": min_y, "max_x": max_x, "max_y": max_y,
        "w": w, "h": h, "max_dim": max(w, h), "min_dim": min(w, h),
        "eq_diam": math.sqrt(w * h), "hull_d": math.sqrt(_convex_hull_area(hull_pts)),
        "cx": cx, "cy": cy, "mass_cx": mass_cx, "mass_cy": mass_cy,
    }


def _transform_layers(layers, cx, cy, scale, tx, ty):
    out = []
    for outlines, fill, stroke, even_odd, rel in layers:
        new_outlines = [
            ([(round((x - cx) * scale + cx + tx, 4), round((y - cy) * scale + cy + ty, 4)) for x, y in pts], closed)
            for pts, closed in outlines
        ]
        out.append((new_outlines, fill, stroke, even_odd, rel))
    return out


def _fits_frame(m):
    return (
        m["min_x"] >= OPTICAL_FRAME_MIN
        and m["max_x"] <= OPTICAL_FRAME_MAX
        and m["min_y"] >= OPTICAL_FRAME_MIN
        and m["max_y"] <= OPTICAL_FRAME_MAX
    )


def _clamp_axis_shift(min_v, max_v, c_v, shift):
    if max_v - min_v <= OPTICAL_MAX_SPAN:
        return max(OPTICAL_FRAME_MIN - min_v, min(OPTICAL_FRAME_MAX - max_v, shift))
    return 12.0 - c_v


def calibrate_layers(layers, style):
    """Normalize an icon into the 24x24 optical frame while keeping physical stroke widths constant."""
    m0 = measure_layers(layers)
    if m0["max_dim"] <= 1e-6:
        return layers
    hull_max = OPTICAL_HULL_MAX_OUTLINED if style == "outlined" else OPTICAL_HULL_MAX_FILLED

    def solve_feasible(metric_key, target, lo, hi):
        # Return the largest feasible scale in [lo, hi] whose quantized metric stays <= target.
        for _ in range(24):
            mid = 0.5 * (lo + hi)
            if measure_layers(_transform_layers(layers, m0["cx"], m0["cy"], mid, 0.0, 0.0))[metric_key] <= target:
                lo = mid
            else:
                hi = mid
        return lo

    # Stage 1: soft optical scale & centroid balance (subject to deadbands).
    s = 1.0
    if m0["max_dim"] > OPTICAL_MAX_SPAN:
        s = min(s, solve_feasible("max_dim", OPTICAL_MAX_SPAN, OPTICAL_SCALE_MIN, 1.0))
    if m0["hull_d"] > hull_max:
        s = min(s, solve_feasible("hull_d", hull_max, OPTICAL_SCALE_MIN, 1.0))
    aspect = m0["min_dim"] / m0["max_dim"]
    if s == 1.0 and aspect >= 0.65 and m0["max_dim"] < OPTICAL_FLOOR_MAX:
        s = max(s, solve_feasible("max_dim", OPTICAL_FLOOR_MAX, 1.0, OPTICAL_SCALE_MAX))
    s = max(OPTICAL_SCALE_MIN, min(OPTICAL_SCALE_MAX, s))
    if abs(s - 1.0) < 0.008:
        s = 1.0

    ms = m0 if s == 1.0 else measure_layers(_transform_layers(layers, m0["cx"], m0["cy"], s, 0.0, 0.0))

    def soft_axis_shift(c_v, m_v):
        d_box = c_v - 12.0
        d_mass = m_v - 12.0
        if d_box * d_mass > 0.0:
            # Pull optical center toward 12 without ever overshooting bbox center past 12.
            raw = -0.5 * (d_box + d_mass)
            shift = max(-d_box, min(0.0, raw)) if d_box > 0.0 else min(-d_box, max(0.0, raw))
        else:
            shift = 0.0
        return 0.0 if abs(shift) < 0.02 else shift

    soft_tx = soft_axis_shift(ms["cx"], ms["mass_cx"])
    soft_ty = soft_axis_shift(ms["cy"], ms["mass_cy"])

    # Stage 2: hard [OPTICAL_FRAME_MIN, OPTICAL_FRAME_MAX] envelope after deadbands.
    # Quantized coordinates (4 decimals, including stroke width/2) may never escape [2.0, 22.0].
    def clamp_and_apply(scale, pref_tx, pref_ty):
        base = layers if scale == 1.0 else _transform_layers(layers, m0["cx"], m0["cy"], scale, 0.0, 0.0)
        mb = m0 if scale == 1.0 else measure_layers(base)
        tx = _clamp_axis_shift(mb["min_x"], mb["max_x"], mb["cx"], pref_tx)
        ty = _clamp_axis_shift(mb["min_y"], mb["max_y"], mb["cy"], pref_ty)
        if scale == 1.0 and tx == 0.0 and ty == 0.0:
            return layers, m0
        cand = _transform_layers(layers, m0["cx"], m0["cy"], scale, tx, ty)
        mc = measure_layers(cand)
        if not _fits_frame(mc) and mc["w"] <= OPTICAL_MAX_SPAN and mc["h"] <= OPTICAL_MAX_SPAN:
            # Correct any 1e-4 rounding spill on a fit-width icon without re-applying deadbands.
            adj_x = max(0.0, OPTICAL_FRAME_MIN - mc["min_x"]) - max(0.0, mc["max_x"] - OPTICAL_FRAME_MAX)
            adj_y = max(0.0, OPTICAL_FRAME_MIN - mc["min_y"]) - max(0.0, mc["max_y"] - OPTICAL_FRAME_MAX)
            cand = _transform_layers(layers, m0["cx"], m0["cy"], scale, tx + adj_x, ty + adj_y)
            mc = measure_layers(cand)
        return cand, mc

    out, mc = clamp_and_apply(s, soft_tx, soft_ty)
    if _fits_frame(mc):
        return out

    # Hard shrink (permitted below OPTICAL_SCALE_MIN if needed) to strictly fit [2.0, 22.0].
    _, m_zero = clamp_and_apply(0.0, 0.0, 0.0)
    if not _fits_frame(m_zero):
        raise ValueError(f"icon stroke exceeds [{OPTICAL_FRAME_MIN}, {OPTICAL_FRAME_MAX}] optical frame")
    lo, hi = 0.0, s
    for _ in range(30):
        mid = 0.5 * (lo + hi)
        _, mm = clamp_and_apply(mid, soft_tx, soft_ty)
        if _fits_frame(mm):
            lo = mid
        else:
            hi = mid
    out, mc = clamp_and_apply(lo, soft_tx, soft_ty)
    if not _fits_frame(mc):
        raise ValueError(f"failed to fit icon inside [{OPTICAL_FRAME_MIN}, {OPTICAL_FRAME_MAX}] optical frame")
    return out


def calibrate_sf_weights(weight_layers, style):
    """Normalize a 4-weight SF Symbol family onto the 24x24 optical frame while preserving relative proportions.

    All 4 weights (light, regular, medium, semibold) share the same global scale (`SF_GLOBAL_SCALE`) and the same
    optical scale/centering derived from `regular`, so symbols keep Apple's designed relative sizes (no per-icon
    stretching) and switching weight never shifts the glyph. Only oversized symbols (e.g. wide slash/laptop glyphs)
    are scaled down to fit `[OPTICAL_FRAME_MIN, OPTICAL_FRAME_MAX]` and `OPTICAL_HULL_MAX_*`.
    """
    reg0 = weight_layers["regular"]
    m_reg0 = measure_layers(reg0)
    if m_reg0["max_dim"] <= 1e-6:
        return weight_layers
    hull_max = OPTICAL_HULL_MAX_OUTLINED if style == "outlined" else OPTICAL_HULL_MAX_FILLED

    # 1. Apply uniform global scale and center Regular on (12, 12) for all 4 weights.
    cx0, cy0 = m_reg0["cx"], m_reg0["cy"]
    base = {
        w: _transform_layers(layers, cx0, cy0, SF_GLOBAL_SCALE, 12.0 - cx0, 12.0 - cy0)
        for w, layers in weight_layers.items()
    }
    m_reg = measure_layers(base["regular"])

    # 2. Only shrink (never enlarge) if Regular exceeds OPTICAL_MAX_SPAN or hull_max.
    def solve_feasible(layers, cx, cy, metric_key, target, lo, hi):
        for _ in range(24):
            mid = 0.5 * (lo + hi)
            if measure_layers(_transform_layers(layers, cx, cy, mid, 0.0, 0.0))[metric_key] <= target:
                lo = mid
            else:
                hi = mid
        return lo

    s = 1.0
    if m_reg["max_dim"] > OPTICAL_MAX_SPAN:
        s = min(s, solve_feasible(base["regular"], m_reg["cx"], m_reg["cy"], "max_dim", OPTICAL_MAX_SPAN, 0.1, 1.0))
    if m_reg["hull_d"] > hull_max:
        s = min(s, solve_feasible(base["regular"], m_reg["cx"], m_reg["cy"], "hull_d", hull_max, 0.1, 1.0))

    reg_s = base["regular"] if s == 1.0 else _transform_layers(base["regular"], m_reg["cx"], m_reg["cy"], s, 0.0, 0.0)
    ms = measure_layers(reg_s)

    def soft_axis_shift(c_v, m_v):
        d_box = c_v - 12.0
        d_mass = m_v - 12.0
        if d_box * d_mass > 0.0:
            raw = -0.5 * (d_box + d_mass)
            shift = max(-d_box, min(0.0, raw)) if d_box > 0.0 else min(-d_box, max(0.0, raw))
        else:
            shift = 0.0
        return 0.0 if abs(shift) < 0.02 else shift

    tx = _clamp_axis_shift(ms["min_x"], ms["max_x"], ms["cx"], soft_axis_shift(ms["cx"], ms["mass_cx"]))
    ty = _clamp_axis_shift(ms["min_y"], ms["max_y"], ms["cy"], soft_axis_shift(ms["cy"], ms["mass_cy"]))

    # 3. Apply shared (s, tx, ty) to all weights, then enforce hard [2.0, 22.0] frame per weight.
    result = {}
    for w, layers in base.items():
        cand = _transform_layers(layers, m_reg["cx"], m_reg["cy"], s, tx, ty)
        mc = measure_layers(cand)
        if not _fits_frame(mc):
            if mc["w"] <= OPTICAL_MAX_SPAN and mc["h"] <= OPTICAL_MAX_SPAN:
                adj_x = max(0.0, OPTICAL_FRAME_MIN - mc["min_x"]) - max(0.0, mc["max_x"] - OPTICAL_FRAME_MAX)
                adj_y = max(0.0, OPTICAL_FRAME_MIN - mc["min_y"]) - max(0.0, mc["max_y"] - OPTICAL_FRAME_MAX)
                cand = _transform_layers(cand, 12.0, 12.0, 1.0, adj_x, adj_y)
                mc = measure_layers(cand)
            if not _fits_frame(mc):
                lo, hi = 0.1, 1.0
                for _ in range(28):
                    mid = 0.5 * (lo + hi)
                    trial = _transform_layers(cand, mc["cx"], mc["cy"], mid, 12.0 - mc["cx"], 12.0 - mc["cy"])
                    if _fits_frame(measure_layers(trial)):
                        lo = mid
                    else:
                        hi = mid
                cand = _transform_layers(cand, mc["cx"], mc["cy"], lo, 12.0 - mc["cx"], 12.0 - mc["cy"])
                mc = measure_layers(cand)
            if not _fits_frame(mc):
                raise ValueError(f"SF symbol ({w}) failed to fit [{OPTICAL_FRAME_MIN}, {OPTICAL_FRAME_MAX}]")
        result[w] = cand
    return result


# ---- Central Icons React modules ------------------------------------------------------------------------------------

ELEMENT = re.compile(r'createElement\("([a-z]+)",\{([^{}]*)\}')
ATTR = re.compile(r'(\w+):(?:"([^"]*)"|([-\d.]+))')


def read_layers(module):
    """The drawn elements of one icon's index.mjs: those after the svg wrapper (which carries maskId)."""
    src = module.read_text(encoding="utf-8")  # (the modules carry UTF-8, e.g. a title's emoji)
    at = src.rfind('maskId:"')
    if at < 0:
        raise ValueError("no icon body")
    layers = []
    for tag, body in ELEMENT.findall(src[at:]):
        attrs = {k: (v if v else n) for k, v, n in ATTR.findall(body)}
        if tag == "path":
            d = attrs["d"]
        elif tag == "circle":
            d = circle_path(float(attrs["cx"]), float(attrs["cy"]), float(attrs["r"]))
        elif tag in ("g", "title"):
            continue
        else:
            raise ValueError(f"unsupported element {tag}")
        fill = attrs.get("fill", "none") not in ("none", "")
        stroke = attrs.get("stroke", "none") not in ("none", "")
        for k in ("opacity", "fillOpacity", "strokeOpacity", "transform"):
            if k in attrs:
                raise ValueError(f"unsupported attribute {k}")
        sw = float(attrs.get("strokeWidth", "2"))
        if not fill and not stroke:
            continue
        outlines = parse_path(d, Outlines())
        if fill:
            outlines = [(pts, True) for pts, _ in outlines if len(pts) >= 3]
        if outlines:
            layers.append((outlines, fill, stroke, attrs.get("fillRule") == "evenodd", sw / 2.0))
    if not layers:
        raise ValueError("empty icon")
    return layers


def pion_shapes(layers):
    lines = []
    for outlines, fill, stroke, even_odd, rel in layers:
        lines.append("      paint::shape_of([")
        for points, closed in outlines:
            values = [repr(float(v)) for pair in points for v in pair]
            lines.append("        (scaled([")
            for i in range(0, len(values), 10):
                lines.append("          " + ", ".join(values[i:i + 10]) + ",")
            lines.append(f"        ], scale), {str(closed).lower()}),")
        params = []
        if fill:
            params.append("fill=ink")
            if even_odd:
                params.append("even_odd=true")
        if stroke:
            params.extend(("stroke=ink", "width=width" if rel == 1.0 else f"width=width * {rel!r}"))
        lines.append("      ], " + ", ".join(params) + "),")
    return lines


HEADER = """\
// Generated by ui/scripts/gen_icon_pack.py. Do not edit and never commit (ui/deps/ is gitignored).
"""

COMMON = """\
// Each generated contour is a fresh array owned by its shape.
fn scaled(points : Array[Double], scale : Double) -> Array[Double] {
  if scale != 1.0 {
    for i in 0..<points.length() {
      points[i] = points[i] * scale
    }
  }
  points
}
"""


def write_lf(path, text):
    """UTF-8 with LF line ends on every host (a Windows locale would write its own code page and CRLF)."""
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def generate(out, outlined, filled):
    src = out / "src"
    src.mkdir(parents=True, exist_ok=True)
    write_lf(
        out / "pion.toml",
        '[package]\nname = "icon_pack"\nversion = "0.1.0"\n'
        + 'license = "LicenseRef-Iconists"\n'
        + '\n[dependencies]\npaint = { path = "../invar/packages/paint" }\n'
    )
    lines = [HEADER]
    rows = read_map()
    lines += [
        "// Central Icons by Iconists (https://iconists.co/central), round-outlined / round-filled, radius 2, stroke 2:",
        "// licensed to AFK for Zan's own builds; not to be redistributed as icons. Names: ui/scripts/icon_map.txt.",
        'import "paint"',
        "",
        COMMON,
        'pub fn pack_name() -> String {\n  "central"\n}',
        "",
        "/// Central draws a 2-unit stroke where invar's Regular weight draws 1.75.",
        "pub fn pack_stroke_ratio() -> Double {\n  2.0 / 1.75\n}",
        "",
        "pub fn pack_names() -> Array[String] {",
        "  [",
        *[f"    {json.dumps(n)}," for n, _, _ in rows],
        "  ]",
        "}",
        "",
        "pub fn pack_shapes(name : String, scale : Double, ink : Int64, width : Double) -> Option[Array[paint::Shape]] {",
        "  match name {",
    ]
    for name, comp, style in rows:
        module = (outlined if style == "outlined" else filled) / comp / "index.mjs"
        try:
            layers = calibrate_layers(read_layers(module), style)
        except (ValueError, KeyError, OSError) as error:
            raise SystemExit(f"{name} ({comp}, {style}): {error}")
        lines.append(f'    "{name}" => Some([')
        lines += pion_shapes(layers)
        lines.append("    ])")
    lines += [
        "    _ => None",
        "  }",
        "}",
        "",
        "pub fn pack_shapes_weighted(name : String, scale : Double, ink : Int64, width : Double, weight : Int) -> Option[Array[paint::Shape]] {",
        "  let _ = weight",
        "  pack_shapes(name, scale, ink, width)",
        "}",
        "",
    ]
    write_lf(src / "pack.pion", "\n".join(lines))


def _sf_layers_from_svg(d):
    outlines = parse_path(d, Outlines())
    outlines = [(pts, True) for pts, _ in outlines if len(pts) >= 3]
    if not outlines:
        raise ValueError("empty SF symbol path")
    return [(outlines, True, False, False, 1.0)]


def generate_sfsymbols(out, sf_json_path):
    src = out / "src"
    src.mkdir(parents=True, exist_ok=True)
    write_lf(
        out / "pion.toml",
        '[package]\nname = "icon_pack"\nversion = "0.1.0"\n'
        + 'license = "LicenseRef-Apple-SF-Symbols"\n'
        + '\n[dependencies]\npaint = { path = "../invar/packages/paint" }\n'
    )
    payload = json.loads(Path(sf_json_path).read_text(encoding="utf-8"))
    sym_data = payload["symbols"]
    rows = read_sf_map()

    # Calibrate each (name, sym, style) across all 4 weights.
    calibrated = {}
    for name, sym, style in rows:
        if sym not in sym_data:
            raise SystemExit(f"{name} ({sym}): missing from {sf_json_path}")
        try:
            raw_weights = {w: _sf_layers_from_svg(sym_data[sym][w]) for w in SF_WEIGHTS}
            calibrated[name] = calibrate_sf_weights(raw_weights, style)
        except (ValueError, KeyError) as error:
            raise SystemExit(f"{name} ({sym}, {style}): {error}")

    pack_lines = [
        HEADER,
        "// Apple SF Symbols (macOS build host only, generated via SwiftUI ImageRenderer + CoreGraphics PDF scanner):",
        "// licensed by Apple strictly for software running on Apple platforms; never committed. Names: ui/scripts/icon_map_sf.txt.",
        'import "paint"',
        "",
        COMMON,
        'pub fn pack_name() -> String {\n  "sfsymbols"\n}',
        "",
        "/// SF Symbols are filled outlines (no stroke scaling needed); ratio is 1.0 so stroke-based weight selection matches.",
        "pub fn pack_stroke_ratio() -> Double {\n  1.0\n}",
        "",
        "pub fn pack_names() -> Array[String] {",
        "  [",
        *[f"    {json.dumps(n)}," for n, _, _ in rows],
        "  ]",
        "}",
        "",
        "pub fn pack_shapes_weighted(name : String, scale : Double, ink : Int64, width : Double, weight : Int) -> Option[Array[paint::Shape]] {",
        "  let _ = width",
        "  match weight {",
        "    0 => pack_shapes_light(name, scale, ink)",
        "    1 => pack_shapes_regular(name, scale, ink)",
        "    2 => pack_shapes_medium(name, scale, ink)",
        "    _ => pack_shapes_semibold(name, scale, ink)",
        "  }",
        "}",
        "",
        "pub fn pack_shapes(name : String, scale : Double, ink : Int64, width : Double) -> Option[Array[paint::Shape]] {",
        "  let w_idx = if scale > 0.0 {",
        "    let stroke_24 = width / scale",
        "    if stroke_24 < 1.55 { 0 } else if stroke_24 < 1.875 { 1 } else if stroke_24 < 2.125 { 2 } else { 3 }",
        "  } else {",
        "    1",
        "  }",
        "  pack_shapes_weighted(name, scale, ink, width, w_idx)",
        "}",
        "",
    ]
    write_lf(src / "pack.pion", "\n".join(pack_lines))

    for w in SF_WEIGHTS:
        w_lines = [
            HEADER,
            'import "paint"',
            "",
            f"fn pack_shapes_{w}(name : String, scale : Double, ink : Int64) -> Option[Array[paint::Shape]] {{",
            "  match name {",
        ]
        for name, _, _ in rows:
            w_lines.append(f'    "{name}" => Some([')
            w_lines += pion_shapes(calibrated[name][w])
            w_lines.append("    ])")
        w_lines += ["    _ => None", "  }", "}", ""]
        write_lf(src / f"weight_{w}.pion", "\n".join(w_lines))


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--module-lists":
        rows = read_map()
        for style in ("outlined", "filled"):
            components = sorted({comp for _, comp, kind in rows if kind == style})
            for comp in components:
                if not re.fullmatch(r"[a-zA-Z0-9_-]+", comp):
                    raise SystemExit(f"Invalid icon component: {comp}")
            write_lf(Path(sys.argv[2]) / (style + ".list"),
                     "".join(f"package/{comp}/index.mjs\n" for comp in components))
    elif len(sys.argv) == 4 and sys.argv[1] == "--sfsymbols":
        generate_sfsymbols(Path(sys.argv[2]), Path(sys.argv[3]))
    elif len(sys.argv) == 4:
        generate(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]))
    else:
        raise SystemExit(__doc__)
