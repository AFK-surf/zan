import json
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from parity_test import Oracle


class OracleTest(unittest.TestCase):
    def test_concurrent_replay(self):
        with tempfile.TemporaryDirectory() as td, ThreadPoolExecutor(4) as pool:
            folder = Path(td) / "oracle"
            folder.mkdir()
            path = folder / "main.1.json"
            path.write_text(json.dumps({f"value:{i}": [{"value": i, "argv": [str(i)]}] for i in range(100)}))
            oracle = Oracle(folder)

            def visit(i):
                program = oracle.program(str(i), Path(td) / str(i))
                self.assertTrue(oracle.owns(program))
                self.assertEqual(i, oracle.value(str(i)))

            list(pool.map(visit, reversed(range(100))))
            oracle.finish()  # verifies that every queue was consumed
            with self.assertRaises(AssertionError):
                oracle.value("0")
            with self.assertRaisesRegex(AssertionError, "never replayed"):
                Oracle(folder).finish()
            (folder / "main.2.json").write_bytes(path.read_bytes())
            with self.assertRaisesRegex(ValueError, "Duplicate oracle key"):
                Oracle(folder)


if __name__ == "__main__":
    unittest.main()
