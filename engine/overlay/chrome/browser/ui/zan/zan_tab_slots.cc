#include "chrome/browser/ui/zan/zan_tab_slots.h"

#include <algorithm>
#include <utility>

namespace zan {

namespace {

bool IsBlankTabUrl(const std::string& url) {
  return url.empty() || url == "about:blank" || url == "chrome://newtab/" ||
         url == "chrome://newtab";
}

size_t CountUrlMultisetOverlap(
    const std::vector<std::string>& snapshot_urls,
    const std::map<std::string, std::vector<TabSlotEntry>>& slots) {
  std::map<std::string, size_t> url_counts;
  for (const std::string& url : snapshot_urls) {
    if (!IsBlankTabUrl(url)) {
      url_counts[url]++;
    }
  }
  size_t overlap = 0;
  for (const auto& [url, entries] : slots) {
    auto it = url_counts.find(url);
    if (it != url_counts.end()) {
      overlap += std::min(it->second, entries.size());
    }
  }
  return overlap;
}

}  // namespace

TabSlotHydrator::TabSlotHydrator() = default;
TabSlotHydrator::~TabSlotHydrator() = default;

void TabSlotHydrator::Reset() {
  loaded_ = false;
  pending_by_url_.clear();
}

std::optional<std::string> TabSlotHydrator::Load(
    const std::string& own_window_id,
    const std::vector<std::string>& snapshot_urls,
    const std::set<std::string>& live_window_ids,
    const std::map<std::string, WindowTabSlotsRecord>& windows,
    const std::map<std::string, TabSlotEntry>& fallback_meta_by_url) {
  // If no non-blank URLs are present yet (e.g. cold startup before
  // SessionRestore populates tabs) and there are persisted records, wait until
  // non-blank tabs appear before locking in a claim.
  bool has_non_blank_url = false;
  for (const std::string& u : snapshot_urls) {
    if (!IsBlankTabUrl(u)) {
      has_non_blank_url = true;
      break;
    }
  }
  if (!has_non_blank_url &&
      (!windows.empty() || !fallback_meta_by_url.empty())) {
    loaded_ = false;
    return std::nullopt;
  }

  pending_by_url_.clear();
  loaded_ = true;

  std::optional<std::string> best_key;
  size_t best_overlap = 0;
  size_t best_tie_count = 0;
  size_t best_candidate_slot_count = 0;
  bool best_exact = false;
  int64_t best_updated_at = -1;

  size_t non_blank_url_count = 0;
  for (const std::string& u : snapshot_urls) {
    if (!IsBlankTabUrl(u)) {
      ++non_blank_url_count;
    }
  }

  for (const auto& [wid, rec] : windows) {
    if (rec.slots.empty()) {
      continue;
    }
    const bool is_exact = (!own_window_id.empty() && wid == own_window_id);
    // Never steal slots belonging to another currently live or already-claimed
    // window.
    if (!is_exact && live_window_ids.contains(wid)) {
      continue;
    }
    if (!is_exact && !rec.closed && live_window_ids.empty()) {
      continue;
    }
    const size_t overlap = CountUrlMultisetOverlap(snapshot_urls, rec.slots);
    if (overlap == 0) {
      continue;
    }
    size_t rec_slot_count = 0;
    for (const auto& [u, entries] : rec.slots) {
      rec_slot_count += entries.size();
    }
    if (overlap > best_overlap) {
      best_key = wid;
      best_overlap = overlap;
      best_tie_count = 1;
      best_candidate_slot_count = rec_slot_count;
      best_exact = is_exact;
      best_updated_at = rec.updated_at_ms;
    } else if (overlap == best_overlap) {
      ++best_tie_count;
      if (rec_slot_count > best_candidate_slot_count) {
        best_candidate_slot_count = rec_slot_count;
      }
      if ((is_exact && !best_exact) ||
          (is_exact == best_exact && rec.updated_at_ms > best_updated_at)) {
        best_key = wid;
        best_exact = is_exact;
        best_updated_at = rec.updated_at_ms;
      }
    }
  }

  // If multiple non-exact persisted windows tie on a partial set of tabs (e.g.
  // a shared URL arrived before this window's distinguishing anchor URL), defer
  // locking the claim until more tabs arrive instead of guessing by timestamp.
  if (best_key && !best_exact && best_tie_count > 1 &&
      non_blank_url_count < best_candidate_slot_count) {
    loaded_ = false;
    return std::nullopt;
  }

  if (best_key) {
    const WindowTabSlotsRecord& claimed = windows.at(*best_key);
    for (const auto& [url, entries] : claimed.slots) {
      if (IsBlankTabUrl(url)) {
        continue;
      }
      auto& queue = pending_by_url_[url];
      for (const TabSlotEntry& entry : entries) {
        queue.push_back(entry);
      }
    }
  }

  // Single-use fallback from legacy tabMetaByUrl only for URLs not already
  // covered by the claimed window record.
  for (const auto& [url, entry] : fallback_meta_by_url) {
    if (IsBlankTabUrl(url) || pending_by_url_.contains(url)) {
      continue;
    }
    pending_by_url_[url].push_back(entry);
  }
  return best_key;
}

std::optional<TabSlotEntry> TabSlotHydrator::ConsumeNextForUrl(
    const std::string& url) {
  if (IsBlankTabUrl(url)) {
    return std::nullopt;
  }
  auto it = pending_by_url_.find(url);
  if (it == pending_by_url_.end() || it->second.empty()) {
    return std::nullopt;
  }
  TabSlotEntry out = std::move(it->second.front());
  it->second.pop_front();
  if (it->second.empty()) {
    pending_by_url_.erase(it);
  }
  return out;
}

// static
std::map<std::string, std::vector<TabSlotEntry>>
TabSlotHydrator::BuildWindowSlots(
    const std::vector<LiveTabSlotInput>& live_tabs) {
  std::map<std::string, std::vector<TabSlotEntry>> out;
  for (const LiveTabSlotInput& t : live_tabs) {
    if (IsBlankTabUrl(t.url)) {
      continue;
    }
    out[t.url].push_back(TabSlotEntry{t.space_id, t.folder_id});
  }
  return out;
}

// static
std::vector<std::string> TabSlotHydrator::SelectPrunableWindowIds(
    const std::map<std::string, WindowTabSlotsRecord>& windows,
    const std::string& keep_window_id,
    size_t max_windows,
    const std::set<std::string>& live_window_ids) {
  std::vector<std::string> remove_ids;
  if (windows.size() <= max_windows) {
    return remove_ids;
  }
  std::vector<std::pair<std::string, const WindowTabSlotsRecord*>> candidates;
  for (const auto& [wid, rec] : windows) {
    if (wid == keep_window_id) {
      continue;
    }
    // Only closed records (or records proven dead against a non-empty
    // `live_window_ids` set) are prunable. Active live windows are NEVER pruned.
    const bool is_prunable =
        rec.closed ||
        (!live_window_ids.empty() && !live_window_ids.contains(wid));
    if (!is_prunable) {
      continue;
    }
    candidates.emplace_back(wid, &rec);
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const auto& a, const auto& b) {
                     return a.second->updated_at_ms < b.second->updated_at_ms;
                   });
  const size_t excess = windows.size() - max_windows;
  for (size_t i = 0; i < excess && i < candidates.size(); ++i) {
    remove_ids.push_back(candidates[i].first);
  }
  return remove_ids;
}

}  // namespace zan
