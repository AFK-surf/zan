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
  // Base >= 320 + companion >= 200 + gap 8 => minimum 528 DIP.
  assert(!zan::CanPinLivePageToSplitWidth(508));
  assert(!zan::CanPinLivePageToSplitWidth(527));
  assert(zan::CanPinLivePageToSplitWidth(528));

  // Narrow viewports must reject split promotion (would violate base >= 320).
  assert(!zan::ComputeLivePagesPinSplitRatio(508, 420, true).has_value());
  assert(!zan::ComputeLivePagesPinSplitRatio(527, 200, false).has_value());

  // At exact minimum 528 DIP: avail = 520, companion = 200, base = 320.
  auto min_r = zan::ComputeLivePagesPinSplitRatio(528, 420, true);
  assert(min_r.has_value());
  assert(std::fabs(*min_r - (320.0 / 520.0)) < 1e-6);

  // At 1208 DIP with 420 DIP card: avail = 1200, base = 780, companion = 420.
  auto wide_r = zan::ComputeLivePagesPinSplitRatio(1208, 420, true);
  assert(wide_r.has_value());
  assert(std::fabs(*wide_r - (780.0 / 1200.0)) < 1e-6);

  // Mirrored rail on left: companion on left (420 / 1200).
  auto wide_l = zan::ComputeLivePagesPinSplitRatio(1208, 420, false);
  assert(wide_l.has_value());
  assert(std::fabs(*wide_l - (420.0 / 1200.0)) < 1e-6);

  // At 628 DIP: avail = 620, max_companion = 300 so base keeps 320 DIP.
  auto tight_r = zan::ComputeLivePagesPinSplitRatio(628, 420, true);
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

void TestSameOriginNavigationClassification() {
  assert(zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                      "HTTPS://APP.EXAMPLE.COM:443/thread/1"));
  assert(zan::IsSameOriginForLivePage("http://localhost:80/a",
                                      "http://localhost/b?x=1#top"));
  assert(zan::IsSameOriginForLivePage("https://[::1]:8443/a",
                                      "https://[::1]:8443/b"));
  assert(zan::IsSameOriginForLivePage("https://user@app.example.com/a",
                                      "https://app.example.com/b"));

  // Scheme, host, subdomain, or port differences are external links.
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "http://app.example.com/chat"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "https://docs.example.com/guide"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "https://app.example.com:8443/chat"));
  assert(!zan::IsSameOriginForLivePage("https://[::1]:8443/a",
                                       "https://[::1]:9443/a"));

  // Non-HTTP(S) and malformed URLs never match same-origin.
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "mailto:test@example.com"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "javascript:void(0)"));
  assert(!zan::IsSameOriginForLivePage("about:blank", "about:blank"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com",
                                       "https://app.example.com:99999/"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com",
                                       "https://app.example.com:0/"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "https://app.example.com@evil.com/a"));
  assert(!zan::IsSameOriginForLivePage("https://app.example.com/chat",
                                       "https://foo:bar:443/a"));
  assert(!zan::IsSameOriginForLivePage("", "https://app.example.com"));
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
  TestSameOriginNavigationClassification();
  TestStoreSyncGateAndRemovedPinDiff();
  std::cout << "live_pages_policy_test: ALL PASSED\n";
  return 0;
}
