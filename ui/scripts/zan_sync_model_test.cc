// Pure C++20 STL deterministic property-based model test (30,000+ steps) for
// Zan Sync Step 3b policy helpers (`zan_sync_policy.h`).
// Zero Chromium / `base/` dependencies; auto-discovered by `verify-native-ui.sh`.
//
// The main PBT loop (`RunStatefulPbt`) exercises list-merge policy helpers
// (`CompareSyncLww`, `ComputeRetainedTombstoneIndicesForMerge`,
// `ComputeMergedOrderIndices`, `ComputeSyncEffectiveOrderIndices`) against an
// independent `RefModel` that implements the specification from scratch;
// `NormalizeBoostHost` and `SyncSafeNextMonotonicMs` are covered by fixed
// regression assertions in `RunRegressionSuite`.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace {

constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;
constexpr int64_t kRetMs = 30LL * kDayMs;
constexpr int64_t kFutureGraceMs = 10LL * 60 * 1000;
constexpr size_t kMaxTombs = 500;
constexpr int64_t kMaxSafe = 9007199254740991LL;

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
  bool Coin(int num = 1, int den = 2) {
    return static_cast<int>(Range(static_cast<uint64_t>(den))) < num;
  }
};

struct Item {
  std::string id;
  std::string title;
  std::optional<int64_t> order;
  int64_t upd = 0;
  int64_t del = 0;
  bool operator==(const Item&) const = default;
};

struct State {
  std::vector<Item> live;
  std::vector<Item> tombs;
  bool operator==(const State&) const = default;
};

struct LocalEditOp {
  bool is_delete = false;
  std::string id;
  std::string title;
  std::optional<int64_t> order;
  int64_t now_ms = 0;
  size_t cap = 12;
};

