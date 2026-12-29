// Pure C++20 STL offline tests & deterministic stateful PBT for
// `zan_sync_boost_policy.h` (`ResolveSyncBoostMerge`, `BoostSyncIdForHost`,
// `IsValidBoostSyncId`, `MakeSyncBoostStableTieKey`, `Sha256Hex`).
// Zero Chromium / `base/` dependencies; auto-discovered by `verify-native-ui.sh`.

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace {

void Check(bool cond, const char* msg, int line) {
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << msg << "\n";
    std::abort();
  }
}
#define ZAN_CHECK(expr) Check((expr), #expr, __LINE__)

constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;
constexpr int64_t kMaxSafe = zan::kSyncMaxSafeJsonInt;

zan::SyncBoostEntry MakeLive(const std::string& raw_id,
                             const std::string& host,
                             int64_t upd,
                             const std::string& css = "body{}",
                             const std::string& name = "B",
                             bool enabled = true,
                             bool remote = false,
                             size_t idx = 0,
                             const std::string& extra_tie = "") {
  zan::SyncBoostEntry e;
  e.id = zan::BoostSyncIdForHost(host);
  e.raw_id = raw_id;
  e.norm_host = host;
  e.stable_tie_key = zan::MakeSyncBoostStableTieKey(name, enabled, css, "");
  e.extra_tie_key = extra_tie;
  e.updated_at_ms = upd;
  e.deleted_at_ms = 0;
  e.source_index = idx;
  e.from_remote = remote;
  return e;
}

zan::SyncBoostEntry MakeTomb(const std::string& id,
                             int64_t upd,
                             int64_t del,
                             bool remote = false) {
  zan::SyncBoostEntry e;
  e.id = id;
  e.raw_id = id;
  e.updated_at_ms = upd;
  e.deleted_at_ms = del;
  e.from_remote = remote;
  return e;
}

// Mirrors `sync/pion/core/src/schema.pion` `merge_lww_entries_impl(..., true)`
// verbatim: folds by `(lww_ts, sat_tomb, device_id, is_tombstone)` ascending.
std::vector<zan::SyncBoostEntry> SimulatePionMerge(
    const std::vector<std::pair<std::string, zan::SyncBoostMergeResult>>&
        peers) {
  struct Ver {
    std::string dev;
    zan::SyncBoostEntry e;
  };
  std::map<std::string, std::vector<Ver>> by_id;
  for (const auto& [dev, st] : peers) {
    for (const auto& w : st.winners) by_id[w.id].push_back({dev, w});
    for (const auto& t : st.tombstones) {
      if (zan::IsValidBoostSyncId(t.id)) by_id[t.id].push_back({dev, t});
    }
  }
  std::vector<zan::SyncBoostEntry> out;
  for (auto& [id, vers] : by_id) {
    std::stable_sort(vers.begin(), vers.end(), [](const Ver& a, const Ver& b) {
      const int64_t ta =
          zan::SyncLwwEffectiveTs(a.e.updated_at_ms, a.e.deleted_at_ms);
      const int64_t tb =
          zan::SyncLwwEffectiveTs(b.e.updated_at_ms, b.e.deleted_at_ms);
      if (ta != tb) return ta < tb;
      if (ta >= kMaxSafe) {
        const int sa =
            (a.e.is_tombstone() && a.e.deleted_at_ms >= kMaxSafe) ? 1 : 0;
        const int sb =
            (b.e.is_tombstone() && b.e.deleted_at_ms >= kMaxSafe) ? 1 : 0;
        if (sa != sb) return sa < sb;
      }
      if (a.dev != b.dev) return a.dev < b.dev;
      const int da = a.e.is_tombstone() ? 1 : 0;
      const int db = b.e.is_tombstone() ? 1 : 0;
      return da < db;
    });
    zan::SyncBoostEntry win = vers.back().e;
    win.from_remote = true;
    out.push_back(std::move(win));
  }
  return out;
}

