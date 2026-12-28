#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace zan {

inline constexpr int kZanToastMarginTrailingDip = 28;
inline constexpr int kZanToastMarginTopDip = 28;
inline constexpr int kZanToastHeightDip = 44;
inline constexpr int kZanToastCornerRadiusDip = 14;
inline constexpr int kZanToastShadowPadDip = 28;
inline constexpr int kZanToastMinWidthDip = 140;
inline constexpr int kZanToastMaxWidthDip = 460;
inline constexpr int kZanToastDurationMs = 2000;
inline constexpr int kZanToastActionDurationMs = 3000;
inline constexpr int kZanToastDrmRetryDurationMs = 6000;
// The action of a toast that says how to undo what was done: its trailing check
// is an Undo button.
inline constexpr char kZanToastUndoAction[] = "undo";
// Action for a Mixed DRM Tab failure/crash toast: its trailing control is a
// Retry button that calls `OnUserRequestContainer()`.
inline constexpr char kZanToastDrmRetryAction[] = "drmRetry";
// Its width, where the check and the other actions' buttons are 28 DIP
// (`TOAST_UNDO_W` in toast_view.pion).
inline constexpr int kZanToastUndoButtonWidthDip = 54;
inline constexpr int kZanToastDrmRetryButtonWidthDip = 54;
inline constexpr std::string_view kZanBackgroundTabToastMessage =
    "New background tab opened!";

// Warm amber fallback matching Arc/Zen toast styling when no Space color is set.
inline constexpr uint32_t kZanToastDefaultFillArgb = 0xFFE87A14u;
inline constexpr uint32_t kZanToastDarkInkArgb = 0xFF141414u;
inline constexpr uint32_t kZanToastLightInkArgb = 0xFFFFFFFFu;

struct ToastColors {
  uint32_t fill_argb = kZanToastDefaultFillArgb;
  uint32_t ink_argb = kZanToastDarkInkArgb;
  uint32_t badge_fill_argb = 0x26FFFFFFu;
  uint32_t border_argb = 0x28000000u;
};

struct ToastBounds {
  // Outer translucent widget bounds in screen DIPs (includes shadow padding).
  int widget_x = 0;
  int widget_y = 0;
  int widget_w = 0;
  int widget_h = 0;
  // Pill rectangle inside the widget in local DIPs.
  int pill_x = 0;
  int pill_y = 0;
  int pill_w = 0;
  int pill_h = 0;
};

namespace detail {

inline double SrgbToLinear(uint8_t c) {
  const double v = static_cast<double>(c) / 255.0;
  return v <= 0.04045 ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
}

inline double RelativeLuminance(uint32_t argb) {
  const uint8_t r = static_cast<uint8_t>((argb >> 16) & 0xFFu);
  const uint8_t g = static_cast<uint8_t>((argb >> 8) & 0xFFu);
  const uint8_t b = static_cast<uint8_t>(argb & 0xFFu);
  return 0.2126 * SrgbToLinear(r) + 0.7152 * SrgbToLinear(g) +
         0.0722 * SrgbToLinear(b);
}

inline uint32_t MixOpaqueRgb(uint32_t a, uint32_t b, double t) {
  const double clamped = std::clamp(t, 0.0, 1.0);
  auto mix_ch = [clamped](uint8_t c0, uint8_t c1) -> uint32_t {
    const double v =
        static_cast<double>(c0) + (static_cast<double>(c1) - c0) * clamped;
    return static_cast<uint32_t>(std::clamp(std::lround(v), 0L, 255L));
  };
  const uint32_t r = mix_ch(static_cast<uint8_t>((a >> 16) & 0xFFu),
                            static_cast<uint8_t>((b >> 16) & 0xFFu));
  const uint32_t g = mix_ch(static_cast<uint8_t>((a >> 8) & 0xFFu),
                            static_cast<uint8_t>((b >> 8) & 0xFFu));
  const uint32_t bl = mix_ch(static_cast<uint8_t>(a & 0xFFu),
                             static_cast<uint8_t>(b & 0xFFu));
  return 0xFF000000u | (r << 16) | (g << 8) | bl;
}

}  // namespace detail

inline double ToastContrastRatio(uint32_t argb_a, uint32_t argb_b) {
  const double l1 = detail::RelativeLuminance(argb_a);
  const double l2 = detail::RelativeLuminance(argb_b);
  const double hi = std::max(l1, l2);
  const double lo = std::min(l1, l2);
  return (hi + 0.05) / (lo + 0.05);
}

