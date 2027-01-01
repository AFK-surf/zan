#ifndef CHROME_BROWSER_UI_ZAN_ZAN_BUBBLE_ANCHOR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_BUBBLE_ANCHOR_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_split_header_policy.h"

namespace zan {

// Screen-DIP rectangle used by pure bubble-anchor policy math.
struct BubbleRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  constexpr int right() const { return x + w; }
  constexpr int bottom() const { return y + h; }
  constexpr bool IsEmpty() const { return w <= 0 || h <= 0; }
  constexpr bool operator==(const BubbleRect&) const = default;
};

enum class BubbleAnchorSource {
  kNone,
  kPeekOrLittleZan,
  kSplitHeader,
  kTopToolbar,
  kSidebarCapsule,
  kPageCorner,
};

enum class BubbleAnchorAlignment {
  kLeading,
  kTrailing,
};

// Mirrors ui/packages/shell_ui/top_toolbar.pion layout constants (DIP).
inline constexpr int kBubblePageCornerInsetDip = 8;
inline constexpr int kBubbleBackButtonClearanceDip = 4;
inline constexpr int kTopToolbarPadDip = 8;
inline constexpr int kTopToolbarBtnWidthDip = 32;
inline constexpr int kTopToolbarCompactBtnWidthDip = 28;
inline constexpr int kTopToolbarGapDip = 6;
inline constexpr int kTopToolbarCompactGapDip = 2;
inline constexpr int kTopToolbarSpacerMinDip = 8;
inline constexpr int kTopToolbarUrlMaxWidthDip = 520;
inline constexpr int kTopToolbarMinAddrWidthDip = 24;
inline constexpr int kSplitHeaderLeadButtonsDip = 96;
inline constexpr int kSplitHeaderTrailButtonsDip = 96;
inline constexpr int kLittleZanCtrlHeightDip = 28;
inline constexpr int kLittleZanEdgePadDip = 10;
inline constexpr int kLittleZanBackPullDip = 12;
inline constexpr int kLittleZanGapDip = 8;
inline constexpr int kLittleZanCaptionBtnWidthDip = 46;
inline constexpr int kLittleZanDomainMinRoomDip = 210;
inline constexpr int kLittleZanAddressLeadDip = 96;

struct TopToolbarGeometryInput {
  BubbleRect toolbar_bounds;
  // Physical left/right caption insets from TopToolbarInsets (already
  // converted from logical leading/trailing in zan_top_toolbar_host_policy.h).
  int leading_caption_inset = 0;
  int trailing_caption_inset = 0;
  int leading_seam_inset = 0;
  bool sidebar_visible = false;
  bool spans_window = false;
  bool is_mac = false;
  // Rigid spacer (DIP) inserted between the anchored leading button(s) and
  // Back in PDR-020 spanning mode (0 otherwise).
  int nav_gap_dip = 0;
  // True when the host supplies `sidebarEdgeX` (PDR-020 spanning mode),
  // locking the leading toggle (and Windows Zan Menu) width to 32 DIP without
  // affecting legacy rail-in-place compact 28 DIP buttons.
  bool has_sidebar_edge = false;
  // Non-split visible DRM badge width (26 DIP when visible, 0 otherwise;
  // populated only in PDR-020 spanning mode).
  int drm_badge_w_dip = 0;
  // True when the DRM badge is in an expandable state (`activating` or
  // `playing` with no active prompt; populated only in PDR-020 spanning
  // mode so address width reserves `DRM_BADGE_PILL_LABEL_W = 98` DIP).
  bool drm_may_expand = false;
  // Live DRM word-pill expansion width (0..98 DIP: 0 collapsed, 1..97
  // mid-transition, 98 fully expanded) so address X tracks the shifted field.
  int drm_pill_extra_w_dip = 0;
  // Number of pinned extensions (populated only in PDR-020 spanning
  // mode so address width mirrors top_toolbar.pion's right-group budget).
  int extension_count = 0;
};

