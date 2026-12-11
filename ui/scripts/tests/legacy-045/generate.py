"""Regenerate the original #237 input and reject any change to the golden CSV."""
import argparse
import csv
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--out', type=Path, help='save rebuilt CSV at a new path')
args = parser.parse_args()
with tempfile.TemporaryDirectory() as tmp:
    exe = Path(tmp) / 'frames'
    subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-I', str(here/'include'),
                    str(here/'frames.cc'), '-o', str(exe)], check=True)
    data = subprocess.check_output([str(exe)]).replace(b'\r\n', b'\n')
gold = (here/'expected.csv').read_bytes().replace(b'\r\n', b'\n')
if data != gold or len(list(csv.DictReader(data.decode().splitlines()))) != 1480:
    raise SystemExit('FAIL: regenerated host trace differs from the 1,480 original rows')
if args.out:
    with args.out.open('xb') as f:
        f.write(data)
print('PASS 1480 frames; sha256', hashlib.sha256(data).hexdigest())