bool ResultsEqual(const zan::SyncBoostMergeResult& a,
                  const zan::SyncBoostMergeResult& b) {
  if (a.winners.size() != b.winners.size() ||
      a.tombstones.size() != b.tombstones.size()) {
    return false;
  }
  for (size_t i = 0; i < a.winners.size(); ++i) {
    if (a.winners[i].id != b.winners[i].id ||
        a.winners[i].norm_host != b.winners[i].norm_host ||
        a.winners[i].updated_at_ms != b.winners[i].updated_at_ms ||
        a.winners[i].stable_tie_key != b.winners[i].stable_tie_key ||
        a.winners[i].extra_tie_key != b.winners[i].extra_tie_key) {
      return false;
    }
  }
  for (size_t i = 0; i < a.tombstones.size(); ++i) {
    if (a.tombstones[i].id != b.tombstones[i].id ||
        a.tombstones[i].updated_at_ms != b.tombstones[i].updated_at_ms ||
        a.tombstones[i].deleted_at_ms != b.tombstones[i].deleted_at_ms) {
      return false;
    }
  }
  return true;
}

void CheckInvariants(const zan::SyncBoostMergeResult& r, int64_t now_ms) {
  std::set<std::string> seen_ids;
  std::set<std::string> seen_hosts;
  for (size_t i = 0; i < r.winners.size(); ++i) {
    const auto& w = r.winners[i];
    ZAN_CHECK(zan::IsValidBoostSyncId(w.id));
    ZAN_CHECK(!w.is_tombstone());
    ZAN_CHECK(!w.norm_host.empty());
    ZAN_CHECK(zan::NormalizeBoostHost(w.norm_host) == w.norm_host);
    ZAN_CHECK(w.id == zan::BoostSyncIdForHost(w.norm_host));
    ZAN_CHECK(seen_ids.insert(w.id).second);
    ZAN_CHECK(seen_hosts.insert(w.norm_host).second);
    if (i > 0) {
      ZAN_CHECK(r.winners[i - 1].norm_host < w.norm_host);
    }
  }
  ZAN_CHECK(r.tombstones.size() <= zan::kSyncMaxTombstonesPerCollection);
  std::set<std::string> seen_tids;
  for (const auto& t : r.tombstones) {
    ZAN_CHECK(!t.id.empty());
    ZAN_CHECK(t.is_tombstone());
    ZAN_CHECK(!zan::IsSyncTombstoneExpired(t.deleted_at_ms, now_ms));
    ZAN_CHECK(seen_tids.insert(t.id).second);
    ZAN_CHECK(!seen_ids.contains(t.id));
  }
}