// Converts Chromium 0xAARRGGBB SkColor to Pion/Invar 0xRRGGBBAA color integer.
inline uint32_t ArgbToRgba(uint32_t argb) {
  const uint32_t a = (argb >> 24) & 0xFFu;
  return ((argb & 0x00FFFFFFu) << 8) | a;
}

// Classifies a Chromium ARGB dialog background (`ui::kColorDialogBackground`)
// as dark vs light using ITU-R BT.601 luma, matching ZanInvarSidebar.
inline bool IsDarkDialogBackgroundArgb(uint32_t argb) {
  const int luma = static_cast<int>((argb >> 16) & 0xFFu) * 299 +
                   static_cast<int>((argb >> 8) & 0xFFu) * 587 +
                   static_cast<int>(argb & 0xFFu) * 114;
  return luma < 128000;
}

// Computes an opaque Space-tinted pill fill and WCAG AA (>= 4.5:1) foreground
// ink, gently adjusting fill brightness only if the raw Space color falls in
// the mid-luminance gap where neither dark nor light ink hits 4.5:1.
// The badge tint shifts away from ink so badge iconography strictly exceeds
// 4.5:1 contrast across all 16,777,216 opaque inputs.
inline ToastColors ComputeToastColors(std::optional<uint32_t> space_frame_argb) {
  uint32_t fill = kZanToastDefaultFillArgb;
  if (space_frame_argb.has_value() && ((*space_frame_argb >> 24) & 0xFFu) > 0) {
    fill = 0xFF000000u | (*space_frame_argb & 0x00FFFFFFu);
  }
  const double c_dark = ToastContrastRatio(fill, kZanToastDarkInkArgb);
  const double c_light = ToastContrastRatio(fill, kZanToastLightInkArgb);
  const bool use_dark_ink = c_dark >= c_light;
  const uint32_t ink =
      use_dark_ink ? kZanToastDarkInkArgb : kZanToastLightInkArgb;
  const uint32_t push_target = use_dark_ink ? 0xFFFFFFFFu : 0xFF000000u;
  uint32_t adjusted = fill;
  for (int step = 1; step <= 12 && ToastContrastRatio(adjusted, ink) < 4.5;
       ++step) {
    adjusted = detail::MixOpaqueRgb(fill, push_target, 0.06 * step);
  }
  ToastColors out;
  out.fill_argb = adjusted;
  out.ink_argb = ink;
  out.badge_fill_argb = use_dark_ink ? 0x26FFFFFFu : 0x24000000u;
  out.border_argb = use_dark_ink ? 0x28000000u : 0x2EFFFFFFu;
  return out;
}

// Deterministic width estimator for the Pion/Invar toast pill (in DIPs),
// avoiding Chromium Views text measurement on the host side.
inline int EstimateToastPillWidthDip(std::string_view message,
                                     std::string_view action_kind = {}) {
  int text_w = 0;
  if (action_kind == kZanToastUndoAction) {
    text_w = kZanToastUndoButtonWidthDip - 28;
  } else if (action_kind == kZanToastDrmRetryAction) {
    text_w = kZanToastDrmRetryButtonWidthDip - 28;
  }
  for (size_t i = 0; i < message.size();) {
    const unsigned char c = static_cast<unsigned char>(message[i]);
    if (c < 0x80u) {
      text_w += (c == 'i' || c == 'l' || c == '!' || c == '.' || c == ' ')
                    ? 5
                    : 8;
      ++i;
    } else if ((c & 0xE0u) == 0xC0u) {
      text_w += 9;
      i += 2;
    } else if ((c & 0xF0u) == 0xE0u) {
      text_w += 13;
      i += 3;
    } else {
      text_w += 14;
      i += 4;
    }
  }
  // 12pt leading + text + 8pt gap + 28pt badge/button (Undo: wider) + 8pt trailing + 10pt breathing.
  return std::clamp(66 + text_w, kZanToastMinWidthDip, kZanToastMaxWidthDip);
}

