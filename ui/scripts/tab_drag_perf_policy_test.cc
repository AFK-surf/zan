#include <cassert>
#include <iostream>
#include <vector>

#include "chrome/browser/ui/zan/zan_tab_drag_perf_policy.h"

using namespace zan;

namespace {

void TestNativeWindowPreFilter() {
  const WebViewDragRect self_client{100, 100, 1000, 700};
  const WebViewDragRect self_sidebar{100, 100, 240, 700};
  const WebViewDragPoint inside{600, 400};
  const WebViewDragPoint outside{50, 400};
  const DragWindowQueryCacheState empty_cache{};

  // 1. Single window: cursor inside self -> skip native query.
  {
    const std::vector<DragWindowCandidate> cands = {
        {.id = 1, .bounds = self_client, .is_self = true, .visible = true},
        {.id = 2, .bounds = {500, 300, 200, 200}, .is_drag_card = true, .visible = true},
    };
    const auto d = EvaluateNativeWindowQueryNeed(
        inside, self_client, self_sidebar, cands, empty_cache);
    assert(!d.need_native_query);
    assert(!d.use_cached_result);
    assert(d.key.in_self_window);
    assert(d.key.covering_ids.empty());
  }

  // 2. Another visible window that does NOT overlap cursor -> skip native query.
  {
    const std::vector<DragWindowCandidate> cands = {
        {.id = 1, .bounds = self_client, .is_self = true, .visible = true},
        {.id = 2, .bounds = {1200, 100, 800, 600}, .visible = true},
    };
    const auto d = EvaluateNativeWindowQueryNeed(
        inside, self_client, self_sidebar, cands, empty_cache);
    assert(!d.need_native_query);
    assert(!d.use_cached_result);
  }

  // 3. Another window overlaps cursor, but is minimized or invisible -> skip.
  {
    const std::vector<DragWindowCandidate> cands = {
        {.id = 2, .bounds = {400, 200, 500, 500}, .visible = false},
        {.id = 3, .bounds = {400, 200, 500, 500}, .visible = true, .minimized = true},
        {.id = 4, .bounds = {400, 200, 500, 500}, .is_drag_card = true, .visible = true},
    };
    const auto d = EvaluateNativeWindowQueryNeed(
        inside, self_client, self_sidebar, cands, empty_cache);
    assert(!d.need_native_query);
    assert(!d.use_cached_result);
  }

  // 4. Another visible window covers cursor -> must query native window once,
  //    then cache hit while covering set stays identical.
  {
    const std::vector<DragWindowCandidate> cands = {
        {.id = 10, .bounds = {400, 200, 500, 500}, .visible = true},
        {.id = 20, .bounds = {550, 350, 200, 200}, .is_drag_card = true, .visible = true},
    };
    const auto d1 = EvaluateNativeWindowQueryNeed(
        inside, self_client, self_sidebar, cands, empty_cache);
    assert(d1.need_native_query);
    assert(!d1.use_cached_result);
    assert(d1.key.in_self_window);
    assert(d1.key.covering_ids == std::vector<uint64_t>({10}));

    const DragWindowQueryCacheState populated{.valid = true, .key = d1.key};
    const WebViewDragPoint inside_still_covered{610, 410};
    const auto d2 = EvaluateNativeWindowQueryNeed(
        inside_still_covered, self_client, self_sidebar, cands, populated);
    assert(!d2.need_native_query);
    assert(d2.use_cached_result);

    // Cursor moves off the covering window -> back to fast path (no query, no cache).
    const WebViewDragPoint inside_uncovered{300, 400};
    const auto d3 = EvaluateNativeWindowQueryNeed(
        inside_uncovered, self_client, self_sidebar, cands, populated);
    assert(!d3.need_native_query);
    assert(!d3.use_cached_result);
  }

  // 5. Cursor leaves self window -> query once, then cache hit while outside.
  {
    const std::vector<DragWindowCandidate> cands = {
        {.id = 1, .bounds = self_client, .is_self = true, .visible = true},
    };
    const auto d1 = EvaluateNativeWindowQueryNeed(
        outside, self_client, self_sidebar, cands, empty_cache);
    assert(d1.need_native_query);
    assert(!d1.use_cached_result);
    assert(!d1.key.in_self_window);

    const DragWindowQueryCacheState populated{.valid = true, .key = d1.key};
    const auto d2 = EvaluateNativeWindowQueryNeed(
        {40, 410}, self_client, self_sidebar, cands, populated);
    assert(!d2.need_native_query);
    assert(d2.use_cached_result);

    // Moving back inside self window takes fast path (no native query, no stale
    // outside-window cache reuse), and leaving again triggers a fresh check if
    // cache was from a different key.
    const auto d3 = EvaluateNativeWindowQueryNeed(
        inside, self_client, self_sidebar, cands, populated);
    assert(!d3.need_native_query);
    assert(!d3.use_cached_result);
    assert(d3.key.in_self_window);
    assert(!(d3.key == populated.key));
  }
}

void TestFrameCoalescer() {
  TabDragMoveCoalescer c;
  const int64_t k60Hz = ClampDragFrameIntervalUs(60.0);
  assert(k60Hz == 16667);
  const int64_t k120Hz = ClampDragFrameIntervalUs(120.0);
  assert(k120Hz == 8333);

  // Move #1 at t=0ms -> process immediately.
  auto r1 = c.OnMoveArrived(0, k60Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 1});
  assert(r1.action == DragMoveCoalesceAction::kProcessNow);
  assert(!r1.superseded_pending.has_value());
  assert(!c.has_pending());

