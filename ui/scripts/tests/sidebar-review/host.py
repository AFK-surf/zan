"""Compile the two revisions' patched M160 code against deterministic view/input fixtures."""
import csv
import hashlib
import os
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent
FIX = HERE / 'fixtures'
FRAME = Path('chrome/browser/ui/views/frame')
VTS = FRAME / 'vertical_tab_strip_region_view.cc'
LAYOUT = FRAME / 'layout/browser_view_tabbed_layout_impl.cc'
AREA = Path('ui/views/controls/resize_area.cc')

def take(s, start, stop):
    i = s.index(start)
    return s[i:s.index(stop, i)]

def method(s, sig):
    i = s.index(sig)
    return s[i:s.index('\n}', i) + 2]

def read_csv(path):
    with path.open(newline='') as f:
        return list(csv.DictReader(f))

def write_csv(path, rows):
    if not rows:
        raise ValueError('empty output: ' + str(path))
    with path.open('w', newline='') as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0]))
        w.writeheader()
        w.writerows(rows)

def binary(out, name, sources, includes=()):
    paths = []
    for i, body in enumerate(sources):
        p = out / f'{name}-{i}.cc'
        p.write_text(body)
        paths.append(str(p))
    exe = out / name
    subprocess.run([os.environ.get('CXX','c++'), '-std=c++20',
                    *['-I'+str(p) for p in includes], *paths, '-o', str(exe)],check=True)
    return exe

