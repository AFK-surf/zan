"""Measure selected tabs' actual drawn rectangles on both Pion layout branches."""
import itertools
import os
from pathlib import Path
import re
import subprocess
from host import read_csv, write_csv

def legacy_frames(csv_path):
    rows=[]
    for f in read_csv(csv_path):
        rows.append(dict(scenario='-'.join(f[k] for k in ('motion_profile','hz','rtl')),stage=f['stage'],
                         frame=f['frame'],region=f['region'],x='',child=f['child'],visible=f['visible'],
                         collapsed=f['collapsed'],snapshot_width=f['snapshot_width'],viewport=-1,
                         flyout=f['flyout'],hz=f['hz'],cap='',user='',expected_inset=f['expected_inset']))
    return rows

def render(root,out,rows):
    pkg=root/'ui/packages/zan_shell'
    # Old host frames have no viewport notification. Never infer a mode from the oracle.
    has_vp='pub extern "C" fn zan_pion_set_docked_viewport' in (pkg/'src/entry.pion').read_text()
    tests=['import "ui"','import "lg"','import "view"']
    metadata={}
    for group,(_,it) in enumerate(itertools.groupby(rows,key=lambda r:r['scenario'])):
        frames=list(it)
        visible=[f for f in frames if int(f['visible'])]
        if not visible:raise ValueError('scenario has no visible frame')
        for f in visible:
            metadata[group,int(f['frame'])]=f
        # One literal per run of identical inputs; render once per original frame.
        segments=[]
        for _,same in itertools.groupby(frames,key=lambda f:(f['visible'],f['stage'],f['child'],f['snapshot_width'],f['viewport'],f.get('presentation',''))):
            segment=list(same)
            for _,consecutive in itertools.groupby(enumerate(segment),key=lambda z:int(z[1]['frame'])-z[0]):
                values=[f for _,f in consecutive]; f=values[0]
                segments.append('('+','.join(map(str,(f['child'],f['snapshot_width'],f['viewport'],{'floating':1,'pinned':2,'':0}[f.get('presentation','')],f['visible'],f['frame'],len(values))))+')')
        tests.append('''
test "sidebar review draw GROUP" (w : World) {
 // Frame rows go to a file: `pionc test` truncates captured stdout at 8 KiB.
 let dir=match env_get(w,"ZAN_SIDEBAR_REVIEW_OUT") { Some(d) => d, None => "" }
 debug_assert(dir!="","ZAN_SIDEBAR_REVIEW_OUT is not set")
 let sb=StringBuilder::new()
 for platform in [0,3] {
  let st=SidebarStore::new(1,fn(_,_) { () },fn(_,_,_,_) { () })
  let t=ui::Tester::tree(fn(root : view::View) { build_sidebar_view(root,st) },w=300.0,h=640.0,theme=lg::ui_theme,platform=platform)
  let mut previous = -1
  let mut previous_mode = -1
  for item in [INPUT] {
   let (child,sw,viewport,mode,visible,first,count)=item
   NOTIFY
   if sw!=previous || mode!=previous_mode {
    let extra=if mode==1 { ",\\"sidebarPresentation\\":\\"floating\\"" } else if mode==2 { ",\\"sidebarPresentation\\":\\"pinned\\"" } else { "" }
    st.apply_snapshot(parse_snapshot_json("{\\"windowId\\":\\"1\\",\\"activeProfileId\\":\\"Default\\",\\"activeTabId\\":1,\\"tabs\\":[{\\"id\\":1,\\"title\\":\\"Tab 1\\",\\"url\\":\\"https://example.com\\"}],\\"sidebarWidth\\":\\{sw}\\{extra}}"))
    previous=sw
    previous_mode=mode
   }
   if visible==0 { continue }
   t.resize(child.to_double(),640.0)
   for j in 0..<count {
    t.draw()
    let row=t.get(view::Role::Button,label="Tab 1").rect
    let mut widest=0.0
    for rect in t.drawn_rects() {
     if rect.0==8.0 && rect.1>=row.1-2.0 && rect.1<row.1+row.3 && rect.3==36.0 && rect.2>widest {widest=rect.2}
    }
    debug_assert(widest>0.0,"selected row was not identified in the display list")
    sb.write_string("REVIEW,GROUP,\\{platform},\\{first+j},\\{widest}\\n")
   }
  }
  t.dispose()
 }
 match fs_write(w,dir+"/frames-GROUP.txt",sb.to_string()) {
  Ok(_) => (),
  Err(e) => debug_assert(false,"cannot write sidebar review frames: "+e),
 }
}
'''.replace('GROUP',str(group)).replace('INPUT',','.join(segments)).replace('NOTIFY','if viewport>=0 {st.docked_viewport.set(viewport)}' if has_vp else ''))
    tests.append((Path(__file__).parent/'fixtures/narrow.pion.in').read_text())
    (pkg/'src/review_geometry_gate_test.pion').write_text('\n'.join(tests))
    log=out/'pion.log'
    frames=out/'pion-frames';frames.mkdir()
    env=dict(os.environ,ZAN_SIDEBAR_REVIEW_OUT=frames.resolve().as_posix())
    with log.open('w') as f:
        subprocess.run(['bash','ui/scripts/verify-native-ui.sh','--fast','zan_shell','sidebar review draw'],cwd=root,env=env,stdout=f,stderr=subprocess.STDOUT,check=True)
    result=[]; seen=set(); boundary=[]
    lines=[l for name in sorted(frames.glob('frames-*.txt')) for l in name.read_text().splitlines()]
    for line in lines:
        if line.startswith('BOUNDARY,'):
            _, platform, width, actual, expected = line.split(',')
            boundary.append(dict(platform=platform, width=width, actual=actual, expected=expected))
            continue
        m=re.fullmatch(r'REVIEW,(\d+),(0|3),(\d+),(\d+(?:\.\d+)?)',line)
        if not m:continue
        group,platform,frame=map(int,m.groups()[:3]); width=float(m[4])
        key=(group,platform,frame)
        if key in seen:raise ValueError('duplicate rendered frame '+str(key))
        seen.add(key);f=metadata[group,frame];x=f['x']
        result.append(dict(f,platform=platform,row_left=8,row_width=width,
                           child_right_gap=int(f['child'])-8-width,
                           region_right='' if x=='' else int(x)+8+width))
    if seen!={(g,p,n) for g,n in metadata for p in (0,3)}:
        raise ValueError('incomplete Pion frame output: see '+str(frames))
    for platform in ('0','3'):
        widths=[int(v['width']) for v in boundary if v['platform']==platform]
        if widths != [300,0,126,159,160,300]:
            raise ValueError('incomplete narrow-width sequence')
    write_csv(out/'sequence.csv',boundary)
    write_csv(out/'paint.csv',result)
