#!/usr/bin/env python3
"""Tests of check_retired_name.py (the retired framework's name only where the allowlist says why)."""
import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import check_retired_name as crn  # noqa: E402

OLD = crn.OLD


class RetiredName(unittest.TestCase):
    def run_check(self, files, entries=None):
        with tempfile.TemporaryDirectory() as td:
            for rel, text in files.items():
                fp = os.path.join(td, rel)
                os.makedirs(os.path.dirname(fp), exist_ok=True)
                with open(fp, "w", encoding="utf-8") as f:
                    f.write(text)
            rels = sorted(files)
            if entries is not None:
                fp = os.path.join(td, crn.ALLOWLIST)
                os.makedirs(os.path.dirname(fp), exist_ok=True)
                with open(fp, "w", encoding="utf-8") as f:
                    f.write(entries if isinstance(entries, str) else json.dumps({"entries": entries}))
                rels.append(crn.ALLOWLIST)
            return [(f, ln) for f, ln, _ in crn.check(td, rels)]

    def test_hits_in_any_case(self):
        self.assertEqual(self.run_check({"a.py": "x\n# " + OLD.upper() + "_X\n", "b.txt": "none\n"}), [("a.py", 2)])

    def test_entries_allow_their_lines_and_stale_ones_fail(self):
        files = {"a.c": '  "' + OLD + '-keep"\n"' + OLD + '-other"\n"' + OLD + '-keep" // ' + OLD + '_new\n'}
        entries = [{"file": "a.c", "text": '"' + OLD + '-keep"', "why": "kept"}, {"file": "b.c", "text": "x", "why": "gone"}]
        # (the whole line, stripped: one only containing it, a new use added to it, is a hit)
        self.assertEqual(self.run_check(files, entries), [("a.c", 2), ("a.c", 3), (crn.ALLOWLIST, 1)])

    def test_broken_allowlist_and_no_whole_file_entry(self):
        self.assertEqual(self.run_check({"a.c": "x\n"}, "{"), [(crn.ALLOWLIST, 1)])
        self.assertEqual(self.run_check({"a.c": OLD + "\n"}, [{"file": "a.c", "text": "*", "why": "all"}]),
                         [(crn.ALLOWLIST, 1)])

    def test_new_files_naming_it_fail(self):
        # A new source line, a new doc line, a new line beside a kept one, and new paths naming it whose contents are
        # clean (a binary one too, whose contents are never read).
        files = {
            "src/new.py": "def f():\n    return " + OLD + "_thing()\n",
            "docs/guide.md": "# Guide\n\nBuilt on " + OLD.upper() + ".\n",
            "keep.c": '"' + OLD + '-keep"\n// ' + OLD + " also does this now\n",
            "src/" + OLD + "_extra/a.py": "x = 1\n",
            "assets/" + OLD.upper() + "-logo.png": "\0 binary, not read\n",
        }
        entries = [{"file": "keep.c", "text": '"' + OLD + '-keep"', "why": "kept"}]
        self.assertEqual(self.run_check(files, entries), [
            ("assets/" + OLD.upper() + "-logo.png", 0), ("docs/guide.md", 3), ("keep.c", 2),
            ("src/" + OLD + "_extra/a.py", 0), ("src/new.py", 2),
        ])

    def test_binary_is_decided_by_content_not_by_name(self):
        # Plain text under a binary-looking name is read; a file with a NUL in its first 8000 bytes is not, whatever the
        # bytes after it say.
        files = {"tests/fixtures/review.pdf": "%PDF-1.4\n% " + OLD + "\n", "logo.png": "text " + OLD + "\n",
                 "real.bin": "\x89PNG\r\n\x1a\n\0\0\0\rIHDR" + "x" * 100 + OLD + "\n",
                 "late.dat": "x" * 9000 + "\0" + OLD + "\n"}
        self.assertEqual(self.run_check(files), [("late.dat", 1), ("logo.png", 1), ("tests/fixtures/review.pdf", 2)])

    def test_repository_is_clean(self):
        self.assertEqual(crn.main(["x", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")]), 0)


if __name__ == "__main__":
    unittest.main()
