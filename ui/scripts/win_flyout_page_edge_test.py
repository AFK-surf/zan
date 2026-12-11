"""Replay the tabbed layout, card, shadow and Win32 placement with recording Views."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OVERLAY = ROOT / 'engine/overlay'
ZAN = OVERLAY / 'chrome/browser/ui/zan'


def between(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


def generate(chromium=None, alternate=False):
    patch = (ROOT / 'engine/scripts/apply-patches.mjs').read_text()
    frame = 'chrome/browser/ui/views/frame'
    def source(name):
        return (chromium / frame / name).read_text() if chromium else patch

    if chromium:
        tabbed = source('layout/browser_view_tabbed_layout_impl.cc')
        applied = tabbed.index('shell->SetProperty(zan::kFlyoutFrameInsets, insets);')
        assert tabbed.index('params.InsetHorizontal(inset_amount,') < applied
        assert applied < tabbed.index('params.InsetHorizontal(visible_width, side_panel_leading)')
    window = (ZAN / 'zan_invar_view_win.cc').read_text()
    inset = re.search(r'inline constexpr int kZanSinglePageFrameInsetDip = (\d+);',
                      (ZAN / 'zan_flyout_frame.h').read_text()).group()
    template = Path(__file__).with_name('win_flyout_page_edge.cc.in').read_text()
    tabbed = source('layout/browser_view_tabbed_layout_impl.cc')
    site = tabbed.index('      auto* region = views().vertical_tab_strip_region_view.get();')
    directive = tabbed.rindex('#if', 0, site)
    outer = tabbed[directive:tabbed.index('#endif', site) + len('#endif')]
    blocks = {
        'INSET': re.sub(r'= \d+;', '= 9;', inset) if alternate else inset,
        'OUTER': outer,
        'PAGE': between(source('multi_contents_view.cc').split('multi_contents_view:includes')[-1], '    const int frame = zan::',
                        '\n  }'),
        'CARD': between(source('vertical_tab_strip_region_view.cc'), '    gfx::Rect card(shell_layout.x',
                        '    zan_shell->SetVisible(true);'),
        'SHADOW': between(source('vertical_tab_strip_region_view.cc'),
                          '    if (auto* zan_shell = GetViewByID(zan::kZanShellViewId);',
                          '\n  } else {'),
        'READ': between((ZAN/'zan_shell_view.cc').read_text(),
                        'const gfx::Insets* ZanShellView::flyout_frame_insets()', '\n#endif'),
        'NATIVE': between(window, '    ScaledPixelRect px = ComputeScaledChildRect(',
                          '    if (px.w > 0 && px.h > 0)'),
    }
    for label, block in blocks.items():
        template = template.replace('/* '+label+' */', block)
    return template


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--emit', type=Path)
    parser.add_argument('--chromium-src', type=Path, help='cold-patched M160 source root')
    parser.add_argument('--csv', action='store_true')
    args = parser.parse_args()
    if args.emit:
        args.emit.write_text(generate(args.chromium_src))
    else:
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp)/'recorder.cc', Path(tmp)/'recorder'
            for alternate in (False, True):
                src.write_text(generate(args.chromium_src, alternate))
                subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++20', '-I'+str(OVERLAY),
                                str(src), '-o', str(exe)], check=True)
                subprocess.run([str(exe)] + (['--csv'] if args.csv and not alternate else []),
                               check=True)
