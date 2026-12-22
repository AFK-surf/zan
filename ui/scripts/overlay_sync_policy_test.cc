// Pure C++20 ASan+UBSan unit tests for warm overlay base-snapshot sync and
// omnibox PostTask generation fencing (`zan_omnibox_policy.h`).

#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
// Guard Windows compilation units that include <windows.h> without NOMINMAX.
#ifndef min
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define ZAN_TEST_DEFINED_MIN 1
#endif
#ifndef max
#define max(a, b) (((a) > (b)) ? (a) : (b))
#define ZAN_TEST_DEFINED_MAX 1
#endif
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#ifdef ZAN_TEST_DEFINED_MIN
#undef min
#undef ZAN_TEST_DEFINED_MIN
#endif
#ifdef ZAN_TEST_DEFINED_MAX
#undef max
#undef ZAN_TEST_DEFINED_MAX
#endif
// Also verify including zan_mru_switcher_policy.h after
// zan_overlay_floating_policy.h has zero symbol redefinitions.
#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"

namespace {

using zan::OverlayOmniboxPushMode;
using zan::OverlayOpenPushMode;
using zan::OverlaySnapshotUpdateKind;
using zan::OverlaySyncState;
using zan::PlanSidebarOmniboxDispatch;
using zan::ShouldDeliverOmniboxPostTask;
using zan::ShouldHideOverlayBeforeShortcut;
using zan::ShouldInvalidateOverlayBase;

void TestOmniboxCloseLateCallbackDoesNotDirtyBase() {
  OverlaySyncState sync;
  // Cold open syncs full base snapshot.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  sync.MarkBaseSynced();

  // While visible, omnibox results forward to the overlay without dirtying base.
  assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.base_synced);

  // User closes Omnibox (Escape). A late pure-omnibox callback arriving while
  // hidden MUST be ignored and MUST NOT invalidate `base_synced`.
  assert(!ShouldInvalidateOverlayBase(/*overlay_showing=*/false,
                                      OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.base_synced);

  // Next 10 hot Ctrl+L reopens stay on the ~100 B OverlayDelta fast path.
  for (int i = 0; i < 10; ++i) {
    assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                             /*has_overlay_delta_cap=*/true) ==
           OverlayOpenPushMode::kDeltaOnly);
    // Visible omnibox update while open, then hide + late hidden omnibox update.
    assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                  OverlaySnapshotUpdateKind::kOmniboxOnly));
    assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                   OverlaySnapshotUpdateKind::kOmniboxOnly));
    assert(sync.base_synced);
  }
}

void TestRealBaseMutationInvalidatesHiddenOverlay() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();

  // Real tab/space/favorite/site-controls mutation while hidden MUST dirty base.
  assert(ShouldInvalidateOverlayBase(/*overlay_showing=*/false,
                                     OverlaySnapshotUpdateKind::kBaseState));
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kBaseState));
  assert(!sync.base_synced);

  // A subsequent pure-omnibox update while still hidden MUST NOT re-sync base.
  assert(!sync.OnSnapshotUpdated(/*overlay_showing=*/false,
                                 OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.base_synced);

  // Next open MUST push a full snapshot so the overlay never shows stale tabs.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  sync.MarkBaseSynced();

  // Once resynced, subsequent reopens return to Delta.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kDeltaOnly);
}

void TestPendingSidebarSnapshotForcesFullPush() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/true,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kFullSnapshot);
  // Once flushed, Delta resumes.
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/true) ==
         OverlayOpenPushMode::kDeltaOnly);
}

void TestCommandBarAndOmniboxInterleavingStaysDelta() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();

  // Command Bar (Ctrl+K) open -> close -> Omnibox (Ctrl+L) open -> omnibox
  // update -> close -> Command Bar (Ctrl+K) open -> Omnibox (Ctrl+L) open:
  // every single warm transition stays Delta when base state did not change.
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.OnSnapshotUpdated(true, OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(!sync.OnSnapshotUpdated(false, OverlaySnapshotUpdateKind::kOmniboxOnly));
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kDeltaOnly);
}

void TestLegacyHostWithoutDeltaCapabilityFallsBackToFull() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(sync.PlanOpenPush(/*has_pending_sidebar_snapshot=*/false,
                           /*has_overlay_delta_cap=*/false) ==
         OverlayOpenPushMode::kFullSnapshot);
}

void TestVisibleBaseUpdateForwardsAndPreservesSync() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  assert(!ShouldInvalidateOverlayBase(/*overlay_showing=*/true,
                                      OverlaySnapshotUpdateKind::kBaseState));
  assert(sync.OnSnapshotUpdated(/*overlay_showing=*/true,
                                OverlaySnapshotUpdateKind::kBaseState));
  assert(sync.base_synced);
}

