#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_space_tab_policy.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"

namespace zan {

inline constexpr size_t kMruThumbnailCacheMaxEntries = 8;
inline constexpr int64_t kMruSwitcherRevealDelayMs = 120;
inline constexpr int kMruThumbnailTargetWidth = 314;
inline constexpr int kMruThumbnailTargetHeight = 210;

static_assert(kMruThumbnailTargetWidth <= kDragThumbnailWidth);
static_assert(kMruThumbnailTargetHeight <= kDragThumbnailHeight);

struct MruThumbnailPlan {
  int crop_x = 0, crop_y = 0, crop_w = 0, crop_h = 0;
  int out_w = kMruThumbnailTargetWidth, out_h = kMruThumbnailTargetHeight;
  bool operator==(const MruThumbnailPlan&) const = default;
};

inline MruThumbnailPlan PlanMruThumbnailCrop(int src_w, int src_h) noexcept {
  if (src_w <= 0 || src_h <= 0) return {};
  int crop_x = 0, crop_y = 0, crop_w = src_w, crop_h = src_h;
  const int64_t lhs = static_cast<int64_t>(src_w) * kMruThumbnailTargetHeight;
  const int64_t rhs = static_cast<int64_t>(src_h) * kMruThumbnailTargetWidth;
  if (lhs > rhs) {
    crop_w = (std::max)(1, (std::min)(src_w, static_cast<int>(std::lround(static_cast<double>(src_h) * kMruThumbnailTargetWidth / kMruThumbnailTargetHeight))));
    crop_x = (src_w - crop_w) / 2;
  } else if (lhs < rhs) {
    crop_h = (std::max)(1, (std::min)(src_h, static_cast<int>(std::lround(static_cast<double>(src_w) * kMruThumbnailTargetHeight / kMruThumbnailTargetWidth))));
    crop_y = (src_h - crop_h) / 2;
  }
  const double scale = (std::min)(1.0, (std::min)(static_cast<double>(kMruThumbnailTargetWidth) / crop_w, static_cast<double>(kMruThumbnailTargetHeight) / crop_h));
  return {crop_x, crop_y, crop_w, crop_h,
          (std::max)(1, (std::min)(kMruThumbnailTargetWidth, static_cast<int>(std::lround(crop_w * scale)))),
          (std::max)(1, (std::min)(kMruThumbnailTargetHeight, static_cast<int>(std::lround(crop_h * scale))))};
}
inline std::pair<int, int> PlanMruThumbnailSize(int src_w, int src_h) noexcept {
  const MruThumbnailPlan p = PlanMruThumbnailCrop(src_w, src_h);
  return {p.out_w, p.out_h};
}
inline bool ShouldCaptureMruThumbnailUrl(std::string_view url) noexcept {
  return !url.empty() && !(url == "about:blank" || url.starts_with("about:") || url.starts_with("chrome://") ||
         url.starts_with("chrome-extension://") || url.starts_with("devtools://") || url.starts_with("view-source:"));
}

class MruTabHistory {
 public:
  void RecordActivated(int tab_id) { if (tab_id > 0) { EraseId(tab_id); order_.insert(order_.begin(), tab_id); } }
  void OnTabRemoved(int tab_id) { if (tab_id > 0) EraseId(tab_id); }
  void OnTabReplaced(int old_tab_id, int new_tab_id) {
    if (old_tab_id <= 0 || new_tab_id <= 0 || old_tab_id == new_tab_id) return;
    bool replaced = false;
    for (int& id : order_) { if (id == old_tab_id) { id = new_tab_id; replaced = true; break; } }
    if (!replaced) return;
    bool seen = false;
    std::vector<int> dedup;
    dedup.reserve(order_.size());
    for (int id : order_) { if (id == new_tab_id) { if (seen) continue; seen = true; } dedup.push_back(id); }
    order_ = std::move(dedup);
  }
  void Clear() { order_.clear(); }
  const std::vector<int>& raw_order() const noexcept { return order_; }
  std::vector<int> QueryVisible(const std::vector<SpaceTabEntry>& strip_tabs, std::string_view active_space_id,
                                int current_active_tab_id, size_t max_items = kMruSwitcherMaxItems) const {
    if (max_items == 0 || strip_tabs.empty()) return {};
    std::vector<int> eligible;
    eligible.reserve(strip_tabs.size());
    for (const SpaceTabEntry& e : strip_tabs) {
      if (e.tab_id > 0 && TabValidAsRememberedForSpace(e, active_space_id) && !Contains(eligible, e.tab_id))
        eligible.push_back(e.tab_id);
    }
    if (eligible.empty()) return {};
    std::vector<int> out;
    out.reserve((std::min)(max_items, eligible.size()));
    if (current_active_tab_id > 0 && Contains(eligible, current_active_tab_id)) out.push_back(current_active_tab_id);
    for (int id : order_) { if (out.size() >= max_items) break; if (Contains(eligible, id) && !Contains(out, id)) out.push_back(id); }
    for (int id : eligible) { if (out.size() >= max_items) break; if (!Contains(out, id)) out.push_back(id); }
    return out;
  }
 private:
  static bool Contains(const std::vector<int>& v, int id) noexcept { return std::find(v.begin(), v.end(), id) != v.end(); }
  void EraseId(int id) { order_.erase(std::remove(order_.begin(), order_.end(), id), order_.end()); }
  std::vector<int> order_;
};

enum class MruSwitcherState { kIdle, kArmed, kVisible };
enum class MruStepDirection { kForward = 1, kBackward = -1 };

struct MruSessionAction {
  bool state_changed = false, start_reveal_timer = false, stop_reveal_timer = false;
  bool show_or_update_hud = false, hide_hud = false, install_monitor = false, remove_monitor = false;
  int commit_tab_id = -1;
  bool operator==(const MruSessionAction&) const = default;
};

class MruSwitcherSession {
 public:
  explicit MruSwitcherSession(int64_t reveal_delay_ms = kMruSwitcherRevealDelayMs)
      : reveal_delay_ms_((std::max)(int64_t{0}, reveal_delay_ms)) {}
  MruSwitcherState state() const noexcept { return state_; }
  bool is_active() const noexcept { return state_ != MruSwitcherState::kIdle; }
  bool is_visible() const noexcept { return state_ == MruSwitcherState::kVisible; }
  int selected_index() const noexcept { return selected_index_; }
  const std::vector<int>& items() const noexcept { return items_; }
  int64_t reveal_delay_ms() const noexcept { return reveal_delay_ms_; }
  int selected_tab_id() const noexcept {
    return (selected_index_ >= 0 && selected_index_ < static_cast<int>(items_.size()))
               ? items_[static_cast<size_t>(selected_index_)] : -1;
  }