struct LittleZanGeometryInput {
  BubbleRect bar_bounds;
  int leading_caption_inset = 0;
  int trailing_caption_inset = 0;
  bool bar_visible = false;
  bool can_go_back = false;
  bool is_mac = false;
  bool win_caption_buttons = false;
};

struct LittleZanBubbleAnchorSnapshot {
  LittleZanGeometryInput geometry;
  BubbleRect page_bounds;
};

struct BubbleAnchorInput {
  BubbleRect peek_or_little_zan_address;
  BubbleRect split_pane_header;
  BubbleRect top_toolbar_address;
  BubbleRect sidebar_address_capsule;
  BubbleRect page_bounds;

  // Navigation back button rect in screen DIPs (empty when not visible).
  BubbleRect back_button_rect;

  bool sidebar_on_right = false;
  bool is_rtl = false;
};

struct BubbleAnchorResult {
  BubbleRect anchor_rect;
  BubbleAnchorSource source = BubbleAnchorSource::kNone;
  BubbleAnchorAlignment alignment = BubbleAnchorAlignment::kLeading;

  constexpr bool IsValid() const {
    return source != BubbleAnchorSource::kNone;
  }
  constexpr bool operator==(const BubbleAnchorResult&) const = default;
};

// Returns true when `anchor` (including a zero-size anchor point) overlaps
// `forbidden`.
constexpr bool BubbleAnchorOverlapsRect(const BubbleRect& anchor,
                                        const BubbleRect& forbidden) {
  if (forbidden.IsEmpty()) {
    return false;
  }
  const int ax0 = anchor.x;
  const int ay0 = anchor.y;
  const int ax1 = anchor.x + (std::max)(anchor.w, 1);
  const int ay1 = anchor.y + (std::max)(anchor.h, 1);
  return ax0 < forbidden.right() && ax1 > forbidden.x &&
         ay0 < forbidden.bottom() && ay1 > forbidden.y;
}

// Computes the navigation back button rect inside Zan's top address toolbar.
constexpr BubbleRect ComputeTopToolbarBackButtonRect(
    const TopToolbarGeometryInput& in) {
  if (in.toolbar_bounds.IsEmpty()) {
    return {};
  }
  const bool span_edge = in.has_sidebar_edge && in.spans_window;
  const int seam =
      (!span_edge && in.leading_seam_inset > 0) ? in.leading_seam_inset : 0;
  const int base_lead = (std::max)(0, kTopToolbarPadDip - seam);
  const int lead = (std::max)(base_lead, (std::max)(0, in.leading_caption_inset));
  const int trail =
      (std::max)(kTopToolbarPadDip, (std::max)(0, in.trailing_caption_inset));
  const bool show_sidebar_toggle = !in.sidebar_visible || in.spans_window;
  const bool show_app_menu = in.spans_window && !in.is_mac;
  const int before_back =
      (show_app_menu ? 1 : 0) + (show_sidebar_toggle ? 1 : 0);
  const int left_n = before_back + 3;  // Back, Forward, Reload.
  const int nav_gap = (span_edge && in.nav_gap_dip > 0) ? in.nav_gap_dip : 0;
  const int inner =
      (std::max)(0, in.toolbar_bounds.w - lead - nav_gap - trail);
  const int need_std =
      (left_n + 1) * kTopToolbarBtnWidthDip + kTopToolbarGapDip +
      kTopToolbarSpacerMinDip + 40;
  const int btn_w =
      inner < need_std ? kTopToolbarCompactBtnWidthDip : kTopToolbarBtnWidthDip;
  const int app_menu_w =
      (span_edge && show_app_menu) ? kTopToolbarBtnWidthDip : btn_w;
  const int toggle_w =
      (span_edge && show_sidebar_toggle) ? kTopToolbarBtnWidthDip : btn_w;
  const int offset_from_leading =
      lead + (show_app_menu ? app_menu_w : 0) +
      (show_sidebar_toggle ? toggle_w : 0) + nav_gap;
  const int x = in.toolbar_bounds.x + offset_from_leading;
  return BubbleRect{x, in.toolbar_bounds.y, btn_w, in.toolbar_bounds.h};
}