void TestResetForcesFullSnapshotOnRecreate() {
  OverlaySyncState sync;
  sync.MarkBaseSynced();
  sync.Reset();
  assert(!sync.base_synced);
  assert(sync.PlanOpenPush(false, true) == OverlayOpenPushMode::kFullSnapshot);
}

void TestOmniboxPostTaskGenerationFence() {
  // Active session with matching generation & seq while overlay is visible.
  assert(ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                      /*expected_generation=*/2,
                                      /*current_seq=*/5,
                                      /*expected_seq=*/5,
                                      /*overlay_showing=*/true));

  // StopOmniboxSession() bumped generation; even if a subsequent session reuses
  // the same seq=5, the stale PostTask from generation 2 MUST be dropped.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/3,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/5,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/true));

  // Newer query superseded seq within the same generation.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/6,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/true));

  // Overlay is already hidden (e.g. NTP query or close race): drop before
  // building a snapshot.
  assert(!ShouldDeliverOmniboxPostTask(/*current_generation=*/2,
                                       /*expected_generation=*/2,
                                       /*current_seq=*/5,
                                       /*expected_seq=*/5,
                                       /*overlay_showing=*/false));

  // Zero generation or zero seq is never deliverable.
  assert(!ShouldDeliverOmniboxPostTask(0, 0, 5, 5, true));
  assert(!ShouldDeliverOmniboxPostTask(2, 2, 0, 0, true));
}

void TestWarmHiddenOverlayReclaimDelayBounds() {
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds == 120);
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds > 30);
  static_assert(zan::kZanHiddenOverlayReclaimDelaySeconds <= 300);
}

void TestOmniboxDeltaDispatchCapabilityAndFallback() {
  static_assert(ZAN_INVAR_CAP_OMNIBOX_DELTA == (1u << 7));

  struct FakeSidebarHost {
    OverlaySyncState sync;
    uint32_t caps = 0;
    bool overlay_showing = false;
    bool empty_ntp_showing = false;
    bool popup_active = false;
    int build_snapshot_calls = 0;
    int omnibox_delta_calls = 0;

    void DispatchOmniboxUpdate() {
      const bool has_cap = (caps & ZAN_INVAR_CAP_OMNIBOX_DELTA) != 0;
      const OverlayOmniboxPushMode mode = PlanSidebarOmniboxDispatch(
          overlay_showing, empty_ntp_showing, popup_active, sync, has_cap);
      if (mode == OverlayOmniboxPushMode::kOmniboxDeltaOnly) {
        ++omnibox_delta_calls;
      } else if (mode == OverlayOmniboxPushMode::kFullSnapshot) {
        ++build_snapshot_calls;
      }
    }
  };

  // 1) With ZAN_INVAR_CAP_OMNIBOX_DELTA + synced visible overlay: zero BuildSnapshot calls.
  FakeSidebarHost host;
  host.caps = ZAN_INVAR_CAP_OVERLAY_DELTA | ZAN_INVAR_CAP_OMNIBOX_DELTA;
  host.sync.MarkBaseSynced();
  host.overlay_showing = true;
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 0);

  // 2) Legacy UI without ZAN_INVAR_CAP_OMNIBOX_DELTA: falls back to full BuildSnapshot.
  host.caps = ZAN_INVAR_CAP_OVERLAY_DELTA;
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 1);

  // 3) Unsynced base snapshot: falls back to full BuildSnapshot even with capability.
  host.caps = ZAN_INVAR_CAP_OMNIBOX_DELTA;
  host.sync.Reset();
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 2);

  // 4) Active popup menu on overlay: falls back to full path to preserve popup_owner_ checks.
  host.sync.MarkBaseSynced();
  host.popup_active = true;
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 3);

  // 5) Empty NTP showing: falls back to full path so NTP receives the snapshot.
  host.popup_active = false;
  host.empty_ntp_showing = true;
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 4);

  // 6) Neither overlay nor empty NTP showing: skip completely (zero calls).
  host.overlay_showing = false;
  host.empty_ntp_showing = false;
  host.DispatchOmniboxUpdate();
  assert(host.omnibox_delta_calls == 1);
  assert(host.build_snapshot_calls == 4);
}

void TestFindShortcutHidesVisibleOverlayAndPassesThrough() {
  struct FakeShellShortcutRouter {
    bool overlay_showing = false;
    int hide_calls = 0;

    bool HandleShortcut(std::string_view action) {
      if (action == "find") {
        if (ShouldHideOverlayBeforeShortcut(action, overlay_showing)) {
          ++hide_calls;
          overlay_showing = false;
        }
        return false;
      }
      return true;
    }
  };

  FakeShellShortcutRouter router;
  // Cmd+K open -> Cmd+F: synchronously hides overlay, returns false so
  // Chromium opens FindBar immediately with zero overlap/flicker.
  router.overlay_showing = true;
  assert(!router.HandleShortcut("find"));
  assert(router.hide_calls == 1);
  assert(!router.overlay_showing);

  // Overlay already hidden -> Cmd+F: no-op hide, still returns false.
  assert(!router.HandleShortcut("find"));
  assert(router.hide_calls == 1);

  // Other shortcuts do not trigger the find pre-hide helper.
  assert(!ShouldHideOverlayBeforeShortcut("focus_location", true));
  assert(!ShouldHideOverlayBeforeShortcut("new_tab", true));
  assert(!ShouldHideOverlayBeforeShortcut("search_tabs", true));
  assert(!ShouldHideOverlayBeforeShortcut("", true));
}

