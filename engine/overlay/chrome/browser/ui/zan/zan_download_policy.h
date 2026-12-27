#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

inline constexpr size_t kZanMaxDownloadSnapshotItems = 12;
inline constexpr int64_t kZanDownloadProgressThrottleMs = 250;
inline constexpr int64_t kZanDownloadHistoryCoalesceMs = 50;
inline constexpr size_t kZanDownloadToastMaxFilenameChars = 48;
inline constexpr size_t kZanDownloadSnapshotMaxFilenameChars = 128;

enum class ZanDownloadState { kInProgress, kComplete, kInterrupted, kCancelled };

inline std::string_view ZanDownloadStateToString(ZanDownloadState state) {
  switch (state) {
    case ZanDownloadState::kInProgress: return "in_progress";
    case ZanDownloadState::kComplete: return "complete";
    case ZanDownloadState::kInterrupted: return "interrupted";
    case ZanDownloadState::kCancelled: return "cancelled";
  }
  return "interrupted";
}

struct ZanDownloadItemView {
  uint32_t id = 0;
  std::string filename, url, full_path;
  ZanDownloadState state = ZanDownloadState::kInProgress;
  int64_t received_bytes = 0, total_bytes = 0;
  int percent = -1;
  bool can_open = false, is_paused = false, file_externally_removed = false;
  int64_t updated_ms = 0;
  // What keeps it from going on: "keep" (the user's Keep or Discard settles it),
  // "review" (Discard, or a closer look on the Downloads page), "blocked" (a
  // policy or a scan ended it), and why, as Chromium says it.
  std::string hold, note;
};

struct ZanDownloadsSnapshot {
  int active_count = 0, aggregate_percent = -1;
  std::vector<ZanDownloadItemView> items;
};

struct ZanDownloadEventEffect {
  bool push_snapshot_now = false, schedule_throttled_snapshot = false;
  int64_t throttle_delay_ms = 0;
  std::string toast_message;
  // It says what holds or blocked the download, not that anything went well.
  bool toast_held = false;
  // Its name known, a new download is under way (said once per download), or one
  // is held or blocked.
  bool started = false;
};

// What Chromium knows of a download it may hold back.
struct ZanDownloadHoldFacts {
  ZanDownloadState state = ZanDownloadState::kInProgress;
  bool insecure = false, silent_block = false;
  // It waits for the user to accept its danger (only then may Keep be asked of
  // Chromium, or `insecure`), and is of a kind chrome://downloads keeps on one press.
  bool dangerous = false, one_press = false;
  // It waits to be scanned, or for a password to be.
  bool scan_prompt = false;
  // A policy or a scan ended it.
  bool blocked = false;
};

// ZanDownloadItemView::hold for it. What chrome://downloads puts behind a dialog
// (known malware), a password or a review is left to that page.
inline std::string_view DownloadHold(const ZanDownloadHoldFacts& facts) {
  if (facts.silent_block) return "";
  if (facts.state == ZanDownloadState::kInProgress) {
    if (facts.insecure || (facts.dangerous && facts.one_press)) return "keep";
    return facts.dangerous || facts.scan_prompt ? "review" : "";
  }
  return facts.state == ZanDownloadState::kInterrupted && facts.blocked ? "blocked" : "";
}

inline int ComputeDownloadItemPercent(ZanDownloadState state, int64_t rx, int64_t total) {
  if (state == ZanDownloadState::kComplete) return 100;
  if (total <= 0) return -1;
  if (rx <= 0) return 0;
  if (rx >= total) return 100;
  return std::clamp(static_cast<int>((static_cast<double>(rx) * 100.0) / static_cast<double>(total)), 0, 100);
}

inline std::string SanitizeDownloadFilename(
    std::string_view raw,
    size_t max_codepoints = kZanDownloadToastMaxFilenameChars) {
  std::string cleaned;
  cleaned.reserve(raw.size());
  bool prev_space = true;
  for (unsigned char c : raw) {
    if (c < 0x20u || c == 0x7Fu || c == ' ') {
      if (!prev_space) { cleaned.push_back(' '); prev_space = true; }
    } else {
      cleaned.push_back(static_cast<char>(c));
      prev_space = false;
    }
  }
  while (!cleaned.empty() && cleaned.back() == ' ') cleaned.pop_back();
  if (cleaned.empty() || max_codepoints == 0) return {};

  const size_t keep_cp = max_codepoints > 3 ? (max_codepoints - 3) : 0;
  size_t total_cp = 0, cut = 0;
  for (size_t i = 0; i < cleaned.size();) {
    const unsigned char lead = static_cast<unsigned char>(cleaned.at(i));
    size_t step = lead < 0x80u ? 1 : (lead & 0xE0u) == 0xC0u ? 2 :
                  (lead & 0xF0u) == 0xE0u ? 3 : (lead & 0xF8u) == 0xF0u ? 4 : 1;
    i += std::min(step, cleaned.size() - i);
    if (++total_cp == keep_cp) cut = i;
  }
  if (total_cp <= max_codepoints) return cleaned;
  std::string out = cleaned.substr(0, cut);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  if (max_codepoints >= 3) out.append("...");
  return out;
}

