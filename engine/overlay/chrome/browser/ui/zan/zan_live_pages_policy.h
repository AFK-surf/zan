#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

// Pure C++20 policy SSOT for PDR-018 Live Pages (capability gating, strict
// 320 DIP base-pane floor, warm-pool LRU eviction protection, companion close
// routing, overlay bounds geometry, and binding-set diff).
// Avoids std::min/std::max so Windows <windows.h> macros never collide.
namespace live_pages_wire {

inline constexpr int kProtocolVersion = 1;
inline constexpr std::string_view kSurfaceKind = "live_pages_rail";
inline constexpr std::string_view kErrInvalidPin = "invalid_pin";
inline constexpr std::string_view kErrAlreadySplit = "already_split";
inline constexpr std::string_view kErrNoBaseTab = "no_base_tab";
inline constexpr std::string_view kErrNotLive = "not_live";
inline constexpr std::string_view kErrFolderNotFound = "folder_not_found";
inline constexpr std::string_view kErrLiveFolderConflict =
    "live_folder_conflict";
inline constexpr std::string_view kErrCapabilityMissing = "capability_missing";
inline constexpr std::string_view kErrWindowUnavailable = "window_unavailable";

}  // namespace live_pages_wire

inline constexpr bool kLivePagesHostRuntimeEnabled = false;
inline constexpr int kLivePagesRailWidthDip = 52;
inline constexpr int kLivePagesGapDip = 8;
inline constexpr int kLivePagesSplitDividerWidthDip = 10;
inline constexpr int kLivePagesCardDefaultWidthDip = 420;
inline constexpr int kLivePagesCardMinWidthDip = 320;
inline constexpr int kLivePagesCardMaxWidthDip = 720;
inline constexpr int kLivePagesCardHardFloorDip = 200;
inline constexpr int kLivePagesCardCornerRadiusDip = 12;
inline constexpr int kLivePagesCardHeaderHeightDip = 32;
inline constexpr int kLivePagesCardHeaderDividerHeightDip = 1;
inline constexpr int kLivePagesCardResizeHandleWidthDip = 6;
inline constexpr int kLivePagesCardHeaderButtonWidthDip = 28;
inline constexpr int kLivePagesCardHeaderButtonHeightDip = 24;
inline constexpr int kLivePagesCardHeaderButtonGapDip = 2;
inline constexpr int kLivePagesBaseMinFloorDip = 320;
inline constexpr int kLivePagesWinTopClearanceDip = 34;
inline constexpr size_t kLivePagesWarmPoolLimit = 3;

inline constexpr int LivePagesMinInt(int a, int b) { return a < b ? a : b; }
inline constexpr int LivePagesMaxInt(int a, int b) { return a > b ? a : b; }

inline constexpr int ComputeLivePagesRailTopClearanceDip(
    bool is_win,
    bool rail_on_right,
    bool top_toolbar_hidden,
    bool fullscreen,
    int container_top_dip) {
  if (fullscreen || !top_toolbar_hidden || !is_win || !rail_on_right) return 0;
  return LivePagesMaxInt(0, kLivePagesWinTopClearanceDip - container_top_dip);
}

inline constexpr int ComputeLivePagesCardTopInsetDip(bool is_win,
                                                     bool rail_on_right,
                                                     bool top_toolbar_hidden,
                                                     bool fullscreen,
                                                     int contents_top_dip) {
  const int clearance = ComputeLivePagesRailTopClearanceDip(
      is_win, rail_on_right, top_toolbar_hidden, fullscreen, contents_top_dip);
  return clearance + kLivePagesGapDip;
}

inline constexpr bool ShouldGateLivePages(bool host_enabled,
                                          uint32_t ui_caps) {
  return host_enabled && (ui_caps & ZAN_INVAR_CAP_LIVE_PAGES) != 0u;
}

