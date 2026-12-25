#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                \
  do {                                                             \
    ++g_checks;                                                    \
    if (!(cond)) {                                                 \
      std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
      ++g_failed;                                                  \
    }                                                              \
  } while (0)

using zan::DrmBoundsEqual;
using zan::DrmContainerBounds;
using zan::DrmInvarPrepareShowCapsReady;
using zan::DrmPrepareShowMachine;
using zan::DrmPrepareShowPhase;

void TestPrepareShowCapsGate() {
  CHECK(DrmInvarPrepareShowCapsReady(ZAN_INVAR_CAP_PREPARE_SHOW, true, true,
                                     true));
  CHECK(!DrmInvarPrepareShowCapsReady(0, true, true, true));
  CHECK(!DrmInvarPrepareShowCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, true, true,
                                      true));
  CHECK(!DrmInvarPrepareShowCapsReady(ZAN_INVAR_CAP_PREPARE_SHOW, false, true,
                                      true));
  CHECK(!DrmInvarPrepareShowCapsReady(ZAN_INVAR_CAP_PREPARE_SHOW, true, false,
                                      true));
  CHECK(!DrmInvarPrepareShowCapsReady(ZAN_INVAR_CAP_PREPARE_SHOW, true, true,
                                      false));
}

void TestBasicShowReadyHideReshowAndVisibleResize() {
  DrmPrepareShowMachine m;
  const DrmContainerBounds b{10, 20, 1200, 800, 1.0f, 0};

  auto a1 = m.OnPlace(b, /*visible=*/true, /*can_prepare=*/true);
  CHECK(a1.resize_hidden);
  CHECK(a1.request_prepare);
  CHECK(!a1.show_now);
  CHECK(!a1.hide_now);
  CHECK(DrmBoundsEqual(m.bounds(), b));
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);

  m.BeginPrepareCall();
  auto a2 = m.EndPrepareCall(/*ticket=*/101);
  CHECK(a2.arm_timer);
  CHECK(!a2.show_now);
  CHECK(!a2.cancel_old_ticket);
  CHECK(m.active_ticket() == 101);

  // Stale ticket & ticket 0 ignored.
  auto stale = m.OnPrepared(/*ticket=*/99, ZAN_INVAR_PREPARED_READY);
  CHECK(!stale.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);
  auto zero = m.OnPrepared(/*ticket=*/0, ZAN_INVAR_PREPARED_READY);
  CHECK(!zero.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);

  auto ready = m.OnPrepared(/*ticket=*/101, ZAN_INVAR_PREPARED_READY);
  CHECK(ready.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);
  CHECK(m.active_ticket() == 0);

  // Visible resize MUST update cached bounds and show immediately.
  const DrmContainerBounds b2{15, 25, 1280, 900, 1.25f, 0};
  auto vis_resize = m.OnPlace(b2, /*visible=*/true, /*can_prepare=*/true);
  CHECK(vis_resize.show_now);
  CHECK(!vis_resize.request_prepare);
  CHECK(!vis_resize.resize_hidden);
  CHECK(DrmBoundsEqual(m.bounds(), b2));
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);

  auto hide = m.OnPlace(b2, /*visible=*/false, /*can_prepare=*/true);
  CHECK(hide.hide_now);
  CHECK(!hide.cancel_old_ticket);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  auto reshow = m.OnPlace(b2, /*visible=*/true, /*can_prepare=*/true);
  CHECK(reshow.resize_hidden);
  CHECK(reshow.request_prepare);
  CHECK(!reshow.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);
}

void TestSyncReentrancyAndSyncHideDuringPrepare() {
  // 1. Sync READY matching ticket reveals immediately with no timer.
  {
    DrmPrepareShowMachine m;
    const DrmContainerBounds b{0, 0, 800, 600, 1.0f, 0};
    auto a1 = m.OnPlace(b, true, true);
    CHECK(a1.request_prepare);

    m.BeginPrepareCall();
    auto sync_cb = m.OnPrepared(202, ZAN_INVAR_PREPARED_READY);
    CHECK(!sync_cb.show_now);
    auto post = m.EndPrepareCall(202);
    CHECK(post.show_now);
    CHECK(!post.arm_timer);
    CHECK(!post.cancel_old_ticket);
    CHECK(m.phase() == DrmPrepareShowPhase::kShown);
  }

  // 2. Sync callback with MISMATCHED ticket is ignored; timer still arms.
  {
    DrmPrepareShowMachine m;
    const DrmContainerBounds b{0, 0, 800, 600, 1.0f, 0};
    m.OnPlace(b, true, true);
    m.BeginPrepareCall();
    auto sync_cb = m.OnPrepared(999, ZAN_INVAR_PREPARED_READY);
    CHECK(!sync_cb.show_now);
    auto post = m.EndPrepareCall(203);
    CHECK(!post.show_now);
    CHECK(post.arm_timer);
    CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);
    CHECK(m.active_ticket() == 203);
  }

  // 3. Synchronous hide/detach INSIDE prepare_show() cancels freshly minted ticket.
  {
    DrmPrepareShowMachine m;
    const DrmContainerBounds b{0, 0, 800, 600, 1.0f, 0};
    m.OnPlace(b, true, true);
    m.BeginPrepareCall();
    auto hide = m.OnPlace(b, false, true);
    CHECK(hide.hide_now);
    CHECK(m.phase() == DrmPrepareShowPhase::kHidden);
    auto post = m.EndPrepareCall(204);
    CHECK(post.cancel_old_ticket);
    CHECK(post.old_ticket == 204);
    CHECK(!post.show_now);
    CHECK(!post.arm_timer);
    CHECK(m.phase() == DrmPrepareShowPhase::kHidden);
  }
}

