#!/usr/bin/env python3
"""Run frozen or current M160 sidebar checks without writing to the source checkout."""
import argparse, base64, collections, csv, http.client, json, os, re, secrets, shutil, subprocess, sys, time
import urllib.error, urllib.request
from pathlib import Path
# Isolated Python omits the script directory from the import path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from host import AREA, HERE, read_csv, run_host, write_csv
from paint import legacy_frames, render

def git(repo,*args):
    return subprocess.check_output(['git','-C',str(repo),*args])

def export(repo,ref,dst):
    sha=git(repo,'rev-parse','--verify',ref+'^{commit}').decode().strip()
    dst.mkdir()
    with subprocess.Popen(['git','-C',str(repo),'archive',sha],stdout=subprocess.PIPE) as p:
        subprocess.run(['tar','xf','-','-C',str(dst)],stdin=p.stdout,check=True)
        if p.wait():raise ValueError('git archive failed')
    return sha

def cold_inputs(root):
    """Every pinned Chromium file the tree's patch applier reads, from the one list cold_inputs.mjs derives."""
    listed=subprocess.check_output(['node',str(HERE/'cold_inputs.mjs'),str(root)])
    files=json.loads(listed)
    if not files or not all(isinstance(f,str) and f for f in files):raise ValueError('empty Chromium input list')
    return files

GITILES='https://chromium.googlesource.com/chromium/src/+'
GITHUB_RAW='https://raw.githubusercontent.com/chromium/chromium'

def _check_commit_sha(commit):
    if not isinstance(commit,str) or not re.fullmatch(r'[0-9a-f]{40}',commit):
        raise ValueError(f'engine-manifest.json needs a 40-char lowercase hex chromiumCommit, got {commit!r}')

def fetch(url,attempts=7,decode_base64=True,backoff=1.0,stop_on_404=False):
    for attempt in range(attempts):
        try:
            with urllib.request.urlopen(url,timeout=45) as response:
                raw=response.read()
                data=base64.b64decode(raw,validate=True) if decode_base64 else raw
            if not data:raise ValueError('empty body from upstream')
            return data
        except urllib.error.HTTPError as err:
            if stop_on_404 and err.code==404:raise
            if attempt==attempts-1:raise
            if backoff>0:time.sleep(backoff*(2**attempt))
        except (OSError,ValueError,http.client.HTTPException):
            if attempt==attempts-1:raise
            if backoff>0:time.sleep(backoff*(2**attempt))

def fetch_upstream(commit,rel):
    _check_commit_sha(commit)
    gitiles=os.environ.get('ZAN_GITILES_BASE',GITILES).rstrip('/')
    github_raw=os.environ.get('ZAN_GITHUB_RAW_BASE',GITHUB_RAW).rstrip('/')
    backoff=float(os.environ['ZAN_UPSTREAM_BACKOFF_MS'])/1000.0 if 'ZAN_UPSTREAM_BACKOFF_MS' in os.environ else 1.0
    try:
        return fetch(f'{gitiles}/{commit}/{rel}?format=TEXT',attempts=2,decode_base64=True,backoff=backoff,stop_on_404=True)
    except urllib.error.HTTPError as err:
        if err.code==404:raise
        return fetch(f'{github_raw}/{commit}/{rel}',attempts=3,decode_base64=False,backoff=backoff)
    except (OSError,ValueError,http.client.HTTPException):
        return fetch(f'{github_raw}/{commit}/{rel}',attempts=3,decode_base64=False,backoff=backoff)