inline std::string FormatDownloadStartToast(std::string_view raw) {
  std::string clean = SanitizeDownloadFilename(raw);
  return clean.empty() ? std::string() : ("Downloading " + clean);
}

inline std::string FormatDownloadCompleteToast(std::string_view raw) {
  std::string clean = SanitizeDownloadFilename(raw);
  return clean.empty() ? std::string() : ("Downloaded " + clean);
}

inline std::string FormatDownloadHoldToast(std::string_view raw, std::string_view note) {
  std::string clean = SanitizeDownloadFilename(raw);
  if (clean.empty() || note.empty()) return clean + std::string(note);
  return clean + ": " + std::string(note);
}

inline ZanDownloadsSnapshot BuildDownloadsSnapshot(std::vector<ZanDownloadItemView> items) {
  ZanDownloadsSnapshot snap;
  double known_rx = 0.0, known_total = 0.0;
  for (const ZanDownloadItemView& item : items) {
    // (one held is not under way: it waits, listed first with those that are)
    if (item.state != ZanDownloadState::kInProgress || !item.hold.empty()) continue;
    ++snap.active_count;
    if (item.total_bytes > 0) {
      known_rx += static_cast<double>(std::clamp<int64_t>(item.received_bytes, 0, item.total_bytes));
      known_total += static_cast<double>(item.total_bytes);
    }
  }
  snap.aggregate_percent = (snap.active_count > 0 && known_total > 0.0)
      ? std::clamp(static_cast<int>((known_rx * 100.0) / known_total), 0, 100) : -1;
  auto cmp = [](const ZanDownloadItemView& a, const ZanDownloadItemView& b) {
    const bool aa = (a.state == ZanDownloadState::kInProgress);
    const bool ba = (b.state == ZanDownloadState::kInProgress);
    if (aa != ba) return aa;
    return a.updated_ms != b.updated_ms ? a.updated_ms > b.updated_ms : a.id > b.id;
  };
  if (items.size() > kZanMaxDownloadSnapshotItems) {
    std::partial_sort(items.begin(),
                      items.begin() + static_cast<std::ptrdiff_t>(kZanMaxDownloadSnapshotItems),
                      items.end(), cmp);
    items.resize(kZanMaxDownloadSnapshotItems);
  } else {
    std::sort(items.begin(), items.end(), cmp);
  }
  snap.items = std::move(items);
  return snap;
}

class ZanDownloadTracker {
 public:
  void Reset() {
    items_.clear();
    last_snapshot_push_ms_ = -1;
    has_deferred_progress_ = false;
  }
  size_t tracked_count() const { return items_.size(); }
  bool has_deferred_progress() const { return has_deferred_progress_; }

  void SeedExistingItem(const ZanDownloadItemView& view, bool is_transient) {
    if (is_transient || view.id == 0) return;
    items_[view.id] = {view, true, view.state != ZanDownloadState::kInProgress};
  }

  ZanDownloadEventEffect OnCreated(const ZanDownloadItemView& view, bool is_transient, int64_t now_ms) {
    ZanDownloadEventEffect effect;
    if (is_transient || view.id == 0) return effect;
    TrackedItem& entry = items_[view.id];
    entry.view = view;
    if (view.state == ZanDownloadState::kInProgress) {
      if (view.hold.empty()) {
        effect.started = MaybeEmitToast(entry.start_toast_sent, FormatDownloadStartToast(view.filename), effect);
      } else {
        TellHold(entry, effect);
      }
      MarkImmediatePush(now_ms, effect);
    } else {
      entry.start_toast_sent = entry.complete_toast_sent = true;
      has_deferred_progress_ = true;
      effect.schedule_throttled_snapshot = true;
      effect.throttle_delay_ms = kZanDownloadHistoryCoalesceMs;
    }
    return effect;
  }