void TestFloatingBoostBoundsAndPolicies() {
  using zan::ComputeFloatingBoostBounds;
  using zan::FloatingOverlayRect;
  using zan::ShouldAutoDismissOverlayOnFocusLoss;
  using zan::ShouldUseFloatingWindowStyle;

  // Standard 1440x900 window at origin: right-aligned (4 DIP inset),
  // 284x560, vertically centered.
  const FloatingOverlayRect std_bounds =
      ComputeFloatingBoostBounds({0, 0, 1440, 900});
  assert(std_bounds == (FloatingOverlayRect{1152, 170, 284, 560}));

  // Narrow 240x300 window: width clamped to 240, x clamped to browser x (0),
  // height clamped to 300 - 24 = 276, vertically centered at y = 12.
  const FloatingOverlayRect narrow_bounds =
      ComputeFloatingBoostBounds({0, 0, 240, 300});
  assert(narrow_bounds == (FloatingOverlayRect{0, 12, 240, 276}));

  // Short 1280x200 window: height clamped to browser_client.height (200),
  // y clamped to 0, x = 1280 - 284 - 4 = 992.
  const FloatingOverlayRect short_bounds =
      ComputeFloatingBoostBounds({0, 0, 1280, 200});
  assert(short_bounds == (FloatingOverlayRect{992, 0, 284, 200}));

  // Non-zero screen offset (1920, 100) on secondary monitor.
  const FloatingOverlayRect offset_bounds =
      ComputeFloatingBoostBounds({1920, 100, 1440, 900});
  assert(offset_bounds == (FloatingOverlayRect{3072, 270, 284, 560}));

  // Degenerate zero/negative window sizes clamp safely to 0 without inverting.
  const FloatingOverlayRect empty_bounds =
      ComputeFloatingBoostBounds({50, 80, 0, 0});
  assert(empty_bounds == (FloatingOverlayRect{50, 80, 0, 0}));

  // Extreme origin coordinates (INT_MIN / INT_MAX) must not trigger signed
  // integer overflow under UBSan.
  const FloatingOverlayRect min_origin_bounds =
      ComputeFloatingBoostBounds({INT_MIN, 0, 1, 100});
  assert(min_origin_bounds == (FloatingOverlayRect{INT_MIN, 0, 1, 100}));

  const FloatingOverlayRect max_origin_bounds =
      ComputeFloatingBoostBounds({INT_MAX, INT_MAX, 1440, 900});
  assert(max_origin_bounds == (FloatingOverlayRect{INT_MAX, INT_MAX, 284, 560}));

  // Non-modal focus loss policy: floating boost never auto-dismisses on focus
  // loss; modal overlays and popups still do.
  assert(!ShouldAutoDismissOverlayOnFocusLoss(/*is_popup=*/false,
                                              /*is_floating_boost=*/true));
  assert(!ShouldAutoDismissOverlayOnFocusLoss(/*is_popup=*/true,
                                              /*is_floating_boost=*/true));
  assert(ShouldAutoDismissOverlayOnFocusLoss(/*is_popup=*/false,
                                             /*is_floating_boost=*/false));
  assert(ShouldAutoDismissOverlayOnFocusLoss(/*is_popup=*/true,
                                             /*is_floating_boost=*/false));

  // Floating window style (no DWM rounding/border on Win11, no corner mask on
  // macOS) applies to popups, floating boost overlays, and MRU switcher
  // overlays, not full-window modal overlays.
  assert(!ShouldUseFloatingWindowStyle(/*is_popup=*/false,
                                       /*is_floating_boost=*/false));
  assert(ShouldUseFloatingWindowStyle(/*is_popup=*/true,
                                      /*is_floating_boost=*/false));
  assert(ShouldUseFloatingWindowStyle(/*is_popup=*/false,
                                      /*is_floating_boost=*/true));
  assert(ShouldUseFloatingWindowStyle(/*is_popup=*/true,
                                      /*is_floating_boost=*/true));
  assert(ShouldUseFloatingWindowStyle(/*is_popup=*/false,
                                      /*is_floating_boost=*/false,
                                      /*is_mru_switcher=*/true));
}