// Computes screen coordinates for the non-activating top-trailing toast pill.
// Guarantees both the outer translucent widget and inner pill stay strictly
// within [anchor_x, anchor_x + anchor_w] x [anchor_y, anchor_y + anchor_h]
// for every positive anchor size, LTR/RTL, and negative screen coordinates.
inline ToastBounds ComputeToastBoundsInScreen(int anchor_x,
                                              int anchor_y,
                                              int anchor_w,
                                              int anchor_h,
                                              int preferred_pill_w,
                                              int top_inset_dip,
                                              bool is_rtl) {
  ToastBounds out;
  if (anchor_w <= 0 || anchor_h <= 0) {
    return out;
  }
  const int safe_top_inset = std::max(0, top_inset_dip);
  const int pad = std::min(
      kZanToastShadowPadDip,
      std::min((anchor_w - 1) / 2, (anchor_h - 1) / 2));
  const int max_pill_w_fit = std::max(1, anchor_w - 2 * pad);
  const int max_pill_w_margin =
      anchor_w - 2 * kZanToastMarginTrailingDip > 0
          ? std::min(max_pill_w_fit, anchor_w - 2 * kZanToastMarginTrailingDip)
          : max_pill_w_fit;
  const int max_w = std::max(1, std::min(kZanToastMaxWidthDip, max_pill_w_margin));
  const int clamped_min_w = std::min(kZanToastMinWidthDip, max_w);
  const int pill_w = std::clamp(preferred_pill_w, clamped_min_w, max_w);
  const int pill_h = std::min(kZanToastHeightDip, std::max(1, anchor_h - 2 * pad));

  const int widget_w = pill_w + 2 * pad;
  const int widget_h = pill_h + 2 * pad;

  const int64_t max_rel_x =
      std::max<int64_t>(0, static_cast<int64_t>(anchor_w) - widget_w);
  const int64_t desired_rel_x =
      is_rtl ? (static_cast<int64_t>(kZanToastMarginTrailingDip) - pad)
             : (static_cast<int64_t>(anchor_w) - kZanToastMarginTrailingDip -
                pill_w - pad);
  const int64_t rel_x = std::clamp<int64_t>(desired_rel_x, 0, max_rel_x);

  const int64_t max_rel_y =
      std::max<int64_t>(0, static_cast<int64_t>(anchor_h) - widget_h);
  const int64_t desired_rel_y =
      static_cast<int64_t>(safe_top_inset) + kZanToastMarginTopDip - pad;
  const int64_t rel_y = std::clamp<int64_t>(desired_rel_y, 0, max_rel_y);

  const int64_t kIntMin = static_cast<int64_t>(std::numeric_limits<int>::min());
  const int64_t kIntMax = static_cast<int64_t>(std::numeric_limits<int>::max());
  out.widget_x = static_cast<int>(std::clamp<int64_t>(
      static_cast<int64_t>(anchor_x) + rel_x, kIntMin, kIntMax));
  out.widget_y = static_cast<int>(std::clamp<int64_t>(
      static_cast<int64_t>(anchor_y) + rel_y, kIntMin, kIntMax));
  out.widget_w = widget_w;
  out.widget_h = widget_h;
  out.pill_x = pad;
  out.pill_y = pad;
  out.pill_w = pill_w;
  out.pill_h = pill_h;
  return out;
}

// Matches Chromium's GURL::IsAboutBlank() semantics for canonical specs:
// "about:blank" with optional trailing '/' followed by end, '?query', or '#ref'.
inline bool IsAboutBlankSpec(std::string_view url) {
  constexpr std::string_view kPrefix = "about:blank";
  if (url.size() < kPrefix.size() ||
      url.substr(0, kPrefix.size()) != kPrefix) {
    return false;
  }
  std::string_view rest = url.substr(kPrefix.size());
  if (!rest.empty() && rest.front() == '/') {
    rest.remove_prefix(1);
  }
  return rest.empty() || rest.front() == '?' || rest.front() == '#';
}

// Matches Chromium's internal New Tab Page scheme + host URLs
// (chrome://newtab, chrome://new-tab-page, chrome://new-tab-page-third-party,
// chrome-native://newtab) with any trailing path, '?query', or '#fragment'.
inline bool IsInternalNewTabUrlSpec(std::string_view url) {
  constexpr std::string_view kChromePrefix = "chrome://";
  constexpr std::string_view kChromeNativePrefix = "chrome-native://";
  std::string_view rest;
  if (url.size() > kChromePrefix.size() &&
      url.substr(0, kChromePrefix.size()) == kChromePrefix) {
    rest = url.substr(kChromePrefix.size());
  } else if (url.size() > kChromeNativePrefix.size() &&
             url.substr(0, kChromeNativePrefix.size()) == kChromeNativePrefix) {
    rest = url.substr(kChromeNativePrefix.size());
  } else {
    return false;
  }
  const size_t host_end = rest.find_first_of("/?#");
  const std::string_view host =
      host_end == std::string_view::npos ? rest : rest.substr(0, host_end);
  return host == "newtab" || host == "new-tab-page" ||
         host == "new-tab-page-third-party";
}