// Computes the address box rect inside Zan's top address toolbar (including
// spans-window / 52 DIP icon-rail / PDR-020 modes). TopToolbarInsets already
// resolves physical left/right insets and top_toolbar.pion lays out from
// physical left.
constexpr BubbleRect ComputeTopToolbarAddressRect(
    const TopToolbarGeometryInput& in) {
  if (in.toolbar_bounds.IsEmpty()) {
    return {};
  }
  const bool span_edge = in.has_sidebar_edge && in.spans_window;
  const int seam =
      (!span_edge && in.leading_seam_inset > 0) ? in.leading_seam_inset : 0;
  const int base_lead = (std::max)(0, kTopToolbarPadDip - seam);
  const int lead = (std::max)(base_lead, (std::max)(0, in.leading_caption_inset));
  const int trail =
      (std::max)(kTopToolbarPadDip, (std::max)(0, in.trailing_caption_inset));
  const bool show_sidebar_toggle = !in.sidebar_visible || in.spans_window;
  const bool show_app_menu = in.spans_window && !in.is_mac;
  const int left_n =
      (show_app_menu ? 1 : 0) + (show_sidebar_toggle ? 1 : 0) + 3;
  const int nav_gap = (span_edge && in.nav_gap_dip > 0) ? in.nav_gap_dip : 0;
  const int inner =
      (std::max)(0, in.toolbar_bounds.w - lead - nav_gap - trail);
  const int need_std =
      (left_n + 1) * kTopToolbarBtnWidthDip + kTopToolbarGapDip +
      kTopToolbarSpacerMinDip + 40;
  const bool compact = inner < need_std;
  const int btn_w =
      compact ? kTopToolbarCompactBtnWidthDip : kTopToolbarBtnWidthDip;
  const int btn_delta = kTopToolbarBtnWidthDip - btn_w;
  const int leading_extra =
      span_edge ? ((show_sidebar_toggle ? btn_delta : 0) +
                   (show_app_menu ? btn_delta : 0))
                : 0;
  const int gap_l = compact ? kTopToolbarCompactGapDip : kTopToolbarGapDip;
  const int spacer_min = compact ? 0 : kTopToolbarSpacerMinDip;
  const int drm_w =
      (span_edge && in.drm_badge_w_dip > 0) ? in.drm_badge_w_dip : 0;
  const int left_btns_w = left_n * btn_w + leading_extra;
  const int core_btns_w = left_btns_w + btn_w;
  const int avail = inner - core_btns_w - gap_l - spacer_min - drm_w;
  if (avail < kTopToolbarMinAddrWidthDip) {
    return {};
  }
  int addr_w = (std::min)(avail, kTopToolbarUrlMaxWidthDip);
  int drm_extra_w = 0;
  if (span_edge) {
    // Mirror `top_toolbar.pion:254-275` right-group budget (Site Controls +
    // Copy + Split + visible extensions + drag reserve) in PDR-020 mode.
    constexpr int kUrlMinW = 88;
    constexpr int kDragReserveW = 64;
    constexpr int kMaxPinnedExt = 6;
    const int url_min_w = (std::min)(40, (std::max)(24, avail));
    int rem = inner - core_btns_w - gap_l - spacer_min - drm_w - kUrlMinW;
    int right_btns = 1;  // Site Controls.
    if (rem >= btn_w) {
      right_btns += 1;  // Copy Link.
      rem -= btn_w;
    }
    if (rem >= btn_w) {
      right_btns += 1;  // Split View.
      rem -= btn_w;
    }
    if (in.extension_count > 0 && rem >= btn_w) {
      const int cap = (std::min)(in.extension_count, kMaxPinnedExt);
      const int fit = rem / btn_w;
      right_btns += (std::min)(fit, cap);
    }
    const int avail_mid = (std::max)(
        0, inner - left_btns_w - right_btns * btn_w - gap_l - spacer_min -
               drm_w);
    const int url_budget =
        avail_mid >= kUrlMinW + kDragReserveW + 48
            ? (avail_mid - kDragReserveW)
            : avail_mid;
    constexpr int kDrmPillLabelW = 98;
    const bool allow_drm_pill =
        drm_w > 0 && avail_mid >= kUrlMinW + kDrmPillLabelW + 40;
    if (allow_drm_pill && in.drm_pill_extra_w_dip > 0) {
      drm_extra_w = (std::min)(in.drm_pill_extra_w_dip, kDrmPillLabelW);
    }
    const int eff_url_budget =
        (in.drm_may_expand && allow_drm_pill)
            ? (std::min)(url_budget, avail_mid - kDrmPillLabelW)
            : url_budget;
    addr_w = (std::min)(kTopToolbarUrlMaxWidthDip,
                        (std::max)(url_min_w, eff_url_budget));
  }
  const int offset_from_leading =
      lead + left_btns_w + nav_gap + gap_l + drm_w + drm_extra_w;
  const int x = in.toolbar_bounds.x + offset_from_leading;
  return BubbleRect{x, in.toolbar_bounds.y, addr_w, in.toolbar_bounds.h};
}