def run_host(out, patched, cfg, drag):
    v = (patched/VTS).read_text()
    h = (patched/LAYOUT).read_text()
    alloc = method(h,'BrowserViewTabbedLayoutImpl::CalculateHorizontalLayout(')
    extended = 'bool fully_expanded' in alloc.split('{')[0]
    alloc_src = (FIX/'allocation.cc.in').read_text()
    decl = alloc_src.index('namespace base')
    alloc_src = alloc_src[:decl] + 'namespace replay_alloc {\n' + alloc_src[decl:]
    alloc_src = alloc_src.replace('ALLOCATION_ARGUMENT',', bool' if extended else '').replace(
        'ALLOCATION_METHOD','BrowserViewTabbedLayoutImpl::HorizontalLayout\n'+alloc)
    def call(flag):
        return 'b.CalculateHorizontalLayout(p'+(', '+flag if extended else '')+')'
    alloc_src += '''
int eval(int user,int window,int lead,int trail,bool organizer,bool panel,bool floating){
 BrowserViewTabbedLayoutImpl b;
 b.v.toolbar=std::make_unique<View>(); b.v.toolbar->min=160;
 b.v.vertical_tab_strip_region_view=std::make_unique<View>();
 b.v.side_panel=std::make_unique<View>(); b.v.side_panel->min=180; b.v.side_panel->visible=panel;
 b.data.organizer_panel_animation.location=organizer?OrganizerPanelLocation::kVerticalTabStrip:OrganizerPanelLocation::kOther;
 BrowserLayoutParams p{{window},{lead},{trail}}; auto& v=*b.v.vertical_tab_strip_region_view;
 v.user=user; v.min=126; v.pref=user;b.state=VerticalTabStripCollapsedState::kExpanded;
 if(floating && EXT){v.min=0;v.pref=0;b.state=VerticalTabStripCollapsedState::kCollapsed;return HYP.vertical_tab_strip_width;}
 return ACT.vertical_tab_strip_width;
}
}
int review_alloc(int user,int cap){return replay_alloc::eval(user,cap+200,0,0,false,false,true);}
'''.replace('EXT',str(extended).lower()).replace('HYP',call('true')).replace('ACT',call('false'))
    alloc_main = '#include <cstdio>\nint main(){int u,w,l,t,o,p;while(std::scanf("%d%d%d%d%d%d",&u,&w,&l,&t,&o,&p)==6)std::printf("%d,%d\\n",replay_alloc::eval(u,w,l,t,o,p,false),replay_alloc::eval(u,w,l,t,o,p,true));}'
    exe=binary(out,'allocation',[alloc_src+alloc_main])
    from itertools import product
    cs=list(product(*(cfg['allocation'][k] for k in ('user','window','leading','trailing','organizer','panel'))))
    output=subprocess.check_output([exe],input=''.join(' '.join(map(str,a))+'\n' for a in cs),text=True)
    answers=output.splitlines()
    if len(answers)!=len(cs): raise ValueError('incomplete allocation output')
    records=[]
    for args,line in zip(cs,answers):
        actual,forecast=map(int,line.split(','))
        records.append(dict(zip(('user','window','leading','trailing','organizer','panel'),args),
                            actual=actual,forecast=forecast))
    write_csv(out/'allocation.csv',records)

    state=method(v,'void VerticalTabStripRegionView::OnCollapseStateChanged(')
    resize_prefix=take(state,'bool collapsed =','  if (tab_strip_view())')
    resize_prefix=resize_prefix.replace('resize_area_->SetVisible(ShouldShowResizeArea());','')
    constants='\n'.join(re.findall(r'constexpr int k(?:Collapsed)?ResizeAreaWidth = [0-9]+;',v))
    if len(constants.splitlines())!=2:raise ValueError('unexpected M160 resize constants')
    handle='namespace tabs { enum class VerticalTabStripCollapseState{kCollapsed,kExpanded}; }\n'+constants+'\nint ReplayHandleWidth(tabs::VerticalTabStripCollapseState state){int resize_area_width_=0;'+resize_prefix+'return resize_area_width_;}'
    if 'void VerticalTabStripRegionView::LayoutZanSidebar(' in v:
        shell=method(v,'void VerticalTabStripRegionView::LayoutZanSidebar(')
        shell=shell.replace('LayoutZanSidebar(int allocated_width) {','Layout() {\n const int allocated_width=review_alloc(docked_w,window_cap);')
    else:
        layout=method(v,'void VerticalTabStripRegionView::Layout(PassKey)')
        shell='void VerticalTabStripRegionView::Layout(){\n'+take(layout,'  const bool is_member =','  resize_area_->SetBoundsRect')+'\n}'
    cold_width=take(method(h,'BrowserViewTabbedLayoutImpl::CalculateProposedLayout('),'ZanFlyoutCurveState* zan_curve_state = nullptr;', 'vertical_tab_strip_bounds =')
    template=(FIX/'motion.cc.in').read_text()
    # The width curve is each version's own, like the layout that calls it.
    curve='double ComputeZanHoverWidthFactor('
    if curve in h:template=template.replace(method(template,curve),method(h,curve))
    template=template.replace('HANDLE_WIDTH',handle).replace('CHILD_LAYOUT',shell).replace('PARENT_WIDTH',cold_width)
    template=template.replace('std::min(v.vertical_tab_strip_region_view->window_cap, v.vertical_tab_strip_region_view->docked_w)','review_alloc(v.vertical_tab_strip_region_view->docked_w,v.vertical_tab_strip_region_view->window_cap)')
    shell_source=(patched/'chrome/browser/ui/zan/zan_shell_view.cc').read_text()
    sidebar_source=(patched/'chrome/browser/ui/zan/zan_invar_sidebar.cc').read_text()
    setter=method(shell_source,'void ZanShellView::SetFlyoutLayoutActive(').replace(
        'ZanShellView::','').replace('ShadowFrameView*','void*').replace('flyout_layout_active_', 'flyout_active')
    producer=method(sidebar_source,'base::DictValue ZanInvarSidebar::BuildSnapshot()')
    field=''
    if '"sidebarPresentation"' in producer:
        field=re.search(r'if \(shell_view_\) \{\s*snap.Set\("sidebarPresentation",[\s\S]*?\n  \}',producer)[0]
    pub=(FIX/'publication.inc').read_text().replace('PRESENTATION_FIELD',field).replace('PRESENTATION_SETTER',setter)
    template=template.replace('void SetFlyoutLayoutActive(bool a, void*) { flyout_active = a; }',pub)
    motion='int review_alloc(int,int);\n'+template+(FIX/'motion-main.cc.in').read_text()
    exe=binary(out,'motion',[motion,alloc_src],[patched])
    # A four-column historical case uses the original symmetric 75 ms handoff.
    default = int(cfg.get('handoff_ms', 75))
    cases = [row + [default, default] if len(row) == 4 else row for row in cfg['motion']]
    data = ''.join(' '.join(map(str, row)) + '\n' for row in cases)
    outdata = subprocess.check_output([exe], input=data, text=True)
    (out/'frames.csv').write_text(outdata)
    if not read_csv(out/'frames.csv'):raise ValueError('empty frame trace')
    events(out,patched,v,cfg,drag)
    (out/'source-hashes.txt').write_text('\n'.join(f'{hashlib.sha256((patched/p).read_bytes()).hexdigest()}  {p}' for p in (VTS,LAYOUT,AREA))+'\n')