// Rejects empty / blank / internal New Tab URLs so Ctrl/Cmd+Shift+C on a blank
// tab never clobbers the user's clipboard with about:blank or chrome://newtab/.
inline bool ShouldCopyTabUrl(std::string_view url) {
  if (url.empty() || IsAboutBlankSpec(url) || IsInternalNewTabUrlSpec(url)) {
    return false;
  }
  return true;
}

// Returns true when `mime_type` identifies a PDF document (ignoring any
// trailing MIME parameters such as "; charset=utf-8" and ASCII case).
inline bool IsPdfMimeType(std::string_view mime_type) {
  const size_t semi = mime_type.find(';');
  std::string_view media =
      semi == std::string_view::npos ? mime_type : mime_type.substr(0, semi);
  while (!media.empty() && (media.front() == ' ' || media.front() == '\t')) {
    media.remove_prefix(1);
  }
  while (!media.empty() && (media.back() == ' ' || media.back() == '\t')) {
    media.remove_suffix(1);
  }
  constexpr std::string_view kPdf = "application/pdf";
  if (media.size() != kPdf.size()) {
    return false;
  }
  for (size_t i = 0; i < kPdf.size(); ++i) {
    unsigned char c = static_cast<unsigned char>(media[i]);
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<unsigned char>(c + ('a' - 'A'));
    }
    if (static_cast<char>(c) != kPdf[i]) {
      return false;
    }
  }
  return true;
}

struct ZoomToastInput {
  bool is_active_tab = false;
  bool is_active_host_window = false;
  bool is_empty_placeholder = false;
  bool is_blank_or_internal_ntp = false;
  bool is_pdf_document = false;
  bool has_persistent_zoom_indicator = false;
  bool sidebar_collapsed = false;
  bool can_show_bubble = false;
  int old_zoom_percent = 100;
  int new_zoom_percent = 100;
};

// Suppresses zoom toasts on tab switches, initial loads, navigation default-zoom
// restores (`can_show_bubble == false`), blank/NTP/placeholder/PDF tabs, no-op
// zoom changes, and when a persistent zoom indicator is already visible.
inline bool ShouldShowZoomToast(const ZoomToastInput& in) {
  if (!in.is_active_tab || !in.is_active_host_window || !in.can_show_bubble) {
    return false;
  }
  if (in.is_empty_placeholder || in.is_blank_or_internal_ntp ||
      in.is_pdf_document) {
    return false;
  }
  if (in.has_persistent_zoom_indicator && !in.sidebar_collapsed) {
    return false;
  }
  if (in.new_zoom_percent <= 0 || in.old_zoom_percent == in.new_zoom_percent) {
    return false;
  }
  return true;
}

inline std::string FormatZoomToast(int zoom_percent) {
  if (zoom_percent <= 0) {
    return std::string();
  }
  return std::to_string(zoom_percent) + "%";
}

inline bool ShouldShowClearTodayToast(int closed_count,
                                      bool is_active_host_window) {
  return closed_count >= 1 && is_active_host_window;
}

// Reopen Closed Tab (`IDC_RESTORE_TAB`) is bound to Cmd+Shift+T on macOS and
// Ctrl+Shift+T on Windows/Linux (matches `settings_panel.pion` &
// `zan_win_layout_policy.h`).
inline std::string FormatClearTodayToast(bool is_mac) {
  return is_mac ? "Tabs closed! Use \xE2\x8C\x98\xE2\x87\xA7T to undo."
                : "Tabs closed! Use Ctrl+Shift+T to undo.";
}

struct SidebarCollapseToastState {
  bool was_collapsed_or_collapsing = false;
  bool explicit_toggle_pending = false;
};

inline void MarkExplicitSidebarToggle(SidebarCollapseToastState& state,
                                      bool target_collapsed) {
  state.explicit_toggle_pending = target_collapsed;
}

// Emits the sidebar-hidden hint only on a fresh `expanded -> collapsed` edge
// caused by dragging the sidebar narrow (not an explicit Toggle Sidebar action,
// not animation completion `collapsing -> collapsed`, and not fullscreen).
inline bool ShouldShowSidebarHiddenToast(SidebarCollapseToastState& state,
                                         bool now_collapsed_or_collapsing,
                                         bool is_active_host_window,
                                         bool is_fullscreen) {
  if (!now_collapsed_or_collapsing) {
    state.was_collapsed_or_collapsing = false;
    state.explicit_toggle_pending = false;
    return false;
  }
  if (state.was_collapsed_or_collapsing) {
    return false;
  }
  state.was_collapsed_or_collapsing = true;
  const bool was_explicit = state.explicit_toggle_pending;
  state.explicit_toggle_pending = false;
  return !was_explicit && is_active_host_window && !is_fullscreen;
}