// ============================================================================
// Independent Reference Model (NEVER calls zan_sync_policy.h SUT functions!)
// ============================================================================
namespace ref {

int64_t EffTs(int64_t u, int64_t d) {
  int64_t cu = u > 0 ? u : 0, cd = d > 0 ? d : 0;
  return cd > cu ? cd : cu;
}

bool Expired(int64_t del, int64_t now_ms) {
  if (del <= 0) return true;
  if (del >= now_ms) return false;
  return (now_ms - del) > kRetMs;
}

bool RemoteWins(int64_t lu, int64_t ld, int64_t ru, int64_t rd, bool prefer_local = false) {
  int64_t le = EffTs(lu, ld), re = EffTs(ru, rd);
  if (re != le) return re > le;
  return !prefer_local;
}

std::vector<int64_t> EffOrders(const std::vector<std::optional<int64_t>>& exps) {
  bool inc = true;
  for (size_t i = 0; i < exps.size(); ++i) {
    if (!exps[i] || (i > 0 && *exps[i] <= *exps[i - 1])) { inc = false; break; }
  }
  std::vector<int64_t> out(exps.size());
  for (size_t i = 0; i < exps.size(); ++i) out[i] = inc ? *exps[i] : static_cast<int64_t>(i);
  return out;
}

template <class T>
std::vector<T> RetainTombsRef(std::vector<T> pool, int64_t now_ms) {
  pool.erase(std::remove_if(pool.begin(), pool.end(),
                            [&](const T& t) { return Expired(t.del, now_ms); }),
             pool.end());
  int64_t cut = now_ms <= kMaxSafe - kFutureGraceMs ? now_ms + kFutureGraceMs : kMaxSafe;
  auto lt = [&](const T& a, const T& b) {
    int64_t ea = EffTs(a.upd, a.del), eb = EffTs(b.upd, b.del);
    bool ia = ea <= cut, ib = eb <= cut;
    if (ia != ib) return ia < ib;
    if (ea != eb) return ea < eb;
    return a.id < b.id;
  };
  std::sort(pool.begin(), pool.end(), [&](const T& a, const T& b) { return lt(b, a); });
  if (pool.size() > kMaxTombs) pool.resize(kMaxTombs);
  std::reverse(pool.begin(), pool.end());
  return pool;
}

void ApplyLocalEditRef(State& st, const LocalEditOp& op) {
  if (op.is_delete) {
    st.live.erase(std::remove_if(st.live.begin(), st.live.end(),
                                 [&](const Item& x) { return x.id == op.id; }),
                  st.live.end());
    st.tombs.push_back({op.id, "", std::nullopt, op.now_ms, op.now_ms});
  } else {
    Item it{op.id, op.title, op.order, op.now_ms, 0};
    auto f = std::find_if(st.live.begin(), st.live.end(),
                          [&](const Item& x) { return x.id == op.id; });
    if (f != st.live.end()) *f = it;
    else if (st.live.size() < op.cap) st.live.push_back(it);
  }
}

State MergeRef(const State& local,
               const std::vector<Item>& inc_items,
               int64_t now_ms,
               size_t max_live = 1000,
               bool col_changed = false) {
  State out;

  // --- Items (Step 1: raw tombs suppress local live; Step 2: skip expired before dedup;
  //     Step 3: ALL unexpired incoming participate; Step 4: order-independent retain) ---
  std::map<std::string, Item> tombs;
  for (const auto& t : local.tombs) {
    if (t.id.empty() || Expired(t.del, now_ms)) continue;
    auto it = tombs.find(t.id);
    if (it == tombs.end() || RemoteWins(it->second.upd, it->second.del, t.upd, t.del))
      tombs[t.id] = t;
  }
  std::map<std::string, Item> live;
  std::vector<std::string> local_ids;
  std::vector<std::optional<int64_t>> local_exps;
  std::set<std::string> orig_local;
  for (const auto& it : local.live) {
    if (it.id.empty()) continue;
    bool suppressed = false;
    for (const auto& t : local.tombs) {
      if (t.id == it.id && t.del > 0 && RemoteWins(it.upd, 0, t.upd, t.del)) {
        suppressed = true;
        break;
      }
    }
    if (suppressed) continue;
    tombs.erase(it.id);
    if (!live.contains(it.id)) {
      local_ids.push_back(it.id);
      local_exps.push_back(it.order);
    }
    orig_local.insert(it.id);
    live[it.id] = it;
  }
  std::map<std::string, int64_t> local_eff;
  auto leff = EffOrders(local_exps);
  for (size_t i = 0; i < local_ids.size(); ++i) local_eff[local_ids[i]] = leff[i];

  std::vector<std::string> inc_order;
  std::map<std::string, Item> inc_map;
  for (const auto& r : inc_items) {
    if (r.id.empty()) continue;
    if (r.del > 0 && Expired(r.del, now_ms)) continue;
    auto it = inc_map.find(r.id);
    if (it == inc_map.end()) { inc_order.push_back(r.id); inc_map[r.id] = r; }
    else if (RemoteWins(it->second.upd, it->second.del, r.upd, r.del)) it->second = r;
  }
  std::set<std::string> remote_won, echo_order_ids;
  for (const std::string& id : inc_order) {
    const Item& r = inc_map[id];
    const bool has_local = live.contains(id) || tombs.contains(id);
    int64_t lu = live.contains(id) ? live[id].upd : 0, ld = 0;
    if (auto tit = tombs.find(id);
        tit != tombs.end() && RemoteWins(lu, ld, tit->second.upd, tit->second.del)) {
      lu = tit->second.upd;
      ld = tit->second.del;
    }
    const bool prefer_local = has_local && col_changed;
    if (RemoteWins(lu, ld, r.upd, r.del, prefer_local)) {
      if (r.del > 0) {
        live.erase(id);
        remote_won.erase(id);
        tombs[id] = Item{id, "", std::nullopt, r.upd > 0 ? r.upd : r.del, r.del};
      } else {
        tombs.erase(id);
        Item nl = r;
        nl.del = 0;
        live[id] = nl;
        remote_won.insert(id);
      }
    } else if (prefer_local && ld == 0 && r.del == 0 && live.contains(id)) {
      if (auto eit = local_eff.find(id); eit != local_eff.end() && r.order == eit->second)
        echo_order_ids.insert(id);
    }
  }

  auto cmp_opt = [](const std::optional<int64_t>& oa, const std::string& ida,
                    const std::optional<int64_t>& ob, const std::string& idb) {
    if (oa.has_value() != ob.has_value()) return oa.has_value();
    if (oa.has_value() && *oa != *ob) return *oa < *ob;
    return ida < idb;
  };
  std::vector<Item> loc_v, rem_v;
  for (const auto& [id, it] : live) {
    if (orig_local.contains(id)) loc_v.push_back(it);
    else rem_v.push_back(it);
  }
  std::sort(loc_v.begin(), loc_v.end(), [&](const Item& a, const Item& b) {
    return cmp_opt(local_eff.contains(a.id) ? std::optional<int64_t>(local_eff[a.id]) : a.order, a.id,
                   local_eff.contains(b.id) ? std::optional<int64_t>(local_eff[b.id]) : b.order, b.id);
  });
  std::sort(rem_v.begin(), rem_v.end(), [&](const Item& a, const Item& b) {
    return cmp_opt(a.order, a.id, b.order, b.id);
  });
  bool any_remote_admitted = false;
  for (const auto& x : loc_v) {
    if (out.live.size() < max_live) {
      if (remote_won.contains(x.id)) any_remote_admitted = true;
      out.live.push_back(x);
    }
  }
  for (const auto& x : rem_v) {
    if (out.live.size() < max_live) {
      if (remote_won.contains(x.id)) any_remote_admitted = true;
      out.live.push_back(x);
    }
  }
  if (any_remote_admitted) {
    std::sort(out.live.begin(), out.live.end(), [&](const Item& a, const Item& b) {
      auto oa = echo_order_ids.contains(a.id) && local_eff.contains(a.id)
                    ? std::optional<int64_t>(local_eff[a.id])
                    : a.order;
      auto ob = echo_order_ids.contains(b.id) && local_eff.contains(b.id)
                    ? std::optional<int64_t>(local_eff[b.id])
                    : b.order;
      return cmp_opt(oa, a.id, ob, b.id);
    });
  }
  std::vector<Item> tpool;
  for (const auto& [id, td] : tombs) tpool.push_back(td);
  out.tombs = RetainTombsRef(std::move(tpool), now_ms);
  return out;
}

}  // namespace ref