void TestMruSwitcherBoundsAndPolicies() {
  using zan::ComputeMruSwitcherBounds;
  using zan::FloatingOverlayRect;

  const FloatingOverlayRect work_area{0, 0, 1512, 945};

  // Wide window (1280x800 >= 956x282): stays identical to browser client.
  assert(ComputeMruSwitcherBounds({100, 50, 1280, 800}, work_area, 5) ==
         (FloatingOverlayRect{100, 50, 1280, 800}));

  // Centered narrow window (640x800, 5 cards -> needed_w=956): overflows
  // equally on both sides (158 DIP each).
  assert(ComputeMruSwitcherBounds({436, 50, 640, 800}, work_area, 5) ==
         (FloatingOverlayRect{278, 50, 956, 800}));

  // Left-docked narrow window (x=0, w=640, 5 cards): clamps to work_area.x
  // and overflows rightward to 956 DIP.
  assert(ComputeMruSwitcherBounds({0, 50, 640, 800}, work_area, 5) ==
         (FloatingOverlayRect{0, 50, 956, 800}));

  // Right-docked narrow window (x=872, w=640 on 1512-wide display, 5 cards):
  // clamps to work_area.right and overflows leftward to x=556, w=956.
  assert(ComputeMruSwitcherBounds({872, 50, 640, 800}, work_area, 5) ==
         (FloatingOverlayRect{556, 50, 956, 800}));

  // Narrow window (640x800) with 1..3 cards (needed_w = 300, 464, 628 <= 640):
  // stays identical to browser client (centered inside narrow window).
  for (int count = 1; count <= 3; ++count) {
    assert(ComputeMruSwitcherBounds({0, 50, 640, 800}, work_area, count) ==
           (FloatingOverlayRect{0, 50, 640, 800}));
  }

  // Narrow window (640x800) with 4 cards (needed_w = 792): overflows to 792.
  assert(ComputeMruSwitcherBounds({436, 50, 640, 800}, work_area, 4) ==
         (FloatingOverlayRect{360, 50, 792, 800}));

  // Short window (640x200): expands height to needed_h=282 and clamps to
  // work_area.y.
  assert(ComputeMruSwitcherBounds({100, 0, 640, 200}, work_area, 3) ==
         (FloatingOverlayRect{100, 0, 640, 282}));

  // Very narrow display (work_area.w=800 < needed_w=956): clamps w to 800.
  assert(ComputeMruSwitcherBounds({100, 50, 640, 500}, {0, 0, 800, 600}, 5) ==
         (FloatingOverlayRect{0, 50, 800, 500}));

  // Non-zero work_area origin (secondary monitor) and item_count clamping.
  assert(ComputeMruSwitcherBounds({1920, 40, 640, 800}, {1920, 40, 1440, 860},
                                  99) ==
         (FloatingOverlayRect{1920, 40, 956, 800}));
  assert(ComputeMruSwitcherBounds({1920, 40, 640, 800}, {1920, 40, 1440, 860},
                                  0) ==
         (FloatingOverlayRect{1920, 40, 640, 800}));

  // Empty/invalid work_area: fail-open returns browser_client verbatim.
  assert(ComputeMruSwitcherBounds({100, 50, 640, 800}, {0, 0, 0, 945}, 5) ==
         (FloatingOverlayRect{100, 50, 640, 800}));
  assert(ComputeMruSwitcherBounds({100, 50, 640, 800}, {0, 0, 1512, 0}, 5) ==
         (FloatingOverlayRect{100, 50, 640, 800}));

  // Extreme origin coordinates do not overflow signed int under UBSan.
  assert(ComputeMruSwitcherBounds({INT_MIN, INT_MIN, 640, 200},
                                  {INT_MIN, INT_MIN, 1512, 945}, 5) ==
         (FloatingOverlayRect{INT_MIN, INT_MIN, 956, 282}));
}

}  // namespace

int main() {
  TestOmniboxCloseLateCallbackDoesNotDirtyBase();
  TestRealBaseMutationInvalidatesHiddenOverlay();
  TestPendingSidebarSnapshotForcesFullPush();
  TestCommandBarAndOmniboxInterleavingStaysDelta();
  TestLegacyHostWithoutDeltaCapabilityFallsBackToFull();
  TestVisibleBaseUpdateForwardsAndPreservesSync();
  TestResetForcesFullSnapshotOnRecreate();
  TestOmniboxPostTaskGenerationFence();
  TestWarmHiddenOverlayReclaimDelayBounds();
  TestOmniboxDeltaDispatchCapabilityAndFallback();
  TestFindShortcutHidesVisibleOverlayAndPassesThrough();
  TestFloatingBoostBoundsAndPolicies();
  TestMruSwitcherBoundsAndPolicies();
  std::printf("OVERLAY_SYNC_POLICY_TEST_PASS\n");
  return 0;
}
