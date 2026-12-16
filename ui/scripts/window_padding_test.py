"""Replay the window-relative Chromium layout and the real sidebar policy."""
import argparse
from pathlib import Path
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cpp_host_harness import cxx_command  # noqa: E402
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
    start = source.index('  const bool page_frame_owns_top_edge =')
    end = source.index('!page_frame_owns_top_edge);', start) + len('!page_frame_owns_top_edge);')
    return template.replace('/* REGION_LAYOUT */', region_block(chromium)).replace(
        '/* SEPARATOR_LAYOUT */', source[start:end])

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
            exe = Path(d) / 'window_padding'
            cpp.write_text(source)
            subprocess.run([*cxx_command(os.environ.get('CXX', 'c++')), '-std=c++20', '-I' + str(ROOT / 'engine/overlay'),
                            str(cpp), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)
