"""Replay the window-relative Chromium layout and the real sidebar policy."""
import argparse
from pathlib import Path
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cpp_host_harness import cas_check_call, cxx_command, exe_name, extract_braced  # noqa: E402
from patch_sources import patch_source  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
FRAME = Path('chrome/browser/ui/views/frame/layout/browser_view_tabbed_layout_impl.cc')

def region_block(chromium):
    source = (chromium / FRAME).read_text() if chromium else patch_source(FRAME.as_posix())
    start = source.index('    auto* region = views().vertical_tab_strip_region_view.get();')
    end = source.index('    views().vertical_tab_strip_region_view->SetToolbarHeightForLayout(', start)
    return source[start:end]

def generate(chromium):
    template = Path(__file__).with_suffix('.cc.in').read_text()
    source = (chromium / FRAME).read_text() if chromium else patch_source(FRAME.as_posix())
    def statement(text, begin, after=None):
        start = text.index(begin)
        end = text.index(after, start) if after else start
        return text[start:text.index(';', end) + 1]

    contents = FRAME.parent.parent / 'multi_contents_view.cc'
    mcv = (chromium / contents).read_text() if chromium else patch_source(contents.as_posix())
    hooks = (ROOT / 'engine/overlay/chrome/browser/ui/zan/zan_hooks.cc').read_text()
    start = source.index('    if (native) {', source.index('auto* native = zan::PrepareTopToolbar('))
    blocks = {
        'REGION_LAYOUT': region_block(chromium),
        'SEPARATOR_LAYOUT': statement(source, '  const bool page_frame_owns_top_edge =',
                                      'SetShouldShowTopSeparator('),
        'NATIVE_LAYOUT': source[start:source.index(' else if (toolbar_visible)', start)],
        'TOP_SEPARATOR': statement(source, '    const bool show_separator = layout_data_->separator_info.'),
        'COLLAPSED_TOP': source[source.index('  if (!delegate().IsToolbarVisible()) {'):source.index('\n}', source.index('return std::max(exclusion_height, provisional_toolbar_height);'))],
        'PAGE_INSET': statement(mcv, '  const int zan_top_inset ='),
        'VIEWS_HIDDEN': extract_braced(hooks, 'bool IsViewsToolbarHiddenForBrowser('),
        'RAIL_EXPANDED_SETTLED': statement(source, '      const bool zan_expanded_settled ='),
        'RAIL_RESTING_GAP': statement(source, '      const int zan_resting_gap ='),
        'RAIL_REGION_WIDTH': statement(source, '      const int zan_region_width = zan::ComputeRailInPlaceRegionWidthDip('),
        'RAIL_REGION_X': statement(source, '      const int zan_region_x = zan::ComputeRailInPlaceRegionXDip('),
        'RAIL_PAGE_INSET': statement(source, '      const int zan_rail_inset = zan::ComputeRailInPlacePageInsetDip('),
        'RAIL_INSET_HORIZONTAL': statement(source, '      params.InsetHorizontal(zan_rail_inset,'),
        'RAIL_UNCLIPPED_INSET': statement(source, '        unclipped_contents_region = zan_unclipped_before_vts;', 'unclipped_contents_region.Inset('),
        'RAIL_SIDEBAR_RIGHT': source[source.index('  const bool zan_sidebar_right ='):source.index('  const int zan_toolbar_height =')],
        'RAIL_TOOLBAR_SPAN': statement(source, '    const zan::TopToolbarSpanAdjustment top_span ='),
        'RAIL_TOOLBAR_OUTSET': statement(source, '        top_container_layout.bounds.Outset(gfx::Outsets::TLBR('),
        'RAIL_TOOLBAR_GROW': statement(source, '      const int toolbar_width_grow ='),
        'MCV_RIGHT_INSETS': statement(mcv, '    const bool sidebar_right =', 'const int zan_right_inset ='),
        'MCV_GAP_GRIP': mcv[mcv.index('    const bool sidebar_right =', mcv.index('zan_state && zan_state->sidebar_resize_gap')):
                            mcv.index('    const int gap =', mcv.index('zan_state && zan_state->sidebar_resize_gap'))] +
                        statement(mcv, '    const int gap_x ='),
        'SHADOW_FRAME_GUARD': source[source.index('    if (!zan::ShouldSuppressHostFlyoutShadow('):
                                     source.index(') {', source.index('    if (!zan::ShouldSuppressHostFlyoutShadow(')) + 3],
        'SIDE_PANEL_CLIP': statement(source, '    side_panel_start = zan::ComputeRailInPlaceSidePanelClipStartDip('),
    }
    for key, block in blocks.items():
        template = template.replace('/* ' + key + ' */', block)
    return template

if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--chromium-src', type=Path)
    parser.add_argument('--emit', type=Path)
    args = parser.parse_args()
    source = generate(args.chromium_src)
    if args.emit:
        args.emit.write_text(source)
    else:
        with tempfile.TemporaryDirectory() as d:
            cpp = Path(d) / 'window_padding.cc'
            exe = Path(d) / exe_name('window_padding')
            cpp.write_text(source)
            cas_check_call([*cxx_command(os.environ.get('CXX', 'c++')), '-std=c++20', '-I' + str(ROOT / 'engine/overlay'),
                            str(cpp), '-o', str(exe)], exe, work=d)
            subprocess.run([str(exe)], check=True)