def events(out,patched,v,cfg,drag):
    area=(patched/AREA).read_text()
    handle=re.search(r'class ZanSidebarResizeArea : public views::ResizeArea \{[\s\S]*?BEGIN_METADATA\(ZanSidebarResizeArea\)\s*END_METADATA',v)
    if drag and not handle:
        raise ValueError('drag contract selected but floating resize class was not found; update the adapter for a renamed class')
    s=(FIX/'pointer.cc.in').read_text()
    names = [('void',n) for n in ('OnMouseCaptureLost','ReportResizeAmount','SetInitialPosition','OnMouseReleased','OnGestureEvent')]
    names += [('bool',n) for n in ('OnMousePressed','OnMouseDragged')]
    prod = [method(area, ret+' ResizeArea::'+name).replace(ret+' ResizeArea::', ret+' views::ResizeArea::').replace('delegate_->','owner->') for ret,name in names]
    s=s.replace('POINTER_METHODS','\n'.join(prod)).replace('HANDLE_CLASS',handle[0] if handle else 'using ZanSidebarResizeArea=views::ResizeArea;').replace('RESIZE_METHOD',method(v,'void VerticalTabStripRegionView::OnResize('))
    exe=binary(out,'pointer',[s+(FIX/'pointer-main.cc.in').read_text()])
    cases=[c for c in cfg['pointer'] if drag or c['mode']=='fixed']
    # Feed local points at a prescribed screen origin. The production ReportResizeAmount
    # computes and mirrors its own deltas. Native capture loss also uses the real conversion.
    lines=[]
    for c in cases:
        lines.append(' '.join(map(str,[c['user'],c['cap'],int(c['mode']=='float'),c['rtl'],int(c['move'] is not None),c['move'] or 0,int(c['closing']),int(c['release'] is None),c['release'] or 0,c['origin_shift'],c.get('new_cap',c['cap'])])))
    raw=subprocess.check_output([exe],input='\n'.join(lines)+'\n',text=True).splitlines()
    if len(raw)!=len(cases):raise ValueError('incomplete pointer trace')
    write_csv(out/'pointer.csv',[dict(case=c['name'],**dict(zip(('saved','writes','requests','resizing','after_move','saved_before_release'),map(int,line.split(','))))) for c,line in zip(cases,raw)])
    if drag:
        shell=(patched/'chrome/browser/ui/zan/zan_shell_view.cc').read_text()
        callback=re.search(r'\[\]\(VerticalTabStripRegionView\* vts, int width\) \{(.*?)\n        \},',v,re.S)
        if not callback:raise ValueError('absolute setter callback not found')
        rpc=(FIX/'rpc.cc.in').read_text().replace('RPC_CALLBACK',callback[1]).replace(
            'RPC_METHOD',method(shell,'std::optional<int> ZanShellView::ResizeSidebarToWidth('))
        exe=binary(out,'rpc',[s+rpc+'''
int main(){int current,target,closing;while(std::scanf("%d%d%d",&current,&target,&closing)==3){
 VerticalTabStripRegionView v(current,400);v.target_collapse_state_.collapsed=true;
 v.is_expanded_on_hover_=!closing;v.shell.floating=true;v.shell.w=current+1;
 ZanSidebarResizeArea h(&v);v.resize_area_.ptr=&h;
 ZanShellView shell{{&v},&v.controller,true};
 auto result=shell.ResizeSidebarToWidth(target);
 std::printf("%d,%d,%d\\n",result.value_or(-1),v.controller.saved,v.controller.collapse_requests);
}}
'''])
        inputs=cfg['rpc']
        raw=subprocess.check_output([exe],input=''.join(f'{u} {t} {c}\n' for u,t,c in inputs),text=True).splitlines()
        if len(raw)!=len(inputs):raise ValueError('incomplete rpc trace')
        write_csv(out/'rpc.csv',[dict(user=u,target=t,closing=c,result=a,saved=b,requests=n)
                                 for (u,t,c),(a,b,n) in zip(inputs,(map(int,line.split(',')) for line in raw))])