void TestTicketZeroMissingCapAndLoseCapMidPrepare() {
  DrmPrepareShowMachine m;
  const DrmContainerBounds b1{0, 0, 640, 480, 1.0f, 0};
  const DrmContainerBounds b2{12, 34, 720, 540, 1.5f, 0};

  // No cap -> reveals directly and updates cached bounds.
  auto a0 = m.OnPlace(b1, true, /*can_prepare=*/false);
  CHECK(a0.show_now);
  CHECK(!a0.request_prepare);
  CHECK(DrmBoundsEqual(m.bounds(), b1));
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);

  auto a0_resize = m.OnPlace(b2, true, /*can_prepare=*/false);
  CHECK(a0_resize.show_now);
  CHECK(DrmBoundsEqual(m.bounds(), b2));

  m.OnPlace(b2, false, false);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  // ticket == 0 fails open immediately.
  auto a1 = m.OnPlace(b1, true, /*can_prepare=*/true);
  CHECK(a1.request_prepare);
  m.BeginPrepareCall();
  auto post = m.EndPrepareCall(/*ticket=*/0);
  CHECK(post.show_now);
  CHECK(!post.arm_timer);
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);

  // Losing capability while preparing cancels active ticket and reveals.
  m.OnPlace(b1, false, true);
  m.OnPlace(b1, true, true);
  m.BeginPrepareCall();
  m.EndPrepareCall(250);
  auto lost = m.OnPlace(b2, true, /*can_prepare=*/false);
  CHECK(lost.cancel_old_ticket);
  CHECK(lost.old_ticket == 250);
  CHECK(lost.show_now);
  CHECK(DrmBoundsEqual(m.bounds(), b2));
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);
}

void TestContinuousResizeAndMoveDuringPrepareNeverStarvesReveal() {
  DrmPrepareShowMachine m;
  const DrmContainerBounds b1{0, 0, 800, 600, 1.0f, 0};

  auto start = m.OnPlace(b1, true, true);
  CHECK(start.resize_hidden);
  CHECK(start.request_prepare);
  m.BeginPrepareCall();
  auto end = m.EndPrepareCall(301);
  CHECK(end.arm_timer);

  // Idempotent duplicate bounds -> complete no-op.
  auto dup = m.OnPlace(b1, true, true);
  CHECK(!dup.request_prepare);
  CHECK(!dup.cancel_old_ticket);
  CHECK(!dup.resize_hidden);
  CHECK(!dup.show_now);
  CHECK(m.active_ticket() == 301);

  // Move-only (x/y change) updates hidden bounds without replacing ticket.
  const DrmContainerBounds b_move{40, 50, 800, 600, 1.0f, 0};
  auto mv = m.OnPlace(b_move, true, true);
  CHECK(mv.resize_hidden);
  CHECK(!mv.cancel_old_ticket);
  CHECK(!mv.request_prepare);
  CHECK(DrmBoundsEqual(m.bounds(), b_move));
  CHECK(m.active_ticket() == 301);

  // 200 consecutive 16ms drag-resizes NEVER cancel or re-arm timer; single
  // ticket stays alive and final bounds are tracked accurately.
  DrmContainerBounds latest = b_move;
  for (int i = 1; i <= 200; ++i) {
    latest.width = 800 + i;
    latest.height = 600 + i;
    latest.device_scale_factor = (i > 100) ? 1.5f : 1.0f;
    auto step = m.OnPlace(latest, true, true);
    CHECK(step.resize_hidden);
    CHECK(!step.cancel_old_ticket);
    CHECK(!step.request_prepare);
    CHECK(!step.show_now);
    CHECK(m.active_ticket() == 301);
  }
  CHECK(DrmBoundsEqual(m.bounds(), latest));

  // Initial 150ms deadline fires once and reveals at latest bounds WITHOUT cancel.
  auto to = m.OnFailOpenTimeout(301);
  CHECK(to.show_now);
  CHECK(!to.cancel_old_ticket);
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);
  CHECK(m.active_ticket() == 0);
  CHECK(m.late_ticket() == 301);
  CHECK(DrmBoundsEqual(m.bounds(), latest));
}