// ============================================================================
// SUT Adapter (calls zan_sync_policy.h production helpers)
// ============================================================================
void ApplyLocalEditSut(State& st, const LocalEditOp& op) {
  if (op.is_delete) {
    st.live.erase(std::remove_if(st.live.begin(), st.live.end(),
                                 [&](const Item& x) { return x.id == op.id; }),
                  st.live.end());
    st.tombs.push_back({op.id, "", std::nullopt, op.now_ms, op.now_ms});
  } else {
    Item it{op.id, op.title, op.order, op.now_ms, 0};
    auto f = std::find_if(st.live.begin(), st.live.end(),
                          [&](const Item& x) { return x.id == op.id; });
    if (f != st.live.end()) *f = it;
    else if (st.live.size() < op.cap) st.live.push_back(it);
  }
}

State MergeSut(const State& local,
               const std::vector<Item>& inc_items,
               int64_t now_ms,
               size_t max_live = 1000,
               bool col_changed = false) {
  State out;

  std::map<std::string, Item> tombs;
  for (const auto& t : local.tombs) {
    if (t.id.empty() || zan::IsSyncTombstoneExpired(t.del, now_ms)) continue;
    auto it = tombs.find(t.id);
    if (it == tombs.end() ||
        zan::CompareSyncLww(it->second.upd, it->second.del, t.upd, t.del) ==
            zan::SyncLwwWinner::kRemote) {
      tombs[t.id] = t;
    }
  }
  std::map<std::string, Item> live;
  std::vector<std::string> local_ids;
  std::vector<std::optional<int64_t>> local_exps;
  std::set<std::string> orig_local;
  for (const auto& it : local.live) {
    if (it.id.empty()) continue;
    bool suppressed = false;
    for (const auto& t : local.tombs) {
      if (t.id == it.id && t.del > 0 &&
          zan::CompareSyncLww(it.upd, 0, t.upd, t.del) == zan::SyncLwwWinner::kRemote) {
        suppressed = true;
        break;
      }
    }
    if (suppressed) continue;
    tombs.erase(it.id);
    if (!live.contains(it.id)) {
      local_ids.push_back(it.id);
      local_exps.push_back(it.order);
    }
    orig_local.insert(it.id);
    live[it.id] = it;
  }
  std::map<std::string, int64_t> local_eff;
  auto leff = zan::ComputeSyncEffectiveOrderIndices(local_exps);
  for (size_t i = 0; i < local_ids.size(); ++i) local_eff[local_ids[i]] = leff[i];

  std::vector<std::string> inc_order;
  std::map<std::string, Item> inc_map;
  for (const auto& inc : inc_items) {
    if (inc.id.empty()) continue;
    if (inc.del > 0 && zan::IsSyncTombstoneExpired(inc.del, now_ms)) continue;
    auto it = inc_map.find(inc.id);
    if (it == inc_map.end()) { inc_order.push_back(inc.id); inc_map[inc.id] = inc; }
    else if (zan::CompareSyncLww(it->second.upd, it->second.del, inc.upd, inc.del) ==
             zan::SyncLwwWinner::kRemote) {
      it->second = inc;
    }
  }
  std::set<std::string> remote_won, echo_order_ids;
  for (const auto& id : inc_order) {
    const Item& inc = inc_map[id];
    const bool has_local = live.contains(id) || tombs.contains(id);
    int64_t lu = live.contains(id) ? live[id].upd : 0, ld = 0;
    if (auto tit = tombs.find(id);
        tit != tombs.end() &&
        zan::CompareSyncLww(lu, ld, tit->second.upd, tit->second.del) ==
            zan::SyncLwwWinner::kRemote) {
      lu = tit->second.upd;
      ld = tit->second.del;
    }
    const bool prefer_local = has_local && col_changed;
    if (zan::CompareSyncLww(lu, ld, inc.upd, inc.del, prefer_local) !=
        zan::SyncLwwWinner::kRemote) {
      if (prefer_local && ld == 0 && inc.del == 0 && live.contains(id)) {
        if (auto eit = local_eff.find(id);
            eit != local_eff.end() && inc.order == eit->second)
          echo_order_ids.insert(id);
      }
      continue;
    }
    if (inc.del > 0) {
      live.erase(id);
      remote_won.erase(id);
      tombs[id] = Item{id, "", std::nullopt, inc.upd > 0 ? inc.upd : inc.del, inc.del};
    } else {
      tombs.erase(id);
      Item nl = inc;
      nl.del = 0;
      live[id] = nl;
      remote_won.insert(id);
    }
  }

  std::vector<std::string> l_ids, r_ids, sel_ids;
  std::vector<zan::SyncOrderEntry> lo, ro;
  for (const auto& [id, it] : live) {
    if (orig_local.contains(id)) {
      lo.push_back({id, local_eff.contains(id) ? std::optional<int64_t>(local_eff[id]) : it.order, 0});
      l_ids.push_back(id);
    } else {
      ro.push_back({id, it.order, 0});
      r_ids.push_back(id);
    }
  }
  std::vector<Item> sel;
  bool any_remote_admitted = false;
  auto take = [&](const auto& ords, const auto& ids) {
    for (size_t idx : zan::ComputeMergedOrderIndices(ords)) {
      if (sel.size() >= max_live) break;
      const auto& id = ids[idx];
      if (remote_won.contains(id)) any_remote_admitted = true;
      sel_ids.push_back(id);
      sel.push_back(live[id]);
    }
  };
  take(lo, l_ids);
  take(ro, r_ids);
  if (any_remote_admitted) {
    std::vector<zan::SyncOrderEntry> sel_o;
    for (size_t i = 0; i < sel_ids.size(); ++i) {
      std::optional<int64_t> ord =
          echo_order_ids.contains(sel_ids[i]) && local_eff.contains(sel_ids[i])
              ? std::optional<int64_t>(local_eff[sel_ids[i]])
              : sel[i].order;
      sel_o.push_back({sel_ids[i], ord, 0});
    }
    for (size_t idx : zan::ComputeMergedOrderIndices(sel_o)) out.live.push_back(sel[idx]);
  } else {
    out.live = std::move(sel);
  }

  std::vector<Item> tvec;
  std::vector<int64_t> teff, tdel;
  std::vector<std::string> tid;
  for (const auto& [id, td] : tombs) {
    teff.push_back(zan::SyncLwwEffectiveTs(td.upd, td.del));
    tdel.push_back(td.del);
    tid.push_back(id);
    tvec.push_back(td);
  }
  for (size_t idx : zan::ComputeRetainedTombstoneIndicesForMerge(teff, tid, tdel, now_ms))
    out.tombs.push_back(tvec[idx]);
  return out;
}

