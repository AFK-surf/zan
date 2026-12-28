#!/usr/bin/env python3
"""Offline unit tests for check_zan_build_gn.py bidirectional BUILD.gn coverage gate."""

from __future__ import annotations

import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECKER = ROOT / "ui" / "scripts" / "check_zan_build_gn.py"
sys.path.insert(0, str(CHECKER.parent))
import check_zan_build_gn  # noqa: E402

ZAN_REL = pathlib.Path("engine/overlay/chrome/browser/ui/zan")


def _make_tree(root: pathlib.Path, build_gn: str, files: list[str]) -> None:
    zan_dir = root / ZAN_REL
    zan_dir.mkdir(parents=True, exist_ok=True)
    (zan_dir / "BUILD.gn").write_text(build_gn, encoding="utf-8")
    for rel in files:
        dst = zan_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text("// stub\n", encoding="utf-8")


class CheckZanBuildGnTest(unittest.TestCase):
    def test_valid_tree_with_platform_conditionals_and_comments_passes(self) -> None:
        build_gn = """
# Comment with fake "ghost.cc" that must be ignored
source_set("zan_hooks") {
  public = [
    "zan_hooks.h", # inline comment with "ghost.h"
  ]
  sources = [ "zan_hooks.cc" ]
  if (is_mac) {
    sources += [
      "zan_backdrop_mac.mm",
      "zan_clip_mac.h",
    ]
    frameworks = [ "AppKit.framework" ]
  } else if (is_win) {
    public += [ "zan_topbar_win.h" ]
    sources += [ "zan_topbar_win.cc" ]
    libs = [ "dwmapi.lib" ]
  } else {
    sources += [ "zan_backdrop_stub.cc" ]
  }
  deps = [ "//base" ]
}
"""
        files = [
            "zan_hooks.h",
            "zan_hooks.cc",
            "zan_backdrop_mac.mm",
            "zan_clip_mac.h",
            "zan_topbar_win.h",
            "zan_topbar_win.cc",
            "zan_backdrop_stub.cc",
        ]
        with tempfile.TemporaryDirectory(prefix="zan_build_gn_ok_") as td:
            root = pathlib.Path(td)
            _make_tree(root, build_gn, files)
            self.assertEqual(check_zan_build_gn.find_violations(root), [])

            entries = check_zan_build_gn.parse_build_gn_declarations(build_gn)
            by_path = {e.path: e for e in entries}
            self.assertEqual(by_path["zan_hooks.h"].conditions, ())
            self.assertEqual(by_path["zan_backdrop_mac.mm"].conditions, ("if (is_mac)",))
            self.assertEqual(by_path["zan_clip_mac.h"].conditions, ("if (is_mac)",))
            self.assertEqual(by_path["zan_topbar_win.h"].conditions, ("if (is_win)",))
            self.assertEqual(by_path["zan_topbar_win.h"].field, "public")
            self.assertEqual(by_path["zan_topbar_win.cc"].conditions, ("if (is_win)",))
            self.assertEqual(by_path["zan_backdrop_stub.cc"].conditions, ("else(if (is_win))",))

    def test_forward_check_fails_when_declared_file_missing_on_disk(self) -> None:
        build_gn = """
source_set("zan") {
  public = [ "exists.h" ]
  sources = [ "exists.cc" ]
  if (is_mac) {
    sources += [ "deleted_mac.mm" ]
  } else if (is_win) {
    sources += [ "deleted_win.cc" ]
  }
}
"""
        with tempfile.TemporaryDirectory(prefix="zan_build_gn_fwd_") as td:
            root = pathlib.Path(td)
            _make_tree(root, build_gn, ["exists.h", "exists.cc"])
            violations = check_zan_build_gn.find_violations(root)
            self.assertEqual(len(violations), 2, violations)
            self.assertTrue(any("deleted_mac.mm" in v and "if (is_mac)" in v for v in violations), violations)
            self.assertTrue(any("deleted_win.cc" in v and "if (is_win)" in v for v in violations), violations)

    def test_reverse_check_fails_for_undeclared_cc_and_h_files(self) -> None:
        build_gn = """
source_set("zan") {
  public = [ "declared.h" ]
  sources = [ "declared.cc" ]
}
"""
        with tempfile.TemporaryDirectory(prefix="zan_build_gn_rev_") as td:
            root = pathlib.Path(td)
            _make_tree(
                root,
                build_gn,
                ["declared.h", "declared.cc", "orphan_policy.h", "orphan_impl.cc", "sub/orphan_mac.mm"],
            )
            violations = check_zan_build_gn.find_violations(root)
            self.assertEqual(len(violations), 3, violations)
            self.assertTrue(any("orphan_policy.h" in v and "not declared" in v for v in violations), violations)
            self.assertTrue(any("orphan_impl.cc" in v and "not declared" in v for v in violations), violations)
            self.assertTrue(any("sub/orphan_mac.mm" in v and "not declared" in v for v in violations), violations)

    def test_ignores_commented_out_declarations_and_non_source_files(self) -> None:
        build_gn = """
source_set("zan") {
  sources = [
    "live.cc",
    # "commented_out.h",
  ]
}
"""
        with tempfile.TemporaryDirectory(prefix="zan_build_gn_cmt_") as td:
            root = pathlib.Path(td)
            _make_tree(root, build_gn, ["live.cc", "commented_out.h"])
            (root / ZAN_REL / "README.md").write_text("docs\n", encoding="utf-8")
            violations = check_zan_build_gn.find_violations(root)
            self.assertEqual(len(violations), 1, violations)
            self.assertIn("commented_out.h", violations[0])
            self.assertIn("not declared", violations[0])

    def test_real_repo_passes(self) -> None:
        self.assertEqual(check_zan_build_gn.find_violations(ROOT), [])
        res = subprocess.run(
            [sys.executable, str(CHECKER), str(ROOT)],
            capture_output=True,
            text=True,
        )
        self.assertEqual(res.returncode, 0, res.stderr)


if __name__ == "__main__":
    unittest.main()
