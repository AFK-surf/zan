"""Mock host. Reopen a popup that grows as it opens, over viz's CALayerParams dedupe with and without Zan's patch.

A macOS window shown at a size it has no frame of is kept at alpha 0 until the browser is told of a frame of that
size. A popup that opens at its estimate, then grows to the size its last opening ended at before any frame of the
estimate is swapped, gets a frame whose CALayerParams equal the last ones viz sent, and viz keeps those to itself
for 10s. The run below is that popup: Resize() and the dedupe are Chromium's own text (Resize() from the patch, its
old side being upstream's), the window is a model of the three places named beside it.
"""
import argparse
from pathlib import Path
import re

from cpp_host_harness import compile_and_run, extract_braced
from patch_sources import ROOT, manifest, patch_source

REL = "components/viz/service/frame_sinks/root_compositor_frame_sink_impl.cc"
RESIZE = "void RootCompositorFrameSinkImpl::Resize("
DEDUPE = "void RootCompositorFrameSinkImpl::DisplayDidReceiveCALayerParams("

# Upstream's dedupe at the pinned Chromium, which no patch touches (--chromium-src checks it against the checkout).
UPSTREAM_DEDUPE = r"""void RootCompositorFrameSinkImpl::DisplayDidReceiveCALayerParams(
    gfx::CALayerParams ca_layer_params) {
#if BUILDFLAG(IS_APPLE)
  // If |ca_layer_params| should have content only when there exists a client
  // to send it to.
  CHECK(ca_layer_params.IsEmpty() || display_client_);
  if (last_ca_layer_params_ == ca_layer_params &&
      base::TimeTicks::Now() < next_forced_ca_layer_params_update_time_) {
    return;
  }
  last_ca_layer_params_ = ca_layer_params.CloneWithoutFence();
  // OnDisplayReceivedCALayerParams() is ultimately responsible for triggering
  // updates to vsync. VSync may change dynamically. To ensure the value is
  // updated correctly, OnDisplayReceivedCALayerParams() is periodically called,
  // even if the params haven't changed. The value here matches that of
  // DisplayLinkMac, which is responsible for querying for vsync updates.
  next_forced_ca_layer_params_update_time_ =
      base::TimeTicks::Now() + base::Seconds(10);
  if (display_client_) {
    display_client_->OnDisplayReceivedCALayerParams(std::move(ca_layer_params));
  }

#else
  NOTREACHED();
#endif
}"""

