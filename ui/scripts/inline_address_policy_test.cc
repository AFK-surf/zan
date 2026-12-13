#include "chrome/browser/ui/zan/zan_inline_address_policy.h"

#include <cassert>
#include <cstdio>

namespace {

using zan::DecideFocusLocationTarget;
using zan::FocusLocationInput;
using zan::FocusLocationTarget;

void TestNamedScenarios() {
  // Expanded docked sidebar, top toolbar hidden, no overlay, windowed -> inline.
  FocusLocationInput base{
      .has_sidebar = true,
      .sidebar_attached = true,
      .sidebar_collapsed = false,
      .sidebar_hover_revealed = false,
      .top_toolbar_visible = false,
      .overlay_open = false,
      .in_fullscreen = false,
  };
  assert(DecideFocusLocationTarget(base) ==
         FocusLocationTarget::kInlineSidebarAddress);

  // Collapsed sidebar without hover reveal -> floating overlay.
  FocusLocationInput collapsed = base;
  collapsed.sidebar_collapsed = true;
  assert(DecideFocusLocationTarget(collapsed) ==
         FocusLocationTarget::kFloatingOverlay);

  // Collapsed sidebar revealed via hover flyout -> inline.
  FocusLocationInput hover_flyout = collapsed;
  hover_flyout.sidebar_hover_revealed = true;
  assert(DecideFocusLocationTarget(hover_flyout) ==
         FocusLocationTarget::kInlineSidebarAddress);

  // Top toolbar visible -> floating overlay (sidebar address capsule hidden).
  FocusLocationInput top_bar = base;
  top_bar.top_toolbar_visible = true;
  assert(DecideFocusLocationTarget(top_bar) ==
         FocusLocationTarget::kFloatingOverlay);

  // Floating overlay already open -> floating overlay.
  FocusLocationInput overlay_open = base;
  overlay_open.overlay_open = true;
  assert(DecideFocusLocationTarget(overlay_open) ==
         FocusLocationTarget::kFloatingOverlay);

  // Fullscreen without hover reveal -> floating overlay.
  FocusLocationInput fs_hidden = base;
  fs_hidden.in_fullscreen = true;
  assert(DecideFocusLocationTarget(fs_hidden) ==
         FocusLocationTarget::kFloatingOverlay);

  // Fullscreen with hover-revealed sidebar -> inline.
  FocusLocationInput fs_revealed = fs_hidden;
  fs_revealed.sidebar_hover_revealed = true;
  assert(DecideFocusLocationTarget(fs_revealed) ==
         FocusLocationTarget::kInlineSidebarAddress);

  // Missing or detached sidebar -> floating overlay.
  FocusLocationInput no_sidebar = base;
  no_sidebar.has_sidebar = false;
  assert(DecideFocusLocationTarget(no_sidebar) ==
         FocusLocationTarget::kFloatingOverlay);

  FocusLocationInput detached = base;
  detached.sidebar_attached = false;
  assert(DecideFocusLocationTarget(detached) ==
         FocusLocationTarget::kFloatingOverlay);

  // Windows Texture Host lacks keyboard/IME forwarding -> floating overlay.
  FocusLocationInput tex_host = base;
  tex_host.sidebar_supports_inline_keyboard = false;
  assert(DecideFocusLocationTarget(tex_host) ==
         FocusLocationTarget::kFloatingOverlay);
}

void TestExhaustiveMatrix() {
  int inline_count = 0;
  int overlay_count = 0;
  for (int mask = 0; mask < 256; ++mask) {
    FocusLocationInput in{
        .has_sidebar = (mask & (1 << 0)) != 0,
        .sidebar_attached = (mask & (1 << 1)) != 0,
        .sidebar_collapsed = (mask & (1 << 2)) != 0,
        .sidebar_hover_revealed = (mask & (1 << 3)) != 0,
        .top_toolbar_visible = (mask & (1 << 4)) != 0,
        .overlay_open = (mask & (1 << 5)) != 0,
        .in_fullscreen = (mask & (1 << 6)) != 0,
        .sidebar_supports_inline_keyboard = (mask & (1 << 7)) != 0,
    };
    const bool expect_inline =
        in.has_sidebar && in.sidebar_attached &&
        in.sidebar_supports_inline_keyboard && !in.top_toolbar_visible &&
        !in.overlay_open &&
        (in.in_fullscreen
             ? in.sidebar_hover_revealed
             : (!in.sidebar_collapsed || in.sidebar_hover_revealed));
    const FocusLocationTarget got = DecideFocusLocationTarget(in);
    assert(got == (expect_inline ? FocusLocationTarget::kInlineSidebarAddress
                                 : FocusLocationTarget::kFloatingOverlay));
    if (got == FocusLocationTarget::kInlineSidebarAddress) {
      ++inline_count;
    } else {
      ++overlay_count;
    }
  }
  // 3 visible states in windowed + 2 visible states in fullscreen (when
  // sidebar_supports_inline_keyboard == true) = 5.
  assert(inline_count == 5);
  assert(overlay_count == 251);
}

}  // namespace

int main() {
  TestNamedScenarios();
  TestExhaustiveMatrix();
  std::printf("INLINE_ADDRESS_POLICY_TEST_OK\n");
  return 0;
}