  MruSessionAction OnStep(MruStepDirection dir, const std::vector<int>& mru_ids, int64_t now_ms) {
    if (state_ == MruSwitcherState::kIdle) {
      if (mru_ids.size() < 2) return {};
      items_.clear();
      const size_t limit = (std::min)(mru_ids.size(), kMruSwitcherMaxItems);
      items_.reserve(limit);
      for (size_t i = 0; i < limit; ++i) { if (mru_ids[i] > 0) items_.push_back(mru_ids[i]); }
      if (items_.size() < 2) { items_.clear(); return {}; }
      selected_index_ = (dir == MruStepDirection::kForward) ? 1 : (static_cast<int>(items_.size()) - 1);
      state_ = MruSwitcherState::kArmed;
      armed_at_ms_ = now_ms;
      MruSessionAction act;
      act.state_changed = act.start_reveal_timer = act.install_monitor = true;
      return act;
    }
    if (items_.empty()) return OnCancel();
    const int n = static_cast<int>(items_.size());
    selected_index_ = (selected_index_ + (dir == MruStepDirection::kForward ? 1 : -1) + n) % n;
    MruSessionAction act;
    if (state_ == MruSwitcherState::kArmed) {
      state_ = MruSwitcherState::kVisible;
      act.state_changed = act.stop_reveal_timer = true;
    }
    act.show_or_update_hud = true;
    return act;
  }
  MruSessionAction OnRevealTimer(int64_t now_ms) {
    if (state_ != MruSwitcherState::kArmed || now_ms - armed_at_ms_ < reveal_delay_ms_) return {};
    state_ = MruSwitcherState::kVisible;
    MruSessionAction act;
    act.state_changed = act.show_or_update_hud = true;
    return act;
  }
  MruSessionAction OnModifierReleased() {
    return (state_ == MruSwitcherState::kIdle) ? MruSessionAction{} : FinishSession(selected_tab_id());
  }
  MruSessionAction OnSelectIndex(int index) {
    if (state_ == MruSwitcherState::kIdle || items_.empty()) return {};
    const int clamped = (std::max)(0, (std::min)(index, static_cast<int>(items_.size()) - 1));
    if (clamped == selected_index_) return {};
    selected_index_ = clamped;
    MruSessionAction act;
    act.show_or_update_hud = (state_ == MruSwitcherState::kVisible);
    return act;
  }
  MruSessionAction OnCommitTabId(int tab_id) {
    if (state_ == MruSwitcherState::kIdle) return {};
    const bool ok = tab_id > 0 && std::find(items_.begin(), items_.end(), tab_id) != items_.end();
    return FinishSession(ok ? tab_id : -1);
  }
  MruSessionAction OnCancel() {
    return (state_ == MruSwitcherState::kIdle) ? MruSessionAction{} : FinishSession(-1);
  }
  MruSessionAction OnTabsChanged(const std::vector<int>& live_mru_ids) {
    if (state_ == MruSwitcherState::kIdle) return {};
    const int prev_id = selected_tab_id();
    std::vector<int> filtered;
    filtered.reserve(items_.size());
    for (int id : items_) {
      if (std::find(live_mru_ids.begin(), live_mru_ids.end(), id) != live_mru_ids.end()) filtered.push_back(id);
    }
    if (filtered.empty()) return OnCancel();
    const bool list_changed = (filtered != items_);
    items_ = std::move(filtered);
    int next_idx = -1;
    for (size_t i = 0; i < items_.size(); ++i) { if (items_[i] == prev_id) { next_idx = static_cast<int>(i); break; } }
    if (next_idx < 0) next_idx = (std::max)(0, (std::min)(selected_index_, static_cast<int>(items_.size()) - 1));
    const bool idx_changed = (next_idx != selected_index_);
    selected_index_ = next_idx;
    if (!list_changed && !idx_changed) return {};
    MruSessionAction act;
    act.show_or_update_hud = (state_ == MruSwitcherState::kVisible);
    return act;
  }