HOST = r"""
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#define IS_APPLE 1
#define BUILDFLAG(flag) (flag)
#define CHECK(condition) assert(condition)
#define NOTREACHED() assert(false)
namespace base {
struct TimeDelta { long long ms; };
inline TimeDelta Seconds(int seconds) { return {seconds * 1000LL}; }
struct TimeTicks {
  long long ms = 0;
  static inline long long now = 1000;
  static TimeTicks Now() { return {now}; }
  friend bool operator<(TimeTicks a, TimeTicks b) { return a.ms < b.ms; }
  friend TimeTicks operator+(TimeTicks a, TimeDelta d) { return {a.ms + d.ms}; }
};
}
namespace gfx {
struct Size {
  int width = 0, height = 0;
  bool operator==(const Size&) const = default;
};
struct CALayerParams {
  unsigned ca_context_id = 0;
  Size pixel_size;
  bool IsEmpty() const { return !ca_context_id; }
  CALayerParams CloneWithoutFence() const { return *this; }
  bool operator==(const CALayerParams&) const = default;
};
}
// The window: NativeWidgetNSWindowBridge, as far as its alpha goes.
struct Window {
  gfx::Size content, frame;
  bool visible = false;
  double alpha = 1;
  std::optional<double> pending;
  void SetSize(gfx::Size size) { content = size; }
  // SetVisibilityState(), kAlphaInsteadOfCATransaction: unseen until a frame of the window's size comes.
  void Show() {
    if (!visible && frame != content) {
      if (!pending) pending = alpha;
      alpha = 0;
    }
    visible = true;
  }
  void Hide() { visible = false; }
  // SetCALayerParams(): a frame of another size is dropped; one of the window's size reveals it.
  void OnDisplayReceivedCALayerParams(gfx::CALayerParams params) {
    if (content != params.pixel_size) return;
    frame = params.pixel_size;
    if (pending) alpha = *std::exchange(pending, std::nullopt);
  }
  bool seen() const { return visible && alpha > 0; }
};
struct Display {
  gfx::Size size;
  bool resize_based_on_root_surface() const { return false; }
  void Resize(const gfx::Size& to) { size = to; }
};
struct RootCompositorFrameSinkImpl {
  void Resize(const gfx::Size& size);
  void DisplayDidReceiveCALayerParams(gfx::CALayerParams ca_layer_params);
  Display* display_;
  Window* display_client_;
  gfx::CALayerParams last_ca_layer_params_;
  base::TimeTicks next_forced_ca_layer_params_update_time_;
};
@RESIZE@
@DEDUPE@

// `rounds` openings `pace` ms apart: 'V' where the popup came on screen, 'X' where it stayed unseen till closed.
static std::string Reopen(long long pace, int rounds) {
  const gfx::Size estimate{324, 498}, measured{324, 514};
  Display display;
  Window window;
  RootCompositorFrameSinkImpl sink{&display, &window, {}, {}};
  auto resize = [&](gfx::Size size) { window.SetSize(size); sink.Resize(size); };
  // A frame is swapped only at the size the display has by then: the one of the estimate is skipped.
  auto swap = [&] { sink.DisplayDidReceiveCALayerParams({7, display.size}); };
  std::string seen;
  const long long start = base::TimeTicks::now;
  for (int i = 0; i < rounds; ++i) {
    base::TimeTicks::now = start + i * pace;
    resize(estimate);   // hidden, at the opener's estimate
    window.Show();
    base::TimeTicks::now += 10;
    resize(measured);   // the card's own measure, before a frame of the estimate
    base::TimeTicks::now += 20;
    swap();             // the one frame a popup that then stands still draws
    seen += window.seen() ? 'V' : 'X';
    assert(display.size == measured);
    window.Hide();
  }
  return seen;
}

int main() {
  std::printf("4.5s x7: %s\n5.5s x4: %s\n12.5s x4: %s\n", Reopen(4500, 7).c_str(), Reopen(5500, 4).c_str(),
              Reopen(12500, 4).c_str());
}
"""


def _old_side(rel):
    """Upstream's lines of the hunks Zan's patches hold for `rel`: what the file said before them."""
    out = []
    for patch in manifest()["apply"]["patches"]:
        for block in re.split(r"^(?=diff --git )", (ROOT / patch).read_text(encoding="utf-8"), flags=re.M):
            if block.startswith(f"diff --git a/{rel} b/{rel}\n"):
                for hunk in re.split(r"^@@ [^\n]*@@[^\n]*\n", block, flags=re.M)[1:]:
                    out.append("".join(line[1:] for line in hunk.splitlines(True) if line[:1] in (" ", "-")))
    return "\n".join(out)


def run(resize, dedupe, name):
    code = HOST.replace("@RESIZE@", resize).replace("@DEDUPE@", dedupe)
    return compile_and_run(code, name, include_overlay=False, capture_output=True).splitlines()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--chromium-src", type=Path)
    args = parser.parse_args()
    dedupe = UPSTREAM_DEDUPE
    patched = patch_source(REL)
    if args.chromium_src:
        patched = (args.chromium_src / REL).read_text(encoding="utf-8")
        assert extract_braced(patched, DEDUPE) == dedupe, "upstream's CALayerParams dedupe changed: read it again"
    upstream = run(extract_braced(_old_side(REL), RESIZE), dedupe, "mac_window_reveal_upstream")
    # Upstream is the defect, at the paces a real Zan 0.5.24 window was driven at (Real Chromium 159.0.8154.113
    # gave these same rows): unseen whenever the last frame told to the browser is less than 10s old.
    assert upstream == ["4.5s x7: VXXVXXV", "5.5s x4: VXVX", "12.5s x4: VVVV"], upstream
    fixed = run(extract_braced(patched, RESIZE), dedupe, "mac_window_reveal_patched")
    assert fixed == ["4.5s x7: VVVVVVV", "5.5s x4: VVVV", "12.5s x4: VVVV"], fixed
    print("mac_window_reveal_test: PASS upstream resize leaves the reopened popup unseen (" + ", ".join(upstream) +
          "); patched resize reveals it every time (" + ", ".join(fixed) + ")")