def cold(root,out,source,cache,fixture=True):
    manifest=json.loads((root/'engine-manifest.json').read_text())
    commit=manifest['chromiumCommit'];tag=manifest['chromiumVersion']
    _check_commit_sha(commit)
    if fixture and tag!='160.0.8195.19':raise ValueError(f'M160 fixture expects 160.0.8195.19, received {tag}')
    # the tree's own applier: standard patches through patch-manifest.mjs once its manifest says git-apply; before
    # that (no manifest, or a node-entry one such as 355fcb9's) engine/scripts/apply-patches.mjs
    carrier=root/'engine/scripts/patch-manifest.mjs'
    declared_path=root/'engine/patches/manifest.json'
    declared=declared_path.exists() and json.loads(declared_path.read_text()).get('apply',{}).get('kind')=='git-apply'
    files=set(cold_inputs(root))|{str(AREA),'chrome/VERSION'}
    patched=out/'chromium'; patched.mkdir()
    for rel in sorted(files):
        f=patched/rel; f.parent.mkdir(exist_ok=True,parents=True)
        if source:
            if (source/'.git').exists():data=git(source,'show',commit+':'+rel)
            else:data=(source/rel).read_bytes()
        else:
            key=cache/commit/rel
            if not key.exists() or key.stat().st_size==0:
                key.parent.mkdir(parents=True,exist_ok=True)
                part=key.with_name(f'{key.name}.part-{os.getpid()}-{secrets.token_hex(6)}')
                try:
                    part.write_bytes(fetch_upstream(commit,rel))
                    os.replace(part,key)
                finally:
                    part.unlink(missing_ok=True)
            data=key.read_bytes()
        f.write_bytes(data)
    version=dict(l.split('=',1) for l in (patched/'chrome/VERSION').read_text().splitlines() if '=' in l)
    if '.'.join(version[k] for k in ('MAJOR','MINOR','BUILD','PATCH')) != tag:
        raise ValueError('Chromium source version differs from the manifest')
    log_path=out/'cold-patch.log'
    with log_path.open('w') as log:
        command=(['node',str(carrier),'apply','--repo',str(root),'--src',str(patched)] if declared
                 else ['node',str(root/'engine/scripts/apply-patches.mjs'),str(patched)])
        applied=subprocess.run(command,stdout=log,stderr=subprocess.STDOUT)
    if applied.returncode:
        log=log_path.read_text(errors='replace')
        missing=sorted({Path(m).resolve().relative_to(patched.resolve()).as_posix()
                        for m in re.findall(r"ENOENT: no such file or directory, \w+ '([^']+)'",log)
                        if Path(m).resolve().is_relative_to(patched.resolve())})
        if missing:raise ValueError('cold patch read Chromium files missing from the input list: '+', '.join(missing))
        raise ValueError(f'cold patch failed (exit {applied.returncode}); see {log_path}')
    return patched

