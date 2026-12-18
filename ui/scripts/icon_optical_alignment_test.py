"""Optical alignment regression tests for ui/scripts/gen_icon_pack.py and ui/scripts/icon_map.txt."""
import importlib.util
import json
import math
import shutil
import statistics
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
ROOT = SCRIPTS.parents[1]

_spec = importlib.util.spec_from_file_location("gen_icon_pack", SCRIPTS / "gen_icon_pack.py")
gen_icon_pack = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gen_icon_pack)


def _rect_outline(x0, y0, x1, y1):
    return [(x0, y0), (x1, y0), (x1, y1), (x0, y1)]


class IconOpticalAlignmentTest(unittest.TestCase):
    def test_icon_map_preserves_chain_link4_and_license_budget(self):
        rows = gen_icon_pack.read_map()
        by_name = {(n, s): c for n, c, s in rows}
        self.assertEqual(by_name.get(("link", "outlined")), "IconChainLink4")
        self.assertEqual(by_name.get(("close", "outlined")), "IconCrossLarge")
        self.assertEqual(by_name.get(("plus", "outlined")), "IconPlusLarge")
        self.assertEqual(by_name.get(("panel-left", "outlined")), "IconSidebarSimpleLeftSquare")
        self.assertEqual(by_name.get(("panel-right", "outlined")), "IconSidebarSimpleRightSquare")
        self.assertEqual(by_name.get(("sidebar", "outlined")), "IconSidebarSimpleLeftSquare")
        self.assertEqual(by_name.get(("sidebar-filled", "filled")), "IconSidebarSimpleLeftSquare")
        for style in ("outlined", "filled"):
            comps = {c for _, c, s in rows if s == style}
            self.assertLessEqual(len(comps), 300)

    def test_calibrate_oversized_stroked_keeps_stroke_width_constant(self):
        # 22x22 inked stroked square (centerline 2..22 + stroke 2 => inked 1..23)
        layers = [([(_rect_outline(2.0, 2.0, 22.0, 22.0), True)], False, True, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "outlined")
        m = gen_icon_pack.measure_layers(cal)
        self.assertLessEqual(m["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN)
        self.assertLessEqual(m["hull_d"], gen_icon_pack.OPTICAL_HULL_MAX_OUTLINED)
        self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)
        self.assertGreaterEqual(m["min_y"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_y"], gen_icon_pack.OPTICAL_FRAME_MAX)
        # Stroke relative width stays untouched (1.0 => constant physical stroke on screen)
        self.assertEqual(cal[0][4], 1.0)
        self.assertAlmostEqual(m["cx"], 12.0, delta=0.05)
        self.assertAlmostEqual(m["cy"], 12.0, delta=0.05)

    def test_calibrate_oversized_filled_fits_safe_frame(self):
        # 24x18 full-bleed filled rectangle (0..24 x 3..21)
        layers = [([(_rect_outline(0.0, 3.0, 24.0, 21.0), True)], True, False, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "filled")
        m = gen_icon_pack.measure_layers(cal)
        self.assertLessEqual(m["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN)
        self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)
        self.assertGreaterEqual(m["min_y"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_y"], gen_icon_pack.OPTICAL_FRAME_MAX)

    def test_calibrate_centers_offcenter_symmetric_glyph(self):
        # Symmetric 16x16 box shifted +0.8 in y
        layers = [([(_rect_outline(5.0, 5.8, 19.0, 19.8), True)], False, True, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "outlined")
        m = gen_icon_pack.measure_layers(cal)
        self.assertAlmostEqual(m["cx"], 12.0, delta=0.05)
        self.assertAlmostEqual(m["cy"], 12.0, delta=0.05)

    def test_calibrate_preserves_play_triangle_optical_balance(self):
        # Right-pointing play triangle: bbox center is 13.25 (+1.25) while area centroid is 10.5 (-1.5) -> opposite signs.
        tri = [(5.0, 3.0), (21.5, 12.0), (5.0, 21.0)]
        layers = [([(tri, True)], True, False, False, 1.0)]
        m0 = gen_icon_pack.measure_layers(layers)
        cal = gen_icon_pack.calibrate_layers(layers, "filled")
        m1 = gen_icon_pack.measure_layers(cal)
        # Must NOT drag the triangle left into visual imbalance (bbox center remains > 12.5)
        self.assertGreater(m1["cx"], 12.5)
        self.assertLess(abs(m1["mass_cx"] - m0["mass_cx"]), 0.5)

    def test_calibrate_does_not_bloat_compact_decorator_chevron(self):
        # 8x14 chevron (min_dim/max_dim = 0.57 < 0.65)
        chev = [(14.5, 18.0), (8.5, 12.0), (14.5, 6.0)]
        layers = [([(chev, False)], False, True, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "outlined")
        m = gen_icon_pack.measure_layers(cal)
        self.assertAlmostEqual(m["h"], 14.0, delta=0.1)
        self.assertLess(abs(m["cx"] - 12.0), 0.3)

    def test_calibrate_deadband_never_breaks_hard_frame_on_small_overshoot(self):
        # Stroked 20.08x16.0 box (1.96..22.04 inked): scale needed (~0.996) sits inside the 0.008 soft deadband.
        layers = [([(_rect_outline(2.96, 5.0, 21.04, 19.0), True)], False, True, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "outlined")
        m = gen_icon_pack.measure_layers(cal)
        self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)
        self.assertGreaterEqual(m["min_y"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_y"], gen_icon_pack.OPTICAL_FRAME_MAX)
        self.assertLessEqual(m["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN)

    def test_calibrate_deadband_never_breaks_hard_frame_on_tiny_shift(self):
        # 18.0x14.0 filled box spilling only 0.01 left of 2.0 (smaller than the 0.02 shift deadband).
        layers = [([(_rect_outline(1.99, 5.0, 19.99, 19.0), True)], True, False, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(layers, "filled")
        m = gen_icon_pack.measure_layers(cal)
        self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)

    def test_calibrate_overrides_soft_scale_floor_when_needed_and_rejects_impossible_stroke(self):
        # 28x16 filled box requires scale <= 20/28 (~0.714 < OPTICAL_SCALE_MIN=0.83) to fit [2.0, 22.0].
        wide = [([(_rect_outline(-2.0, 4.0, 26.0, 20.0), True)], True, False, False, 1.0)]
        cal = gen_icon_pack.calibrate_layers(wide, "filled")
        m = gen_icon_pack.measure_layers(cal)
        self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
        self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)
        self.assertLessEqual(m["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN)

        # Stroke width 21.0 alone exceeds the 20.0 frame even at scale 0: must raise ValueError.
        impossible = [([(_rect_outline(12.0, 12.0, 12.0, 12.0), False)], False, True, False, 10.5)]
        with self.assertRaises(ValueError):
            gen_icon_pack.calibrate_layers(impossible, "outlined")

    def test_nonzero_fill_centroid_subtracts_opposite_winding_hole(self):
        # Outer 4..20 square (CW) with a cutout hole on the right side (14..18, CCW): ink mass must shift left of 12.
        outer = [(4.0, 4.0), (20.0, 4.0), (20.0, 20.0), (4.0, 20.0)]
        hole = [(14.0, 8.0), (14.0, 16.0), (18.0, 16.0), (18.0, 8.0)]
        m = gen_icon_pack.measure_layers([([(outer, True), (hole, True)], True, False, False, 1.0)])
        self.assertLess(m["mass_cx"], 11.5)

    def test_central_pack_all_icons_within_optical_bounds(self):
        # When Central Icons archives or unpacked cache exist locally, validate all mapped icons.
        ver = "1.2.31"
        tgz_dir = ROOT / f"ui/deps/icon_pack_src/{ver}-tgz"
        unpacked = ROOT / f"ui/deps/icon_pack_src/{ver}"
        has_tgz = (tgz_dir / "outlined.tgz").is_file() and (tgz_dir / "filled.tgz").is_file()
        has_unpacked = (unpacked / "outlined/package").is_dir() and (unpacked / "filled/package").is_dir()
        if not has_tgz and not has_unpacked:
            self.skipTest("Central Icons archive not cached in offline environment")

        rows = gen_icon_pack.read_map()
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            if has_unpacked:
                dirs = {"outlined": unpacked / "outlined/package", "filled": unpacked / "filled/package"}
            else:
                dirs = {}
                for style in ("outlined", "filled"):
                    want = {f"package/{comp}/index.mjs" for _, comp, st in rows if st == style}
                    with tarfile.open(tgz_dir / f"{style}.tgz", "r:gz") as tf:
                        tf.extractall(tdp / style, members=[m for m in tf.getmembers() if m.name in want])
                    dirs[style] = tdp / style / "package"

            for name, comp, style in rows:
                layers = gen_icon_pack.read_layers(dirs[style] / comp / "index.mjs")
                cal = gen_icon_pack.calibrate_layers(layers, style)
                m = gen_icon_pack.measure_layers(cal)
                hull_cap = (
                    gen_icon_pack.OPTICAL_HULL_MAX_OUTLINED
                    if style == "outlined"
                    else gen_icon_pack.OPTICAL_HULL_MAX_FILLED
                )
                self.assertLessEqual(m["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN, f"{name} ({comp}): max_dim={m['max_dim']:.4f}")
                self.assertGreaterEqual(m["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN, f"{name} ({comp}): min_x={m['min_x']:.4f}")
                self.assertLessEqual(m["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX, f"{name} ({comp}): max_x={m['max_x']:.4f}")
                self.assertGreaterEqual(m["min_y"], gen_icon_pack.OPTICAL_FRAME_MIN, f"{name} ({comp}): min_y={m['min_y']:.4f}")
                self.assertLessEqual(m["max_y"], gen_icon_pack.OPTICAL_FRAME_MAX, f"{name} ({comp}): max_y={m['max_y']:.4f}")
                self.assertLessEqual(m["hull_d"], hull_cap, f"{name} ({comp}): hull_d={m['hull_d']:.4f}")
                # Whenever bbox and ink mass agree on drift direction, bbox center must not stay far off 12.0.
                for axis, c_v, m_v in (("x", m["cx"], m["mass_cx"]), ("y", m["cy"], m["mass_cy"])):
                    d_box = c_v - 12.0
                    d_mass = m_v - 12.0
                    if d_box * d_mass > 0.0:
                        self.assertLessEqual(
                            abs(d_box),
                            0.55,
                            f"{name} ({comp}): {axis} drift d_box={d_box:+.2f}, d_mass={d_mass:+.2f}",
                        )


    def test_sf_icon_map_matches_central_names_and_styles(self):
        central = gen_icon_pack.read_map()
        sf = gen_icon_pack.read_sf_map()
        self.assertEqual([(n, s) for n, _, s in sf], [(n, s) for n, _, s in central])

    def test_calibrate_sf_weights_preserves_proportions_and_fits_frame(self):
        # Compact symbol (16x16 raw) stays smaller than a full 22x22 symbol (never stretched up to fill).
        small = {w: [([(_rect_outline(0.0, 0.0, 16.0, 16.0), True)], True, False, False, 1.0)] for w in gen_icon_pack.SF_WEIGHTS}
        large = {w: [([(_rect_outline(0.0, 0.0, 22.0, 22.0), True)], True, False, False, 1.0)] for w in gen_icon_pack.SF_WEIGHTS}
        cal_small = gen_icon_pack.calibrate_sf_weights(small, "outlined")
        cal_large = gen_icon_pack.calibrate_sf_weights(large, "outlined")
        ms = gen_icon_pack.measure_layers(cal_small["regular"])
        ml = gen_icon_pack.measure_layers(cal_large["regular"])
        self.assertLess(ms["max_dim"], ml["max_dim"] - 2.0)
        self.assertAlmostEqual(ms["cx"], 12.0, delta=0.05)
        self.assertAlmostEqual(ms["cy"], 12.0, delta=0.05)
        # Oversized wide symbol (32x18 raw) clamps cleanly into [2.0, 22.0] across all 4 weights.
        wide = {w: [([(_rect_outline(-2.0, 0.0, 30.0, 18.0), True)], True, False, False, 1.0)] for w in gen_icon_pack.SF_WEIGHTS}
        cal_wide = gen_icon_pack.calibrate_sf_weights(wide, "filled")
        for w in gen_icon_pack.SF_WEIGHTS:
            mw = gen_icon_pack.measure_layers(cal_wide[w])
            self.assertGreaterEqual(mw["min_x"], gen_icon_pack.OPTICAL_FRAME_MIN)
            self.assertLessEqual(mw["max_x"], gen_icon_pack.OPTICAL_FRAME_MAX)
            self.assertGreaterEqual(mw["min_y"], gen_icon_pack.OPTICAL_FRAME_MIN)
            self.assertLessEqual(mw["max_y"], gen_icon_pack.OPTICAL_FRAME_MAX)
            self.assertLessEqual(mw["max_dim"], gen_icon_pack.OPTICAL_MAX_SPAN)

    @unittest.skipUnless(sys.platform == "darwin" and shutil.which("swift"), "SF Symbols extraction runs on macOS")
    def test_sf_symbols_scale_calibration_and_fill_ratio_audit(self):
        # Extract all 172 mapped SF Symbols across 4 weights and verify:
        # 1. Global scale keeps the 8-icon baseline median max_dim within <= 5% of Central Icons (18.0).
        # 2. Every symbol x weight has healthy filled-area/bbox-area ratio (catches broken SMask cutouts like ladybug.fill).
        with tempfile.TemporaryDirectory() as td:
            sf_json = Path(td) / "sf.json"
            subprocess.run(
                ["swift", str(SCRIPTS / "extract_sf_symbols.swift"), str(SCRIPTS / "icon_map_sf.txt"), str(sf_json)],
                check=True,
                capture_output=True,
                text=True,
            )
            syms = json.loads(sf_json.read_text(encoding="utf-8"))["symbols"]
        sf_rows = gen_icon_pack.read_sf_map()
        sf_by_name = {n: (sym, st) for n, sym, st in sf_rows}

        bench = ("plus", "close", "chevron-left", "arrow-left", "refresh", "panel-left", "search", "trash")
        central_target_median = 18.0
        sf_dims = []
        for n in bench:
            sym, st = sf_by_name[n]
            raw_w = {w: gen_icon_pack._sf_layers_from_svg(syms[sym][w]) for w in gen_icon_pack.SF_WEIGHTS}
            cal = gen_icon_pack.calibrate_sf_weights(raw_w, st)
            sf_dims.append(gen_icon_pack.measure_layers(cal["regular"])["max_dim"])
        sf_median = statistics.median(sf_dims)
        rel_diff = abs(sf_median - central_target_median) / central_target_median
        self.assertLessEqual(
            rel_diff,
            0.05,
            f"SF baseline median {sf_median:.3f} differs from Central {central_target_median:.3f} by {rel_diff * 100:.2f}% (> 5%)",
        )

        # Fill-ratio guard across all 172 x 4 icons:
        # Filled solid icons must have area/bbox >= 0.22 (except wireframe-only SF glyphs without .fill),
        # and outlined icons >= 0.08. Specifically assert ladybug.fill (regression test for SMask overwrite) >= 0.40.
        wireframe_filled_allow = {
            "command-filled", "globe-filled", "search-filled", "sidebar-filled", "sparkles-filled",
            "window-filled", "git-filled", "laptop-filled", "fingerprint-filled", "headphones-filled",
        }
        for name, sym, style in sf_rows:
            for w in gen_icon_pack.SF_WEIGHTS:
                layers = gen_icon_pack._sf_layers_from_svg(syms[sym][w])
                m = gen_icon_pack.measure_layers(layers)
                area = abs(sum(gen_icon_pack._poly_area_centroid(pts)[0] for ol, _, _, _, _ in layers for pts, _ in ol))
                ratio = area / max(1e-6, m["w"] * m["h"])
                if name == "bug-filled":
                    self.assertGreaterEqual(ratio, 0.40, f"bug-filled ({sym}, {w}) fill ratio {ratio:.3f} < 0.40 (SMask cutout regression)")
                floor = 0.08 if (style == "outlined" or name in wireframe_filled_allow) else 0.22
                self.assertGreaterEqual(ratio, floor, f"{name} ({sym}, {w}) fill ratio {ratio:.3f} < {floor}")


if __name__ == "__main__":
    unittest.main()