// Translates a sidebar address capsule rect (in host-window client DIPs) to
// screen DIPs using the host window's client-area origin (never a Route D
// member browser's offset origin).
constexpr BubbleRect SidebarCapsuleInScreen(const BubbleRect& capsule_in_host,
                                            int host_client_x,
                                            int host_client_y) {
  if (capsule_in_host.IsEmpty()) {
    return {};
  }
  return BubbleRect{host_client_x + capsule_in_host.x,
                    host_client_y + capsule_in_host.y, capsule_in_host.w,
                    capsule_in_host.h};
}

// Computes the address region inside a split pane's 32 DIP header.
constexpr BubbleRect ComputeSplitHeaderAddressRect(
    const BubbleRect& pane_bounds,
    int header_height,
    bool is_rtl) {
  if (pane_bounds.IsEmpty() || header_height <= 0) {
    return {};
  }
  const int h = (std::min)(header_height, pane_bounds.h);
  const int lead = (std::min)(kSplitHeaderLeadButtonsDip, pane_bounds.w / 3);
  const int trail = (std::min)(kSplitHeaderTrailButtonsDip, pane_bounds.w / 3);
  const int w = (std::max)(1, pane_bounds.w - lead - trail);
  const int x = is_rtl ? pane_bounds.right() - lead - w : pane_bounds.x + lead;
  return BubbleRect{x, pane_bounds.y, w, h};
}

// Computes the centered address field rect inside Peek's 32 DIP header, which
// sits directly above `peek_web_bounds`, reusing PlacePeekField SSOT.
constexpr BubbleRect ComputePeekAddressRect(const BubbleRect& peek_web_bounds,
                                            int header_height) {
  if (peek_web_bounds.IsEmpty() || header_height <= 0) {
    return {};
  }
  const PeekField field = PlacePeekField(peek_web_bounds.w);
  if (field.w <= 0 || field.h <= 0) {
    return {};
  }
  return BubbleRect{peek_web_bounds.x + field.x,
                    peek_web_bounds.y - header_height + field.y, field.w,
                    field.h};
}