// MultiContentsView deducts side frame insets and the 10 DIP resize divider
// (4 + 6 DIP) before dividing width between the two split panes.
inline constexpr int ComputeLivePagesNetSplitWidthDip(int container_width_dip,
                                                      int side_insets_dip) {
  return LivePagesMaxInt(
      0, container_width_dip - LivePagesMaxInt(0, side_insets_dip) -
             kLivePagesSplitDividerWidthDip);
}

// Strict PDR-018 floor: base pane retains >= 320 DIP and companion >= 200 DIP.
inline constexpr bool CanPinLivePageToSplitWidth(int net_split_width_dip) {
  return net_split_width_dip >=
         kLivePagesBaseMinFloorDip + kLivePagesCardHardFloorDip;
}

inline constexpr std::optional<double> ComputeLivePagesPinSplitRatio(
    int net_split_width_dip,
    int card_width_dip,
    bool rail_on_right) {
  if (!CanPinLivePageToSplitWidth(net_split_width_dip)) return std::nullopt;
  const int avail = net_split_width_dip;
  const int max_companion = avail - kLivePagesBaseMinFloorDip;
  const int desired =
      card_width_dip > 0 ? card_width_dip : kLivePagesCardDefaultWidthDip;
  const int companion_w = LivePagesMinInt(
      LivePagesMaxInt(desired, kLivePagesCardHardFloorDip), max_companion);
  const int left_w = rail_on_right ? (avail - companion_w) : companion_w;
  return static_cast<double>(left_w) / static_cast<double>(avail);
}

enum class LivePageCloseAction {
  // Detach companion back into the warm pool without reopening the overlay
  // and without recording closed-tab history or undo state.
  kParkWarmNoOverlay,
  // Explicitly unload or release when no warm pool is active.
  kReleaseAndDestroy,
};

inline constexpr LivePageCloseAction ResolveLivePageCloseAction(
    bool unload_requested,
    bool has_warm_pool) {
  if (unload_requested || !has_warm_pool) {
    return LivePageCloseAction::kReleaseAndDestroy;
  }
  return LivePageCloseAction::kParkWarmNoOverlay;
}

struct LivePagesPoolEntryInfo {
  std::string pin_id;
  uint64_t last_used_seq = 0;
  bool is_warm_hidden = false;
  bool is_audible = false;
  bool is_capturing_media = false;
  bool has_unsaved_input = false;
  bool is_fullscreen = false;
};

inline constexpr bool ShouldProtectLivePageFromEviction(
    bool is_audible,
    bool is_capturing_media,
    bool has_unsaved_input,
    bool is_fullscreen,
    bool is_visible) {
  return is_visible || is_audible || is_capturing_media || has_unsaved_input ||
         is_fullscreen;
}

inline std::vector<std::string> SelectLivePagesEvictions(
    const std::vector<LivePagesPoolEntryInfo>& entries,
    size_t limit) {
  size_t warm_count = 0;
  std::vector<const LivePagesPoolEntryInfo*> candidates;
  for (const auto& entry : entries) {
    if (!entry.is_warm_hidden) continue;
    ++warm_count;
    if (!ShouldProtectLivePageFromEviction(
            entry.is_audible, entry.is_capturing_media, entry.has_unsaved_input,
            entry.is_fullscreen, /*is_visible=*/false)) {
      candidates.push_back(&entry);
    }
  }
  std::vector<std::string> victims;
  if (warm_count <= limit) return victims;
  const size_t need = warm_count - limit;
  std::vector<bool> picked(candidates.size(), false);
  for (size_t k = 0; k < need && k < candidates.size(); ++k) {
    size_t best = candidates.size();
    for (size_t i = 0; i < candidates.size(); ++i) {
      if (!picked[i] &&
          (best == candidates.size() ||
           candidates[i]->last_used_seq < candidates[best]->last_used_seq)) {
        best = i;
      }
    }
    if (best == candidates.size()) break;
    picked[best] = true;
    victims.push_back(candidates[best]->pin_id);
  }
  return victims;
}

inline constexpr bool ShouldSyncLivePagesStoreSnapshot(bool folders_loaded,
                                                       bool profile_matches) {
  return folders_loaded && profile_matches;
}

