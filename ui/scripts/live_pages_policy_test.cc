#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_remote_api.h"

namespace {

void TestAbiAndCapabilityGate() {
  static_assert(ZAN_REMOTE_LIVE_PAGES == (1u << 13));
  static_assert(ZAN_INVAR_CAP_LIVE_PAGES == (1u << 29));
  static_assert(ZAN_INVAR_CAP_LIVE_PAGES != ZAN_INVAR_CAP_PERMISSION_PROMPT);

  assert(!zan::ShouldGateLivePages(false, ZAN_INVAR_CAP_LIVE_PAGES));
  assert(!zan::ShouldGateLivePages(true, 0u));
  assert(!zan::ShouldGateLivePages(true, ZAN_INVAR_CAP_PERMISSION_PROMPT));
  assert(zan::ShouldGateLivePages(true, ZAN_INVAR_CAP_LIVE_PAGES));
}

void TestStrictBaseFloorAndPinSplitRatio() {
  // Net split width deducts side insets and the 10 DIP MultiContentsResizeArea.
  // Base >= 320 + companion >= 200 => minimum net width 520 DIP.
  assert(zan::ComputeLivePagesNetSplitWidthDip(528, 0) == 518);
  assert(!zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(528, 0)));
  assert(zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(530, 0)));
  assert(!zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(545, 16)));
  assert(zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(546, 16)));

  assert(!zan::CanPinLivePageToSplitWidth(519));
  assert(zan::CanPinLivePageToSplitWidth(520));

  // Narrow viewports must reject split promotion (would violate base >= 320).
  assert(!zan::ComputeLivePagesPinSplitRatio(518, 420, true).has_value());
  assert(!zan::ComputeLivePagesPinSplitRatio(519, 200, false).has_value());

  // At exact minimum 520 net DIP: companion = 200, base = 320.
  auto min_r = zan::ComputeLivePagesPinSplitRatio(520, 420, true);
  assert(min_r.has_value());
  assert(std::fabs(*min_r - (320.0 / 520.0)) < 1e-6);

  // At 1200 net DIP with 420 DIP card: base = 780, companion = 420.
  auto wide_r = zan::ComputeLivePagesPinSplitRatio(1200, 420, true);
  assert(wide_r.has_value());
  assert(std::fabs(*wide_r - (780.0 / 1200.0)) < 1e-6);

  // Mirrored rail on left: companion on left (420 / 1200).
  auto wide_l = zan::ComputeLivePagesPinSplitRatio(1200, 420, false);
  assert(wide_l.has_value());
  assert(std::fabs(*wide_l - (420.0 / 1200.0)) < 1e-6);

  // At 620 net DIP: max_companion = 300 so base keeps 320 DIP.
  auto tight_r = zan::ComputeLivePagesPinSplitRatio(620, 420, true);
  assert(tight_r.has_value());
  assert(std::fabs(*tight_r - (320.0 / 620.0)) < 1e-6);
}

void TestCompanionClosePolicy() {
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/false,
                                         /*has_warm_pool=*/true) ==
         zan::LivePageCloseAction::kParkWarmNoOverlay);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/true,
                                         /*has_warm_pool=*/true) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/false,
                                         /*has_warm_pool=*/false) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/true,
                                         /*has_warm_pool=*/false) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
}

void TestEvictionAndDecoupledProtection() {
  // Each protection signal works independently.
  assert(!zan::ShouldProtectLivePageFromEviction(false, false, false, false,
                                                 false));
  assert(zan::ShouldProtectLivePageFromEviction(true, false, false, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, true, false, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, true, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, false, true,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, false, false,
                                                true));

  // K=3 eviction picks oldest unprotected warm entries and spares protected.
  std::vector<zan::LivePagesPoolEntryInfo> entries = {
      {"p1", 1, true, false, true, false, false},   // capturing media
      {"p2", 2, true, false, false, false, false},  // oldest unprotected
      {"p3", 3, true, false, false, true, false},   // unsaved/dirty input
      {"p4", 4, true, false, false, false, false},  // second oldest unprotected
      {"p5", 5, true, true, false, false, false},   // audible
      {"p6", 6, true, false, false, false, true},   // fullscreen
  };
  auto victims = zan::SelectLivePagesEvictions(entries, 3);
  assert(victims.size() == 2);
  assert(victims[0] == "p2");
  assert(victims[1] == "p4");

  // Under limit (K=3 with 3 warm unprotected entries): 0 evictions.
  std::vector<zan::LivePagesPoolEntryInfo> under = {
      {"a", 1, true, false, false, false, false},
      {"b", 2, true, false, false, false, false},
      {"c", 3, true, false, false, false, false},
  };
  assert(zan::SelectLivePagesEvictions(under, 3).empty());

  // Critical memory pressure (limit 0) evicts all unprotected warm entries
  // without touching protected ones.
  auto critical = zan::SelectLivePagesEvictions(entries, 0);
  assert(critical.size() == 2);
  assert(critical[0] == "p2");
  assert(critical[1] == "p4");
}

void TestOverlayBoundsAndWidthClamp() {
  assert(zan::ClampLivePagesCardWidthDip(0, 900) == 420);
  assert(zan::ClampLivePagesCardWidthDip(260, 900) == 320);
  assert(zan::ClampLivePagesCardWidthDip(900, 900) == 720);
  assert(zan::ClampLivePagesCardWidthDip(420, 260) == 260);

  const auto right =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, true, 8);
  assert(right == (zan::LivePagesOverlayRect{572, 8, 420, 784}));

  const auto left =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, false, 8);
  assert(left == (zan::LivePagesOverlayRect{8, 8, 420, 784}));

  const auto win_top =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, true, 42);
  assert(win_top == (zan::LivePagesOverlayRect{572, 42, 420, 750}));
}

void TestStoreSyncGateAndRemovedPinDiff() {
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(false, true));
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(true, false));
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(false, false));
  assert(zan::ShouldSyncLivePagesStoreSnapshot(true, true));

  const std::vector<std::string> tracked = {"p1", "p2", "p3", "p4"};
  const std::vector<std::string> next = {"p2", "p4", "p5"};
  const auto removed = zan::SelectRemovedLivePagePinIds(tracked, next);
  assert(removed.size() == 2);
  assert(removed[0] == "p1");
  assert(removed[1] == "p3");

  assert(zan::SelectRemovedLivePagePinIds({}, next).empty());
  assert(zan::SelectRemovedLivePagePinIds(tracked, tracked).empty());
}

}  // namespace

int main() {
  TestAbiAndCapabilityGate();
  TestStrictBaseFloorAndPinSplitRatio();
  TestCompanionClosePolicy();
  TestEvictionAndDecoupledProtection();
  TestOverlayBoundsAndWidthClamp();
  TestStoreSyncGateAndRemovedPinDiff();
  std::cout << "live_pages_policy_test: ALL PASSED\n";
  return 0;
}