// Computes Little Zan's expanded Back button rect in screen DIPs when the top
// bar is visible and history back is available (mirrors little_zan_bar.pion).
constexpr BubbleRect ComputeLittleZanBackButtonRect(
    const LittleZanGeometryInput& in) {
  if (!in.bar_visible || in.bar_bounds.IsEmpty() || !in.can_go_back) {
    return {};
  }
  const int lead_inset = (std::max)(0, in.leading_caption_inset);
  const int trail_inset = in.win_caption_buttons
                              ? 3 * kLittleZanCaptionBtnWidthDip
                              : (std::max)(0, in.trailing_caption_inset);
  const int lead_pad = lead_inset + kLittleZanEdgePadDip;
  const int trail_pad = trail_inset + kLittleZanEdgePadDip;
  const int avail = (std::max)(0, in.bar_bounds.w - lead_pad - trail_pad);
  const bool actions_lead = !in.is_mac;
  const int back_room =
      (actions_lead && in.can_go_back)
          ? (kLittleZanCtrlHeightDip + kLittleZanGapDip)
          : 0;
  const int room = avail - back_room;
  if (room < kLittleZanDomainMinRoomDip) {
    return {};
  }
  const int back_pull = lead_inset > 0 ? kLittleZanBackPullDip : 0;
  const int x = in.bar_bounds.x + lead_pad - back_pull;
  const int h = (std::min)(kLittleZanCtrlHeightDip, in.bar_bounds.h);
  const int y = in.bar_bounds.y + (in.bar_bounds.h - h) / 2;
  return BubbleRect{x, y, kLittleZanCtrlHeightDip, h};
}

// Converts a physical horizontal edge (`visual_right`) into the logical
// BubbleBorder::Arrow alignment expected by Chromium Views. Views mirrors
// BubbleBorder::Arrow automatically in RTL (bubble_dialog_delegate_view.cc),
// so a visual right edge in RTL requires logical kLeading (TOP_LEFT), while a
// visual left edge in RTL requires logical kTrailing (TOP_RIGHT).
constexpr BubbleAnchorAlignment LogicalBubbleAlignmentForVisualEdge(
    bool visual_right,
    bool is_rtl) {
  return (visual_right != is_rtl) ? BubbleAnchorAlignment::kTrailing
                                  : BubbleAnchorAlignment::kLeading;
}

// Computes Little Zan's address anchor rect from its real bar bounds. Returns
// empty when the bar is hidden (e.g. tab fullscreen / remote fallback) or too
// narrow to show the domain (`room < 210`, matching little_zan_bar.pion), so
// ResolveBubbleAnchor falls back to the 8 DIP page corner without subtracting
// 41 DIP.
constexpr BubbleRect ComputeLittleZanAddressRect(
    const LittleZanGeometryInput& in) {
  if (!in.bar_visible || in.bar_bounds.IsEmpty()) {
    return {};
  }
  const int lead_inset = (std::max)(0, in.leading_caption_inset);
  const int trail_inset = in.win_caption_buttons
                              ? 3 * kLittleZanCaptionBtnWidthDip
                              : (std::max)(0, in.trailing_caption_inset);
  const int lead_pad = lead_inset + kLittleZanEdgePadDip;
  const int trail_pad = trail_inset + kLittleZanEdgePadDip;
  const int avail = (std::max)(0, in.bar_bounds.w - lead_pad - trail_pad);
  const bool actions_lead = !in.is_mac;
  const int back_room =
      (actions_lead && in.can_go_back)
          ? (kLittleZanCtrlHeightDip + kLittleZanGapDip)
          : 0;
  const int room = avail - back_room;
  if (room < kLittleZanDomainMinRoomDip) {
    return {};
  }
  const BubbleRect back = ComputeLittleZanBackButtonRect(in);
  int min_left = in.bar_bounds.x + lead_pad;
  if (!back.IsEmpty()) {
    min_left = (std::max)(min_left, back.right() + kLittleZanGapDip);
  }
  const int max_right = in.bar_bounds.right() - trail_pad;
  if (max_right <= min_left) {
    return {};
  }
  const int sym_lead =
      (std::min)(kLittleZanAddressLeadDip, in.bar_bounds.w / 3);
  const int left = (std::max)(in.bar_bounds.x + sym_lead, min_left);
  const int right = (std::min)(in.bar_bounds.right() - sym_lead, max_right);
  const int final_right = right > left ? right : max_right;
  if (final_right <= left) {
    return {};
  }
  return BubbleRect{left, in.bar_bounds.y, final_right - left, in.bar_bounds.h};
}

