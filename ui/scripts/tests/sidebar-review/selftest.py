#!/usr/bin/env python3
"""Run the frozen positive and negative controls against local Zan Git objects."""
import argparse
import json
from pathlib import Path
import subprocess
import sys

p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--repo',required=True,type=Path)
p.add_argument('--invar',type=Path)
p.add_argument('--chromium-src',type=Path)
p.add_argument('--out',required=True,type=Path)
args=p.parse_args()
args.out.mkdir(parents=True,exist_ok=False)
kit=Path(__file__).resolve().parent
subprocess.run([sys.executable,'-I', str(kit.parent/'legacy-045/generate.py')],check=True)
controls=[
    ('old-host','legacy','5e0c190','2dadbd6',set()),
    ('mixed','presentation','5e0c190','2dadbd6',set()),
    ('fixed-collapse','geometry','5e0c190','82fe204',{'parent-row_width','parent-region_right'}),
    ('pin-reversal','geometry','2dadbd6','5cbb8d1',{'interrupted-pin-region','interrupted-pin-region_right'}),
    ('capture','drag','0169487','b324fb6',{'pointer-saved','pointer-requests','rpc-requests'}),
]
for name,mode,base,head,required_failures in controls:
    out=args.out/name
    command=[sys.executable,'-I',str(kit/'review.py'),'--repo',str(args.repo),'--mode',mode,
             '--base',base,'--head',head,'--out',str(out)]
    if args.invar:command+=['--invar',str(args.invar)]
    if args.chromium_src:command+=['--chromium-src',str(args.chromium_src)]
    result=subprocess.run(command)
    expected_exit=1 if required_failures else 0
    if result.returncode!=expected_exit:
        sys.exit(f'{name}: expected exit {expected_exit}, received {result.returncode}')
    summary=json.loads((out/'summary.json').read_text())
    if not required_failures.issubset(summary['by_rule']):
        sys.exit(f'{name}: missing expected regression signals: {summary}')
    print('CONTROL PASS',name,flush=True)
