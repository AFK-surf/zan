import json
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from parity_test import Oracle


class OracleTest(unittest.TestCase):
    def test_concurrent_record_and_replay(self):
        with tempfile.TemporaryDirectory() as td, ThreadPoolExecutor(4) as pool:
            folder = Path(td) / "oracle"
            oracle = Oracle("record", folder)

            def visit(i):
                path = oracle.program(str(i), Path(td) / str(i))
                self.assertTrue(oracle.owns(path))
                self.assertEqual(i, oracle.value(str(i), lambda: i))

            list(pool.map(visit, reversed(range(100))))
            oracle.save()
            path = folder / "main.1.json"
            keys = list(json.loads(path.read_text()))
            self.assertEqual(keys, sorted(f"value:{i}" for i in range(100)))
            oracle = Oracle("golden", folder)
            list(pool.map(visit, range(100)))
            oracle.save()  # verifies that every queue was consumed
            with self.assertRaises(AssertionError):
                oracle.value("0", lambda: 0)
            (folder / "main.2.json").write_bytes(path.read_bytes())
            with self.assertRaisesRegex(ValueError, "Duplicate oracle key"):
                Oracle("golden", folder)


if __name__ == "__main__":
    unittest.main()
