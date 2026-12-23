#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_DRAG_PERF_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_DRAG_PERF_POLICY_H_

#include <algorithm>
#include <cstdint>
#include <optional>
#include <vector>

#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"

namespace zan {

// Pure, Chromium-free policies for reducing UI main-thread overhead during
// sidebar tab dragging without changing zone semantics or drop behavior:
//
// 1. In-process native-window query pre-filter & candidate-set cache:
//    Skips expensive WindowServer IPC (`GetLocalProcessWindowAtPoint`) when
//    the cursor is inside the active window and no other visible,
//    non-minimized in-process top-level window covers the cursor. When a
//    query is needed, caches the result keyed by `(in_self, covering_ids)`.
// 2. Same-frame move coalescing:
//    Coalesces multiple `"move"` updates arriving within a single display
//    frame so at most one full drag update runs per frame, while ensuring
//    every request receives a reply in FIFO order and `"drop"` / `"cancel"`
//    always flush pending replies and execute immediately.

struct DragWindowCandidate {
  uint64_t id = 0;
  WebViewDragRect bounds;
  bool is_self = false;
  bool is_drag_card = false;
  bool visible = false;
  bool minimized = false;
};

struct DragWindowQueryKey {
  bool in_self_window = false;
  std::vector<uint64_t> covering_ids;

  bool operator==(const DragWindowQueryKey&) const = default;
};

struct DragWindowQueryCacheState {
  bool valid = false;
  DragWindowQueryKey key;
};

struct DragWindowQueryDecision {
  bool need_native_query = false;
  bool use_cached_result = false;
  DragWindowQueryKey key;
};

inline DragWindowQueryDecision EvaluateNativeWindowQueryNeed(
    const WebViewDragPoint& cursor_screen,
    const WebViewDragRect& self_client_bounds,
    const WebViewDragRect& self_sidebar_bounds,
    const std::vector<DragWindowCandidate>& candidates,
    const DragWindowQueryCacheState& cache) {
  DragWindowQueryDecision out;
  const bool in_self = self_client_bounds.Contains(cursor_screen) ||
                       self_sidebar_bounds.Contains(cursor_screen);
  out.key.in_self_window = in_self;

  for (const auto& c : candidates) {
    if (c.is_self || c.is_drag_card || !c.visible || c.minimized) {
      continue;
    }
    if (c.bounds.Contains(cursor_screen)) {
      out.key.covering_ids.push_back(c.id);
    }
  }
  std::sort(out.key.covering_ids.begin(), out.key.covering_ids.end());
  out.key.covering_ids.erase(
      std::unique(out.key.covering_ids.begin(), out.key.covering_ids.end()),
      out.key.covering_ids.end());

  // Fast path: cursor is strictly inside our own window and no other visible
  // in-process top-level window's bounds contain the cursor.
  if (in_self && out.key.covering_ids.empty()) {
    out.need_native_query = false;
    out.use_cached_result = false;
    return out;
  }

  // Candidate set unchanged since last native query: reuse cached occlusion
  // and destination window result without hitting WindowServer.
  if (cache.valid && cache.key == out.key) {
    out.need_native_query = false;
    out.use_cached_result = true;
    return out;
  }

  out.need_native_query = true;
  out.use_cached_result = false;
  return out;
}

inline int64_t ClampDragFrameIntervalUs(double refresh_hz) {
  if (!(refresh_hz >= 24.0 && refresh_hz <= 240.0)) {
    return 16667;  // Default 60Hz.
  }
  const int64_t us = static_cast<int64_t>(1000000.0 / refresh_hz + 0.5);
  return std::clamp<int64_t>(us, 4167, 33333);
}

struct PendingDragMoveRequest {
  int tab_id = -1;
  int32_t reply_surface_id = 0;
  uint64_t mount_gen = 0;
  uint64_t req_id = 0;
};

enum class DragMoveCoalesceAction {
  kProcessNow,
  kDeferToFrameBoundary,
  kReplacePending,
};

struct DragMoveCoalesceResult {
  DragMoveCoalesceAction action = DragMoveCoalesceAction::kProcessNow;
  std::optional<PendingDragMoveRequest> superseded_pending;
  int64_t flush_delay_us = 0;
};

// Coalesces `"move"` requests arriving within the same display frame.
// Preserves FIFO reply ordering:
// - If a move arrives outside the coalesce window, any pending move is
//   returned as `superseded_pending` (caller sends cached reply immediately)
//   and the new move is processed immediately.
// - If a move arrives within the same frame, it is stored as `pending` (any
//   older `pending` is returned as `superseded_pending` for immediate cached
//   reply) and a frame-boundary flush is scheduled.
// - `"drop"` / `"cancel"` call `ConsumePendingForImmediatePhase()`, sending
//   cached reply to any pending move before executing immediately.
class TabDragMoveCoalescer {
 public:
  void Reset() {
    has_last_processed_ = false;
    last_processed_us_ = 0;
    pending_.reset();
  }

  bool has_pending() const { return pending_.has_value(); }

  DragMoveCoalesceResult OnMoveArrived(int64_t now_us,
                                       int64_t frame_interval_us,
                                       const PendingDragMoveRequest& req) {
    DragMoveCoalesceResult res;
    const int64_t clamped_interval =
        std::clamp<int64_t>(frame_interval_us, 4167, 33333);
    // Use 75% of the display frame interval as the same-frame coalesce window:
    // - On 60Hz (16.67ms): window = 12.5ms -> 8ms moves coalesce 2:1.
    // - On 120Hz (8.33ms): window = 6.25ms -> 8ms moves run at full 120Hz,
    //   while sub-frame bursts (< 6.25ms) coalesce cleanly.
    const int64_t min_interval_us = (clamped_interval * 3) / 4;

    if (!has_last_processed_ ||
        (now_us - last_processed_us_) >= min_interval_us) {
      res.action = DragMoveCoalesceAction::kProcessNow;
      if (pending_.has_value()) {
        res.superseded_pending = *pending_;
        pending_.reset();
      }
      has_last_processed_ = true;
      last_processed_us_ = now_us;
      return res;
    }

    const int64_t target_us = last_processed_us_ + clamped_interval;
    res.flush_delay_us = std::max<int64_t>(1000, target_us - now_us);
    if (pending_.has_value()) {
      res.action = DragMoveCoalesceAction::kReplacePending;
      res.superseded_pending = *pending_;
    } else {
      res.action = DragMoveCoalesceAction::kDeferToFrameBoundary;
    }
    pending_ = req;
    return res;
  }

  std::optional<PendingDragMoveRequest> OnFrameBoundaryFlush(int64_t now_us) {
    if (!pending_.has_value()) {
      return std::nullopt;
    }
    PendingDragMoveRequest out = *pending_;
    pending_.reset();
    has_last_processed_ = true;
    last_processed_us_ = now_us;
    return out;
  }

  std::optional<PendingDragMoveRequest> ConsumePendingForImmediatePhase() {
    std::optional<PendingDragMoveRequest> out = pending_;
    Reset();
    return out;
  }

 private:
  bool has_last_processed_ = false;
  int64_t last_processed_us_ = 0;
  std::optional<PendingDragMoveRequest> pending_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_DRAG_PERF_POLICY_H_