 private:
  MruSessionAction FinishSession(int commit_id) {
    const bool was_visible = (state_ == MruSwitcherState::kVisible);
    state_ = MruSwitcherState::kIdle;
    items_.clear();
    selected_index_ = 0;
    armed_at_ms_ = 0;
    MruSessionAction act;
    act.state_changed = act.stop_reveal_timer = act.remove_monitor = true;
    act.hide_hud = was_visible;
    act.commit_tab_id = commit_id;
    return act;
  }
  MruSwitcherState state_ = MruSwitcherState::kIdle;
  std::vector<int> items_;
  int selected_index_ = 0;
  int64_t armed_at_ms_ = 0;
  int64_t reveal_delay_ms_ = kMruSwitcherRevealDelayMs;
};

struct MruThumbnailEntry {
  int tab_id = -1;
  std::string url, data_url;
  int width = 0, height = 0;
  bool operator==(const MruThumbnailEntry&) const = default;
};

class MruThumbnailCache {
 public:
  explicit MruThumbnailCache(size_t max_entries = kMruThumbnailCacheMaxEntries) : max_entries_(max_entries) {}
  size_t size() const noexcept { return entries_.size(); }
  bool empty() const noexcept { return entries_.empty(); }
  void Put(int tab_id, std::string url, std::string data_url, int width, int height) {
    if (max_entries_ == 0 || tab_id <= 0 || data_url.empty() || width <= 0 || height <= 0 ||
        !ValidDragThumbnailSize(width, height)) return;
    InvalidateTab(tab_id);
    entries_.push_front(MruThumbnailEntry{tab_id, std::move(url), std::move(data_url), width, height});
    while (entries_.size() > max_entries_) entries_.pop_back();
  }
  const MruThumbnailEntry* Get(int tab_id, std::string_view current_url) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->tab_id != tab_id) continue;
      if (it->url != current_url) { entries_.erase(it); return nullptr; }
      if (it != entries_.begin()) { MruThumbnailEntry e = std::move(*it); entries_.erase(it); entries_.push_front(std::move(e)); }
      return &entries_.front();
    }
    return nullptr;
  }
  const MruThumbnailEntry* Peek(int tab_id, std::string_view current_url) const noexcept {
    for (const MruThumbnailEntry& e : entries_) { if (e.tab_id == tab_id) return (e.url == current_url) ? &e : nullptr; }
    return nullptr;
  }
  void InvalidateTab(int tab_id) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) { if (it->tab_id == tab_id) { entries_.erase(it); return; } }
  }
  void InvalidateIfUrlChanged(int tab_id, std::string_view current_url) {
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->tab_id == tab_id) { if (it->url != current_url) entries_.erase(it); return; }
    }
  }
  void OnTabReplaced(int old_tab_id, int new_tab_id) {
    if (old_tab_id <= 0 || new_tab_id <= 0 || old_tab_id == new_tab_id) return;
    InvalidateTab(new_tab_id);
    for (MruThumbnailEntry& e : entries_) { if (e.tab_id == old_tab_id) { e.tab_id = new_tab_id; return; } }
  }
  void Clear() { entries_.clear(); }

 private:
  size_t max_entries_ = kMruThumbnailCacheMaxEntries;
  std::deque<MruThumbnailEntry> entries_;
};

