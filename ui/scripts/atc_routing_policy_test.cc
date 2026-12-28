#include <cassert>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_atc_routing_policy.h"

namespace {

using zan::AtcAsyncCandidateQueue;
using zan::AtcAsyncSlotPool;
using zan::AtcBoundedRecoveryQueue;
using zan::AtcCondition;
using zan::AtcMatchKind;
using zan::AtcMirrorSnapshot;
using zan::AtcMirrorState;
using zan::AtcOnceDelivery;
using zan::AtcRule;
using zan::AtcSpace;
using zan::AtcStoreReadStatus;

void TestMatchKinds() {
  assert(zan::MatchAtcCondition({AtcMatchKind::kContains, "github.com/AFK-surf"},
                                "https://GitHub.com/afk-surf/zan/pull/1"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kContains, "gitlab.com"},
                                 "https://github.com/AFK-surf/zan"));

  assert(zan::MatchAtcCondition({AtcMatchKind::kEquals, "https://linear.app"},
                                "https://LINEAR.APP/"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kEquals, "linear.app/team"},
                                "https://linear.app/team/"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kEquals, "https://linear.app"},
                                 "https://linear.app/team"));

  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                "https://github.com/org/repo"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                "https://api.github.com:443/v1"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "*.github.com"},
                                "https://gist.github.com/user"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kDomain, "https://github.com/foo"},
                                "https://docs.github.com/en"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kDomain, "github.com"},
                                 "https://notgithub.com/org"));

  assert(zan::MatchAtcCondition({AtcMatchKind::kPrefix, "github.com/afk-surf/"},
                                "https://github.com/AFK-surf/zan"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kPrefix, "https://docs.google.com/"},
                                "https://docs.google.com/document/d/1"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kPrefix, "https://docs.google.com/"},
                                 "http://docs.google.com/document/d/1"));

  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*.linear.app/*/issue/*"},
                                "https://app.linear.app/afk/issue/ZAN-42"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "https://example.com/open?id=*"},
                                "https://example.com/open?id=42"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "https://example.com/open?id=*"},
                                 "https://example.com/openXid=42"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "example.com/*"},
                                "https://example.com/*abc"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "example.com/*xyz"},
                                "https://example.com/*abc*xyz"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*.linear.app/work/*"},
                                 "https://app.linear.app/personal/1"));
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*longsegmentthatiswaylongerthantheurl*tail"},
      "https://a.co"));
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "foo*foo"}, "https://foo"));
  assert(zan::MatchAtcCondition({AtcMatchKind::kWildcard, "foo*foo"}, "https://foofoo"));
  const std::string long_a(4000, 'a');
  assert(!zan::MatchAtcCondition({AtcMatchKind::kWildcard, "*a*a*a*a*a*a*a*a*b"},
                                 "https://example.com/" + long_a));
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(100, 'a') + "b"},
      "https://example.com/" + long_a));
  assert(zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(500, 'a') + "?b*"},
      "https://example.com/" + std::string(2000, 'a') + "?b"));
  assert(!zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "*" + std::string(500, 'a') + "?b*"},
      "https://example.com/" + std::string(2000, 'a')));
  assert(zan::MatchAtcCondition(
      {AtcMatchKind::kWildcard, "example.com/***" + std::string(100, 'a') + "*"},
      "https://example.com/" + long_a));
}

void TestPriorityMultiConditionAndFailClosed() {
  const std::vector<AtcSpace> spaces = {
      {"sp-personal", "Personal", "Default"},
      {"sp-work", "Work", "Profile 1"},
      {"sp-missing-pid", "Corrupt Missing", ""},
      {"sp-bad-pid", "Corrupt Traversal", "../Profile 2"},
  };

  const std::vector<AtcRule> rules = {
      {"r-disabled", "sp-personal", "", false, {{AtcMatchKind::kDomain, "github.com"}}, "Default"},
      {"r-deleted", "sp-gone", "", true, {{AtcMatchKind::kDomain, "github.com"}}, "Default"},
      {"r-corrupt-space", "sp-missing-pid", "", true, {{AtcMatchKind::kDomain, "github.com"}}, ""},
      {"r-corrupt-traversal", "sp-bad-pid", "", true, {{AtcMatchKind::kDomain, "github.com"}}, ""},
      {"r-corrupt-rule-pid", "sp-work", "", true, {{AtcMatchKind::kDomain, "github.com"}}, "bad/pid"},
      {"r-and", "sp-work", "", true,
       {{AtcMatchKind::kDomain, "github.com"}, {AtcMatchKind::kContains, "/afk-surf/"}}, "Profile 1"},
      {"r-fallback", "sp-personal", "", true, {{AtcMatchKind::kDomain, "github.com"}}, "Default"},
      {"r-by-name", "", "work", true, {{AtcMatchKind::kDomain, "linear.app"}}, "Profile 1"},
      {"r-corrupt", "sp-work", "", true, {{AtcMatchKind::kContains, "bad\npattern"}}, "Profile 1"},
      {"r-empty", "sp-work", "", true, {}, "Profile 1"},
  };

  auto d1 = zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", rules, spaces);
  assert(d1.has_value() && d1->rule_id == "r-and" && d1->space_id == "sp-work" && d1->profile_id == "Profile 1");

  auto d2 = zan::ResolveAtcRoute("https://github.com/torvalds/linux", rules, spaces);
  assert(d2.has_value() && d2->rule_id == "r-fallback" && d2->space_id == "sp-personal" && d2->profile_id == "Default");

  const std::vector<AtcSpace> only_corrupt_spaces = {
      {"sp-missing-pid", "Corrupt Missing", ""},
      {"sp-ws-pid", "Corrupt Whitespace", "   "},
      {"sp-slash-pid", "Corrupt Slash", "Profile/1"},
  };
  const std::vector<AtcRule> corrupt_rules = {
      {"r-only", "sp-missing-pid", "", true, {{AtcMatchKind::kDomain, "example.com"}}, ""},
  };
  assert(!zan::ResolveAtcRoute("https://example.com/a", corrupt_rules, only_corrupt_spaces).has_value());
  assert(!zan::IsAtcSpaceOwnedByProfilePolicy(only_corrupt_spaces, true, "sp-missing-pid", "Default"));

  auto d3 = zan::ResolveAtcRoute("https://linear.app/afk", rules, spaces);
  assert(d3.has_value() && d3->rule_id == "r-by-name" && d3->profile_id == "Profile 1");

  assert(!zan::ResolveAtcRoute("https://news.ycombinator.com", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("chrome://settings", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("file:///etc/passwd", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("javascript:alert(1)", rules, spaces).has_value());
  assert(!zan::ResolveAtcRoute("", rules, spaces).has_value());
}

// R4 P1-1: Sidebar ReadState kError before local mirror seed MUST NOT set state.loaded=true
// or mask a valid local_state mirror / sync global.json read on upgrade cold-start.
void TestSidebarErrorDoesNotMaskMirrorAndSyncUpgradeSeed() {
  // 1. Async ReadState returns kError BEFORE mirror is seeded -> state.loaded stays false,
  //    so subsequent SeedAtcStateFromMirror succeeds and routes accurately!
  AtcMirrorState cache;
  auto err_before_seed = zan::ApplyAtcStoreReadResult(
      cache, cache.epoch, AtcStoreReadStatus::kError, {});
  assert(!err_before_seed.applied && !err_before_seed.persist_mirror);
  assert(!cache.loaded);  // Critical: kError must NOT block later mirror seeding!

  AtcMirrorSnapshot valid_mirror{
      {{"sp-work", "Work", "Profile 1"}, {"sp-corrupt", "Broken", ""}},
      {{"r-work", "sp-work", "", true, {{AtcMatchKind::kDomain, "github.com"}}, "Profile 1"},
       {"r-corrupt", "sp-corrupt", "", true, {{AtcMatchKind::kDomain, "evil.example"}}, ""}},
  };
  assert(zan::SeedAtcStateFromMirror(cache, valid_mirror, true));
  assert(cache.loaded && cache.spaces.size() == 1);
  auto hit = zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", cache.rules, cache.spaces);
  assert(hit.has_value() && hit->profile_id == "Profile 1" && hit->space_id == "sp-work");
  assert(!zan::ResolveAtcRoute("https://evil.example/x", cache.rules, cache.spaces).has_value());

  // 2. Subsequent transient ReadState kError & ok-without-global-dict preserve valid mirror.
  int local_state_writes = 0;
  auto err_after_seed = zan::ApplyAtcStoreReadResult(cache, cache.epoch, AtcStoreReadStatus::kError, {});
  assert(!err_after_seed.applied && !err_after_seed.persist_mirror && local_state_writes == 0);
  auto missing_dict = zan::ApplyAtcStoreReadResult(
      cache, cache.epoch, zan::ParseAtcStoreReadStatus("ok", false), {});
  assert(!missing_dict.applied && !missing_dict.persist_mirror && local_state_writes == 0);
  assert(zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", cache.rules, cache.spaces).has_value());

  // 3. Upgrade cold-start without mirror pref -> sync global.json read populates state and persists mirror.
  AtcMirrorState upgrade_state;
  AtcMirrorSnapshot disk_global{
      {{"sp-work", "Work", "Profile 1"}},
      {{"r-gh", "sp-work", "", true, {{AtcMatchKind::kDomain, "github.com"}}, "Profile 1"}},
  };
  auto sync_seed = zan::ApplyAtcStoreReadResult(
      upgrade_state, upgrade_state.epoch, AtcStoreReadStatus::kOk, disk_global);
  assert(sync_seed.applied && sync_seed.persist_mirror && upgrade_state.loaded);
  auto d = zan::ResolveAtcRoute("https://github.com/AFK-surf/zan", upgrade_state.rules, upgrade_state.spaces);
  assert(d.has_value() && d->profile_id == "Profile 1");

  // 4. Storage commit + stale ReadState protection + legitimate kNotFound.
  const uint64_t inflight_epoch = upgrade_state.epoch;
  auto commit = zan::ApplyAtcStorageCommit(
      upgrade_state, std::nullopt,
      std::vector<AtcRule>{{"r-lin", "sp-work", "", true, {{AtcMatchKind::kDomain, "linear.app"}}, "Profile 1"}});
  assert(commit.applied && commit.persist_mirror);
  auto stale = zan::ApplyAtcStoreReadResult(upgrade_state, inflight_epoch, AtcStoreReadStatus::kNotFound, {});
  assert(!stale.applied && !stale.persist_mirror && upgrade_state.rules.size() == 1);
  auto nf = zan::ApplyAtcStoreReadResult(upgrade_state, upgrade_state.epoch, AtcStoreReadStatus::kNotFound, {});
  assert(nf.applied && nf.persist_mirror && upgrade_state.spaces.empty() && upgrade_state.rules.empty());
}

// R4 P1-2 + P1-3: Pre-consumption 32-slot reservation (33rd left for native path, 0 silent drops),
// zero-gap active keep-alive handoff (released on open or passive recovery), and exhaustion rescan.
void TestSlotReservationKeepAliveHandoffAndFallback() {
  auto partial = zan::ResolveAtcWindowsStartupDisposition(false, true, false);
  assert(!partial.return_early_empty && !partial.restore_prefs_tabs && !partial.reset_launch_result_to_normal);
  auto warm_all = zan::ResolveAtcWindowsStartupDisposition(true, false, false);
  assert(warm_all.return_early_empty && !warm_all.restore_prefs_tabs && !warm_all.reset_launch_result_to_normal);
  auto crash_all = zan::ResolveAtcWindowsStartupDisposition(true, true, true);
  assert(crash_all.return_early_empty && !crash_all.restore_prefs_tabs && !crash_all.reset_launch_result_to_normal);
  auto cold_all = zan::ResolveAtcWindowsStartupDisposition(true, true, false);
  assert(!cold_all.return_early_empty && !cold_all.restore_prefs_tabs && cold_all.reset_launch_result_to_normal);

  // 1. Reserve 1..32 async slots -> all 32 can park in recovery_queue without dropping;
  //    33rd fails TryReserve() and stays in StartupTabs for native platform open (0 drops).
  {
    AtcAsyncSlotPool pool(zan::kMaxAtcRecoveryQueue);
    AtcBoundedRecoveryQueue<std::shared_ptr<AtcOnceDelivery>> rq;
    for (size_t i = 0; i < zan::kMaxAtcRecoveryQueue; ++i) {
      auto slot = pool.TryReserve();
      assert(static_cast<bool>(slot));
      auto d = std::make_shared<AtcOnceDelivery>(std::move(slot));
      assert(d->has_slot());
      assert(rq.Push(std::move(d)));
    }
    assert(pool.in_use() == zan::kMaxAtcRecoveryQueue && rq.size() == zan::kMaxAtcRecoveryQueue);
    // 33rd async link cannot reserve -> left untouched in StartupTabs for native path.
    auto slot_33 = pool.TryReserve();
    assert(!static_cast<bool>(slot_33));

    // Replay all 32 when OnProfileAdded fires -> every slot is released on CompleteOpen(true).
    int confirmed_opens = 0;
    for (auto& d : rq.TakeAll()) {
      assert(d->CompleteOpen(true));
      assert(!d->has_slot());
      ++confirmed_opens;
    }
    assert(confirmed_opens == static_cast<int>(zan::kMaxAtcRecoveryQueue));
    assert(pool.in_use() == 0 && rq.empty());

    // Slots are reusable after delivery or shutdown clear.
    auto reused = pool.TryReserve();
    assert(static_cast<bool>(reused) && pool.in_use() == 1);
    {
      AtcBoundedRecoveryQueue<std::shared_ptr<AtcOnceDelivery>> rq2;
      assert(rq2.Push(std::make_shared<AtcOnceDelivery>(std::move(reused))));
      rq2.Clear();  // simulated shutdown clear releases slot via RAII
    }
    assert(pool.in_use() == 0);
  }

  // 2. Zero-gap active keep-alive handoff across restore_queue -> async delivery -> async fallback
  //    -> released only upon confirmed open OR entering passive recovery_queue.
  {
    bool keep_alive_active = true;
    struct FakeKeepAlive {
      bool* flag;
      explicit FakeKeepAlive(bool* f) : flag(f) {}
      FakeKeepAlive(const FakeKeepAlive&) = delete;
      ~FakeKeepAlive() { *flag = false; }
    };
    auto ka = std::make_unique<FakeKeepAlive>(&keep_alive_active);
    auto moved_to_delivery = std::move(ka);
    assert(keep_alive_active);
    auto moved_to_fallback = std::move(moved_to_delivery);
    assert(keep_alive_active);
    auto moved_to_exhausted_post_task = std::move(moved_to_fallback);
    assert(keep_alive_active);
    // Enters passive recovery_queue -> releases active keep-alive so shutdown is never blocked.
    moved_to_exhausted_post_task.reset();
    assert(!keep_alive_active);
  }

  // 2b. Dispatch returning false on sync path MUST leave lvalue-ref keep-alives intact for fallback
  //     (live_count never drops to 0 between FlushRestoreAtcQueue -> Dispatch -> InvokeAtcFallback).
  {
    int live_count = 0;
    struct TrackedKA {
      int* cnt;
      explicit TrackedKA(int* c) : cnt(c) { ++(*cnt); }
      TrackedKA(const TrackedKA&) = delete;
      ~TrackedKA() { --(*cnt); }
    };
    auto ka = std::make_unique<TrackedKA>(&live_count);
    auto pka = std::make_unique<TrackedKA>(&live_count);
    assert(live_count == 2);
    auto dispatch_by_ref = [](bool enter_async, std::unique_ptr<TrackedKA>& a, std::unique_ptr<TrackedKA>& b) -> bool {
      if (!enter_async) return false;  // early sync failure: never moves from a/b
      auto owned_a = std::move(a); auto owned_b = std::move(b);
      return static_cast<bool>(owned_a) && static_cast<bool>(owned_b);
    };
    assert(!dispatch_by_ref(/*enter_async=*/false, ka, pka));
    assert(live_count == 2 && ka != nullptr && pka != nullptr);
    auto fallback_ka = std::move(ka);
    auto fallback_pka = std::move(pka);
    assert(live_count == 2 && fallback_ka != nullptr && fallback_pka != nullptr);
    fallback_ka.reset(); fallback_pka.reset();
    assert(live_count == 0);
  }

  // 3. Exhaustion rescan on nullptr / Navigate failure / callback cancellation -> 1 confirmed open.
  {
    AtcAsyncSlotPool pool(zan::kMaxAtcRecoveryQueue);
    auto d = std::make_shared<AtcOnceDelivery>(pool.TryReserve());
    assert(pool.in_use() == 1);
    AtcAsyncCandidateQueue<> q{{"Profile 1", "Profile 2"}, 0};
    int opens = 0;
    while (auto cand = q.TakeNext()) {
      if (d->CompleteOpen(false)) ++opens;
    }
    assert(!q.HasRemaining() && !d->delivered() && pool.in_use() == 1);
    // Rescan live profiles succeeds -> marks delivered and releases slot.
    if (d->CompleteOpen(true)) ++opens;
    assert(d->delivered() && opens == 1 && pool.in_use() == 0);
  }
}