void CheckInvariants(const State& s, int64_t now_ms, const char* ctx) {
  std::set<std::string> live_ids, tomb_ids;
  for (const auto& x : s.live) {
    if (!live_ids.insert(x.id).second) { std::cerr << "FAIL(" << ctx << "): dup live\n"; std::exit(1); }
  }
  if (s.tombs.size() > kMaxTombs) { std::cerr << "FAIL(" << ctx << "): tombs>500\n"; std::exit(1); }
  for (const auto& t : s.tombs) {
    if (!tomb_ids.insert(t.id).second || live_ids.contains(t.id) || ref::Expired(t.del, now_ms)) {
      std::cerr << "FAIL(" << ctx << "): bad tomb " << t.id << "\n";
      std::exit(1);
    }
  }
}

void TestTombstoneRetentionBoundaries(int64_t now) {
  const std::vector<int64_t> eff = {
      now + kFutureGraceMs + 1,  // [0] out-of-range (+10m+1ms)
      now + kFutureGraceMs,      // [1] in-range boundary (+10m)
      now,                       // [2] in-range, id-b
      now,                       // [3] in-range, id-a (loses tie to id-b)
      now - 1                    // [4] in-range, oldest
  };
  const std::vector<std::string> ids = {"out", "edge", "id-b", "id-a", "old"};
  auto got3 = zan::ComputeRetainedTombstoneIndicesForMerge(eff, ids, eff, now, kRetMs, 3);
  assert((got3 == std::vector<size_t>{3, 2, 1}));
  auto got5 = zan::ComputeRetainedTombstoneIndicesForMerge(eff, ids, eff, now, kRetMs, 5);
  assert((got5 == std::vector<size_t>{0, 4, 3, 2, 1}));
  auto sat = zan::ComputeRetainedTombstoneIndicesForMerge(
      {kMaxSafe, kMaxSafe - 1}, {"hi", "lo"}, {kMaxSafe, kMaxSafe - 1}, kMaxSafe - 1000, kRetMs, 2);
  assert((sat == std::vector<size_t>{1, 0}));

  // Mixed-clock 500-slot GC horizon: out-of-range tomb suppresses stale live in Round 1, then evicts.
  State s;
  s.tombs.push_back({"X", "", std::nullopt, now + 11 * 60 * 1000, now + 11 * 60 * 1000});
  for (int i = 1; i <= 499; ++i)
    s.tombs.push_back({"F" + std::to_string(i), "", std::nullopt, now, now});
  std::vector<Item> inc = {{"X", "old", 0, now - 1, 0}, {"Y", "", std::nullopt, now, now}};
  State r1 = MergeSut(s, inc, now);
  assert(r1 == ref::MergeRef(s, inc, now));
  assert(r1.live.empty() && r1.tombs.size() == 500);
  for (const auto& t : r1.tombs) assert(t.id != "X");

  // Future-clock defense + ascending output: future tombs at head, newest in-range at tail.
  State sf;
  sf.tombs.push_back({"X", "", std::nullopt, now - 1, now - 1});
  for (int i = 1; i <= 499; ++i) {
    int64_t fts = now + kDayMs + i;
    sf.tombs.push_back({"F" + std::to_string(i), "", std::nullopt, fts, fts});
  }
  std::vector<Item> inc_i = {{"X", "", std::nullopt, now - 1, now - 1}, {"Y", "", std::nullopt, now, now}};
  State rf1 = MergeSut(sf, inc_i, now);
  assert(rf1 == ref::MergeRef(sf, inc_i, now));
  assert(rf1.tombs.size() == 500 && rf1.tombs[498].id == "X" && rf1.tombs[499].id == "Y");
  assert(MergeSut(rf1, inc_i, now) == rf1);

  // Full 500 in-range tombstones stay 2-round strictly idempotent (no eviction churn).
  State sin;
  sin.tombs.push_back({"X", "", std::nullopt, now - 1, now - 1});
  for (int i = 1; i <= 499; ++i)
    sin.tombs.push_back({"F" + std::to_string(i), "", std::nullopt, now, now});
  State ri1 = MergeSut(sin, inc_i, now);
  assert(ri1 == ref::MergeRef(sin, inc_i, now));
  assert(ri1.tombs.size() == 500 && MergeSut(ri1, inc_i, now) == ri1);
}