inline std::vector<std::string> SelectRemovedLivePagePinIds(
    const std::vector<std::string>& tracked_pin_ids,
    const std::vector<std::string>& next_bound_pin_ids) {
  std::vector<std::string> removed;
  for (const std::string& id : tracked_pin_ids) {
    bool kept = false;
    for (const std::string& next : next_bound_pin_ids) {
      if (next == id) {
        kept = true;
        break;
      }
    }
    if (!kept) removed.push_back(id);
  }
  return removed;
}

struct LivePagesOverlayRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  constexpr bool operator==(const LivePagesOverlayRect&) const = default;
};

inline constexpr int ClampLivePagesCardWidthDip(int requested_dip,
                                                int available_width_dip) {
  const int base =
      requested_dip > 0 ? requested_dip : kLivePagesCardDefaultWidthDip;
  const int clamped = LivePagesMinInt(
      LivePagesMaxInt(base, kLivePagesCardHardFloorDip),
      kLivePagesCardMaxWidthDip);
  const int max_w = LivePagesMaxInt(0, available_width_dip);
  return LivePagesMinInt(clamped, max_w);
}

inline constexpr int ComputeLivePagesMaxCardWidthForAreaDip(
    int area_width_dip) {
  const int avail_w =
      LivePagesMaxInt(0, area_width_dip - 2 * kLivePagesGapDip);
  if (avail_w <= kLivePagesCardHardFloorDip) return avail_w;
  const int base_preserving =
      area_width_dip - kLivePagesGapDip - kLivePagesBaseMinFloorDip;
  const int upper = LivePagesMaxInt(
      kLivePagesCardHardFloorDip, LivePagesMinInt(avail_w, base_preserving));
  return LivePagesMinInt(kLivePagesCardMaxWidthDip, upper);
}

inline constexpr int ComputeLivePagesResizedCardWidthDip(
    int start_width_dip,
    int drag_delta_x_dip,
    bool rail_on_right,
    int area_width_dip) {
  const int base =
      start_width_dip > 0 ? start_width_dip : kLivePagesCardDefaultWidthDip;
  const int requested =
      rail_on_right ? (base - drag_delta_x_dip) : (base + drag_delta_x_dip);
  const int max_w = ComputeLivePagesMaxCardWidthForAreaDip(area_width_dip);
  const int min_w = LivePagesMinInt(max_w, kLivePagesCardHardFloorDip);
  return LivePagesMinInt(LivePagesMaxInt(requested, min_w), max_w);
}

inline constexpr LivePagesOverlayRect ComputeLivePagesOverlayBounds(
    int area_w,
    int area_h,
    int card_width_dip,
    bool rail_on_right,
    int top_inset_dip) {
  const int max_w = ComputeLivePagesMaxCardWidthForAreaDip(area_w);
  const int w = ClampLivePagesCardWidthDip(card_width_dip, max_w);
  const int top = LivePagesMaxInt(kLivePagesGapDip, top_inset_dip);
  const int h = LivePagesMaxInt(0, area_h - top - kLivePagesGapDip);
  const int x = rail_on_right
                    ? LivePagesMaxInt(kLivePagesGapDip,
                                      area_w - kLivePagesGapDip - w)
                    : kLivePagesGapDip;
  return {x, top, w, h};
}

inline constexpr LivePagesOverlayRect ComputeLivePagesResizeHandleBounds(
    const LivePagesOverlayRect& card,
    int area_w,
    bool rail_on_right) {
  if (card.width <= 0 || card.height <= 0 || area_w <= 0) return {};
  const int w = LivePagesMinInt(kLivePagesCardResizeHandleWidthDip, area_w);
  const int raw_x = rail_on_right ? (card.x - w) : (card.x + card.width);
  const int x = LivePagesMinInt(LivePagesMaxInt(raw_x, 0),
                                LivePagesMaxInt(0, area_w - w));
  return {x, card.y, w, card.height};
}

