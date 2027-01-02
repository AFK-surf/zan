#!/usr/bin/env python3
"""Offline unit tests for check-pr-budget.sh (4a Widevine boundary & 4f Win32 SDK header ordering gates)."""

from __future__ import annotations

import contextlib
import io
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECKER = ROOT / "ui" / "scripts" / "check_win_sdk_headers.py"
DRM_CHECKER = ROOT / "ui" / "scripts" / "check_drm_boundary.py"
sys.path.insert(0, str(CHECKER.parent))
import check_drm_boundary  # noqa: E402
import check_win_sdk_headers  # noqa: E402


def run_checker(files: dict[str, str | bytes]) -> subprocess.CompletedProcess[str]:
    # The synthetic cases call the checker in-process (one interpreter instead of one per case); case 9 still runs
    # it as a separate process on the real repository.
    with tempfile.TemporaryDirectory(prefix="zan_win_hdr_gate_") as td:
        td_path = pathlib.Path(td)
        for rel, content in files.items():
            dst = td_path / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            if isinstance(content, bytes):
                dst.write_bytes(content)
            else:
                dst.write_text(content, encoding="utf-8")
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc = check_win_sdk_headers.main([str(CHECKER), str(td_path)])
        return subprocess.CompletedProcess([str(CHECKER), str(td_path)], rc, stdout.getvalue(), stderr.getvalue())