// Resolves the Chromium native bubble anchor rect for a Zan window or
// standalone surface. Priority:
//   1. Peek / Little Zan address bar
//   2. Split View pane header address
//   3. Top address toolbar (including 52 DIP icon rail mode)
//   4. Expanded sidebar address capsule (left or right)
//   5. Full-hidden / fullscreen fallback: page top corner on the sidebar side,
//      inset by 8 DIP
//
// Hard invariant: whenever `in.back_button_rect` is non-empty, the returned
// anchor rect never intersects `in.back_button_rect` and opens downward clear
// of `in.back_button_rect`.
constexpr BubbleAnchorResult ResolveBubbleAnchor(const BubbleAnchorInput& in) {
  BubbleAnchorResult out;
  const BubbleAnchorAlignment default_align =
      in.is_rtl ? BubbleAnchorAlignment::kTrailing
                : BubbleAnchorAlignment::kLeading;
  const bool visual_right =
      IsSidebarOnVisualRightEdge(in.sidebar_on_right, in.is_rtl);

  if (!in.peek_or_little_zan_address.IsEmpty()) {
    out.anchor_rect = in.peek_or_little_zan_address;
    out.source = BubbleAnchorSource::kPeekOrLittleZan;
    out.alignment = default_align;
  } else if (!in.split_pane_header.IsEmpty()) {
    out.anchor_rect = in.split_pane_header;
    out.source = BubbleAnchorSource::kSplitHeader;
    out.alignment = default_align;
  } else if (!in.top_toolbar_address.IsEmpty()) {
    out.anchor_rect = in.top_toolbar_address;
    out.source = BubbleAnchorSource::kTopToolbar;
    out.alignment = default_align;
  } else if (!in.sidebar_address_capsule.IsEmpty()) {
    out.anchor_rect = in.sidebar_address_capsule;
    out.source = BubbleAnchorSource::kSidebarCapsule;
    out.alignment = LogicalBubbleAlignmentForVisualEdge(visual_right, in.is_rtl);
  } else if (!in.page_bounds.IsEmpty()) {
    const int inset_x =
        (std::min)(kBubblePageCornerInsetDip, (std::max)(0, in.page_bounds.w / 2));
    const int inset_y =
        (std::min)(kBubblePageCornerInsetDip, (std::max)(0, in.page_bounds.h / 2));
    const int x = visual_right ? in.page_bounds.right() - inset_x
                               : in.page_bounds.x + inset_x;
    out.anchor_rect = BubbleRect{x, in.page_bounds.y + inset_y, 0, 0};
    out.source = BubbleAnchorSource::kPageCorner;
    out.alignment = LogicalBubbleAlignmentForVisualEdge(visual_right, in.is_rtl);
  } else {
    return out;
  }

  // Hard invariant: never overlap the navigation back button or place the
  // downward bubble drop-edge inside the back button band.
  if (!in.back_button_rect.IsEmpty()) {
    const bool overlaps_anchor =
        BubbleAnchorOverlapsRect(out.anchor_rect, in.back_button_rect);
    const bool overlaps_drop_edge =
        out.anchor_rect.x < in.back_button_rect.right() &&
        out.anchor_rect.x + (std::max)(out.anchor_rect.w, 1) >
            in.back_button_rect.x &&
        out.anchor_rect.bottom() >= in.back_button_rect.y &&
        out.anchor_rect.bottom() < in.back_button_rect.bottom();
    if (overlaps_anchor || overlaps_drop_edge) {
      out.anchor_rect.y =
          in.back_button_rect.bottom() + kBubbleBackButtonClearanceDip;
    }
  }
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_BUBBLE_ANCHOR_POLICY_H_
