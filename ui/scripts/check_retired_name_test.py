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
        entries = [{"file": "a.c", "text": '"' + OLD + '-keep"', "why": "kept"}, {"file": "b.c", "text": "*", "why": "gone"}]
        # (the whole line, stripped: one only containing it, a new use added to it, is a hit)
        self.assertEqual(self.run_check(files, entries), [("a.c", 2), ("a.c", 3), (crn.ALLOWLIST, 1)])

    def test_broken_allowlist(self):
        self.assertEqual(self.run_check({"a.c": "x\n"}, "{"), [(crn.ALLOWLIST, 1)])

    def test_repository_is_clean(self):
        self.assertEqual(crn.main(["x", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")]), 0)


if __name__ == "__main__":
    unittest.main()