def main() -> int:
    # 1. Repro #346: <knownfolders.h> / <shlobj.h> before <windows.h> must fail with earliest offending header.
    res = run_checker({
        "engine/overlay/chrome/browser/ui/zan/zan_updater_bridge.cc": (
            "#include <knownfolders.h>\n"
            "#include <shlobj.h>\n"
            "#include <windows.h>\n"
        ),
    })
    assert res.returncode != 0, "expected failure for #346 repro, got rc=0"
    assert "knownfolders.h" in res.stderr, f"expected knownfolders.h in stderr, got: {res.stderr!r}"
    assert "engine/overlay/chrome/browser/ui/zan/zan_updater_bridge.cc" in res.stderr, res.stderr

    # 2. Case-insensitive matching: uppercase <KnownFolders.h> before <Windows.h> fails; <Windows.h> first passes.
    res_bad_case = run_checker({
        "engine/overlay/sub/upper_bad.cc": (
            "#include <KnownFolders.h>\n"
            "#include <Windows.h>\n"
        ),
    })
    assert res_bad_case.returncode != 0, "expected failure for <KnownFolders.h> before <Windows.h>"
    assert "KnownFolders.h" in res_bad_case.stderr, res_bad_case.stderr

    res_ok_case = run_checker({
        "engine/overlay/sub/upper_ok.c": (
            "#include <Windows.h>\n"
            "#include <KnownFolders.h>\n"
            "#include <ShlObj.h>\n"
        ),
    })
    assert res_ok_case.returncode == 0, f"expected pass for uppercase <Windows.h> first, got: {res_ok_case.stderr!r}"

    # 3. Correct ordering (<windows.h> first) passes across .cc/.c/.mm/.h.
    res_ok = run_checker({
        "engine/overlay/ok.cc": "#include <windows.h>\n#include <knownfolders.h>\n#include <shlobj.h>\n",
        "engine/overlay/ok.c": "#include <windows.h>\n#include <d3d11.h>\n#include <dxgi1_6.h>\n",
        "engine/overlay/ok.mm": "#include <windows.h>\n#include <dcomp.h>\n",
        "engine/overlay/ok.h": "#define NOMINMAX\n#include <windows.h>\n#include <shobjidl_core.h>\n",
    })
    assert res_ok.returncode == 0, f"expected pass for valid ordering, got: {res_ok.stderr!r}"

    # 4. Missing <windows.h> with only <objbase.h> must fail across .cc/.c/.mm/.h.
    for ext in ("cc", "c", "mm", "h"):
        res_missing = run_checker({
            f"engine/overlay/missing_win.{ext}": "#include <objbase.h>\n",
        })
        assert res_missing.returncode != 0, f"expected failure for missing <windows.h> in .{ext}"
        assert "objbase.h" in res_missing.stderr, res_missing.stderr

    # 5. Commented-out #include <shlobj.h> (line and block comments) must not false-positive.
    res_comments = run_checker({
        "engine/overlay/comments_only.cc": (
            "// #include <shlobj.h>\n"
            "/*\n"
            " * Example:\n"
            "#include <shlobj.h>\n"
            " */\n"
            'const char* url = "https://example.com/*not-a-comment*/";\n'
        ),
        "engine/overlay/comments_before_win.cc": (
            "// #include <knownfolders.h>\n"
            "/* #include <shlobj.h> */\n"
            "#include <windows.h>\n"
            "#include <shlobj.h>\n"
        ),
    })
    assert res_comments.returncode == 0, f"expected pass for commented includes, got: {res_comments.stderr!r}"

    # 6. Preprocessor branch scoping and full #if/#elif/#else/#endif confluence.
    res_branch_after_endif = run_checker({
        "engine/overlay/branch_after_endif.cc": (
            "#ifdef _DEBUG\n"
            "#include <windows.h>\n"
            "#endif\n"
            "#include <knownfolders.h>\n"
        ),
    })
    assert res_branch_after_endif.returncode != 0, "expected failure when <windows.h> only in #ifdef _DEBUG"
    assert "knownfolders.h" in res_branch_after_endif.stderr, res_branch_after_endif.stderr

    res_branch_else = run_checker({
        "engine/overlay/branch_else.cc": (
            "#ifdef FOO\n"
            "#include <windows.h>\n"
            "#else\n"
            "#include <knownfolders.h>\n"
            "#endif\n"
        ),
    })
    assert res_branch_else.returncode != 0, "expected failure when <windows.h> in #ifdef and dep in #else"
    assert "knownfolders.h" in res_branch_else.stderr, res_branch_else.stderr

    res_branch_confluence_ok = run_checker({
        "engine/overlay/branch_confluence_ok.cc": (
            "#ifdef _DEBUG\n"
            "#include <windows.h>\n"
            "#else\n"
            "#include <windows.h>\n"
            "#endif\n"
            "#include <knownfolders.h>\n"
        ),
    })
    assert res_branch_confluence_ok.returncode == 0, (
        f"expected pass when all #ifdef/#else branches include <windows.h>, got: {res_branch_confluence_ok.stderr!r}"
    )

    res_branch_elif_gap = run_checker({
        "engine/overlay/branch_elif_gap.cc": (
            "#ifdef A\n"
            "#include <windows.h>\n"
            "#elif B\n"
            "// missing windows.h here\n"
            "#else\n"
            "#include <windows.h>\n"
            "#endif\n"
            "#include <knownfolders.h>\n"
        ),
    })
    assert res_branch_elif_gap.returncode != 0, "expected failure when #elif branch omits <windows.h>"
    assert "knownfolders.h" in res_branch_elif_gap.stderr, res_branch_elif_gap.stderr

    res_branch_same = run_checker({
        "engine/overlay/branch_same.cc": (
            "#if BUILDFLAG(IS_WIN)\n"
            "#include <windows.h>\n"
            "#include <knownfolders.h>\n"
            "#endif\n"
        ),
    })
    assert res_branch_same.returncode == 0, f"expected pass for same #if branch, got: {res_branch_same.stderr!r}"

    res_branch_outer = run_checker({
        "engine/overlay/branch_outer.cc": (
            "#include <windows.h>\n"
            "#ifdef FOO\n"
            "#include <knownfolders.h>\n"
            "#else\n"
            "#include <shlobj.h>\n"
            "#endif\n"
        ),
    })
    assert res_branch_outer.returncode == 0, f"expected pass for outer <windows.h>, got: {res_branch_outer.stderr!r}"

    # 7. UTF-8 BOM handling (both valid and reversed order on first line).
    res_bom_ok = run_checker({
        "engine/overlay/bom_ok.cc": b"\xef\xbb\xbf#include <windows.h>\n#include <knownfolders.h>\n",
    })
    assert res_bom_ok.returncode == 0, f"expected pass for UTF-8 BOM valid order, got: {res_bom_ok.stderr!r}"

    res_bom_bad = run_checker({
        "engine/overlay/bom_bad.cc": b"\xef\xbb\xbf#include <knownfolders.h>\n#include <windows.h>\n",
    })
    assert res_bom_bad.returncode != 0, "expected failure for UTF-8 BOM reversed order"
    assert "knownfolders.h" in res_bom_bad.stderr, res_bom_bad.stderr

    # 8. C++ raw strings R"delim(...)delim", double-quoted #include "...", inline block comments, and line splicing.
    res_raw_fake_win = run_checker({
        "engine/overlay/raw_fake_win.cc": (
            'const char* sample = R"delim(\n'
            "#include <windows.h>\n"
            ')delim";\n'
            "#include <knownfolders.h>\n"
        ),
    })
    assert res_raw_fake_win.returncode != 0, "expected failure when <windows.h> is only inside raw string"
    assert "knownfolders.h" in res_raw_fake_win.stderr, res_raw_fake_win.stderr

    res_raw_fake_dep = run_checker({
        "engine/overlay/raw_fake_dep.cc": (
            'const char* sample = u8R"(\n'
            "#include <knownfolders.h>\n"
            ')";\n'
        ),
    })
    assert res_raw_fake_dep.returncode == 0, f"expected pass for raw-string fake dep, got: {res_raw_fake_dep.stderr!r}"

    res_quoted_bad = run_checker({
        "engine/overlay/quoted_bad.cc": (
            '#include "knownfolders.h"\n'
            '#include "windows.h"\n'
        ),
    })
    assert res_quoted_bad.returncode != 0, 'expected failure for quoted "knownfolders.h" before "windows.h"'
    assert "knownfolders.h" in res_quoted_bad.stderr, res_quoted_bad.stderr

    res_quoted_ok = run_checker({
        "engine/overlay/quoted_ok.cc": (
            '#include "windows.h"\n'
            '#include "knownfolders.h"\n'
        ),
    })
    assert res_quoted_ok.returncode == 0, f'expected pass for quoted "windows.h" first, got: {res_quoted_ok.stderr!r}'

    res_inline_comment_bad = run_checker({
        "engine/overlay/inline_comment_bad.cc": (
            '#include /* SDK */ "knownfolders.h"\n'
            '#include "windows.h"\n'
        ),
    })
    assert res_inline_comment_bad.returncode != 0, 'expected failure for #include /* SDK */ "knownfolders.h" before windows.h'
    assert "knownfolders.h" in res_inline_comment_bad.stderr, res_inline_comment_bad.stderr

    res_inline_comment_ok = run_checker({
        "engine/overlay/inline_comment_ok.cc": (
            '#include /* SDK */ "windows.h"\n'
            '#include /* SDK */ "knownfolders.h"\n'
        ),
    })
    assert res_inline_comment_ok.returncode == 0, f"expected pass for inline-commented windows.h first, got: {res_inline_comment_ok.stderr!r}"

    res_multiline_block_bad = run_checker({
        "engine/overlay/multiline_block_bad.cc": (
            "#include /* Windows SDK\n"
            '            dependency */ "knownfolders.h"\n'
            "#include <windows.h>\n"
        ),
    })
    assert res_multiline_block_bad.returncode != 0, "expected failure for multiline block comment before knownfolders.h"
    assert "knownfolders.h" in res_multiline_block_bad.stderr, res_multiline_block_bad.stderr

    res_multiline_block_ok = run_checker({
        "engine/overlay/multiline_block_ok.cc": (
            "#include /* Windows SDK\n"
            '            base */ "windows.h"\n'
            "#include /* Windows SDK\n"
            '            dependency */ "knownfolders.h"\n'
        ),
    })
    assert res_multiline_block_ok.returncode == 0, f"expected pass for multiline block comment windows.h first, got: {res_multiline_block_ok.stderr!r}"

    res_splice_bad = run_checker({
        "engine/overlay/splice_bad.cc": (
            "#include \\\n"
            ' "knownfolders.h"\n'
            '#include "windows.h"\n'
        ),
    })
    assert res_splice_bad.returncode != 0, "expected failure for line-spliced knownfolders.h before windows.h"
    assert "knownfolders.h" in res_splice_bad.stderr, res_splice_bad.stderr

    res_splice_ok = run_checker({
        "engine/overlay/splice_ok.cc": (
            "#include \\\n"
            ' "windows.h"\n'
            "#include \\\n"
            ' "knownfolders.h"\n'
        ),
    })
    assert res_splice_ok.returncode == 0, f"expected pass for line-spliced windows.h first, got: {res_splice_ok.stderr!r}"

    # 9. <windows.h> headers under engine/overlay/ require NOMINMAX before <windows.h> and zero bare std::min/max.
    res_hdr_no_nominmax = run_checker({
        "engine/overlay/win_hdr_bad.h": (
            "#include <windows.h>\n"
            "int clamp_x(int a, int b) { return a < b ? a : b; }\n"
        ),
    })
    assert res_hdr_no_nominmax.returncode != 0, "expected failure for <windows.h> header without NOMINMAX"
    assert "NOMINMAX" in res_hdr_no_nominmax.stderr, res_hdr_no_nominmax.stderr

    res_hdr_bare_minmax = run_checker({
        "engine/overlay/win_hdr_minmax.h": (
            "#define NOMINMAX\n"
            "#include <windows.h>\n"
            "int f(int a, int b) { return std::min(a, b); }\n"
        ),
    })
    assert res_hdr_bare_minmax.returncode != 0, "expected failure for bare std::min( in <windows.h> header"
    assert "bare std::min(" in res_hdr_bare_minmax.stderr, res_hdr_bare_minmax.stderr
    assert "(std::min)" in res_hdr_bare_minmax.stderr, res_hdr_bare_minmax.stderr

    res_hdr_safe = run_checker({
        "engine/overlay/win_hdr_ok.h": (
            "// std::min(a, b) in comment is ignored\n"
            "#ifndef NOMINMAX\n"
            "#define NOMINMAX\n"
            "#endif\n"
            "#include <windows.h>\n"
            'const char* msg = "std::max(a, b)";\n'
            "int f(int a, int b) { return (std::min)(a, b) + (std::max)(a, b); }\n"
        ),
    })
    assert res_hdr_safe.returncode == 0, f"expected pass for NOMINMAX + parenthesized std::min/max: {res_hdr_safe.stderr!r}"

    # Preprocessor branch & #undef tracking for NOMINMAX in <windows.h> headers.
    res_hdr_if0_nominmax = run_checker({
        "engine/overlay/win_hdr_if0.h": (
            "#if 0\n"
            "#define NOMINMAX\n"
            "#endif\n"
            "#include <windows.h>\n"
        ),
    })
    assert res_hdr_if0_nominmax.returncode != 0, "expected failure when NOMINMAX is only inside #if 0"
    assert "NOMINMAX" in res_hdr_if0_nominmax.stderr, res_hdr_if0_nominmax.stderr

    res_hdr_undef_nominmax = run_checker({
        "engine/overlay/win_hdr_undef.h": (
            "#define NOMINMAX\n"
            "#undef NOMINMAX\n"
            "#include <windows.h>\n"
        ),
    })
    assert res_hdr_undef_nominmax.returncode != 0, "expected failure when NOMINMAX is #undef'd before <windows.h>"
    assert "NOMINMAX" in res_hdr_undef_nominmax.stderr, res_hdr_undef_nominmax.stderr

    res_hdr_elif_undef_nominmax = run_checker({
        "engine/overlay/win_hdr_elif_undef.h": (
            "#define NOMINMAX\n"
            "#if defined(_WIN32)\n"
            "#undef NOMINMAX\n"
            "#elif defined(__APPLE__)\n"
            "// NOMINMAX stays defined here\n"
            "#endif\n"
            "#include <windows.h>\n"
        ),
    })
    assert res_hdr_elif_undef_nominmax.returncode != 0, (
        "expected failure when #if branch #undef's NOMINMAX before #elif without #else"
    )
    assert "NOMINMAX" in res_hdr_elif_undef_nominmax.stderr, res_hdr_elif_undef_nominmax.stderr

    # 10. Diff-scoped bare std::min/max gate (--base) catches newly added bare calls in .h/.hpp and non-NOMINMAX .cc/.cpp,
    #     while skipping comments, strings, (std::min)/(std::max), and .cc/.cpp where NOMINMAX is active at that line.
    with tempfile.TemporaryDirectory(prefix="zan_minmax_diff_") as td:
        td_path = pathlib.Path(td)
        subprocess.run(["git", "init", "-q"], cwd=td_path, check=True)
        subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=td_path, check=True)
        subprocess.run(["git", "config", "user.name", "Test"], cwd=td_path, check=True)
        ov = td_path / "engine" / "overlay"
        ov.mkdir(parents=True)
        (ov / "legacy.h").write_text("int old(int a, int b) { return std::min(a, b); }\n", encoding="utf-8")
        (ov / "multi_hunk.cc").write_text(
            "int f(int i) {\n"
            "  return i;\n"
            "}\n"
            "int g(int a, int b) {\n"
            "  return a + b;\n"
            "}\n",
            encoding="utf-8",
        )
        subprocess.run(["git", "add", "."], cwd=td_path, check=True)
        subprocess.run(["git", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", "base"], cwd=td_path, check=True)

        # Adding safe forms (comment, string, parenthesized, NOMINMAX .cc, #ifndef NOMINMAX .cc) passes.
        (ov / "safe.hpp").write_text(
            "// std::min(1, 2)\n"
            'const char* s = "std::max(1, 2)";\n'
            "int ok(int a, int b) { return (std::min)(a, b) + (std::max)(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "nominmax.cc").write_text(
            "#define NOMINMAX\n"
            "#include <windows.h>\n"
            "int ok(int a, int b) { return std::max(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "nominmax_line2.cc").write_text(
            "// File header comment before NOMINMAX (no <windows.h> include)\n"
            "#ifndef NOMINMAX\n"
            "#define NOMINMAX\n"
            "#endif\n"
            "int ok(int a, int b) { return std::max(a, b); }\n",
            encoding="utf-8",
        )
        subprocess.run(["git", "add", "."], cwd=td_path, check=True)
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc_safe = check_win_sdk_headers.main([str(CHECKER), "--base", "HEAD", str(td_path)])
        assert rc_safe == 0, f"expected pass for safe diff forms, got rc={rc_safe}, stderr={stderr.getvalue()!r}"

        # Adding bare std::max( in a header (even with NOMINMAX), non-NOMINMAX .cpp, conditional/undef NOMINMAX .cc,
        # <windows.h> header (reported once), or after an added `++ i;` line (`+++ i;` in diff) must fail.
        (ov / "bad_hdr.h").write_text(
            "#define NOMINMAX\n"
            "int bad(int a, int b) { return std::max(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_src.cpp").write_text(
            "int bad(int a, int b) { return std::min(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_if0_nominmax.cc").write_text(
            "#if 0\n"
            "#define NOMINMAX\n"
            "#endif\n"
            "int bad(int a, int b) { return std::min(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_nonwin_nominmax.cc").write_text(
            "#if !defined(_WIN32)\n"
            "#define NOMINMAX\n"
            "#endif\n"
            "int bad(int a, int b) { return std::max(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_undef_nominmax.cc").write_text(
            "#define NOMINMAX\n"
            "#undef NOMINMAX\n"
            "int bad(int a, int b) { return std::min(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_elif_undef_nominmax.cc").write_text(
            "#define NOMINMAX\n"
            "#if defined(_WIN32)\n"
            "#undef NOMINMAX\n"
            "#elif defined(__APPLE__)\n"
            "// NOMINMAX stays defined here\n"
            "#endif\n"
            "int bad(int a, int b) { return std::min(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "bad_win_hdr.h").write_text(
            "#define NOMINMAX\n"
            "#include <windows.h>\n"
            "int bad(int a, int b) { return std::min(a, b); }\n",
            encoding="utf-8",
        )
        (ov / "multi_hunk.cc").write_text(
            "int f(int i) {\n"
            "++ i;\n"
            "  return i;\n"
            "}\n"
            "int g(int a, int b) {\n"
            "  return std::min(a, b);\n"
            "}\n",
            encoding="utf-8",
        )
        subprocess.run(["git", "add", "."], cwd=td_path, check=True)
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            rc_bad = check_win_sdk_headers.main([str(CHECKER), "--base", "HEAD", str(td_path)])
        assert rc_bad != 0, "expected failure for bare std::min/max in diff"
        err_text = stderr.getvalue()
        assert "engine/overlay/bad_hdr.h:2: bare std::max(" in err_text, err_text
        assert "engine/overlay/bad_src.cpp:1: bare std::min(" in err_text, err_text
        assert "engine/overlay/bad_if0_nominmax.cc:4: bare std::min(" in err_text, err_text
        assert "engine/overlay/bad_nonwin_nominmax.cc:4: bare std::max(" in err_text, err_text
        assert "engine/overlay/bad_undef_nominmax.cc:3: bare std::min(" in err_text, err_text
        assert "engine/overlay/bad_elif_undef_nominmax.cc:7: bare std::min(" in err_text, err_text
        assert err_text.count("engine/overlay/bad_win_hdr.h:3:") == 1, err_text
        assert "engine/overlay/multi_hunk.cc:6: bare std::min(" in err_text, err_text

    # 11. Real repository passes the standalone Win32 SDK header & min/max checker.
    res_repo = subprocess.run(
        [sys.executable, str(CHECKER), str(ROOT)],
        capture_output=True,
        text=True,
    )
    assert res_repo.returncode == 0, f"real repo failed Win32 header check: {res_repo.stderr!r}"

    # 12. i18n glossary consistency gate (check_i18n_glossary.py).
    test_i18n_glossary_gate()

    # 13. Engine module line ratchet & zan_invar_abi.h uint32_t capability bit gate (check_engine_ratchet.py).
    test_engine_ratchet_gate()

    # 14. Rule 4a Widevine boundary gate in check-pr-budget.sh (POSIX).
    ran = 13
    if sys.platform != "win32":
        test_widevine_rule_4a()
        ran = 14

    print(f"CHECK_PR_BUDGET_GATE_PASS ({ran}/{ran} cases)")
    return 0


def test_i18n_glossary_gate() -> None:
    import check_i18n_glossary

    glossary_script = ROOT / "ui" / "scripts" / "check_i18n_glossary.py"

    def write_pion(root: pathlib.Path, rel: str, content: str) -> None:
        p = root / "ui" / "packages" / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")

    wl = {
        "Back": (frozenset({"后退", "返回"}), "nav vs wizard"),
    }

    # 1. Clean glossary (including whitelisted 2-variant polyseme and *_test.pion noise) passes.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_clean_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Reload", "刷新")\n  tr("Back", "后退")\n  tr1("Close {0}", "关闭 {0}", x)\n}\n',
        )
        write_pion(
            root,
            "zan_shell/src/b.pion",
            'fn g() {\n  shell_ui::tr("Reload", "刷新")\n  shell_ui::tr("Back", "返回")\n  shell_ui::tr_for(loc, "Close {0}", "关闭 {0}")\n}\n',
        )
        # *_test.pion must be ignored even if it introduces conflicting translations.
        write_pion(
            root,
            "zan_shell/src/b_test.pion",
            'test "t" {\n  shell_ui::tr("Reload", "重新加载")\n  shell_ui::tr("Back", "第三种")\n}\n',
        )
        assert check_i18n_glossary.find_violations(root, whitelist=wl) == []

    # 2. Single-line conflict must fail red.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_single_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Downloads", "下载")\n  tr("Back", "后退")\n  tr("Back", "返回")\n}\n',
        )
        write_pion(
            root,
            "zan_shell/src/b.pion",
            'fn g() {\n  shell_ui::tr("Downloads", "下载内容")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "'Downloads'" in violations[0] and "CONFLICT:" in violations[0], violations

    # 3. Multi-line tr(\n  "Reload",\n  "重新加载"\n) conflicting with "刷新" must fail red.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_multi_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr(\n    "Reload",\n    "重新加载"\n  )\n  tr("Back", "后退")\n  tr("Back", "返回")\n}\n',
        )
        write_pion(
            root,
            "zan_shell/src/b.pion",
            'fn g() {\n  shell_ui::tr("Reload", "刷新")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "'Reload'" in violations[0] and "CONFLICT:" in violations[0], violations

    # 4. Whitelisted term with a 3rd unapproved translation must fail red.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_third_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("Back", "上一步")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    # 5. Zombie whitelist entry (only 1 or 0 translations in source) must fail red.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_zombie1_") as td:
        root = pathlib.Path(td)
        write_pion(root, "shell_ui/a.pion", 'fn f() {\n  tr("Back", "后退")\n}\n')
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "STALE_WHITELIST:" in violations[0] and "'Back'" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_zombie0_") as td:
        root = pathlib.Path(td)
        write_pion(root, "shell_ui/a.pion", 'fn f() {\n  tr("Reload", "刷新")\n}\n')
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "STALE_WHITELIST:" in violations[0] and "'Back'" in violations[0], violations

    # 6. Unicode/hex escapes (\u{...} and raw-byte \xHH) decode per Pion UTF-8 byte semantics.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_unicode_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("B\\u{61}ck", "上一步")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_hex_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("B\\x61ck", "上一步")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    # Multi-byte UTF-8 via \xHH matches literal UTF-8 ("Save\xE2\x80\xA6" == "Save…").
    with tempfile.TemporaryDirectory(prefix="zan_i18n_hex_utf8_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("Save…", "保存")\n  tr("Save\\xE2\\x80\\xA6", "另存")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "CONFLICT:" in violations[0] and "'Save…'" in violations[0], violations

    # Raw-byte \xHH forming an already-whitelisted Chinese string does not false-positive as a 3rd variant,
    # and non-UTF-8 single byte \xA9 stays distinct from UTF-8 "©" (\xC2\xA9).
    with tempfile.TemporaryDirectory(prefix="zan_i18n_hex_exact_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "\\xE5\\x90\\x8E退")\n  tr("Back", "返回")\n  tr("©", "版权")\n  tr("\\xA9", "其他")\n}\n',
        )
        assert check_i18n_glossary.find_violations(root, whitelist=wl) == []

    # 7. Pion multiline raw strings (#|...), interpolated strings ("...\{...}"), and parenthesized args.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_raw_ok_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  let doc =\n    #|tr("Back", "上一步")\n  tr("Back", "后退")\n  tr("Back", "返回")\n}\n',
        )
        assert check_i18n_glossary.find_violations(root, whitelist=wl) == []

    with tempfile.TemporaryDirectory(prefix="zan_i18n_raw_apos_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  let doc =\n    #|don\'t\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("Back", "上一步")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_raw_arg_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr(\n    #|Back\n    , "上一步"\n  )\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_interp_str_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  let s = "word=\\{tr("Back", "上一步")}"\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_parens_en_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr(("Back"), "上一步")\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_i18n_parens_zh_") as td:
        root = pathlib.Path(td)
        write_pion(
            root,
            "shell_ui/a.pion",
            'fn f() {\n  tr("Back", "后退")\n  tr("Back", "返回")\n  tr("Back", ("上一步"))\n}\n',
        )
        violations = check_i18n_glossary.find_violations(root, whitelist=wl)
        assert len(violations) == 1 and "WHITELIST_UNAPPROVED_VARIANT:" in violations[0] and "上一步" in violations[0], violations

    # 8. Empty ui/packages/a.pion (0 bilingual calls) with default CLI must trigger STALE_WHITELIST.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_empty_pkg_") as td:
        root = pathlib.Path(td)
        write_pion(root, "a.pion", "fn noop() -> Unit { () }\n")
        res_empty = subprocess.run(
            [sys.executable, str(glossary_script), "--root", str(root)],
            capture_output=True,
            text=True,
        )
        assert res_empty.returncode != 0 and "STALE_WHITELIST:" in res_empty.stderr, res_empty.stderr

    # 9. CLI --root <dir> smoke (red on conflict) + real repo passes green.
    with tempfile.TemporaryDirectory(prefix="zan_i18n_cli_") as td:
        root = pathlib.Path(td)
        write_pion(root, "shell_ui/a.pion", 'fn f() {\n  tr("Reload", "刷新")\n  tr("Reload", "重新加载")\n}\n')
        res_bad = subprocess.run(
            [sys.executable, str(glossary_script), "--root", str(root)],
            capture_output=True,
            text=True,
        )
        assert res_bad.returncode != 0 and "CONFLICT: 'Reload'" in res_bad.stderr, res_bad.stderr

    res_repo = subprocess.run(
        [sys.executable, str(glossary_script), "--root", str(ROOT)],
        capture_output=True,
        text=True,
    )
    assert res_repo.returncode == 0, f"real repo failed i18n glossary check: {res_repo.stderr!r}"


def test_engine_ratchet_gate() -> None:
    import re
    import check_engine_ratchet

    ratchet_script = ROOT / "ui" / "scripts" / "check_engine_ratchet.py"
    zan_rel = pathlib.Path("engine/overlay/chrome/browser/ui/zan")

    def write_zan(root: pathlib.Path, name: str, content: str) -> None:
        p = root / zan_rel / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(content, encoding="utf-8")

    # 1. Real repo passes CLI --root ROOT and prints ENGINE_RATCHET_OK within bounds (never hardcode abi_caps==32).
    res_repo = subprocess.run(
        [sys.executable, str(ratchet_script), "--root", str(ROOT)],
        capture_output=True,
        text=True,
    )
    assert res_repo.returncode == 0, f"real repo failed engine ratchet check: {res_repo.stderr!r}"
    m = re.search(
        r"ENGINE_RATCHET_OK:\s+sidebar=(\d+)/(\d+)\s+sync=(\d+)/(\d+)\s+overlay_total=(\d+)\s+abi_caps=(\d+)/32\s+views_paint=(\d+)/(\d+)\b",
        res_repo.stdout,
    )
    assert m is not None, res_repo.stdout
    sb, sb_max, sy, sy_max, ov_total, abi_caps, vp, vp_max = (int(x) for x in m.groups())
    assert 0 < sb <= sb_max <= check_engine_ratchet.SIDEBAR_MAX_LINES, res_repo.stdout
    assert 0 < sy <= sy_max <= check_engine_ratchet.SYNC_MAX_LINES, res_repo.stdout
    assert ov_total > 0, res_repo.stdout
    assert 1 <= abi_caps <= 32, res_repo.stdout
    assert 0 <= vp <= vp_max == sum(check_engine_ratchet.VIEWS_PAINT_WHITELIST.values()), res_repo.stdout

    # 1b. Synthetic repo without engine/overlay/chrome/browser/ui/zan skips cleanly (exit 0).
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_empty_") as td:
        res_empty = subprocess.run(
            [sys.executable, str(ratchet_script), "--root", td],
            capture_output=True,
            text=True,
        )
        assert res_empty.returncode == 0, f"expected skip exit 0, got: {res_empty.stderr!r}"

    # 1c. Existing zan_invar_abi.h with 0 ZAN_INVAR_CAP_* definitions must fail closed.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_zero_caps_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", "// empty ABI header\n#define ZAN_INVAR_ABI_VERSION 1u\n")
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 1 and "found 0 ZAN_INVAR_CAP_* definitions" in violations[0], violations

    # 1d. Synthetic clean baseline (hex literal, C++14 digit separator, UINT32_C, static_cast,
    #     parenthesized shift, enum, multiline macro with block comment, // ... \ comment, and boundary caps) passes.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_ok_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_sidebar.cc", "int a;\n" * 10044)
        write_zan(root, "zan_invar_sidebar.h", "int b;\n" * 8000)
        write_zan(root, "zan_sync_core.cc", "int c;\n" * 13013)
        write_zan(root, "zan_sync_core.h", "int d;\n" * 10000)
        write_zan(
            root,
            "zan_invar_abi.h",
            "#define ZAN_INVAR_CAP_A 0x0000'0001u // bit 0\n"
            "#define ZAN_INVAR_CAP_B (UINT32_C(1) << (1))\n"
            "#define ZAN_INVAR_CAP_C (static_cast<uint32_t>(1) << (2))\n"
            "#define ZAN_INVAR_CAP_D /* block\n"
            "   comment */ \\\n"
            "   (1u << 3)\n"
            "// spliced comment \\\n"
            "#define ZAN_INVAR_CAP_SPLICED_COMMENTED (1u << 32)\n"
            "enum { ZAN_INVAR_CAP_E = 1u << 4 };\n"
            "constexpr uint32_t kRef = ZAN_INVAR_CAP_A | ZAN_INVAR_CAP_E;\n"
            "#define ZAN_INVAR_CAP_F 0x80000000u\n",
        )
        checked, stats, violations = check_engine_ratchet.check_repo(root)
        assert checked and violations == [], violations
        assert stats["sidebar"] == 18044 and stats["sync"] == 23013 and stats["abi_caps"] == 6, stats

    # 2. zan_invar_sidebar* across .cc + .h, .hpp, and zan_invar_sidebar/ subdir totaling 18,045 lines must fail red.
    for label, files in (
        ("cc_h", {"zan_invar_sidebar.cc": 10045, "zan_invar_sidebar.h": 8000}),
        ("hpp", {"zan_invar_sidebar.cc": 10045, "zan_invar_sidebar_extra.hpp": 8000}),
        ("subdir", {"zan_invar_sidebar.cc": 10045, "zan_invar_sidebar/rows.cc": 8000}),
    ):
        with tempfile.TemporaryDirectory(prefix=f"zan_ratchet_sb_{label}_") as td:
            root = pathlib.Path(td)
            write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
            for rel, count in files.items():
                write_zan(root, rel, "int a;\n" * count)
            checked, _, violations = check_engine_ratchet.check_repo(root)
            assert checked and len(violations) == 1 and "SIDEBAR_RATCHET:" in violations[0], (label, violations)

    # 3. zan_sync_* across .cc + .h, .hpp, and zan_sync/ subdir totaling 23,014 lines must fail red.
    for label, files in (
        ("cc_h", {"zan_sync_core.cc": 13014, "zan_sync_core.h": 10000}),
        ("hpp", {"zan_sync_core.cc": 13014, "zan_sync_extra.hpp": 10000}),
        ("subdir", {"zan_sync_core.cc": 13014, "zan_sync/extra.cc": 10000}),
    ):
        with tempfile.TemporaryDirectory(prefix=f"zan_ratchet_sync_{label}_") as td:
            root = pathlib.Path(td)
            write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
            for rel, count in files.items():
                write_zan(root, rel, "int c;\n" * count)
            checked, _, violations = check_engine_ratchet.check_repo(root)
            assert checked and len(violations) == 1 and "SYNC_RATCHET:" in violations[0], (label, violations)

    # 4. zan_invar_abi.h with shift >= 32, negative shift, 0 mask, > 0xFFFFFFFF, enum/constexpr/brace-init overflows must fail red.
    for label, macro_line in (
        ("shift32", "#define ZAN_INVAR_CAP_OVERFLOW (1u << 32)\n"),
        ("shift_uint32c_32", "#define ZAN_INVAR_CAP_OVERFLOW (UINT32_C(1) << (32))\n"),
        ("shift_static_cast_32", "#define ZAN_INVAR_CAP_OVERFLOW (static_cast<uint32_t>(1) << (32))\n"),
        ("shift_neg", "#define ZAN_INVAR_CAP_NEG (1u << -1)\n"),
        ("zero_mask", "#define ZAN_INVAR_CAP_ZERO 0u\n"),
        ("hex_overflow", "#define ZAN_INVAR_CAP_HEX_OVER 0x100000000ULL\n"),
        ("enum_overflow", "enum { ZAN_INVAR_CAP_OVER = (1u << 32) };\n"),
        ("enum_implicit", "enum { ZAN_INVAR_CAP_IMPLICIT };\n"),
        ("constexpr_std_multiline", "constexpr std::uint32_t\n  ZAN_INVAR_CAP_STD =\n  (1u << 32);\n"),
        ("constexpr_auto", "inline constexpr auto ZAN_INVAR_CAP_AUTO = 1u << 32;\n"),
        ("constexpr_brace_init", "constexpr uint32_t ZAN_INVAR_CAP_BRACE{1u << 32};\n"),
    ):
        with tempfile.TemporaryDirectory(prefix=f"zan_ratchet_{label}_") as td:
            root = pathlib.Path(td)
            write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n" + macro_line)
            checked, _, violations = check_engine_ratchet.check_repo(root)
            assert checked and len(violations) == 1, f"{label}: expected 1 violation, got {violations!r}"

    # 5. Duplicate capability bit (same shift or equivalent hex mask) must fail red.
    for label, abi_src in (
        (
            "dup_shift",
            "#define ZAN_INVAR_CAP_ONE (1u << 5)\n#define ZAN_INVAR_CAP_TWO (1U << 5)\n",
        ),
        (
            "dup_hex",
            "#define ZAN_INVAR_CAP_ONE (1u << 5)\n#define ZAN_INVAR_CAP_TWO 0x20u\n",
        ),
    ):
        with tempfile.TemporaryDirectory(prefix=f"zan_ratchet_{label}_") as td:
            root = pathlib.Path(td)
            write_zan(root, "zan_invar_abi.h", abi_src)
            checked, _, violations = check_engine_ratchet.check_repo(root)
            assert checked and len(violations) == 1 and "conflicts with" in violations[0], (
                f"{label}: expected conflict violation, got {violations!r}"
            )

    # 6. Commented-out ZAN_INVAR_CAP_FAKE = 1u << 32 and *_test.cc / *_unittest.cc must not false-positive.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_ignore_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_sidebar.cc", "int a;\n" * 100)
        write_zan(root, "zan_invar_sidebar_unittest.cc", "int t;\n" * 20000)
        write_zan(root, "zan_invar_sidebar_test.cc", "int t;\n" * 20000)
        write_zan(root, "zan_sync_core_unittest.cc", "int t;\n" * 25000)
        write_zan(root, "zan_sync_core_test.cc", "int t;\n" * 25000)
        write_zan(
            root,
            "zan_invar_abi.h",
            "// ZAN_INVAR_CAP_FAKE = 1u << 32\n"
            "/* #define ZAN_INVAR_CAP_BLOCK_FAKE (1u << 32) */\n"
            "#define ZAN_INVAR_CAP_REAL (1u << 0)\n",
        )
        res_ignore = subprocess.run(
            [sys.executable, str(ratchet_script), str(root)],
            capture_output=True,
            text=True,
        )
        assert res_ignore.returncode == 0, f"expected comments & tests ignored, got: {res_ignore.stderr!r}"
        assert "sidebar=100/18044" in res_ignore.stdout and "sync=0/23013" in res_ignore.stdout and "abi_caps=1/32" in res_ignore.stdout, res_ignore.stdout

    # 7. Missing zan_invar_abi.h inside an existing engine/overlay/chrome/browser/ui/zan/ directory must fail red.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_missing_hdr_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_sidebar.cc", "int a;\n")
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 1 and "missing required ABI capability header" in violations[0], violations

    # 8. zan_invar_bridge.c parity against zan_invar_abi.h:
    #    - swapped bit 30 & bit 31 fails red;
    #    - unknown ZAN_INVAR_CAP_* not in zan_invar_abi.h fails red;
    #    - matching bit definitions pass green.
    bridge_rel = pathlib.Path("ui/packages/zan_shell/src/zan_invar_bridge.c")
    abi_pair = (
        "#define ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN (1u << 30)\n"
        "#define ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN (1u << 31)\n"
    )
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_bridge_swap_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", abi_pair)
        bp = root / bridge_rel
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_text(
            "#define ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN (1u << 31)\n"
            "#define ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN (1u << 30)\n",
            encoding="utf-8",
        )
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 2, violations
        assert all("mismatches zan_invar_abi.h" in v for v in violations), violations

    with tempfile.TemporaryDirectory(prefix="zan_ratchet_bridge_unknown_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", abi_pair)
        bp = root / bridge_rel
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_text(
            "#define ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN (1u << 30)\n"
            "#define ZAN_INVAR_CAP_GHOST (1u << 29)\n",
            encoding="utf-8",
        )
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 1 and "ZAN_INVAR_CAP_GHOST is not defined in zan_invar_abi.h" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_ratchet_bridge_ok_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", abi_pair)
        bp = root / bridge_rel
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_text(abi_pair, encoding="utf-8")
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and violations == [], violations

    # 8b. Explicit missing bridge_source (direct check_abi_caps and check_repo with ui/packages/zan_shell/) fails closed.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_bridge_missing_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", abi_pair)
        missing_bp = root / bridge_rel
        _, violations_direct = check_engine_ratchet.check_abi_caps(
            root / zan_rel / "zan_invar_abi.h",
            bridge_source=missing_bp,
        )
        assert len(violations_direct) == 1 and "missing required ABI bridge source" in violations_direct[0], violations_direct
        (root / "ui" / "packages" / "zan_shell").mkdir(parents=True, exist_ok=True)
        checked, _, violations_repo = check_engine_ratchet.check_repo(root)
        assert checked and len(violations_repo) == 1 and "missing required ABI bridge source" in violations_repo[0], violations_repo

    # 8c. bridge_source enum / const / constexpr ZAN_INVAR_CAP_* definitions are verified against zan_invar_abi.h.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_bridge_nonpp_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", abi_pair)
        bp = root / bridge_rel
        bp.parent.mkdir(parents=True, exist_ok=True)
        bp.write_text(
            "enum { ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN = (1u << 31) };\n"
            "static const uint32_t ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN = (1u << 30);\n",
            encoding="utf-8",
        )
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 2, violations
        assert all("mismatches zan_invar_abi.h" in v for v in violations), violations

    # 9. Views self-painting whitelist ratchet:
    #    - new file outside whitelist with views::Label / OnPaint( fails red;
    #    - whitelisted file exceeding cap (+1) fails red;
    #    - comments/strings and *_test.cc/*_unittest.cc do not false-positive.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_views_new_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
        write_zan(
            root,
            "zan_new_widget.cc",
            "void OnPaint(gfx::Canvas* canvas) { views::Label* lbl = nullptr; }\n",
        )
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 1 and "VIEWS_PAINT_RATCHET:" in violations[0] and "zan_new_widget.cc" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_ratchet_views_over_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
        # zan_compact_curtain.cc cap is 1; 2 hits must fail red.
        write_zan(
            root,
            "zan_compact_curtain.cc",
            "void Draw(gfx::Canvas* a, gfx::Canvas* b) {}\n",
        )
        checked, _, violations = check_engine_ratchet.check_repo(root)
        assert checked and len(violations) == 1 and "VIEWS_PAINT_RATCHET:" in violations[0] and "+1 over" in violations[0], violations

    with tempfile.TemporaryDirectory(prefix="zan_ratchet_views_ignore_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
        write_zan(
            root,
            "zan_clean_helper.cc",
            "// OnPaint(gfx::Canvas* c) views::Label PaintButtonContents(\n"
            'const char* s = "OnPaint( gfx::Canvas views::Label PaintButtonContents(";\n'
            "class Foo : public gfx::CanvasImageSource {};\n",
        )
        write_zan(
            root,
            "zan_clean_helper_unittest.cc",
            "void OnPaint(gfx::Canvas* c) { views::Label* l = nullptr; }\n",
        )
        write_zan(
            root,
            "zan_compact_curtain.cc",
            "void Draw(gfx::Canvas* c) {}\n",
        )
        checked, stats, violations = check_engine_ratchet.check_repo(root)
        assert checked and violations == [] and stats["views_paint"] == 1, (stats, violations)

    # 9b. C++11 raw string anti-false-positive: multiline raw string & JSON raw string must score 0.
    with tempfile.TemporaryDirectory(prefix="zan_ratchet_views_raw_ok_") as td:
        root = pathlib.Path(td)
        write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
        write_zan(
            root,
            "zan_raw_literals.cc",
            'const char* js = R"JS(\n views::Label OnPaint( gfx::Canvas \n)JS";\n'
            'const char* j = R"({"a":"views::Label"})";\n'
            'const char* u8 = u8R"d(PaintButtonContents( OnPaintBackground()d";\n',
        )
        checked, stats, violations = check_engine_ratchet.check_repo(root)
        assert checked and violations == [] and stats["views_paint"] == 0, (stats, violations)

    # 9c. C++11 raw string anti-bypass (quote flip, fake comment opener, raw `)\\\n"` non-splice)
    #     plus whitespace-tolerant `views :: Label` and `OnPaintBackground(` must all fail red.
    for label, body in (
        ("raw_quote_flip", 'const char* s = R"(")"; void OnPaint(gfx::Canvas* c) {}\n'),
        (
            "raw_fake_comment",
            'const char* a = R"("/*)";\n'
            "void OnPaint(gfx::Canvas* c) { views::Label* l = nullptr; }\n"
            'const char* b = R"(*/")";\n',
        ),
        (
            "raw_backslash_nl",
            'const char* k = R"(hello )\\\n"/*)"; void OnPaint(gfx::Canvas* c) {}\n',
        ),
        ("spaced_label", "views :: Label* lbl = nullptr;\n"),
        ("on_paint_bg", "void OnPaintBackground(gfx :: Canvas* c) {}\n"),
    ):
        with tempfile.TemporaryDirectory(prefix=f"zan_ratchet_views_{label}_") as td:
            root = pathlib.Path(td)
            write_zan(root, "zan_invar_abi.h", "#define ZAN_INVAR_CAP_OK (1u << 0)\n")
            write_zan(root, "zan_bypass_probe.cc", body)
            checked, stats, violations = check_engine_ratchet.check_repo(root)
            assert checked and len(violations) == 1 and "VIEWS_PAINT_RATCHET:" in violations[0] and stats["views_paint"] >= 1, (
                label,
                stats,
                violations,
            )


def test_widevine_rule_4a() -> None:
    with tempfile.TemporaryDirectory(prefix="zan_widevine_4a_") as td:
        repo = pathlib.Path(td) / "repo"
        tmp_sub = pathlib.Path(td) / "tmp"
        repo.mkdir()
        tmp_sub.mkdir()
        for rel in (
            "ui/scripts/check-pr-budget.sh",
            "ui/scripts/check_drm_boundary.py",
            "ui/scripts/check_win_sdk_headers.py",
            "ui/scripts/check_retired_name.py",
            "ui/scripts/check_contrast_workarounds.py",
            "ui/scripts/check_macos_platform.py",
            "ui/scripts/check_zan_build_gn.py",
            "ui/scripts/check_i18n_glossary.py",
            "ui/scripts/check_engine_ratchet.py",
            "engine/scripts/patch-manifest.mjs",
            "engine/scripts/patch-manifest.test.mjs",
            "engine/scripts/verify-child-probe-binding.mjs",
            "engine/scripts/engine-build-id.mjs",
            "engine/scripts/gen-args.mjs",
            "engine/patches",
            "engine/overlay",
            "engine/gn",
            "engine/VERSION",
            "engine-manifest.json",
        ):
            src = ROOT / rel
            dst = repo / rel
            if src.is_dir():
                shutil.copytree(src, dst)
            else:
                dst.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src, dst)

        stub_cxx = repo / "stub-cxx"
        stub_cxx.write_text('#!/bin/sh\nif [ "$1" = --version ]; then echo clang; exit 0; fi\nexit 0\n', encoding="utf-8")
        stub_cxx.chmod(0o755)
        (repo / "ui/scripts/sample_stub_test.py").write_text("line1 = 1\nline2 = 2\nline3 = 3\n", encoding="utf-8")
        (repo / "ui/scripts/chromium_test_stubs.py").write_text("stub1 = 1\nstub2 = 2\n", encoding="utf-8")
        (repo / "ui/scripts/updater_wire_parity_test.py").write_text("wire1 = 1\n", encoding="utf-8")

        subprocess.run(["git", "init", "-q"], cwd=repo, check=True)
        subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=repo, check=True)
        subprocess.run(["git", "config", "user.name", "Test"], cwd=repo, check=True)
        subprocess.run(["git", "add", "."], cwd=repo, check=True)
        subprocess.run(
            ["git", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", "base"],
            cwd=repo,
            check=True,
        )
        base_sha = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=repo, text=True).strip()

        env = {
            **os.environ,
            "CXX": str(stub_cxx),
            "TMPDIR": str(tmp_sub),
            "GIT_CONFIG_GLOBAL": "/dev/null",
            "GIT_CONFIG_NOSYSTEM": "1",
            "ZAN_ENGINE_FREEZE": "",
            "EVENT_NAME": "pull_request",
        }

        def run_budget() -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                ["bash", str(repo / "ui/scripts/check-pr-budget.sh"), "--require-base", base_sha],
                cwd=repo,
                env=env,
                capture_output=True,
                text=True,
            )

        def run_widevine() -> subprocess.CompletedProcess[str]:
            stdout, stderr = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
                rc = check_drm_boundary.main([str(DRM_CHECKER), str(repo)])
            return subprocess.CompletedProcess(
                [str(DRM_CHECKER), str(repo)], rc, stdout.getvalue(), stderr.getvalue()
            )

        def reset_repo() -> None:
            subprocess.run(["git", "reset", "--hard", "-q", base_sha], cwd=repo, check=True)
            subprocess.run(["git", "clean", "-fdq"], cwd=repo, check=True)

        # Positive 1: current engine/gn/common.gn with `enable_widevine = true` passes (end-to-end via shell wrapper).
        ok = run_budget()
        assert ok.returncode == 0, f"expected rule 4a pass for enable_widevine = true, got rc={ok.returncode}\n{ok.stderr}"

        # Positive 2: Widevine doc link under docs/ and non-widevine .crx under docs/ are allowed.
        (repo / "docs").mkdir(parents=True, exist_ok=True)
        (repo / "docs" / "note.md").write_text("See https://example.com/widevine-docs for background.\n", encoding="utf-8")
        (repo / "docs" / "sample_ext.crx").write_text("fake-extension\n", encoding="utf-8")
        subprocess.run(["git", "add", "docs/note.md", "docs/sample_ext.crx"], cwd=repo, check=True)
        ok_docs = run_widevine()
        assert ok_docs.returncode == 0, f"expected docs/ widevine URL & non-widevine .crx to pass, got rc={ok_docs.returncode}\n{ok_docs.stderr}"

        # Negative cases: each must be rejected with its specific rule 4a error.
        negatives = [
            ("bundle_widevine_cdm=true", "engine/gn/common.gn", "bundle_widevine_cdm = true\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("host_verification=true", "engine/gn/common.gn", "enable_widevine_cdm_host_verification = true\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("cdm_host_verification=true", "engine/gn/profiles/release.gn", "enable_cdm_host_verification = true\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("cdm_host_verification_paren_true", "engine/gn/profiles/release.gn", "enable_cdm_host_verification = (true)\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("cdm_host_verification_multiline_1", "engine/gn/profiles/release.gn", "enable_cdm_host_verification =\n  1\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("is_chrome_branded=true", "engine/gn/common.gn", "is_chrome_branded = true\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("is_chrome_branded=1", "engine/gn/common.gn", "is_chrome_branded = 1\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("is_chrome_for_testing_branded=true", "engine/gn/profiles/release.gn", "is_chrome_for_testing_branded = true\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("is_chrome_for_testing_branded_paren", "engine/gn/common.gn", "is_chrome_for_testing_branded = (true)\n", True, "ERROR: rule 4a: forbidden GN assignment"),
            ("enable_widevine=false", "engine/gn/common.gn", "enable_widevine = false\n", True, "ERROR: rule 4a: engine/gn/common.gn may only set 'enable_widevine = true'"),
            ("duplicate_enable_widevine", "engine/gn/common.gn", "enable_widevine = true\n", True, "ERROR: rule 4a: duplicate 'enable_widevine = true'"),
            ("custom_cdm_url", "scripts/tmp_url.mjs", "const u = 'https://dl.google.com/widevine-cdm/latest.zip';\n", False, "ERROR: rule 4a: forbidden custom Widevine CDM URL"),
            ("scripts_widevine", "scripts/tmp_wv.mjs", "// fetch widevine cdm\n", False, "ERROR: rule 4a: Widevine reference outside engine/gn/common.gn"),
            ("ui_widevine", "ui/tmp_wv.txt", "widevine\n", False, "ERROR: rule 4a: Widevine reference outside engine/gn/common.gn"),
            ("engine_patch_widevine", "engine/patches/tmp_wv.txt", "enable_widevine = true\n", False, "ERROR: rule 4a: Widevine reference outside engine/gn/common.gn"),
            ("tracked_cdm_binary", "engine/libwidevinecdm.dylib", "fake-binary\n", False, "ERROR: rule 4a: closed-source CDM or binary artifact tracked"),
            ("tracked_non_ascii_binary", "engine/测试_widevine.crx", "fake-crx\n", False, "ERROR: rule 4a: closed-source CDM or binary artifact tracked"),
        ]
        # Verify the full matrix in-process against check_drm_boundary.py, plus one negative end-to-end
        # through check-pr-budget.sh to cover shell wiring and exit-code propagation.
        for label, rel_path, content, append, want_err in negatives:
            reset_repo()
            target = repo / rel_path
            target.parent.mkdir(parents=True, exist_ok=True)
            if append:
                target.write_text(target.read_text(encoding="utf-8") + content, encoding="utf-8")
            else:
                target.write_text(content, encoding="utf-8")
            subprocess.run(["git", "add", rel_path], cwd=repo, check=True)
            res = run_budget() if label == "bundle_widevine_cdm=true" else run_widevine()
            assert res.returncode != 0, f"expected rule 4a to reject {label}, but got rc=0"
            assert want_err in res.stderr, f"expected {want_err!r} in stderr for {label}, got: {res.stderr!r}"

        # Rule 2a stub test ratchet: shrink-only on ui/scripts/*_test.{py,cc.in,inc} and chromium_test_stubs.py,
        # exempting transitional ui/scripts/drm_*_test.py.
        # Negative 1: net line growth on an existing *_test.py must fail.
        reset_repo()
        (repo / "ui/scripts/sample_stub_test.py").write_text("line1 = 1\nline2 = 2\nline3 = 3\nline4 = 4\n", encoding="utf-8")
        res = run_budget()
        assert res.returncode != 0, "expected stub ratchet to reject net growth on sample_stub_test.py"
        assert "ERROR: stub test ratchet violated" in res.stderr, res.stderr

        # Negative 2: net line growth on chromium_test_stubs.py must fail.
        reset_repo()
        (repo / "ui/scripts/chromium_test_stubs.py").write_text("stub1 = 1\nstub2 = 2\nstub3 = 3\n", encoding="utf-8")
        res = run_budget()
        assert res.returncode != 0, "expected stub ratchet to reject net growth on chromium_test_stubs.py"
        assert "ERROR: stub test ratchet violated" in res.stderr, res.stderr

        # Negative 3: adding a new *_test.py file must fail.
        reset_repo()
        (repo / "ui/scripts/new_stub_test.py").write_text("x = 1\n", encoding="utf-8")
        subprocess.run(["git", "add", "ui/scripts/new_stub_test.py"], cwd=repo, check=True)
        res = run_budget()
        assert res.returncode != 0, "expected stub ratchet to reject new_stub_test.py"
        assert "ERROR: stub test ratchet violated" in res.stderr, res.stderr

        # Negative 4: adding a non-ASCII *_test.py must fail (git diff -z avoids path quoting bypass).
        reset_repo()
        (repo / "ui/scripts/测试_stub_test.py").write_text("x = 1\n", encoding="utf-8")
        subprocess.run(["git", "add", "ui/scripts/测试_stub_test.py"], cwd=repo, check=True)
        res = run_budget()
        assert res.returncode != 0, "expected stub ratchet to reject non-ASCII 测试_stub_test.py"
        assert "ERROR: stub test ratchet violated" in res.stderr, res.stderr

        # Positive 1: net shrinkage on sample_stub_test.py + exempted drm_*_test.py & updater_wire_parity_test.py must pass.
        reset_repo()
        (repo / "ui/scripts/sample_stub_test.py").write_text("line1 = 1\nline2 = 2\n", encoding="utf-8")
        (repo / "ui/scripts/drm_transition_test.py").write_text("drm_ok = True\n", encoding="utf-8")
        (repo / "ui/scripts/updater_wire_parity_test.py").write_text("wire1 = 1\nwire2 = 2\n", encoding="utf-8")
        subprocess.run(
            ["git", "add", "ui/scripts/sample_stub_test.py", "ui/scripts/drm_transition_test.py", "ui/scripts/updater_wire_parity_test.py"],
            cwd=repo,
            check=True,
        )
        res = run_budget()
        assert res.returncode == 0, f"expected stub ratchet to allow shrinkage + exempted tests, got rc={res.returncode}\n{res.stderr}"
        assert "LEGACY_HOST_MARKERS=0" in res.stdout.splitlines(), res.stdout

        # Rule 4n: LEGACY-HOST count reporting (non-blocking for future temporary markers) & retired helper guard.
        reset_repo()
        (repo / "ui/tmp_legacy_marker.pion").write_text(
            "// LEGACY-HOST: temporary compat until next host cut. Do not revive arc_legacy_folder_name.\n"
            "fn arc_legacy_folder_name_for_export() -> Unit { () }\n",
            encoding="utf-8",
        )
        subprocess.run(["git", "add", "ui/tmp_legacy_marker.pion"], cwd=repo, check=True)
        res_marker = run_budget()
        assert res_marker.returncode == 0, f"expected rule 4n to allow temporary LEGACY-HOST comment & longer identifier, got rc={res_marker.returncode}\n{res_marker.stderr}"
        assert "LEGACY_HOST_MARKERS=1" in res_marker.stdout.splitlines(), res_marker.stdout
        assert "ui/tmp_legacy_marker.pion:1:" in res_marker.stdout, res_marker.stdout

        reset_repo()
        (repo / "ui/packages/tmp_retired_helper.pion").parent.mkdir(parents=True, exist_ok=True)
        (repo / "ui/packages/tmp_retired_helper.pion").write_text("fn arc_legacy_folder_name() -> Unit { () }\n", encoding="utf-8")
        subprocess.run(["git", "add", "ui/packages/tmp_retired_helper.pion"], cwd=repo, check=True)
        res_retired = run_budget()
        assert res_retired.returncode != 0, "expected rule 4n to reject retired arc_legacy_folder_name helper"
        assert "retired legacy-host fallback helper" in res_retired.stderr, res_retired.stderr

        # Rule 2d: disallow mixing engine/(overlay|patches) with ui/scripts/real_browser/* harness
        # changes unless engine-manifest.json is also updated (offline *_test.py and tests/* exempt).
        def run_budget_args(*extra_args: str) -> subprocess.CompletedProcess[str]:
            return subprocess.run(
                ["bash", str(repo / "ui/scripts/check-pr-budget.sh"), *extra_args],
                cwd=repo,
                env=env,
                capture_output=True,
                text=True,
            )

        overlay_file = "engine/overlay/chrome/browser/ui/zan/zan_invar_mount.h"
        harness_file = "ui/scripts/real_browser/extended_smoke.py"
        harness_unit_test = "ui/scripts/real_browser/extended_smoke_test.py"
        harness_tests_dir_file = "ui/scripts/real_browser/tests/helper.py"

        def touch_overlay() -> None:
            p = repo / overlay_file
            p.write_text(p.read_text(encoding="utf-8") + "// mixed-harness-guard-test\n", encoding="utf-8")
            subprocess.run(["git", "add", overlay_file], cwd=repo, check=True)

        def touch_file(rel: str, content: str) -> None:
            p = repo / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")
            subprocess.run(["git", "add", rel], cwd=repo, check=True)

        def commit_all(msg: str) -> None:
            subprocess.run(
                ["git", "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", msg],
                cwd=repo,
                check=True,
            )

        # Positive 1: pure engine/overlay change passes.
        reset_repo()
        touch_overlay()
        commit_all("pure engine overlay change")
        res_engine_only = run_budget_args("--require-base", "--base", base_sha)
        assert res_engine_only.returncode == 0, f"expected pure engine/overlay change to pass, got rc={res_engine_only.returncode}\n{res_engine_only.stderr}"

        # Positive 2: pure real_browser harness change passes.
        reset_repo()
        touch_file(harness_file, "# extended smoke change\n")
        commit_all("pure real_browser change")
        res_browser_only = run_budget_args("--require-base", base_sha)
        assert res_browser_only.returncode == 0, f"expected pure real_browser change to pass, got rc={res_browser_only.returncode}\n{res_browser_only.stderr}"

        # Positive 3: engine/overlay + real_browser/*_test.py (offline unit test) passes.
        reset_repo()
        touch_overlay()
        touch_file(harness_unit_test, "# offline unit test\n")
        commit_all("engine overlay + real_browser offline unit test")
        res_offline_test = run_budget_args("--require-base", base_sha)
        assert res_offline_test.returncode == 0, f"expected engine + *_test.py to pass, got rc={res_offline_test.returncode}\n{res_offline_test.stderr}"

        # Positive 4: engine/overlay + real_browser/tests/* passes.
        reset_repo()
        touch_overlay()
        touch_file(harness_tests_dir_file, "# offline test helper\n")
        commit_all("engine overlay + real_browser/tests/*")
        res_tests_dir = run_budget_args("--require-base", base_sha)
        assert res_tests_dir.returncode == 0, f"expected engine + real_browser/tests/* to pass, got rc={res_tests_dir.returncode}\n{res_tests_dir.stderr}"

        # Positive 5: engine/overlay + real_browser/README.md (docs) passes.
        reset_repo()
        touch_overlay()
        touch_file("ui/scripts/real_browser/README.md", "# real browser docs\n")
        commit_all("engine overlay + real_browser/README.md")
        res_readme = run_budget_args("--require-base", base_sha)
        assert res_readme.returncode == 0, f"expected engine + real_browser/README.md to pass, got rc={res_readme.returncode}\n{res_readme.stderr}"

        # Positive 6: engine/overlay + real_browser/extended_smoke.py + real desktop artifact switch in engine-manifest.json passes.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke with host cut\n")
        manifest_path = repo / "engine-manifest.json"
        manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest_data["artifacts"]["win32-x64"]["url"] = "0.6.17-m159.0.8154.113/zan-engine-0.6.17-m159.0.8154.113-win32-x64.zip"
        manifest_data["artifacts"]["win32-x64"]["sha256"] = "a" * 64
        manifest_path.write_text(json.dumps(manifest_data, indent=2) + "\n", encoding="utf-8")
        subprocess.run(["git", "add", "engine-manifest.json"], cwd=repo, check=True)
        commit_all("engine overlay + real_browser + real host artifact switch")
        res_with_manifest = run_budget_args("--require-base", base_sha)
        assert res_with_manifest.returncode == 0, f"expected engine + real_browser + real host artifact switch to pass, got rc={res_with_manifest.returncode}\n{res_with_manifest.stderr}"

        # Positive 7: --merge-group skips rule 2d so batching a pure engine PR and a pure real_browser PR is not false-rejected.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke batched in merge queue\n")
        commit_all("merge group batch: engine overlay + real_browser")
        res_mg_batch = run_budget_args("--require-base", "--merge-group", base_sha)
        assert res_mg_batch.returncode == 0, f"expected --merge-group batch to skip rule 2d and pass, got rc={res_mg_batch.returncode}\n{res_mg_batch.stderr}"

        # Negative 1: engine/overlay + real_browser/extended_smoke.py (without engine-manifest.json) MUST fail.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke mixed with engine overlay\n")
        commit_all("mixed engine overlay + real_browser without manifest")
        res_mixed_overlay = run_budget_args("--require-base", base_sha)
        assert res_mixed_overlay.returncode != 0, "expected mixed engine/overlay + real_browser without engine-manifest.json to fail"
        assert "ERROR: PR mixes engine/(overlay|patches) changes with ui/scripts/real_browser/* harness changes without updating engine-manifest.json" in res_mixed_overlay.stderr, res_mixed_overlay.stderr

        # Negative 2: engine/patches + real_browser/extended_smoke.py (without engine-manifest.json) MUST fail in PR mode.
        reset_repo()
        touch_file("engine/patches/9999-test-mixed.patch", "--- a/x\n+++ b/x\n")
        touch_file(harness_file, "# extended smoke mixed with engine patch\n")
        commit_all("mixed engine patches + real_browser without manifest")
        res_mixed_patches = run_budget_args("--require-base", base_sha)
        assert res_mixed_patches.returncode != 0, "expected mixed engine/patches + real_browser without engine-manifest.json to fail"
        assert "ERROR: PR mixes engine/(overlay|patches) changes with ui/scripts/real_browser/* harness changes without updating engine-manifest.json" in res_mixed_patches.stderr, res_mixed_patches.stderr

        # Negative 3: engine/overlay + real_browser/extended_smoke.py + newline-only edit to engine-manifest.json MUST fail.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke with fake newline manifest edit\n")
        manifest_path.write_text(manifest_path.read_text(encoding="utf-8") + "\n", encoding="utf-8")
        subprocess.run(["git", "add", "engine-manifest.json"], cwd=repo, check=True)
        commit_all("mixed + newline-only engine-manifest.json")
        res_newline_manifest = run_budget_args("--require-base", base_sha)
        assert res_newline_manifest.returncode != 0, "expected newline-only engine-manifest.json edit to be rejected"
        assert "did not switch any desktop host artifact url/sha256" in res_newline_manifest.stderr, res_newline_manifest.stderr

        # Negative 4: engine/overlay + real_browser/extended_smoke.py + appVersion-only edit to engine-manifest.json MUST fail.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke with appVersion-only manifest edit\n")
        manifest_data = json.loads(manifest_path.read_text(encoding="utf-8"))
        manifest_data["appVersion"] = "9.9.9"
        manifest_path.write_text(json.dumps(manifest_data, indent=2) + "\n", encoding="utf-8")
        subprocess.run(["git", "add", "engine-manifest.json"], cwd=repo, check=True)
        commit_all("mixed + appVersion-only engine-manifest.json")
        res_appver_manifest = run_budget_args("--require-base", base_sha)
        assert res_appver_manifest.returncode != 0, "expected appVersion-only engine-manifest.json edit to be rejected"
        assert "did not switch any desktop host artifact url/sha256" in res_appver_manifest.stderr, res_appver_manifest.stderr

        # Negative 5: engine/overlay + real_browser/extended_smoke.py + deleting engine-manifest.json MUST fail.
        reset_repo()
        touch_overlay()
        touch_file(harness_file, "# extended smoke with deleted manifest\n")
        subprocess.run(["git", "rm", "-q", "engine-manifest.json"], cwd=repo, check=True)
        commit_all("mixed + deleted engine-manifest.json")
        res_deleted_manifest = run_budget_args("--require-base", base_sha)
        assert res_deleted_manifest.returncode != 0, "expected deleted engine-manifest.json to be rejected"
        assert "engine-manifest.json was removed" in res_deleted_manifest.stderr, res_deleted_manifest.stderr

        # Negative 6: deeper ui/scripts/real_browser/deep/foo_test.py is NOT exempted from rule 2d.
        reset_repo()
        touch_overlay()
        touch_file("ui/scripts/real_browser/deep/foo_test.py", "# nested test not exempt\n")
        commit_all("mixed engine overlay + nested deep/foo_test.py")
        res_nested_test = run_budget_args("--require-base", base_sha)
        assert res_nested_test.returncode != 0, "expected nested ui/scripts/real_browser/deep/foo_test.py not to be exempt"
        assert "ERROR: PR mixes engine/(overlay|patches) changes with ui/scripts/real_browser/* harness changes" in res_nested_test.stderr, res_nested_test.stderr

        # Negative 7: --base argument parsing rejects flag-like values, empty values, and duplicate base refs.
        reset_repo()
        res_bad_base = run_budget_args("--base", "--merge-group", base_sha)
        assert res_bad_base.returncode != 0, "expected --base --merge-group <sha> to fail"
        assert "ERROR: invalid base ref '--merge-group'" in res_bad_base.stderr, res_bad_base.stderr
        res_empty_base = run_budget_args("--base=")
        assert res_empty_base.returncode != 0, "expected --base= to fail"
        assert "ERROR: invalid base ref ''" in res_empty_base.stderr, res_empty_base.stderr
        res_dup_base = run_budget_args("--base", base_sha, base_sha)
        assert res_dup_base.returncode != 0, "expected duplicate base ref to fail"
        assert "ERROR: base ref specified more than once" in res_dup_base.stderr, res_dup_base.stderr


if __name__ == "__main__":
    raise SystemExit(main())