void TestTombstoneLifecycleAndOverflow(int64_t now) {
  // 501 incoming deletes must still delete local live X before 500-cap retention.
  State s;
  s.live.push_back({"X", "old", 0, now - 10, 0});
  std::vector<Item> inc_i = {{"X", "", std::nullopt, now - 5, now - 5}};
  for (int i = 0; i < 500; ++i) {
    inc_i.push_back({"n-" + std::to_string(i), "", std::nullopt, now + i, now + i});
  }
  State r1 = MergeSut(s, inc_i, now);
  assert(r1 == ref::MergeRef(s, inc_i, now));
  assert(r1.live.empty() && r1.tombs.size() == 500);
  assert(MergeSut(r1, inc_i, now) == r1);

  // Duplicate local tombstones: higher eff_ts expired + lower eff_ts unexpired -> unexpired kept.
  State sd;
  sd.tombs = {{"X", "", std::nullopt, now, now - 31 * kDayMs},
              {"X", "", std::nullopt, now - kDayMs, now - kDayMs}};
  std::vector<Item> stale_i = {{"X", "stale", 0, now - 2 * kDayMs, 0}};
  State rd1 = MergeSut(sd, stale_i, now);
  assert(rd1 == ref::MergeRef(sd, stale_i, now));
  assert(rd1.live.empty() && rd1.tombs.size() == 1 && rd1.tombs[0].del == now - kDayMs);

  // Expired incoming tomb keeps live; local expired tomb suppresses older local live and is GC'd.
  State se;
  se.live = {{"f-old", "Old", 0, now - 40 * kDayMs, 0}};
  State se_inc = MergeSut(se, {{"f-old", "", std::nullopt, now - 31 * kDayMs, now - 31 * kDayMs}}, now);
  assert(se_inc.live.size() == 1 && se_inc.tombs.empty());
  State se_loc = se;
  se_loc.tombs = {{"f-old", "", std::nullopt, now - 31 * kDayMs, now - 31 * kDayMs}};
  State se_loc_r = MergeSut(se_loc, {}, now);
  assert(se_loc_r.live.empty() && se_loc_r.tombs.empty());

  // Local expired tomb + old incoming live is 2-round idempotent.
  State exp_s;
  exp_s.tombs = {{"X", "", std::nullopt, now - 31 * kDayMs, now - 31 * kDayMs}};
  std::vector<Item> exp_inc = {{"X", "old", 0, now - 40 * kDayMs, 0}};
  State er1 = MergeSut(exp_s, exp_inc, now);
  assert(er1.live.size() == 1 && MergeSut(er1, exp_inc, now) == er1);
}