void TestTimeoutLateTicketEmptyBoundsAndOutcomeCodes() {
  DrmPrepareShowMachine m;
  const DrmContainerBounds b{0, 0, 900, 700, 1.0f, 0};

  // Empty width OR empty height when visible stays hidden so real bounds still prepare.
  const DrmContainerBounds empty_w{0, 0, 0, 700, 1.0f, 0};
  const DrmContainerBounds empty_h{0, 0, 900, 0, 1.0f, 0};
  auto zw = m.OnPlace(empty_w, true, true);
  CHECK(zw.hide_now);
  CHECK(!zw.show_now);
  CHECK(!zw.request_prepare);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  auto zh = m.OnPlace(empty_h, true, true);
  CHECK(zh.hide_now);
  CHECK(!zh.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  // Now real bounds arrive -> enters kPreparing and calls prepare_show!
  auto first_real = m.OnPlace(b, true, true);
  CHECK(first_real.resize_hidden);
  CHECK(first_real.request_prepare);
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);
  m.BeginPrepareCall();
  m.EndPrepareCall(401);

  // Hide while preparing cancels ticket.
  auto hide = m.OnPlace(b, false, true);
  CHECK(hide.cancel_old_ticket);
  CHECK(hide.old_ticket == 401);
  CHECK(hide.hide_now);
  CHECK(!hide.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  // Local 150ms fail-open timeout reveals WITHOUT cancelling; late READY clears late_ticket.
  m.OnPlace(b, true, true);
  m.BeginPrepareCall();
  m.EndPrepareCall(402);
  auto stale_t = m.OnFailOpenTimeout(401);
  CHECK(!stale_t.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kPreparing);

  auto t = m.OnFailOpenTimeout(402);
  CHECK(!t.cancel_old_ticket);
  CHECK(t.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kShown);
  CHECK(m.late_ticket() == 402);
  auto late_ready = m.OnPrepared(402, ZAN_INVAR_PREPARED_READY);
  CHECK(!late_ready.show_now);
  CHECK(m.late_ticket() == 0);

  // Timeout followed by hide (before late callback) cancels unreaped late_ticket.
  m.OnPlace(b, false, true);
  m.OnPlace(b, true, true);
  m.BeginPrepareCall();
  m.EndPrepareCall(403);
  auto t2 = m.OnFailOpenTimeout(403);
  CHECK(!t2.cancel_old_ticket);
  CHECK(t2.show_now);
  auto hide_after_to = m.OnPlace(b, false, true);
  CHECK(hide_after_to.cancel_old_ticket);
  CHECK(hide_after_to.old_ticket == 403);
  CHECK(m.late_ticket() == 0);

  // TIMED_OUT, LAPSED, and active-ticket CANCELLED all fail open to kShown.
  for (int32_t code : {ZAN_INVAR_PREPARED_TIMED_OUT, ZAN_INVAR_PREPARED_LAPSED,
                       ZAN_INVAR_PREPARED_CANCELLED}) {
    m.OnPlace(b, false, true);
    m.OnPlace(b, true, true);
    m.BeginPrepareCall();
    m.EndPrepareCall(410 + static_cast<uint64_t>(code));
    auto res = m.OnPrepared(410 + static_cast<uint64_t>(code), code);
    CHECK(res.show_now);
    CHECK(m.phase() == DrmPrepareShowPhase::kShown);
  }

  // DETACHED stays hidden (surface gone).
  m.OnPlace(b, false, true);
  m.OnPlace(b, true, true);
  m.BeginPrepareCall();
  m.EndPrepareCall(420);
  auto det_cb = m.OnPrepared(420, ZAN_INVAR_PREPARED_DETACHED);
  CHECK(!det_cb.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);

  // OnDetach cancels active ticket.
  m.OnPlace(b, true, true);
  m.BeginPrepareCall();
  m.EndPrepareCall(421);
  auto det = m.OnDetach();
  CHECK(det.cancel_old_ticket);
  CHECK(det.old_ticket == 421);
  CHECK(!det.show_now);
  CHECK(m.phase() == DrmPrepareShowPhase::kHidden);
}

}  // namespace

int main() {
  CHECK(zan::kDrmPrepareShowFailOpenMs >= 100 &&
        zan::kDrmPrepareShowFailOpenMs <= 200);
  CHECK(ZAN_INVAR_CAP_PREPARE_SHOW == (1u << 24));
  CHECK((ZAN_INVAR_CAP_PREPARE_SHOW & ZAN_INVAR_CAP_DRM_CONTAINER) == 0);
  CHECK((ZAN_INVAR_CAP_PREPARE_SHOW & ZAN_INVAR_CAP_DOWNLOAD_HOLD) == 0);
  TestPrepareShowCapsGate();
  TestBasicShowReadyHideReshowAndVisibleResize();
  TestSyncReentrancyAndSyncHideDuringPrepare();
  TestTicketZeroMissingCapAndLoseCapMidPrepare();
  TestContinuousResizeAndMoveDuringPrepareNeverStarvesReveal();
  TestTimeoutLateTicketEmptyBoundsAndOutcomeCodes();
  if (g_failed != 0) {
    std::fprintf(stderr, "DRM_PREPARE_SHOW_FAIL failed=%d/%d\n", g_failed,
                 g_checks);
    return 1;
  }
  std::printf("DRM_PREPARE_SHOW_PASS checks=%d\n", g_checks);
  return 0;
}