// SDK-free classification of Win32 WH_GETMESSAGE keyboard events while an MRU
// switcher session is active. Shared across production Windows code and
// cross-platform offline C++20 unit tests.
enum class WinMruKeyAction {
  kIgnore,
  kConsumeNoop,
  kStepForward,
  kStepBackward,
  kCancel,
  kCommitModifierReleased,
};

struct WinMruKeyMessage {
  uint32_t message = 0;
  uint32_t vk = 0;
  int64_t lparam = 0;
  bool ctrl_down = false;
  bool shift_down = false;
  bool hwnd_in_session = false;
};

inline constexpr bool ShouldConsumeWinMruKeyAction(
    WinMruKeyAction action) noexcept {
  return action == WinMruKeyAction::kConsumeNoop ||
         action == WinMruKeyAction::kStepForward ||
         action == WinMruKeyAction::kStepBackward ||
         action == WinMruKeyAction::kCancel;
}

inline constexpr WinMruKeyAction ClassifyWinMruKeyMessage(
    const WinMruKeyMessage& msg) noexcept {
  constexpr uint32_t kWmKeyDown = 0x0100;
  constexpr uint32_t kWmKeyUp = 0x0101;
  constexpr uint32_t kWmSysKeyDown = 0x0104;
  constexpr uint32_t kWmSysKeyUp = 0x0105;
  constexpr uint32_t kVkTab = 0x09;
  constexpr uint32_t kVkControl = 0x11;
  constexpr uint32_t kVkEscape = 0x1B;
  constexpr uint32_t kVkLControl = 0xA2;
  constexpr uint32_t kVkRControl = 0xA3;
  constexpr uint64_t kWinKeyRepeatBit = uint64_t{1} << 30;

  if (!msg.hwnd_in_session) return WinMruKeyAction::kIgnore;

  if (msg.message == kWmKeyUp || msg.message == kWmSysKeyUp) {
    if ((msg.vk == kVkControl || msg.vk == kVkLControl ||
         msg.vk == kVkRControl) &&
        !msg.ctrl_down) {
      return WinMruKeyAction::kCommitModifierReleased;
    }
    return WinMruKeyAction::kIgnore;
  }

  if (msg.message != kWmKeyDown && msg.message != kWmSysKeyDown) {
    return WinMruKeyAction::kIgnore;
  }

  if (msg.vk == kVkEscape) return WinMruKeyAction::kCancel;
  if (msg.vk == kVkTab) {
    if (!msg.ctrl_down) return WinMruKeyAction::kCommitModifierReleased;
    if ((static_cast<uint64_t>(msg.lparam) & kWinKeyRepeatBit) != 0) {
      return WinMruKeyAction::kConsumeNoop;
    }
    return msg.shift_down ? WinMruKeyAction::kStepBackward
                          : WinMruKeyAction::kStepForward;
  }
  return WinMruKeyAction::kIgnore;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MRU_SWITCHER_POLICY_H_
