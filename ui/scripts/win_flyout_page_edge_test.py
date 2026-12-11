"""Compile the production Windows flyout call sites with recording Views."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ZAN = ROOT / 'engine/overlay/chrome/browser/ui/zan'


def between(source, start, end):
    index = source.index(start)
    return source[index:source.index(end, index)]


def generate():
    patch = (ROOT / 'engine/scripts/apply-patches.mjs').read_text()
    # The patch blocks are the text emitted into the M160 sources.
    layout = between(patch, '    const gfx::Rect desired(shell_layout.x', '    zan_shell->SetVisible(true);')
    browser_layout = between(patch, '  const v6PostLayoutBlock =', '  if (out.includes(v5PostLayoutBlock))')
    post = between(browser_layout, '#if BUILDFLAG(IS_WIN)', '#endif') + '#endif'
    defer = between((ZAN/'zan_shell_view.h').read_text(), '  void DeferFlyoutBounds(', '  void ApplyFlyoutPageBounds(')
    apply = between((ZAN/'zan_shell_view.cc').read_text(), 'void ZanShellView::ApplyFlyoutPageBounds(', '\n#endif')
    src = (ROOT/'ui/scripts/win_flyout_page_edge.cc.in').read_text()
    for key, code in [('REGION_LAYOUT', layout), ('POST_LAYOUT', post), ('DEFER_METHOD', defer), ('APPLY_METHOD', apply)]:
        src = src.replace('/* '+key+' */', code)
    return src


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--emit', type=Path)
    args = parser.parse_args()
    if args.emit:
        args.emit.write_text(generate())
    else:
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp)/'probe.cc'
            exe = Path(tmp)/'probe'
            src.write_text(generate())
            subprocess.run([os.environ.get('CXX','c++'), '-std=c++20',
                            '-I'+str(ROOT/'engine/overlay'), str(src), '-o', str(exe)], check=True)
            subprocess.run([exe], check=True)