  ZanDownloadEventEffect OnUpdated(const ZanDownloadItemView& view, bool is_transient, int64_t now_ms) {
    ZanDownloadEventEffect effect;
    if (view.id == 0) return effect;
    if (is_transient) {
      if (items_.erase(view.id) > 0) MarkImmediatePush(now_ms, effect);
      return effect;
    }
    auto it = items_.find(view.id);
    if (it == items_.end()) return OnCreated(view, false, now_ms);

    TrackedItem& entry = it->second;
    const ZanDownloadItemView prev = entry.view;
    entry.view = view;
    if (prev.state == ZanDownloadState::kInProgress &&
        view.state == ZanDownloadState::kInProgress &&
        prev.updated_ms > 0) {
      entry.view.updated_ms = prev.updated_ms;
    }
    const bool immediate = (prev.state != view.state || prev.is_paused != view.is_paused ||
                            prev.can_open != view.can_open || prev.filename != view.filename ||
                            prev.hold != view.hold || prev.note != view.note);
    const bool progress = (prev.received_bytes != view.received_bytes ||
                           prev.total_bytes != view.total_bytes || prev.percent != view.percent);

    if (!view.hold.empty() &&
        (view.state == ZanDownloadState::kInProgress || prev.state == ZanDownloadState::kInProgress)) {
      // (once for each reason, and again if it is held again)
      if (prev.hold != view.hold || prev.note != view.note) TellHold(entry, effect);
    } else if (view.state == ZanDownloadState::kInProgress) {
      if (prev.state != ZanDownloadState::kInProgress) {
        entry.start_toast_sent = true;
        entry.complete_toast_sent = false;
      }
      effect.started = MaybeEmitToast(entry.start_toast_sent, FormatDownloadStartToast(view.filename), effect);
    } else if (prev.state == ZanDownloadState::kInProgress && view.state == ZanDownloadState::kComplete) {
      // (a small file is done by the time its name is known)
      effect.started = !std::exchange(entry.start_toast_sent, true);
      MaybeEmitToast(entry.complete_toast_sent, FormatDownloadCompleteToast(view.filename), effect);
    } else if (view.state == ZanDownloadState::kCancelled || view.state == ZanDownloadState::kInterrupted) {
      entry.complete_toast_sent = true;
    }

    if (immediate) {
      MarkImmediatePush(now_ms, effect);
    } else if (progress) {
      const int64_t elapsed = now_ms - last_snapshot_push_ms_;
      if (last_snapshot_push_ms_ < 0 || elapsed >= kZanDownloadProgressThrottleMs) {
        MarkImmediatePush(now_ms, effect);
      } else {
        has_deferred_progress_ = true;
        effect.schedule_throttled_snapshot = true;
        effect.throttle_delay_ms = std::max<int64_t>(1, kZanDownloadProgressThrottleMs - std::max<int64_t>(0, elapsed));
      }
    }
    return effect;
  }

  ZanDownloadEventEffect OnRemoved(uint32_t id, int64_t now_ms) {
    ZanDownloadEventEffect effect;
    if (id != 0 && items_.erase(id) > 0) MarkImmediatePush(now_ms, effect);
    return effect;
  }

  bool FlushDeferredProgress(int64_t now_ms) {
    if (!has_deferred_progress_) return false;
    has_deferred_progress_ = false;
    last_snapshot_push_ms_ = now_ms;
    return true;
  }

  ZanDownloadsSnapshot Snapshot() const {
    std::vector<ZanDownloadItemView> all;
    all.reserve(items_.size());
    for (const auto& [id, entry] : items_) { (void)id; all.push_back(entry.view); }
    return BuildDownloadsSnapshot(std::move(all));
  }

 private:
  struct TrackedItem {
    ZanDownloadItemView view;
    bool start_toast_sent = false, complete_toast_sent = false;
  };
  static bool MaybeEmitToast(bool& sent_flag, std::string msg, ZanDownloadEventEffect& effect) {
    if (sent_flag || msg.empty()) return false;
    sent_flag = true;
    effect.toast_message = std::move(msg);
    return true;
  }
  // Said in place of the start or the end, and the Library shown as where it is
  // settled.
  static void TellHold(TrackedItem& entry, ZanDownloadEventEffect& effect) {
    entry.start_toast_sent = true;
    // (resumed into it, its end is still to be told)
    if (entry.view.state == ZanDownloadState::kInProgress) entry.complete_toast_sent = false;
    effect.started = true;
    effect.toast_held = true;
    effect.toast_message = FormatDownloadHoldToast(entry.view.filename, entry.view.note);
  }
  void MarkImmediatePush(int64_t now_ms, ZanDownloadEventEffect& effect) {
    effect.push_snapshot_now = true;
    last_snapshot_push_ms_ = now_ms;
    has_deferred_progress_ = false;
  }
  std::map<uint32_t, TrackedItem> items_;
  int64_t last_snapshot_push_ms_ = -1;
  bool has_deferred_progress_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_POLICY_H_