enum class LivePagesPinDisabledReason {
  kNone = 0,
  kAlreadySplit,
  kNarrowWindow,
  kNoBaseTab,
  kModalLocked,
};

struct LivePagesPinButtonState {
  bool enabled = false;
  LivePagesPinDisabledReason reason = LivePagesPinDisabledReason::kNone;
  constexpr bool operator==(const LivePagesPinButtonState&) const = default;
};

inline constexpr LivePagesPinButtonState ComputeLivePagesPinButtonState(
    bool has_active_pin,
    bool modal_locked,
    bool has_base_tab,
    bool base_already_regular_split,
    int net_split_width_dip) {
  if (!has_active_pin) {
    return {false, LivePagesPinDisabledReason::kNoBaseTab};
  }
  if (modal_locked) {
    return {false, LivePagesPinDisabledReason::kModalLocked};
  }
  if (base_already_regular_split) {
    return {false, LivePagesPinDisabledReason::kAlreadySplit};
  }
  if (!has_base_tab) {
    return {false, LivePagesPinDisabledReason::kNoBaseTab};
  }
  if (!CanPinLivePageToSplitWidth(net_split_width_dip)) {
    return {false, LivePagesPinDisabledReason::kNarrowWindow};
  }
  return {true, LivePagesPinDisabledReason::kNone};
}

struct LivePagesPinTakeoverCandidate {
  bool same_profile = false;
  bool normal_browser = false;
  bool browser_closing = false;
  bool tab_is_pinned = false;
  bool is_live_companion = false;
  bool is_placeholder = false;
  bool is_essential = false;
  bool is_in_split = false;
  bool is_modal_locked = false;
  bool is_excluded_base = false;
  bool pin_id_matches = false;
  int tab_count = 0;
};

struct LivePagesPinTakeoverDecision {
  bool should_take_over = false;
  bool insert_fallback_tab = false;
  constexpr bool operator==(const LivePagesPinTakeoverDecision&) const =
      default;
};

enum class LivePagesTakeoverStatus {
  kNotFound = 0,
  kTakenOver,
  kAborted,
};

inline constexpr bool ShouldFallbackCreateAfterLivePagesTakeover(
    LivePagesTakeoverStatus status) {
  return status == LivePagesTakeoverStatus::kNotFound;
}

inline constexpr LivePagesPinTakeoverDecision EvaluateLivePagesPinTakeover(
    const LivePagesPinTakeoverCandidate& c) {
  if (!c.same_profile || !c.normal_browser || c.browser_closing ||
      !c.tab_is_pinned || c.is_live_companion || c.is_placeholder ||
      c.is_essential || c.is_in_split || c.is_modal_locked ||
      c.is_excluded_base || !c.pin_id_matches || c.tab_count <= 0) {
    return {false, false};
  }
  return {true, c.tab_count == 1};
}

struct LivePagesPinSplitTabInfo {
  bool is_placeholder = false;
  bool is_live_companion = false;
  bool is_in_split = false;
  bool matches_target_pin = false;
  bool in_window_space = true;
  bool is_unloaded_pin = false;
};