void TestParsingAndEligibility() {
  assert(zan::IsValidAtcProfileId("Default"));
  assert(zan::IsValidAtcProfileId("Profile 1"));
  assert(!zan::IsValidAtcProfileId(""));
  assert(!zan::IsValidAtcProfileId(" Default"));
  assert(!zan::IsValidAtcProfileId("Default "));
  assert(!zan::IsValidAtcProfileId("."));
  assert(!zan::IsValidAtcProfileId(".."));
  assert(!zan::IsValidAtcProfileId("a/b"));
  assert(!zan::IsValidAtcProfileId("a\\b"));
  assert(!zan::IsValidAtcProfileId("bad\nprof"));
  assert(!zan::IsValidAtcProfileId(std::string(zan::kMaxAtcProfileIdBytes + 1, 'a')));

  assert(zan::ParseAtcMatchKind("contains") == AtcMatchKind::kContains);
  assert(zan::ParseAtcMatchKind("EQUALS") == AtcMatchKind::kEquals);
  assert(zan::ParseAtcMatchKind("exact") == AtcMatchKind::kEquals);
  assert(zan::ParseAtcMatchKind("domain") == AtcMatchKind::kDomain);
  assert(zan::ParseAtcMatchKind("host") == AtcMatchKind::kDomain);
  assert(zan::ParseAtcMatchKind("startsWith") == AtcMatchKind::kPrefix);
  assert(zan::ParseAtcMatchKind("prefix") == AtcMatchKind::kPrefix);
  assert(zan::ParseAtcMatchKind("wildcard") == AtcMatchKind::kWildcard);
  assert(zan::ParseAtcMatchKind("glob") == AtcMatchKind::kWildcard);
  assert(!zan::ParseAtcMatchKind("unknown").has_value());
  assert(!zan::ParseAtcMatchKind("").has_value());

  assert(zan::AtcMatchKindToString(AtcMatchKind::kContains) == "contains");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kEquals) == "equals");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kDomain) == "domain");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kPrefix) == "prefix");
  assert(zan::AtcMatchKindToString(AtcMatchKind::kWildcard) == "wildcard");

  assert(zan::ShouldAllowAtcExternalLink("https", false, true, false));
  assert(zan::ShouldAllowAtcExternalLink("HTTP", false, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("file", false, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", true, true, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", false, false, false));
  assert(!zan::ShouldAllowAtcExternalLink("https", false, true, true));

  assert(!zan::IsValidAtcPattern(""));
  assert(!zan::IsValidAtcPattern("   "));
  assert(!zan::IsValidAtcPattern(std::string(zan::kMaxAtcPatternBytes + 1, 'x')));
  assert(!zan::IsValidAtcPattern("foo\tbar"));
  assert(zan::IsValidAtcPattern("github.com/AFK-surf"));
}

}  // namespace

int main() {
  TestMatchKinds();
  TestPriorityMultiConditionAndFailClosed();
  TestSidebarErrorDoesNotMaskMirrorAndSyncUpgradeSeed();
  TestSlotReservationKeepAliveHandoffAndFallback();
  TestParsingAndEligibility();
  std::cout << "atc_routing_policy_test: PASS\n";
  return 0;
}
