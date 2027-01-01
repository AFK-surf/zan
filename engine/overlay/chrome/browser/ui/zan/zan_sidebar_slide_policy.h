#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SLIDE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SLIDE_POLICY_H_

#include <string_view>

namespace zan {

// Reveal the sidebar toggle only once the expanding sidebar has fully settled
// at its resting edge (`shell_x_dip >= 0`) so it never fades in while sliding
// across the macOS traffic-light region.
inline constexpr int kSidebarSlideExpandRevealRemainingDip = 0;

// Synchronous sidebar origin push threshold (DIP): while the sliding sidebar's
// visible right edge (`shell_origin_x_dip + shell_width_dip`) stays right of
// this threshold, push `sidebarOriginX` synchronously on the same frame so the
// macOS sidebar toggle stays pixel-locked next to the traffic lights with zero
// 16 ms coalescing lag during both collapse and expand.
inline constexpr int kSidebarSlideSyncPushMinEdgeDip = 64;

enum class SidebarSlideCollapseState {
  kExpanded,
  kCollapsing,
  kCollapsed,
};

struct SidebarSlideInput {
  SidebarSlideCollapseState collapse_state =
      SidebarSlideCollapseState::kExpanded;
  bool rail_in_place = false;
  bool sidebar_right = false;
  bool flyout_active = false;
  bool docking_flyout = false;
  bool shell_visible = true;
  bool window_laid_out = true;
  // Window-space DIP origin x of ZanShellView (negative while sliding left).
  int shell_x_dip = 0;
  int shell_width_dip = 0;
  int uncollapsed_width_dip = 240;
};

// Computes the optional `sidebarSlide` snapshot wire value ("out" while
// collapsing, "in" while expanding with >0 DIP remaining, empty at rest or in
// modes where the toggle does not hand off across traffic lights).
constexpr std::string_view ComputeSidebarSlideWire(
    const SidebarSlideInput& input) {
  if (input.rail_in_place || input.sidebar_right || input.flyout_active ||
      input.docking_flyout || !input.window_laid_out) {
    return {};
  }
  if (input.collapse_state == SidebarSlideCollapseState::kCollapsing) {
    return "out";
  }
  if (input.collapse_state == SidebarSlideCollapseState::kCollapsed) {
    return {};
  }
  const int remaining_dip =
      input.shell_visible
          ? (input.shell_x_dip < 0 ? -input.shell_x_dip : 0)
          : (input.uncollapsed_width_dip > 0 ? input.uncollapsed_width_dip : 0);
  if (remaining_dip > kSidebarSlideExpandRevealRemainingDip) {
    return "in";
  }
  return {};
}

// Computes the visible right edge (window-space DIP) of the sliding left
// sidebar, or -1 when no slide handoff is active.
constexpr int ComputeSidebarEdgeXDip(const SidebarSlideInput& input) {
  if (ComputeSidebarSlideWire(input).empty()) {
    return -1;
  }
  if (!input.shell_visible) {
    return 0;
  }
  const int edge = input.shell_x_dip + input.shell_width_dip;
  return edge > 0 ? edge : 0;
}

// Returns true when the sidebar snapshot must push synchronously on the same
// frame (bypassing 16 ms coalescing) so the macOS toggle's composite counter-
// offset tracks `sidebarOriginX` without lag while the toggle overlaps the
// sidebar surface.
constexpr bool ShouldPushSidebarSlideSync(std::string_view slide_wire,
                                          int shell_origin_x_dip,
                                          int shell_width_dip) {
  return (slide_wire == "out" || slide_wire == "in") &&
         shell_width_dip > 0 &&
         (shell_origin_x_dip + shell_width_dip) >
             kSidebarSlideSyncPushMinEdgeDip;
}

// Returns true when the top toolbar has received the collapsed leading caption
// inset (>0) before its own bounds have moved to window x == 0 (the transient
// Adjust-before-bounds half-step), so snapshot emission must wait for Layout().
constexpr bool ShouldDeferTopToolbarInsetPush(int leading_caption_inset_dip,
                                              int toolbar_origin_x_dip) {
  return leading_caption_inset_dip > 0 && toolbar_origin_x_dip > 0;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_SLIDE_POLICY_H_