// Selects an unsplit base tab in the current Space for PinToSplit, avoiding
// self-takeover, cross-Space tabs, and unloaded pins. Returns -1 if none.
inline int SelectLivePagesPinSplitBaseIndex(
    const std::vector<LivePagesPinSplitTabInfo>& tabs,
    int active_index,
    int preferred_index = -1) {
  if (active_index < 0 || static_cast<size_t>(active_index) >= tabs.size()) {
    return -1;
  }
  const auto& cur = tabs[static_cast<size_t>(active_index)];
  if (cur.is_placeholder || cur.is_live_companion || cur.is_in_split) {
    return -1;
  }
  if (!cur.matches_target_pin) return active_index;
  auto ok = [](const LivePagesPinSplitTabInfo& t) {
    return !t.is_placeholder && !t.is_live_companion && !t.is_in_split &&
           !t.matches_target_pin && t.in_window_space && !t.is_unloaded_pin;
  };
  if (preferred_index >= 0 && preferred_index != active_index &&
      static_cast<size_t>(preferred_index) < tabs.size() &&
      ok(tabs[static_cast<size_t>(preferred_index)])) {
    return preferred_index;
  }
  for (size_t i = 0; i < tabs.size(); ++i) {
    if (static_cast<int>(i) != active_index && ok(tabs[i])) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

inline constexpr bool IsLivePagesChineseUiLocale(
    std::string_view ui_lang_pref,
    std::string_view app_locale) {
  if (ui_lang_pref == "zh-Hans") return true;
  if (ui_lang_pref == "en") return false;
  return app_locale.size() >= 2 &&
         (app_locale[0] == 'z' || app_locale[0] == 'Z') &&
         (app_locale[1] == 'h' || app_locale[1] == 'H');
}

struct LivePageUnreadInfo {
  int count = 0;
  bool has_dot = false;
  constexpr bool operator==(const LivePageUnreadInfo&) const = default;
};

inline LivePageUnreadInfo ParseLivePageUnreadFromTitle(std::string_view title) {
  while (!title.empty() && title.front() == ' ') title.remove_prefix(1);
  if (title.empty()) return {};
  if (title.front() == '(' || title.front() == '[') {
    const char close = title.front() == '(' ? ')' : ']';
    size_t pos = 1;
    int val = 0;
    bool digits = false;
    while (pos < title.size() && title[pos] >= '0' && title[pos] <= '9') {
      digits = true;
      val = val < 1000 ? val * 10 + (title[pos] - '0') : 1000;
      ++pos;
    }
    if (digits && pos < title.size() && title[pos] == '+') ++pos;
    if (digits && pos < title.size() && title[pos] == close && val > 0) {
      return {val, true};
    }
  }
  if (title.starts_with("* ") || title.starts_with("\xE2\x80\xA2 ") ||
      title.starts_with("\xE2\x97\x8F ")) {
    return {0, true};
  }
  return {};
}

template <typename DictLike>
inline bool IsLiveFolderDictRecord(const DictLike& dict) {
  if (dict.FindDict("live") != nullptr) return true;
  const std::string* live = dict.FindString("live");
  return live != nullptr && !live->empty();
}

inline constexpr bool IsBetterLivePagesWinner(double candidate_ts,
                                              std::string_view candidate_id,
                                              double current_ts,
                                              std::string_view current_id) {
  if (current_id.empty()) return true;
  if (candidate_ts != current_ts) return candidate_ts > current_ts;
  return candidate_id < current_id;
}

struct LivePagesBindIntentState {
  bool enabled = false;
  bool explicitly_disabled = false;
  uint64_t intent_seq = 0;
  std::string bound_folder_id;

  void RestoreExplicitlyDisabled(bool disabled) {
    explicitly_disabled = disabled;
    if (disabled) enabled = false;
  }

  uint64_t CaptureBindIntent() const { return intent_seq; }

  bool SetEnabled(bool next_enabled) {
    ++intent_seq;
    explicitly_disabled = !next_enabled;
    if (enabled == next_enabled) return false;
    enabled = next_enabled;
    return true;
  }

  void ApplyBindCommit(const std::string& folder_id, uint64_t captured_seq) {
    if (captured_seq == intent_seq) {
      enabled = true;
      explicitly_disabled = false;
    }
    bound_folder_id = folder_id;
  }

  void ApplyUnbindCommit(bool user_initiated, uint64_t captured_seq) {
    bound_folder_id.clear();
    if (user_initiated && captured_seq == intent_seq) {
      explicitly_disabled = true;
    }
    enabled = false;
  }

  void ApplyStoreWinner(const std::string& winner_id) {
    if (!winner_id.empty()) {
      bound_folder_id = winner_id;
      if (!explicitly_disabled) enabled = true;
    } else if (!bound_folder_id.empty()) {
      bound_folder_id.clear();
    }
  }
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_