void TestOrderingIdempotencyAndFavoritesCap(int64_t now) {
  // Cross-device explicit order tie breaks deterministically by id.
  State d1, d2;
  d1.live = {{"B", "b", 5, now, 0}};
  d2.live = {{"A", "a", 5, now, 0}};
  State m1 = MergeSut(d1, {{"A", "a", 5, now, 0}}, now);
  State m2 = MergeSut(d2, {{"B", "b", 5, now, 0}}, now);
  assert(m1 == m2 && m1.live[0].id == "A" && m1.live[1].id == "B");

  // Unordered + ordered mixed local list with incoming explicit order is 2-round idempotent.
  State s0;
  s0.live = {{"A", "a", std::nullopt, now, 0}, {"B", "b", 0, now, 0}};
  State m0 = MergeSut(s0, {{"C", "c", 0, now, 0}}, now);
  assert(m0.live.size() == 3 && m0.live[0].id == "B" && m0.live[1].id == "C" && m0.live[2].id == "A");
  assert(MergeSut(m0, {{"C", "c", 0, now, 0}}, now) == m0);

  State s1;
  s1.live = {{"B", "b", 10, now, 0}, {"A", "a", 0, now, 0}};
  std::vector<Item> inc1 = {{"A", "a", 0, now, 0}, {"C", "c", 0, now, 0}};
  State r1 = MergeSut(s1, inc1, now);
  assert(MergeSut(r1, inc1, now) == r1);

  // Full 12 local favorites reject incoming C(-1) without reordering local items.
  State full;
  full.live.push_back({"f-first", "t0", std::nullopt, now, 0});
  for (int i = 1; i < 12; ++i) full.live.push_back({"f-" + std::to_string(i), "t", i - 1, now, 0});
  State rej = MergeSut(full, {{"C", "c", -1, now, 0}}, now, /*max_live=*/12);
  assert(rej == full && rej.live[0].id == "f-first");
}

void TestSameMsCrossDeviceConvergence(int64_t now) {
  // Device A deleted X at t (dev-a); Device B updated X live at t (dev-z).
  // Pion resolves `(t, dev-z, live) > (t, dev-a, tomb)` in inbox.json; both
  // devices merging that inbox.json MUST converge to X live@t.
  State dev_a, dev_b;
  dev_a.tombs = {{"X", "", std::nullopt, now, now}};
  dev_b.live = {{"X", "from-dev-z", 0, now, 0}};

  std::vector<Item> resolved_i = {{"X", "from-dev-z", 0, now, 0}};

  State ma = MergeSut(dev_a, resolved_i, now);
  State mb = MergeSut(dev_b, resolved_i, now);
  assert(ma == ref::MergeRef(dev_a, resolved_i, now));
  assert(mb == ref::MergeRef(dev_b, resolved_i, now));
  assert(ma == mb);
  assert(ma.live.size() == 1 && ma.live[0].id == "X" && ma.tombs.empty());
}