void TestSha256AndBoostSyncId() {
  // FIPS 180-4 vectors + representative hostnames.
  ZAN_CHECK(zan::Sha256Hex("") ==
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  ZAN_CHECK(zan::Sha256Hex("abc") ==
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  const std::string h_ex = zan::BoostSyncIdForHost("example.com");
  ZAN_CHECK(h_ex ==
            "h-a379a6f6eeafb9a55e378c118034e2751e682fab9f2d30ab13d2125586ce1947");
  ZAN_CHECK(zan::BoostSyncIdForHost("Example.COM.:8443") == h_ex);
  ZAN_CHECK(zan::BoostSyncIdForHost("sub.example.org") ==
            "h-d00e186eaad1b12a95f953404816417d1e5563b1d792d8767cc2c2e0d0eb3f2f");
  ZAN_CHECK(zan::BoostSyncIdForHost("xn--bcher-kva.example") ==
            "h-970ca6b73eaf2630a6b8d6aa59f106433bbe80b15e3f9d427af4363e5bce4436");
  ZAN_CHECK(zan::BoostSyncIdForHost("bad..host").empty());
  ZAN_CHECK(zan::BoostSyncIdForHost("javascript:alert(1)").empty());

  ZAN_CHECK(zan::IsValidBoostSyncId(h_ex));
  ZAN_CHECK(!zan::IsValidBoostSyncId(""));
  ZAN_CHECK(!zan::IsValidBoostSyncId("b-t"));
  ZAN_CHECK(!zan::IsValidBoostSyncId("example.com"));
  ZAN_CHECK(!zan::IsValidBoostSyncId(
      "h-A379A6F6EEAFB9A55E378C118034E2751E682FAB9F2D30AB13D2125586CE1947"));
  ZAN_CHECK(!zan::IsValidBoostSyncId(h_ex.substr(0, 65)));
  ZAN_CHECK(!zan::IsValidBoostSyncId(h_ex + "0"));
}

void TestHostNormalizationAndLegacyMapping() {
  const int64_t now = 1'800'000'000'000LL;
  const std::string h_ex = zan::BoostSyncIdForHost("example.com");
  const std::string h_news = zan::BoostSyncIdForHost("news.example.org");

  std::vector<zan::SyncBoostEntry> local = {
      MakeLive("legacy-uuid-1", "Example.COM.", now - 5000, "loc{}"),
      MakeLive("b-bad-loc", "bad..domain", now - 1000, "x{}"),
  };
  // Legacy non-hash disk tombstone ("b-t") stays preserved on disk.
  std::vector<zan::SyncBoostEntry> local_tombs = {
      MakeTomb("b-t", now - 2000, now - 2000),
  };
  std::vector<zan::SyncBoostEntry> inc = {
      MakeLive("other-uuid-2", "EXAMPLE.com:8443", now - 1000, "rem{}", "B",
               true, true),
      MakeLive("b-js", "javascript:alert(1)", now, "evil{}", "E", true, true),
      MakeLive("b-ctrl", "good.test\x01", now, "ctrl{}", "C", true, true),
      MakeLive("b-ok", "News.Example.ORG.:443", now - 2000, "n{}", "N", true,
               true),
      // Non-hash incoming tombstone MUST be ignored.
      MakeTomb("legacy-non-hash", now, now, true),
  };
  auto res = zan::ResolveSyncBoostMerge(local, local_tombs, inc, now, false);
  CheckInvariants(res, now);
  ZAN_CHECK(!res.resync_needed);
  ZAN_CHECK(res.winners.size() == 2);
  ZAN_CHECK(res.winners[0].id == h_ex &&
            res.winners[0].norm_host == "example.com");
  ZAN_CHECK(res.winners[1].id == h_news &&
            res.winners[1].norm_host == "news.example.org");
  ZAN_CHECK(res.tombstones.size() == 1 && res.tombstones[0].id == "b-t");

  // Incoming hashed tombstone suppresses legacy-ID live entry on same host.
  auto res_del = zan::ResolveSyncBoostMerge(
      {MakeLive("legacy-uuid-1", "Example.COM.", now - 5000, "loc{}")}, {},
      {MakeTomb(h_ex, now, now, true)}, now, false);
  CheckInvariants(res_del, now);
  ZAN_CHECK(res_del.winners.empty());
  ZAN_CHECK(res_del.tombstones.size() == 1 && res_del.tombstones[0].id == h_ex);

  // Confirmable legacy normalized hostname tombstones migrate to `h-<sha256>`
  // while UUIDs / opaque strings are never guessed or hashed.
  const std::string h_x = zan::BoostSyncIdForHost("x.test");
  const std::string h_y = zan::BoostSyncIdForHost("y.test");
  const std::string h_loc = zan::BoostSyncIdForHost("localhost");
  const std::string kUuid = "550e8400-e29b-41d4-a716-446655440000";
  ZAN_CHECK(zan::IsConfirmableLegacyBoostHostId("x.test"));
  ZAN_CHECK(zan::IsConfirmableLegacyBoostHostId("localhost"));
  ZAN_CHECK(!zan::IsConfirmableLegacyBoostHostId("X.TEST"));
  ZAN_CHECK(!zan::IsConfirmableLegacyBoostHostId("b-t"));
  ZAN_CHECK(!zan::IsConfirmableLegacyBoostHostId(kUuid));
  ZAN_CHECK(zan::CanonicalizeBoostTombstoneId("x.test") == h_x);
  ZAN_CHECK(zan::CanonicalizeBoostTombstoneId("localhost") == h_loc);
  ZAN_CHECK(zan::CanonicalizeBoostTombstoneId(h_x) == h_x);
  ZAN_CHECK(zan::CanonicalizeBoostTombstoneId(kUuid).empty());

  auto res_leg_loc = zan::ResolveSyncBoostMerge(
      {}, {MakeTomb("x.test", now - kDayMs, now - kDayMs),
           MakeTomb("localhost", now - kDayMs, now - kDayMs),
           MakeTomb(kUuid, now - kDayMs, now - kDayMs)},
      {MakeLive("rem-x", "x.test", now - 2 * kDayMs, "rx{}", "X", true, true),
       MakeTomb(kUuid, now, now, true)},
      now, false);
  CheckInvariants(res_leg_loc, now);
  ZAN_CHECK(res_leg_loc.winners.empty());
  std::map<std::string, int64_t> tomb_del;
  for (const auto& t : res_leg_loc.tombstones) tomb_del[t.id] = t.deleted_at_ms;
  ZAN_CHECK(tomb_del.size() == 3 && tomb_del[h_x] == now - kDayMs &&
            tomb_del[h_loc] == now - kDayMs && tomb_del[kUuid] == now - kDayMs);

  // Remote legacy hostname tombstone suppresses older local live entry and
  // deduplicates cleanly with an incoming hashed tombstone in the same batch.
  auto res_leg_rem = zan::ResolveSyncBoostMerge(
      {MakeLive("loc-y", "y.test", now - 2 * kDayMs, "ly{}")}, {},
      {MakeTomb("y.test", now - kDayMs, now - kDayMs, true),
       MakeTomb(h_y, now - kDayMs + 10, now - kDayMs + 10, true)},
      now, false);
  CheckInvariants(res_leg_rem, now);
  ZAN_CHECK(res_leg_rem.winners.empty());
  ZAN_CHECK(res_leg_rem.tombstones.size() == 1 &&
            res_leg_rem.tombstones[0].id == h_y &&
            res_leg_rem.tombstones[0].deleted_at_ms == now - kDayMs + 10);

  // Single-label legacy host (e.g. "printer"): NOT confirmable alone, but
  // migrated when corroborated by a live entry (legacy OR already hashed ID);
  // UUID, invalid hosts, and uncorroborated "b-t" remain unmigrated.
  const std::string h_pr = zan::BoostSyncIdForHost("printer");
  ZAN_CHECK(!zan::IsConfirmableLegacyBoostHostId("printer"));
  ZAN_CHECK(zan::CanonicalizeBoostTombstoneId("printer").empty());
  ZAN_CHECK(zan::IsSingleLabelLegacyBoostHostCandidate("printer"));
  ZAN_CHECK(zan::IsSingleLabelLegacyBoostHostCandidate("my-nas-01"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("localhost"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("x.test"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate(h_pr));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate(kUuid));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("PRINTER"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("printer:8080"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("bad..host"));
  ZAN_CHECK(!zan::IsSingleLabelLegacyBoostHostCandidate("javascript:alert(1)"));
  auto res_pr = zan::ResolveSyncBoostMerge(
      {},
      {MakeTomb("printer", now - 200, now - 200),
       MakeTomb(kUuid, now - 200, now - 200),
       MakeTomb("b-t", now - 200, now - 200)},
      {MakeLive(h_pr, "printer", now - 300, "p{}", "P", true, true)}, now,
      false);
  CheckInvariants(res_pr, now);
  ZAN_CHECK(res_pr.winners.empty());
  std::set<std::string> pr_tids;
  for (const auto& t : res_pr.tombstones) pr_tids.insert(t.id);
  ZAN_CHECK(pr_tids.size() == 3 && pr_tids.contains(h_pr) &&
            !pr_tids.contains("printer") && pr_tids.contains(kUuid) &&
            pr_tids.contains("b-t"));

  // Remote single-label legacy tombstone suppresses older local live Boost
  // (even when local live already uses hashed ID), while uncorroborated
  // remote single-label / UUID tombstones are dropped.
  auto res_pr_rem = zan::ResolveSyncBoostMerge(
      {MakeLive(h_pr, "printer", now - 300, "p{}")}, {},
      {MakeTomb("printer", now - 200, now - 200, true),
       MakeTomb("orphan", now - 200, now - 200, true),
       MakeTomb(kUuid, now - 200, now - 200, true)},
      now, false);
  CheckInvariants(res_pr_rem, now);
  ZAN_CHECK(res_pr_rem.winners.empty());
  ZAN_CHECK(res_pr_rem.tombstones.size() == 1 &&
            res_pr_rem.tombstones[0].id == h_pr &&
            res_pr_rem.tombstones[0].deleted_at_ms == now - 200);
}

void TestAssociativity1MsSameMsAndDistinctHosts() {
  const int64_t now = 1000;
  // 1. 10 / 20 / 30 associativity:
  auto a10 = MakeLive("A", "example.com", 10, "a10{}");
  auto b20 = MakeLive("B", "example.com.", 20, "b20{}");
  auto a30 = MakeLive("A", "EXAMPLE.com:443", 30, "a30{}");
  auto pa = zan::ResolveSyncBoostMerge({a10}, {}, {b20}, now, false);
  auto pb = zan::ResolveSyncBoostMerge({b20}, {}, {a30}, now, false);
  auto inbox = SimulatePionMerge({{"dev-z", pa}, {"dev-a", pb}});
  auto ca = zan::ResolveSyncBoostMerge(pa.winners, pa.tombstones, inbox, now);
  auto cb = zan::ResolveSyncBoostMerge(pb.winners, pb.tombstones, inbox, now);
  ZAN_CHECK(ResultsEqual(ca, cb));
  ZAN_CHECK(ca.winners.size() == 1 && ca.winners[0].updated_at_ms == 30);

  // 2. 1ms adjacent edit + reversed device_id (dev-z > dev-a):
  auto a10s = MakeLive("A", "example.com", 10, "a10{}");
  auto b10s = MakeLive("B", "example.com", 10, "b10{}");
  auto a11s = MakeLive("A", "example.com", 11, "a11{}");
  auto pz = zan::ResolveSyncBoostMerge({a10s}, {}, {b10s}, now, false);
  auto pa11 = zan::ResolveSyncBoostMerge({b10s}, {}, {a11s}, now, false);
  auto in_1ms = SimulatePionMerge({{"dev-z", pz}, {"dev-a", pa11}});
  auto cz = zan::ResolveSyncBoostMerge(pz.winners, pz.tombstones, in_1ms, now);
  auto ca11 =
      zan::ResolveSyncBoostMerge(pa11.winners, pa11.tombstones, in_1ms, now);
  ZAN_CHECK(ResultsEqual(cz, ca11));
  ZAN_CHECK(cz.winners.size() == 1 && cz.winners[0].updated_at_ms == 11);

  // 3. Same-ms distinct content (z > y > x): zero mutual delete, both converge.
  auto ax = MakeLive("A", "example.com", 10, "x{}");
  auto by = MakeLive("B", "example.com", 10, "y{}");
  auto az = MakeLive("A", "example.com", 10, "z{}");
  auto pzx = zan::ResolveSyncBoostMerge({ax}, {}, {by}, now, false);
  auto paz = zan::ResolveSyncBoostMerge({by}, {}, {az}, now, false);
  auto in_same = SimulatePionMerge({{"dev-z", pzx}, {"dev-a", paz}});
  auto czx =
      zan::ResolveSyncBoostMerge(pzx.winners, pzx.tombstones, in_same, now);
  auto caz =
      zan::ResolveSyncBoostMerge(paz.winners, paz.tombstones, in_same, now);
  ZAN_CHECK(ResultsEqual(czx, caz));
  ZAN_CHECK(czx.winners.size() == 1 && czx.tombstones.empty());

  // 4. Same-ms distinct hosts (x.test vs y.test): zero mutual delete, both
  //    survive independently with distinct `h-<sha256>` IDs.
  auto hx = MakeLive("same-legacy", "x.test", 10, "x{}");
  auto hy = MakeLive("same-legacy", "y.test", 10, "y{}", "B", true, true);
  auto r_xy = zan::ResolveSyncBoostMerge({hx}, {}, {hy}, now, false);
  CheckInvariants(r_xy, now);
  ZAN_CHECK(r_xy.winners.size() == 2);
  ZAN_CHECK(r_xy.winners[0].norm_host == "x.test" &&
            r_xy.winners[1].norm_host == "y.test");
  ZAN_CHECK(r_xy.tombstones.empty());
}

void Test31dDeleteZeroResurrectionAndStaleSnapshotsNoPingPong() {
  const int64_t now = 1'800'000'000'000LL;
  const int64_t old31 = now - 31LL * kDayMs;
  const std::string h_old = zan::BoostSyncIdForHost("old.example");

  // 1. 31d-old item deleted at `now` -> offline replay MUST NOT resurrect!
  auto old_a = MakeLive("old-a", "old.example", old31, "o1{}", "OldA");
  auto old_b =
      MakeLive("old-b", "old.example", old31 + 100, "o2{}", "OldB", true, true);
  auto r31 = zan::ResolveSyncBoostMerge({old_a}, {}, {old_b}, now, false);
  ZAN_CHECK(r31.winners.size() == 1 && r31.winners[0].id == h_old);
  r31.winners.clear();
  r31.tombstones.push_back(MakeTomb(h_old, now, now));
  auto r_rep = zan::ResolveSyncBoostMerge(
      r31.winners, r31.tombstones, {old_a, old_b}, now + 1000, false);
  CheckInvariants(r_rep, now + 1000);
  ZAN_CHECK(r_rep.winners.empty());
  ZAN_CHECK(r_rep.tombstones.size() == 1 && r_rep.tombstones[0].id == h_old);

  // 2. Two fixed stale snapshots A@10(x) & A@10(y) + online B@20 across
  //    multiple replay rounds: zero ping-pong, and deleting B gives 0
  //    resurrection.
  zan::SyncBoostMergeResult stale1, stale2, online;
  stale1.winners = {MakeLive("s1", "multi.example", 10, "x{}")};
  stale2.winners = {MakeLive("s2", "multi.example", 10, "y{}")};
  online.winners = {MakeLive("on", "multi.example", 20, "b{}")};
  for (int round = 0; round < 4; ++round) {
    auto in = SimulatePionMerge(
        {{"dev-s1", stale1}, {"dev-s2", stale2}, {"dev-on", online}});
    auto next = zan::ResolveSyncBoostMerge(online.winners, online.tombstones,
                                           in, now + round, false);
    CheckInvariants(next, now + round);
    ZAN_CHECK(ResultsEqual(online, next));
    ZAN_CHECK(!next.resync_needed);
  }
  const std::string h_multi = zan::BoostSyncIdForHost("multi.example");
  online.winners.clear();
  online.tombstones.push_back(MakeTomb(h_multi, now + 100, now + 100));
  for (int round = 0; round < 3; ++round) {
    auto in = SimulatePionMerge(
        {{"dev-s1", stale1}, {"dev-s2", stale2}, {"dev-on", online}});
    auto next = zan::ResolveSyncBoostMerge(online.winners, online.tombstones,
                                           in, now + 100 + round, false);
    CheckInvariants(next, now + 100 + round);
    ZAN_CHECK(next.winners.empty());
    ZAN_CHECK(next.tombstones.size() == 1 &&
              next.tombstones[0].id == h_multi);
    ZAN_CHECK(!next.resync_needed);
  }
}

void TestPreferLocalSaturationAndCapPruning() {
  const int64_t now = 1'800'000'000'000LL;
  const std::string h_ex = zan::BoostSyncIdForHost("example.com");

  // 1. Same-ID snapshot protection (`col_changed_since_export=true`):
  auto loc = MakeLive("l1", "example.com", now, "local{}");
  auto rem = MakeLive("r1", "example.com", now, "remote{}", "B", true, true);
  auto r_prot = zan::ResolveSyncBoostMerge({loc}, {}, {rem}, now, true);
  ZAN_CHECK(r_prot.winners.size() == 1 && !r_prot.winners[0].from_remote);
  ZAN_CHECK(r_prot.resync_needed);
  auto r_settle = zan::ResolveSyncBoostMerge({loc}, {}, {rem}, now, false);
  ZAN_CHECK(r_settle.winners.size() == 1 && r_settle.winners[0].from_remote);
  ZAN_CHECK(!r_settle.resync_needed);

  // 2. Saturated 2^53-1 tombstone beats live at 2^53-1 across both device ID
  //    orders, blank 3rd peer, repeat fixed-point, and col_changed_since_export.
  auto sat_t = MakeTomb(h_ex, kMaxSafe, kMaxSafe);
  auto sat_l = MakeLive("sat", "example.com", kMaxSafe, "s{}", "S", true, true);
  auto r_sat = zan::ResolveSyncBoostMerge({}, {sat_t}, {sat_l}, now, false);
  CheckInvariants(r_sat, now);
  ZAN_CHECK(r_sat.winners.empty());
  ZAN_CHECK(r_sat.tombstones.size() == 1 &&
            r_sat.tombstones[0].deleted_at_ms == kMaxSafe);

  for (bool rev : {false, true}) {
    zan::SyncBoostMergeResult dev_t, dev_l, dev_blank;
    dev_t.tombstones = {sat_t};
    dev_l.winners = {sat_l};
    const std::string dt_id = rev ? "dev-z" : "dev-a";
    const std::string dl_id = rev ? "dev-a" : "dev-z";
    auto in1 = SimulatePionMerge({{dt_id, dev_t}, {dl_id, dev_l}});
    auto nt = zan::ResolveSyncBoostMerge(dev_t.winners, dev_t.tombstones, in1,
                                         now, false);
    auto nl = zan::ResolveSyncBoostMerge(dev_l.winners, dev_l.tombstones, in1,
                                         now, true);
    auto nb = zan::ResolveSyncBoostMerge(dev_blank.winners,
                                         dev_blank.tombstones, in1, now, false);
    CheckInvariants(nt, now);
    CheckInvariants(nl, now);
    CheckInvariants(nb, now);
    ZAN_CHECK(!nl.resync_needed);
    ZAN_CHECK(nt.winners.empty() && nl.winners.empty() && nb.winners.empty());
    ZAN_CHECK(ResultsEqual(nt, nl) && ResultsEqual(nt, nb));
    auto in2 = SimulatePionMerge({{dt_id, nt}, {dl_id, nl}, {"dev-m", nb}});
    auto nf = zan::ResolveSyncBoostMerge(nb.winners, nb.tombstones, in2, now,
                                         false);
    ZAN_CHECK(ResultsEqual(nb, nf) && !nf.resync_needed);
  }

  // 3. 500-tombstone cap pruning retains newest 500:
  std::vector<zan::SyncBoostEntry> tombs505;
  tombs505.reserve(505);
  for (int i = 0; i < 505; ++i) {
    tombs505.push_back(MakeTomb(
        zan::BoostSyncIdForHost("h" + std::to_string(i) + ".example"),
        now - 505 + i, now - 505 + i));
  }
  auto r_cap = zan::ResolveSyncBoostMerge({}, tombs505, {}, now, false);
  CheckInvariants(r_cap, now);
  ZAN_CHECK(r_cap.tombstones.size() == zan::kSyncMaxTombstonesPerCollection);
}

void TestBatchDuplicateIdOrderIndependence() {
  const int64_t now = 60'000'000;
  // Duplicate derived ID differing in stable_tie_key:
  auto live_lo = MakeLive("dup-a", "example.com", 5000, "a{}", "Alpha", true,
                          true, 0);
  auto live_hi = MakeLive("dup-b", "example.com.", 5000, "z{}", "Gamma", true,
                          true, 1);
  auto r_ab = zan::ResolveSyncBoostMerge({}, {}, {live_lo, live_hi}, now);
  auto r_ba = zan::ResolveSyncBoostMerge({}, {}, {live_hi, live_lo}, now);
  ZAN_CHECK(ResultsEqual(r_ab, r_ba));
  ZAN_CHECK(r_ab.winners.size() == 1 &&
            r_ab.winners[0].stable_tie_key == live_hi.stable_tie_key);

  // Duplicate derived ID differing ONLY in extra_tie_key:
  auto ex_lo = MakeLive("dup-ex", "x.test", 5000, "same{}", "Same", true, true,
                        0, "{\"colorHex\":\"#111\"}");
  auto ex_hi = MakeLive("dup-ex", "x.test", 5000, "same{}", "Same", true, true,
                        1, "{\"zappedSelectors\":[\".ad\"]}");
  auto r_ex_ab = zan::ResolveSyncBoostMerge({}, {}, {ex_lo, ex_hi}, now);
  auto r_ex_ba = zan::ResolveSyncBoostMerge({}, {}, {ex_hi, ex_lo}, now);
  ZAN_CHECK(ResultsEqual(r_ex_ab, r_ex_ba));
  ZAN_CHECK(r_ex_ab.winners.size() == 1 &&
            r_ex_ab.winners[0].extra_tie_key == ex_hi.extra_tie_key);

  // Duplicate hashed tombstones with equal eff_ts:
  const std::string h_t = zan::BoostSyncIdForHost("tomb.example");
  auto t_lo = MakeTomb(h_t, 5000, 1000, true);
  auto t_hi = MakeTomb(h_t, 5000, 5000, true);
  auto rt_ab = zan::ResolveSyncBoostMerge({}, {}, {t_lo, t_hi}, now);
  auto rt_ba = zan::ResolveSyncBoostMerge({}, {}, {t_hi, t_lo}, now);
  ZAN_CHECK(ResultsEqual(rt_ab, rt_ba));
  ZAN_CHECK(rt_ab.tombstones.size() == 1 &&
            rt_ab.tombstones[0].deleted_at_ms == 5000);
}

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed ? seed : 0x9e3779b97f4a7c15ULL) {}
  uint64_t Next() {
    uint64_t x = s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    s = x;
    return x * 0x2545F4914F6CDD1DULL;
  }
  uint64_t Range(uint64_t n) { return n == 0 ? 0 : Next() % n; }
};

void RunStatefulPbt(int seeds, int steps_per_seed) {
  const std::vector<std::string> hosts = {"a.example", "A.Example.",
                                          "b.example:8443", "c.example",
                                          "bad..host"};
  int total_steps = 0;
  for (int si = 0; si < seeds; ++si) {
    Rng rng(0x20261229ULL + static_cast<uint64_t>(si));
    int64_t now = 1'800'000'000'000LL;
    zan::SyncBoostMergeResult dev_a, dev_b;
    for (int step = 0; step < steps_per_seed; ++step) {
      ++total_steps;
      now += static_cast<int64_t>(rng.Range(5000)) + 1;
      auto mutate = [&](zan::SyncBoostMergeResult& dev) {
        const std::string& raw_h = hosts[rng.Range(hosts.size())];
        const std::string nh = zan::NormalizeBoostHost(raw_h);
        if (nh.empty()) return;
        const std::string hid = zan::BoostSyncIdForHost(nh);
        if (rng.Range(3) == 0) {
          dev.winners.erase(
              std::remove_if(dev.winners.begin(), dev.winners.end(),
                             [&](const auto& w) { return w.id == hid; }),
              dev.winners.end());
          dev.tombstones.push_back(MakeTomb(hid, now, now));
        } else {
          dev.winners.erase(
              std::remove_if(dev.winners.begin(), dev.winners.end(),
                             [&](const auto& w) { return w.id == hid; }),
              dev.winners.end());
          int64_t ts = (rng.Range(20) == 0) ? kMaxSafe : now;
          dev.winners.push_back(
              MakeLive("raw-" + std::to_string(step), raw_h, ts,
                       "c" + std::to_string(step)));
        }
      };
      if (rng.Range(2) == 0) mutate(dev_a);
      if (rng.Range(2) == 0) mutate(dev_b);

      auto inbox1 = SimulatePionMerge({{"dev-a", dev_a}, {"dev-b", dev_b}});
      dev_a = zan::ResolveSyncBoostMerge(dev_a.winners, dev_a.tombstones,
                                         inbox1, now, false);
      dev_b = zan::ResolveSyncBoostMerge(dev_b.winners, dev_b.tombstones,
                                         inbox1, now, false);
      CheckInvariants(dev_a, now);
      CheckInvariants(dev_b, now);
      ZAN_CHECK(ResultsEqual(dev_a, dev_b));

      auto inbox2 = SimulatePionMerge({{"dev-a", dev_a}, {"dev-b", dev_b}});
      auto a2 = zan::ResolveSyncBoostMerge(dev_a.winners, dev_a.tombstones,
                                           inbox2, now, false);
      auto b2 = zan::ResolveSyncBoostMerge(dev_b.winners, dev_b.tombstones,
                                           inbox2, now, false);
      ZAN_CHECK(ResultsEqual(dev_a, a2));
      ZAN_CHECK(ResultsEqual(dev_b, b2));
      ZAN_CHECK(!a2.resync_needed && !b2.resync_needed);
    }
  }
  std::cout << "ZAN_SYNC_BOOST_POLICY_TEST_OK seeds=" << seeds
            << " steps=" << total_steps << "\n";
}

}  // namespace

int main() {
  TestSha256AndBoostSyncId();
  TestHostNormalizationAndLegacyMapping();
  TestAssociativity1MsSameMsAndDistinctHosts();
  Test31dDeleteZeroResurrectionAndStaleSnapshotsNoPingPong();
  TestPreferLocalSaturationAndCapPruning();
  TestBatchDuplicateIdOrderIndependence();
  RunStatefulPbt(/*seeds=*/100, /*steps_per_seed=*/100);
  return 0;
}