  // Move #2 at t=8ms (within 60Hz 12.5ms window) -> defer to frame boundary.
  auto r2 = c.OnMoveArrived(8000, k60Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 2});
  assert(r2.action == DragMoveCoalesceAction::kDeferToFrameBoundary);
  assert(!r2.superseded_pending.has_value());
  assert(r2.flush_delay_us == 8667);
  assert(c.has_pending());

  // Move #3 at t=11ms (still in same frame) -> supersedes req 2 (FIFO reply!),
  // keeps req 3 pending.
  auto r3 = c.OnMoveArrived(11000, k60Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 3});
  assert(r3.action == DragMoveCoalesceAction::kReplacePending);
  assert(r3.superseded_pending.has_value());
  assert(r3.superseded_pending->req_id == 2);
  assert(c.has_pending());

  // Frame boundary flush at t=16.7ms -> flushes req 3 and stamps last_processed_us.
  auto fl = c.OnFrameBoundaryFlush(16700);
  assert(fl.has_value());
  assert(fl->req_id == 3);
  assert(!c.has_pending());

  // Immediately following move at t=20.7ms (+4ms, still same 60Hz frame after flush)
  // MUST be deferred rather than processed twice in the same frame.
  auto r_after_flush = c.OnMoveArrived(
      20700, k60Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 31});
  assert(r_after_flush.action == DragMoveCoalesceAction::kDeferToFrameBoundary);
  assert(!r_after_flush.superseded_pending.has_value());
  assert(c.has_pending());

  // Move #4 at t=24ms (within frame after 16.7ms) -> replaces req 31 (FIFO reply!),
  // then drop arrives: ConsumePendingForImmediatePhase returns req 4.
  auto r4 = c.OnMoveArrived(24000, k60Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 4});
  assert(r4.action == DragMoveCoalesceAction::kReplacePending);
  assert(r4.superseded_pending.has_value());
  assert(r4.superseded_pending->req_id == 31);
  auto drop_fl = c.ConsumePendingForImmediatePhase();
  assert(drop_fl.has_value());
  assert(drop_fl->req_id == 4);
  assert(!c.has_pending());

  // On 120Hz (8.33ms, window=6.25ms), 8ms moves run immediately every frame.
  auto h1 = c.OnMoveArrived(0, k120Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 10});
  assert(h1.action == DragMoveCoalesceAction::kProcessNow);
  auto h2 = c.OnMoveArrived(8000, k120Hz, {.tab_id = 5, .reply_surface_id = 1, .req_id = 11});
  assert(h2.action == DragMoveCoalesceAction::kProcessNow);
}

}  // namespace

int main() {
  TestNativeWindowPreFilter();
  TestFrameCoalescer();
  std::cout << "TAB_DRAG_PERF_POLICY_OK\n";
  return 0;
}