void TestPreferLocalOnTie(int64_t now) {
  assert(zan::CompareSyncLww(now, now, now, 0, false) == zan::SyncLwwWinner::kRemote);
  assert(zan::CompareSyncLww(now, now, now, 0, true) == zan::SyncLwwWinner::kLocal);
  assert(zan::CompareSyncLww(now, 0, now, now, true) == zan::SyncLwwWinner::kLocal);
  assert(zan::CompareSyncLww(now, now, now + 1, 0, true) == zan::SyncLwwWinner::kRemote);

  // Mixed explicit/implicit order under prefer_local: B(order=5), A(none), D(none)
  // receiving echo B(0), A(1), C(2) stays [B, A, C, D] and re-export replays idempotently.
  State loc;
  loc.live = {{"B", "b", 5, now, 0}, {"A", "a", std::nullopt, now, 0}, {"D", "d", std::nullopt, now, 0}};
  std::vector<Item> inc = {{"B", "b", 0, now, 0}, {"A", "a", 1, now, 0}, {"C", "c", 2, now, 0}};
  State merged = MergeSut(loc, inc, now, /*max_live=*/12, /*col_changed=*/true);
  assert(merged == ref::MergeRef(loc, inc, now, /*max_live=*/12, /*col_changed=*/true));
  assert(merged.live.size() == 4 && merged.live[0].id == "B" &&
         merged.live[1].id == "A" && merged.live[2].id == "C" && merged.live[3].id == "D");
  std::vector<Item> reexp = {{"B", "b", 0, now, 0}, {"A", "a", 1, now, 0},
                             {"C", "c", 2, now, 0}, {"D", "d", 3, now, 0}};
  State settled = MergeSut(merged, reexp, now, /*max_live=*/12, /*col_changed=*/false);
  assert(settled == ref::MergeRef(merged, reexp, now, /*max_live=*/12, /*col_changed=*/false));
  assert(settled.live.size() == 4 && settled.live[0].id == "B" &&
         settled.live[1].id == "A" && settled.live[2].id == "C" && settled.live[3].id == "D");
  assert(MergeSut(settled, reexp, now, /*max_live=*/12, /*col_changed=*/false) == settled);

  // Concurrent local rename/collapse pushes B.upd > remote echo B(0, now):
  // B(none, now+50), A(none, now) + incoming B(0, now), A(1, now), C(2, now)
  // preserves [B, A, C] with renamed B and re-export replays idempotently.
  State ren;
  ren.live = {{"B", "b-renamed", std::nullopt, now + 50, 0}, {"A", "a", std::nullopt, now, 0}};
  State ren_m = MergeSut(ren, inc, now + 50, /*max_live=*/12, /*col_changed=*/true);
  assert(ren_m == ref::MergeRef(ren, inc, now + 50, /*max_live=*/12, /*col_changed=*/true));
  assert(ren_m.live.size() == 3 && ren_m.live[0].id == "B" &&
         ren_m.live[0].title == "b-renamed" && ren_m.live[1].id == "A" && ren_m.live[2].id == "C");
  std::vector<Item> ren_re = {{"B", "b-renamed", 0, now + 50, 0},
                              {"A", "a", 1, now, 0},
                              {"C", "c", 2, now, 0}};
  State ren_s = MergeSut(ren_m, ren_re, now + 50, /*max_live=*/12, /*col_changed=*/false);
  assert(ren_s == ref::MergeRef(ren_m, ren_re, now + 50, /*max_live=*/12, /*col_changed=*/false));
  assert(ren_s.live.size() == 3 && ren_s.live[0].id == "B" &&
         ren_s.live[0].title == "b-renamed" && ren_s.live[1].id == "A" && ren_s.live[2].id == "C");
  assert(MergeSut(ren_s, ren_re, now + 50, /*max_live=*/12, /*col_changed=*/false) == ren_s);
}

