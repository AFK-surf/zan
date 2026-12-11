"""Replay the 0.4.5 layout trace against the current sidebar controls."""
import csv
from itertools import groupby
from pathlib import Path
import shutil
import subprocess
import tempfile

here = Path(__file__).resolve().parent
root = here.parents[3]
subprocess.run(["python3", str(here / "generate.py")], check=True)
with (here / "expected.csv").open() as source:
    rows = list(csv.DictReader(source))
fields = ("child", "visible", "snapshot_width", "expected_inset")
runs = []
for values, samples in groupby(rows, lambda r: tuple(int(r[k]) for k in fields)):
    runs.append("(%d,%d,%d,%d,%d)" % (*values, sum(1 for _ in samples)))

with tempfile.TemporaryDirectory(dir=root / "ui/packages", prefix="legacy_replay_") as tmp:
    package = Path(tmp)
    shutil.copytree(root / "ui/packages/zan_shell", package, dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("out", "target"))
    probe = (here / "replay.pion.in").read_text().replace("TRACE_RUNS", ",\n    ".join(runs))
    (package / "src/legacy_replay_test.pion").write_text(probe)
    subprocess.run(["bash", "ui/scripts/verify-native-ui.sh", "--fast", package.name,
                    "legacy host snapshot frames"], cwd=root, check=True)
