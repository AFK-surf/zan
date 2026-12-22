#!/usr/bin/env python3
"""Offline unit tests for check_macos_platform.py redline lint gate."""

from __future__ import annotations

import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECKER = ROOT / "ui" / "scripts" / "check_macos_platform.py"
sys.path.insert(0, str(CHECKER.parent))
import check_macos_platform  # noqa: E402


class CheckMacosPlatformTest(unittest.TestCase):
    def test_allows_safe_platform_usage_shadowing_calls_arithmetic_comments_and_tests(self) -> None:
        with tempfile.TemporaryDirectory(prefix="zan_macos_plat_ok_") as td:
            root = pathlib.Path(td)
            shell_src = root / "ui/packages/zan_shell/src"
            shell_ui = root / "ui/packages/shell_ui"
            shell_src.mkdir(parents=True)
            shell_ui.mkdir(parents=True)

            (shell_src / "good.pion").write_text(
                "fn ok(cond : Bool) -> Bool {\n"
                "  // match ui::platform() and ui::platform() == 1 in comment\n"
                "  /* multiline comment\n"
                "     ui::platform() == 0\n"
                "  */\n"
                '  let doc = "ui::platform() == 0"\n'
                "  let is_mac = proto::keys_are_macos(ui::platform())\n"
                "  let is_win = ui::platform() == 3\n"
                "  let not_win = ui::platform() != 3\n"
                "  let arith = ui::platform() == 1 + 2\n"
                "  let p = ui::platform()\n"
                "  let win_or_linux = p == 3 || p == 5\n"
                "  let normalized = normalize(p) == 0\n"
                "  let call_rhs = p == f(0)\n"
                "  let call_lhs = f(1) == p\n"
                "  let closure_shadow = fn(p : Int) { p == 0 }\n"
                "  let shadowed = if cond {\n"
                "    let p = 0\n"
                "    p == 0\n"
                "  } else {\n"
                "    false\n"
                "  }\n"
                "  is_mac || is_win || not_win || arith || win_or_linux || normalized || call_rhs || call_lhs || closure_shadow(0) || shadowed\n"
                "}\n"
                "fn after_block(cond : Bool) -> Bool {\n"
                "  if cond { let q = ui::platform(); let _ = q }\n"
                "  let q = 0\n"
                "  q == 0\n"
                "}\n",
                encoding="utf-8",
            )
            (shell_ui / "good_test.pion").write_text(
                'test "test files are excluded" {\n'
                "  let _ = match ui::platform() { 0 => true, _ => false }\n"
                "  let _ = ui::platform() == 1\n"
                "}\n",
                encoding="utf-8",
            )
            self.assertEqual(check_macos_platform.find_violations(root), [])

    def test_rejects_raw_macos_checks_multiline_parens_and_bound_vars(self) -> None:
        with tempfile.TemporaryDirectory(prefix="zan_macos_plat_bad_") as td:
            root = pathlib.Path(td)
            shell_src = root / "ui/packages/zan_shell/src"
            shell_ui = root / "ui/packages/shell_ui"
            shell_src.mkdir(parents=True)
            shell_ui.mkdir(parents=True)

            (shell_src / "bad_repro.pion").write_text(
                "fn bad_match() -> Bool {\n"
                "  match ui::platform() { 1 => true, _ => false }\n"
                "}\n"
                "fn bad_zero() -> Bool {\n"
                "  ui::platform() == 0\n"
                "}\n"
                "fn bad_parens() -> Bool {\n"
                "  (ui::platform()) == 0\n"
                "}\n"
                "fn bad_multiline() -> Bool {\n"
                "  ui::platform() ==\n"
                "    0\n"
                "}\n"
                "fn bad_bound() -> Bool {\n"
                "  let p = ui::platform()\n"
                "  let a = p == 0\n"
                "  let b = 1 != p\n"
                "  let c = match p { 0 => true, _ => false }\n"
                "  let d = p == (0)\n"
                "  let e = (1) == p\n"
                "  let _ = fn(p : Int) { p == 0 }\n"
                "  let after_closure = p == 0\n"
                "  a || b || c || d || e || after_closure\n"
                "}\n"
                "fn bad_line_start_lit() -> Bool {\n"
                "  let p = ui::platform()\n"
                "  (1) == p\n"
                "}\n"
                "fn bad_line_start_var() -> Bool {\n"
                "  let p = ui::platform()\n"
                "  (p) == 0\n"
                "}\n"
                "fn bad_line_start_call() -> Bool {\n"
                "  let p = ui::platform()\n"
                "  (ui::platform()) == 0\n"
                "}\n",
                encoding="utf-8",
            )
            (shell_ui / "bad_ui.pion").write_text(
                "fn bad_one() -> Bool {\n"
                "  ui::platform() == 1\n"
                "}\n",
                encoding="utf-8",
            )
            violations = check_macos_platform.find_violations(root)
            self.assertEqual(len(violations), 14, violations)
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:2:", violations[0])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:5:", violations[1])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:8:", violations[2])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:11:", violations[3])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:16:", violations[4])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:17:", violations[5])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:18:", violations[6])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:19:", violations[7])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:20:", violations[8])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:22:", violations[9])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:27:", violations[10])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:31:", violations[11])
            self.assertIn("ui/packages/zan_shell/src/bad_repro.pion:35:", violations[12])
            self.assertIn("ui/packages/shell_ui/bad_ui.pion:2:", violations[13])
            for v in violations:
                self.assertIn("proto::keys_are_macos(ui::platform())", v)

    def test_real_repo_passes(self) -> None:
        self.assertEqual(check_macos_platform.find_violations(ROOT), [])
        res = subprocess.run(
            [sys.executable, str(CHECKER), str(ROOT)],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, res.stderr)


if __name__ == "__main__":
    unittest.main()