def check_cold_inputs(repo,ref,out,source):
    """Cold-apply <ref>'s patches to exactly the pinned files the input list names; 0 when the applier finds them all."""
    root=out/'zan'
    sha=export(repo,ref,root)
    files=cold_inputs(root)
    # ZAN_UPSTREAM_CACHE: a <commit>/<path> cache shared with patch-manifest.mjs cold-check (CI keeps it between runs)
    cache=Path(os.environ['ZAN_UPSTREAM_CACHE']) if os.environ.get('ZAN_UPSTREAM_CACHE') else out/'upstream'
    cold(root,out,source,cache,fixture=False)
    summary=dict(mode='cold-inputs',revision=sha,chromium_inputs=len(files))
    (out/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
    print(json.dumps(summary));print('PASS',out)
    return 0

def compare(out,mode,cfg):
    base=out/'base';head=out/'head';fail=[]
    def check(rule,ident,got,want):
        if got!=want:fail.append(dict(rule=rule,sample=ident,actual=str(got),expected=str(want)))
    def keys(rows,columns):
        ans={tuple(r[k] for k in columns):r for r in rows}
        if len(ans)!=len(rows):raise ValueError('duplicate key '+str(columns))
        return ans
    cols=('scenario','stage','frame','platform')
    a=keys(read_csv(base/'paint.csv'),cols); b=keys(read_csv(head/'paint.csv'),cols)
    for k in sorted(a.keys() | b.keys()):
        stage=k[1]; label='/'.join(k)
        fixed=stage in ('collapse','expand','reverse-in','reverse-out')
        if mode in ('legacy','presentation') or fixed:
            if k not in a or k not in b:
                check('visible-frame',label,k in b,k in a);continue
            tracked=('row_width','child_right_gap') if mode=='legacy' else ('region','child','x','row_width','region_right')
            for f in tracked:check('parent-'+f,label,b[k][f],a[k][f])
        if k not in b:continue
        f=b[k]
        if mode=='legacy':
            check('old-host-inset',label,float(f['child_right_gap']),float(f['expected_inset']))
        elif mode=='presentation':
            check('mode-vs-card',label,f['presentation'],'floating' if int(f['flyout']) else 'pinned')
            check('presentation-inset',label,float(f['child_right_gap']),8 if int(f['flyout']) else 2)
        elif stage in ('float','pin'):
            expect=min(int(f['user']),int(f['cap']))-5-8-2
            check('pin-painted-width',label,float(f['row_width']),expect)
    if mode!='legacy':
        af=keys(read_csv(base/'frames.csv'),cols[:3]);bf=keys(read_csv(head/'frames.csv'),cols[:3])
        if set(af)!=set(bf):raise ValueError('different host sample sets')
        for k in af:
            if k[1] in ('collapse','expand','reverse-in','reverse-out'):
                check('fixed-native-visible', '/'.join(k),bf[k]['visible'],af[k]['visible'])
        acols=('user','window','leading','trailing','organizer','panel')
        ar=keys(read_csv(base/'allocation.csv'),acols);br=keys(read_csv(head/'allocation.csv'),acols)
        if set(ar)!=set(br):raise ValueError('different allocation sample sets')
        for k,v in br.items():
            check('fixed-allocation', '/'.join(k),v['actual'],ar[k]['actual'])
            check('expanded-allocation', '/'.join(k),v['forecast'],v['actual'])
        ar=keys(read_csv(base/'pointer.csv'),('case',));br=keys(read_csv(head/'pointer.csv'),('case',))
        for c in cfg['pointer']:
            if c['mode']=='float' and mode!='drag':continue
            k=(c['name'],);v=br[k]
            if c['mode']=='fixed':check('fixed-pointer',c['name'],v,ar[k])
            for f in ('saved','writes','requests'):check('pointer-'+f,c['name'],int(v[f]),c[f])
            check('release-resizing',c['name'],int(v['resizing']),0)
            if c['move'] is not None:check('save-before-release',c['name'],int(v['saved_before_release']),c['user'])
        if mode=='drag':
            for v in read_csv(head/'rpc.csv'):
                for k in ('result','saved','requests'):
                    check('rpc-'+k,str(v['closing']),int(v[k]),0 if k=='requests' else int(v['target']))
    for row in read_csv(head/'sequence.csv'):
        check('legacy-width-sequence',row['platform']+'/'+row['width'],float(row['actual']),float(row['expected']))
    if mode in ('geometry','drag'):
        handoffs = collections.defaultdict(list)
        for row in read_csv(head/'paint.csv'):
            if row['stage'] in ('handoff-float','handoff-pin','handoff-undo','handoff-repin'):
                handoffs[row['scenario'], row['platform']].append(row)
        if not handoffs:
            raise ValueError('missing interrupted pin samples')
        for key, frames in handoffs.items():
            stages = ('handoff-pin','handoff-undo','handoff-repin') if cfg.get('check_handoffs') else ('handoff-repin',)
            for stage in stages:
                indices = [i for i, f in enumerate(frames) if f['stage'] == stage]
                if not indices:
                    raise ValueError(f'missing {stage} frames for {key}')
                if cfg.get('check_handoffs') and indices[0] > 0:
                    indices.insert(0, indices[0]-1)
                for field in ('region','region_right'):
                    values = [float(frames[i][field]) for i in indices]
                    sign = 1 if values[-1] >= values[0] else -1
                    for prev, cur, i in zip(values, values[1:], indices[1:]):
                        label = '/'.join((*key, stage, frames[i]['frame']))
                        check('interrupted-pin-'+field, label, (cur-prev)*sign >= 0, True)
        groups=collections.defaultdict(list)
        for row in read_csv(head/'frames.csv'):
            if row['stage']=='pin':groups[row['scenario']].append(row)
        for scenario,frames in groups.items():
            last,prev=frames[-1],frames[-2]
            target=min(int(last['cap']),int(last['user']))
            check('pin-final-region',scenario,int(last['region']),target)
            check('pin-final-child',scenario,int(last['child']),target-5)
            check('pin-final-step',scenario,abs(int(last['region'])-int(prev['region']))<=4,True)
    if mode=='presentation':
        for pairing in ('old-host-new-ui','new-host-old-ui'):
            mixed=keys(read_csv(out/pairing/'paint.csv'),cols)
            if set(mixed)!=set(a):raise ValueError('incomplete compatibility sample set')
            for k,v in mixed.items():
                check(pairing,'/'.join(k),v['row_width'],a[k]['row_width'])
    counts=dict(collections.Counter(f['rule'] for f in fail))
    summary=dict(mode=mode,base_painted=len(a),head_painted=len(b),failures=len(fail),by_rule=counts)
    (out/'summary.json').write_text(json.dumps(summary,indent=2)+'\n')
    with (out/'failures.csv').open('w',newline='') as f:
        w=csv.DictWriter(f,fieldnames=['rule','sample','actual','expected']);w.writeheader();w.writerows(fail)
    print(json.dumps(summary,ensure_ascii=False));print('FAIL' if fail else 'PASS',out)
    return int(bool(fail))

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--mode',choices=['legacy','presentation','geometry','drag','cold-inputs'],required=True,
                   help='cold-inputs: only cold-apply --head to the pinned files its input list names')
    p.add_argument('--repo',type=Path,default=Path.cwd())
    p.add_argument('--base');p.add_argument('--head',required=True)
    p.add_argument('--invar',type=Path,help='pinned Invar checkout; defaults to <repo>/ui/deps/invar')
    p.add_argument('--pion',type=Path,help='pinned Pion std/ checkout (fetch-deps.sh); defaults to <repo>/ui/deps/pion when present')
    p.add_argument('--chromium-src',type=Path,help='M160 git checkout or trusted clean source snapshot; default fetch pinned files')
    p.add_argument('--out',type=Path,required=True,help='new directory; all generated sources and results stay here')
    p.add_argument('--sweep', action='store_true', help='also check both directions across gesture boundaries at asymmetric interruption times')
    p.add_argument('--cases',type=Path,default=HERE/'cases.json')
    args=p.parse_args();out=args.out.resolve();out.mkdir(parents=True,exist_ok=False)
    repo=args.repo.resolve()
    if args.mode=='cold-inputs':return check_cold_inputs(repo,args.head,out,args.chromium_src)
    if not args.base:p.error('--base is required for --mode '+args.mode)
    inv=(args.invar or repo/'ui/deps/invar').resolve()
    pion=(args.pion or repo/'ui/deps/pion').resolve()
    if not (pion/'std/os/pion.toml').is_file():
        if args.pion:raise ValueError(f'--pion {pion} has no std/os/pion.toml')
        pion=None
    cfg=json.loads(args.cases.read_text())
    if args.sweep:
        for profile in (300,400):
            for hz in (60,240):
                for user,cap,pin_ms,undo_ms in cfg['handoffs']:
                    cfg['motion'].append([profile,hz,cap,user,pin_ms,undo_ms])
        cfg['check_handoffs']=True
    (out/'cases.json').write_text(json.dumps(cfg,indent=2))
    revs={}
    for name,ref in [('base',args.base),('head',args.head)]:
        tests=out/name;tests.mkdir();root=tests/'zan'
        revs[name]=export(repo,ref,root)
        pin=dict(l.split('=',1) for l in (root/'ui/deps.env').read_text().splitlines() if l.startswith(('INVAR_REV=','PION_REV=')))
        if git(inv,'rev-parse','HEAD').decode().strip()!=pin['INVAR_REV']:raise ValueError('Invar pin mismatch for '+name)
        (root/'ui/deps').mkdir(exist_ok=True);(root/'ui/deps/invar').symlink_to(inv,target_is_directory=True)
        if pion:(root/'ui/deps/pion').symlink_to(pion,target_is_directory=True)
        print(name,revs[name],flush=True)
        if args.mode=='legacy':
            rows=legacy_frames(HERE.parent/'legacy-045/expected.csv');write_csv(tests/'frames.csv',rows)
        else:
            patched=cold(root,tests,args.chromium_src,out/'upstream')
            run_host(tests,patched,cfg,name=='head' and args.mode=='drag')
            rows=read_csv(tests/'frames.csv')
        render(root,tests,rows)
    if args.mode=='presentation':
        for pair,host,ui in [('old-host-new-ui','base','head'),('new-host-old-ui','head','base')]:
            d=out/pair;d.mkdir()
            render(out/ui/'zan',d,read_csv(out/host/'frames.csv'))
    (out/'revisions.json').write_text(json.dumps(revs,indent=2)+'\n')
    return compare(out,args.mode,cfg)

if __name__=='__main__':
    try:sys.exit(main())
    except (OSError,ValueError,KeyError,subprocess.SubprocessError) as exc:
        print('ERROR (incomplete run):',exc,file=sys.stderr);sys.exit(2)