void RunRegressionSuite() {
  const int64_t now = 1'800'000'000'000LL;

  assert(zan::NormalizeBoostHost(" \tExample.COM.\r\n ") == "example.com");
  assert(zan::NormalizeBoostHost("Example.COM:8443") == "example.com");
  assert(zan::NormalizeBoostHost("\x01" "Example.COM").empty());
  assert(zan::SyncSafeNextMonotonicMs(now, kMaxSafe) == kMaxSafe);
  assert(zan::SyncSafeNextMonotonicMs(kMaxSafe + 500, 100) == kMaxSafe);
  assert(zan::SyncSafeNextMonotonicMs(100, 100) == 101);
  assert(zan::SyncSafeNextMonotonicMs(0, 0) == 1);

  TestTombstoneRetentionBoundaries(now);
  TestTombstoneLifecycleAndOverflow(now);
  TestOrderingIdempotencyAndFavoritesCap(now);
  TestSameMsCrossDeviceConvergence(now);
  TestPreferLocalOnTie(now);
}

void RunStatefulPbt(int num_seeds, int steps_per_seed, std::optional<uint64_t> single_seed) {
  const std::vector<std::string> item_ids = {"f-0", "f-1", "f-2", "f-3", "f-4", "f-5"};

  int total_steps = 0;
  for (int si = 0; si < num_seeds; ++si) {
    const uint64_t seed = single_seed ? *single_seed : (0x20261228ULL + static_cast<uint64_t>(si));
    Rng rng(seed);
    const size_t cap = (seed % 3 == 0) ? 4 : 12;
    int64_t now_ms = 1'800'000'000'000LL;
    State sut_state, ref_state;

    for (int step = 0; step < steps_per_seed; ++step) {
      ++total_steps;
      if (rng.Coin(1, 5)) now_ms += static_cast<int64_t>(rng.Range(5)) * kDayMs + 1000;
      else now_ms += static_cast<int64_t>(rng.Range(5000)) + 1;

      if (rng.Range(5) == 0) {
        LocalEditOp op;
        op.is_delete = rng.Coin(1, 3);
        op.id = item_ids[rng.Range(item_ids.size())];
        op.title = "L-" + std::to_string(step);
        op.order = rng.Coin(2, 3)
                       ? std::optional<int64_t>(static_cast<int64_t>(rng.Range(8)) - 2)
                       : std::nullopt;
        op.now_ms = now_ms;
        op.cap = cap;
        ApplyLocalEditSut(sut_state, op);
        ref::ApplyLocalEditRef(ref_state, op);
        assert(sut_state == ref_state);
        continue;
      }

      std::vector<Item> inc_items;
      const size_t ni = rng.Range(5);
      for (size_t k = 0; k < ni; ++k) {
        const std::string& id = item_ids[rng.Range(item_ids.size())];
        int64_t skew = static_cast<int64_t>(rng.Range(70)) * kDayMs - 35 * kDayMs;
        int64_t ts = std::max<int64_t>(1, now_ms + skew);
        if (rng.Coin(1, 3)) {
          inc_items.push_back({id, "", std::nullopt, ts, ts});
        } else {
          std::optional<int64_t> ord =
              rng.Coin(2, 3) ? std::optional<int64_t>(static_cast<int64_t>(rng.Range(8)) - 2)
                             : std::nullopt;
          inc_items.push_back({id, "R-" + std::to_string(step) + "-" + std::to_string(k), ord, ts, 0});
        }
      }

      sut_state = MergeSut(sut_state, inc_items, now_ms, cap);
      ref_state = ref::MergeRef(ref_state, inc_items, now_ms, cap);
      if (!(sut_state == ref_state)) {
        std::cerr << "FAIL: SUT != RefModel at seed=" << seed << " step=" << step << "\n";
        std::exit(1);
      }
      CheckInvariants(sut_state, now_ms, "post-merge");
      State replay = MergeSut(sut_state, inc_items, now_ms, cap);
      if (!(replay == sut_state)) {
        std::cerr << "FAIL: replay not idempotent at seed=" << seed << " step=" << step << "\n";
        std::exit(1);
      }
    }
    if (single_seed) break;
  }
  std::cout << "ZAN_SYNC_MODEL_PBT_OK seeds=" << (single_seed ? 1 : num_seeds)
            << " steps=" << total_steps << "\n";
}

}  // namespace

int main() {
  RunRegressionSuite();
  std::optional<uint64_t> single_seed;
  if (const char* env = std::getenv("ZAN_SYNC_PBT_SEED"); env && *env) {
    single_seed = std::stoull(std::string(env));
  }
  RunStatefulPbt(/*num_seeds=*/200, /*steps_per_seed=*/150, single_seed);
  return 0;
}
