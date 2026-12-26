#include "chrome/browser/ui/zan/zan_compact_header_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_host_policy.h"

#include <cassert>
#include <climits>
#include <limits>

int main() {
  using namespace zan;
  static_assert(ZAN_INVAR_CAP_TOP_TOOLBAR == (1u << 14));
  static_assert(kTopToolbarHeight == 40);
  static_assert(ComputeTopToolbarCaptionHeight(0, 1) == 39);
  static_assert(ComputeTopToolbarCaptionHeight(8, 8) == 40);
  static_assert(ComputeTopToolbarCaptionHeight(0, 1, 0) == 0);
  static_assert(ComputeTopToolbarCaptionHeight(0, 45, 40) == 0);
  for (unsigned mask = 0; mask < 16; ++mask) {
    const uint32_t caps =
        (mask & 1) ? UINT32_MAX : ZAN_INVAR_CAP_LITTLE_ZAN_BAR;
    assert(UseNativeTopToolbar(caps, mask & 2, mask & 4, mask & 8) ==
           (mask == 7));
  }
  for (bool rtl : {false, true}) {
    for (int mac : {0, 78}) {
      const auto controls = TopToolbarInsets(mac, 0, rtl);
      assert(controls.left == (rtl ? 0 : mac));
      assert(controls.right == (rtl ? mac : 0));
    }
    const auto win = TopToolbarInsets(0, 138, rtl);
    assert(win.left == (rtl ? 138 : 0));
    assert(win.right == (rtl ? 0 : 138));
  }

  ToolbarDragRects gaps{{{200, 0, 6, 40}, {580.5f, 0, 209.5f, 40}}};
  const ToolbarInsets reserved{78, 138};
  struct View {
    bool rtl;
    int width() const { return 1000; }
    // ui/views/view.cc, M160 mirrors a coordinate, not a pixel index.
    int GetMirroredXInView(int x) const { return rtl ? width() - x : x; }
  };
  using enum ToolbarHit;
  for (bool rtl : {false, true}) {
    const View view{rtl};
    const auto hit = [&](int x, int y) {
      return TopToolbarHitAt(view, gaps, reserved, x, y);
    };
    for (int x = -1; x <= 1000; ++x) {
      for (int y = -1; y <= 40; ++y) {
        if (x < 0 || x >= 1000 || y < 0 || y >= 40) {
          assert(!hit(x, y));
          continue;
        }
        const int physical = rtl ? 1000 - x : x;
        if (physical < 78 || physical >= 862)
          assert(hit(x, y) == kPassThrough);
        else if ((physical >= 200 && physical < 206) ||
                 (physical >= 581 && physical < 790))
          assert(hit(x, y) == kCaption);
        else
          assert(hit(x, y) == kClient);
      }
    }
    const ToolbarDragRects full{{{0, 0, 1000, 40}, {}}};
    const auto win = TopToolbarInsets(0, 138, rtl);
    const auto mac = TopToolbarInsets(78, 0, rtl);
    assert(TopToolbarHitAt(view, full, win, 999, 0) == kPassThrough);
    assert(TopToolbarHitAt(view, full, win, 500, 39) == kCaption);
    assert(TopToolbarHitAt(view, full, mac, 0, 39) == kPassThrough);
    assert(TopToolbarHitAt(view, full, mac, 100, 0) == kCaption);
  }
  gaps = {
      {{0, 0, 1001, 40}, {0, 0, std::numeric_limits<float>::infinity(), 40}}};
  assert(TopToolbarHitAt(View{false}, gaps, reserved, 510, 10) == kClient);
  assert(TopToolbarHitAt(View{false}, {}, reserved, 205, 15) == kClient);

  using enum ToolbarIntent;
  const auto route = [&](std::string_view name, size_t fields = 0,
                         ToolbarAnchor r = {}, std::string_view id = {}) {
    return TopToolbarRoute(name, fields, r, id, 1000, reserved);
  };
  assert(route("toggleSidebar") == kSidebar);
  assert(route("goBack") == kBack);
  assert(route("goForward") == kForward);
  assert(route("reload") == kReload);
  assert(route("stopLoading") == kStop);
  assert(route("copyUrl") == kCopy);
  assert(route("toggleSplitView") == kSplit);
  constexpr ToolbarAnchor box{830, 0, 32, 40};
  constexpr auto id = "abcdefghijklmnopabcdefghijklmnop";
  assert(route("focusAddressBar", 4, box) == kAddress);
  assert(route("openSiteControls", 4, box) == kSite);
  assert(route("openDrmCard", 4, box) == kDrmCard);
  assert(!route("openDrmCard"));
  assert(route("openExtensionsMenu", 4, box) == kExtensions);
  assert(route("openAppMenu", 4, box) == kAppMenu);
  assert(route("activateExtension", 5, box, id) == kExtension);
  assert(!route("openAppMenu") && !route("executeCommand"));
  assert(!route("reload", 4, box) && !route("openSiteControls"));
  assert(!route("activateExtension", 4, box));
  assert(!route("activateExtension", 5, box, "short"));
  assert(
      !route("activateExtension", 5, box, "abcdefghijklmnopabcdefghijklmnox"));
  for (ToolbarAnchor bad : {ToolbarAnchor{77, 0, 32, 40},
                            {831, 0, 32, 40},
                            {830, -1, 32, 40},
                            {830, 1, 32, 40},
                            {830, 0, 0, 1},
                            {830, 0, 1, -1},
                            {830, 0, INT_MAX, 1},
                            {INT_MAX, 0, 32, 40},
                            {830, INT_MAX, 32, 1}}) {
    assert(!route("focusAddressBar", 4, bad));
    assert(!route("openAppMenu", 4, bad));
    assert(!route("activateExtension", 5, bad, id));
  }
}
