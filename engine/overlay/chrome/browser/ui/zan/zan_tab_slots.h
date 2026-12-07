#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_SLOTS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_SLOTS_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace zan {

struct TabSlotEntry {
  std::string space_id;
  std::string folder_id;
};

struct WindowTabSlotsRecord {
  int64_t updated_at_ms = 0;
  bool closed = false;
  // Ordered per-URL slot list preserving duplicate-URL tab placement 1-to-1.
  std::map<std::string, std::vector<TabSlotEntry>> slots;
};

struct LiveTabSlotInput {
  int tab_id = -1;
  std::string url;
  std::string space_id;
  std::string folder_id;
};

// Pure C++20 stateful per-window tab-slot hydrator & builder matching the v0.3.3
// `zan.shell.tabSlots.v1` schema:
//   { "windows": { "<windowId>": { "updatedAt": ..., "closed": ..., "slots": { "<url>": [...] } } } }
//
// Guarantees:
// 1. Multiple windows of the same Profile own disjoint keys under `tabSlotsByWindow`
//    and never clobber each other's saved placements.
// 2. Duplicate URLs consume slots 1-to-1 in FIFO order even across multiple
//    batched tab-insertion events or when insert fires before store hydration.
// 3. Navigating a tab from URL X to URL Y updates its window's slot map on disk
//    without losing its runtime `tab_id` placement.
class TabSlotHydrator {
 public:
  TabSlotHydrator();
  ~TabSlotHydrator();

  void Reset();

  // Claims AT MOST ONE best-matching persisted window record (1:1 port of
  // legacy `claimColdStartSlotPool` in store.ts) using URL multiset overlap,
  // never stealing slots from another live window (`live_window_ids` or
  // `closed == false` when not an exact match with positive overlap).
  // Returns the claimed window ID (or std::nullopt if none matched) so callers
  // can remove a claimed non-own stale record from `tabSlotsByWindow`.
  std::optional<std::string> Load(
      const std::string& own_window_id,
      const std::vector<std::string>& snapshot_urls,
      const std::set<std::string>& live_window_ids,
      const std::map<std::string, WindowTabSlotsRecord>& windows,
      const std::map<std::string, TabSlotEntry>& fallback_meta_by_url);

  bool loaded() const { return loaded_; }

  // Consumes the next available persisted slot for `url`, or returns
  // std::nullopt if no persisted slot remains for `url`.
  std::optional<TabSlotEntry> ConsumeNextForUrl(const std::string& url);

  // Builds the current window's `slots` map from live tabs (skipping blank/NTP).
  static std::map<std::string, std::vector<TabSlotEntry>> BuildWindowSlots(
      const std::vector<LiveTabSlotInput>& live_tabs);

  // Returns prunable window IDs when `windows.size() > max_windows`.
  // Only closed records (or records known dead via non-empty `live_window_ids`)
  // are ever prunable — live (`!closed`) windows are NEVER pruned.
  static std::vector<std::string> SelectPrunableWindowIds(
      const std::map<std::string, WindowTabSlotsRecord>& windows,
      const std::string& keep_window_id,
      size_t max_windows = 12,
      const std::set<std::string>& live_window_ids = {});

 private:
  bool loaded_ = false;
  std::map<std::string, std::deque<TabSlotEntry>> pending_by_url_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_SLOTS_H_