inline std::string FormatSidebarHiddenToast(bool is_mac) {
  return is_mac ? "Sidebar hidden! Use \xE2\x8C\x98S to bring it back."
                : "Sidebar hidden! Use Ctrl+Shift+S to bring it back.";
}

struct SplitLimitToastInput {
  bool has_valid_active = false;
  bool active_is_placeholder = false;
  bool target_is_placeholder = false;
  bool active_already_in_split = false;
  bool target_already_in_split = false;
};

// Shows the split-limit toast only when splitting fails because the active or
// target tab is already in a split view (not for empty/placeholder/no-partner).
inline bool ShouldShowSplitLimitToast(const SplitLimitToastInput& in) {
  if (!in.has_valid_active || in.active_is_placeholder ||
      in.target_is_placeholder) {
    return false;
  }
  return in.active_already_in_split || in.target_already_in_split;
}

inline std::string FormatSplitLimitToast() {
  return "Can't add more panels to the split view!";
}

enum class RenameTargetKind {
  kProfile,
  kSpace,
  kTab,
};

inline std::string FormatRenameToast(RenameTargetKind kind) {
  switch (kind) {
    case RenameTargetKind::kProfile:
      return "Profile renamed!";
    case RenameTargetKind::kSpace:
      return "Space renamed!";
    case RenameTargetKind::kTab:
      return "Tab renamed!";
  }
  return std::string();
}

// Inputs for deciding whether a TabStripModel change should surface the
// interactive "New background tab opened!" toast. Matches Zen's compact-mode
// rule: only notify when the sidebar is collapsed (so the new tab row is not
// already visible sliding into a pinned sidebar), a single real tab is inserted
// in the background of an active normal browser window that already has another
// real active tab, and the window is past initial startup / session restore.
struct BackgroundTabToastInput {
  bool is_insert = false;
  int inserted_count = 0;
  bool active_tab_changed = false;
  bool inserted_is_placeholder = false;
  bool has_other_real_active_tab = false;
  bool is_normal_browser = false;
  bool is_active_window = false;
  bool is_restoring_session = false;
  bool initial_snapshot_pushed = false;
  bool sidebar_collapsed = false;
};

inline bool ShouldShowBackgroundTabToast(const BackgroundTabToastInput& in) {
  return in.is_insert && in.inserted_count == 1 && !in.active_tab_changed &&
         !in.inserted_is_placeholder && in.has_other_real_active_tab &&
         in.is_normal_browser && in.is_active_window &&
         !in.is_restoring_session && in.initial_snapshot_pushed &&
         in.sidebar_collapsed;
}

inline int ToastDurationMs(bool has_action) {
  return has_action ? kZanToastActionDurationMs : kZanToastDurationMs;
}

inline int ToastDurationMsForAction(std::string_view action_kind) {
  if (action_kind == kZanToastDrmRetryAction) {
    return kZanToastDrmRetryDurationMs;
  }
  return ToastDurationMs(!action_kind.empty());
}

inline std::string FormatDrmFallbackToast(bool is_crash) {
  return is_crash ? "System Playback stopped. Using standard mode."
                  : "System Playback failed. Using standard mode.";
}

inline bool ShouldDismissBackgroundTabToastOnActivate(
    std::optional<int> toast_tab_id,
    int newly_active_tab_id) {
  return toast_tab_id.has_value() && newly_active_tab_id > 0 &&
         *toast_tab_id == newly_active_tab_id;
}

inline bool ShouldDismissDrmRetryToastWhenNotVisible(
    std::string_view action_kind,
    std::optional<int> toast_tab_id,
    bool tab_still_visible) {
  return action_kind == kZanToastDrmRetryAction &&
         toast_tab_id.has_value() && *toast_tab_id > 0 && !tab_still_visible;
}

inline bool ShouldDismissBackgroundTabToastOnRemove(
    std::optional<int> toast_tab_id,
    int removed_tab_id) {
  return toast_tab_id.has_value() && removed_tab_id > 0 &&
         *toast_tab_id == removed_tab_id;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_
