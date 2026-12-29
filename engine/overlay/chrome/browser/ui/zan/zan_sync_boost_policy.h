#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOST_POLICY_H_

// Pure standard C++20 single-key LWW merge policy for synced Boosts (PR 2b-2c).
// Every syncable Boost uses the canonical host-derived primary key
// `id = "h-" + Sha256Hex(NormalizeBoostHost(host))` (66 chars, zero plaintext
// domain leakage in tombstones). Zero Chromium/OS headers, zero raw pointer
// members, zero `std::min`/`std::max`, clean under `-Wunsafe-buffer-usage
// -Werror` + ASan/UBSan + `-O2 -DNDEBUG`.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

struct SyncBoostEntry {
  std::string id;
  std::string raw_id;
  std::string norm_host;
  std::string stable_tie_key;
  std::string extra_tie_key;
  int64_t updated_at_ms = 0;
  int64_t deleted_at_ms = 0;
  size_t source_index = 0;
  bool from_remote = false;

  bool is_tombstone() const { return deleted_at_ms > 0; }
};

struct SyncBoostMergeResult {
  std::vector<SyncBoostEntry> winners;
  std::vector<SyncBoostEntry> tombstones;
  bool resync_needed = false;
};

// Pure standard C++20 FIPS 180-4 SHA-256 returning 64-char lowercase hex.
// Uses only `std::array` and `std::string_view` (no raw C arrays or pointer
// arithmetic) for `-Wunsafe-buffer-usage -Werror` cleanliness.
inline std::string Sha256Hex(std::string_view input) {
  constexpr std::array<uint32_t, 64> kK = {
      0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
      0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
      0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
      0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
      0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
      0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
      0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
      0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
      0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
      0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
      0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
      0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
      0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
      0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
      0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
      0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
  std::array<uint32_t, 8> h = {
      0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
  auto rotr = [](uint32_t x, uint32_t n) -> uint32_t {
    return (x >> n) | (x << (32u - n));
  };
  auto compress = [&](const std::array<uint8_t, 64>& blk) {
    std::array<uint32_t, 64> w{};
    for (size_t i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(blk[i * 4]) << 24u) |
             (static_cast<uint32_t>(blk[i * 4 + 1]) << 16u) |
             (static_cast<uint32_t>(blk[i * 4 + 2]) << 8u) |
             static_cast<uint32_t>(blk[i * 4 + 3]);
    }
    for (size_t i = 16; i < 64; ++i) {
      const uint32_t s0 =
          rotr(w[i - 15], 7u) ^ rotr(w[i - 15], 18u) ^ (w[i - 15] >> 3u);
      const uint32_t s1 =
          rotr(w[i - 2], 17u) ^ rotr(w[i - 2], 19u) ^ (w[i - 2] >> 10u);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
    for (size_t i = 0; i < 64; ++i) {
      const uint32_t s1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
      const uint32_t ch = (e & f) ^ ((~e) & g);
      const uint32_t t1 = hh + s1 + ch + kK[i] + w[i];
      const uint32_t s0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
      const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = s0 + maj;
      hh = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = b;
      b = a;
      a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += hh;
  };

  size_t off = 0;
  while (off + 64 <= input.size()) {
    std::array<uint8_t, 64> blk{};
    for (size_t i = 0; i < 64; ++i) {
      blk[i] = static_cast<uint8_t>(input[off + i]);
    }
    compress(blk);
    off += 64;
  }
  std::array<uint8_t, 64> tail{};
  const size_t rem = input.size() - off;
  for (size_t i = 0; i < rem; ++i) {
    tail[i] = static_cast<uint8_t>(input[off + i]);
  }
  tail[rem] = 0x80u;
  if (rem >= 56) {
    compress(tail);
    tail.fill(0u);
  }
  const uint64_t bit_len = static_cast<uint64_t>(input.size()) * 8u;
  for (size_t i = 0; i < 8; ++i) {
    tail[56 + i] = static_cast<uint8_t>((bit_len >> ((7u - i) * 8u)) & 0xffu);
  }
  compress(tail);

  constexpr std::string_view kHex = "0123456789abcdef";
  std::string out;
  out.reserve(64);
  for (uint32_t word : h) {
    for (int shift = 28; shift >= 0; shift -= 4) {
      out.push_back(kHex[(word >> static_cast<uint32_t>(shift)) & 0xfu]);
    }
  }
  return out;
}

// Canonical host-derived sync ID: `"h-" + Sha256Hex(NormalizeBoostHost(host))`.
// Returns empty string when `raw_host` fails `NormalizeBoostHost`.
inline std::string BoostSyncIdForHost(std::string_view raw_host) {
  const std::string nh = NormalizeBoostHost(raw_host);
  if (nh.empty()) return std::string();
  return "h-" + Sha256Hex(nh);
}

// Returns true iff `s` is `"h-"` followed by 64 lowercase hex characters.
inline bool IsValidBoostSyncId(std::string_view s) {
  if (s.size() != 66 || s[0] != 'h' || s[1] != '-') return false;
  for (size_t i = 2; i < 66; ++i) {
    const char ch = s[i];
    const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    if (!ok) return false;
  }
  return true;
}

// Returns true iff `raw_id` is a confirmable legacy normalized hostname key
// (e.g. `"x.test"` or `"localhost"`) written by pre-hash store versions.
// Never guesses dotless UUIDs or opaque IDs like `"b-t"`.
inline bool IsConfirmableLegacyBoostHostId(std::string_view raw_id) {
  if (raw_id.empty() || IsValidBoostSyncId(raw_id)) return false;
  if (raw_id.find('.') == std::string_view::npos && raw_id != "localhost") {
    return false;
  }
  return NormalizeBoostHost(raw_id) == raw_id;
}

// Returns true iff `s` is a canonical 36-char lowercase UUID (`8-4-4-4-12`).
inline bool IsUuidLikeBoostId(std::string_view s) {
  if (s.size() != 36) return false;
  for (size_t i = 0; i < 36; ++i) {
    const char ch = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') return false;
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

// Returns true iff `raw_id` is a valid normalized single-label hostname
// (e.g. `"printer"`, excluding `"localhost"`, dotted hosts, `h-<64hex>`, and
// canonical UUIDs) that pre-hash store versions could have written as a Boost
// tombstone ID. Never canonicalized standalone; only promoted to `h-<sha256>`
// when a live Boost in the merge corroborates the exact same normalized host.
inline bool IsSingleLabelLegacyBoostHostCandidate(std::string_view raw_id) {
  if (raw_id.empty() || raw_id == "localhost" ||
      IsValidBoostSyncId(raw_id) || IsUuidLikeBoostId(raw_id)) {
    return false;
  }
  if (raw_id.find('.') != std::string_view::npos) return false;
  return NormalizeBoostHost(raw_id) == raw_id;
}

// Canonicalizes a Boost tombstone ID to `h-<sha256>`:
// - Already valid `h-<64 hex>` -> returned verbatim.
// - Confirmable legacy normalized hostname -> `"h-" + Sha256Hex(raw_id)`.
// - Otherwise (UUIDs, `"b-t"`, invalid) -> empty string.
inline std::string CanonicalizeBoostTombstoneId(std::string_view raw_id) {
  if (IsValidBoostSyncId(raw_id)) return std::string(raw_id);
  if (IsConfirmableLegacyBoostHostId(raw_id)) {
    return "h-" + Sha256Hex(raw_id);
  }
  return std::string();
}

// Builds a canonical length-prefixed, device-independent tie-break key from
// Boost fields that survive Pion round-trip verbatim.
inline std::string MakeSyncBoostStableTieKey(std::string_view name,
                                             bool enabled,
                                             std::string_view css,
                                             std::string_view js) {
  std::string out;
  out.reserve(name.size() + css.size() + js.size() + 32);
  out.push_back(enabled ? '1' : '0');
  out.push_back('\x1f');
  out.append(std::to_string(name.size()));
  out.push_back(':');
  out.append(name);
  out.push_back('\x1f');
  out.append(std::to_string(css.size()));
  out.push_back(':');
  out.append(css);
  out.push_back('\x1f');
  out.append(std::to_string(js.size()));
  out.push_back(':');
  out.append(js);
  return out;
}

namespace sync_boost_detail {

inline int64_t ClampSafeMs(int64_t ms) {
  if (ms <= 0) return 0;
  return ms > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : ms;
}

// Strict, order-independent total order for deduplicating duplicate derived IDs
// within a single batch (`local_live`, `local_tombs`, or `incoming`).
inline bool BatchDedupBeats(const SyncBoostEntry& cur,
                            const SyncBoostEntry& cand) {
  const int64_t ce = SyncLwwEffectiveTs(cur.updated_at_ms, cur.deleted_at_ms);
  const int64_t ne =
      SyncLwwEffectiveTs(cand.updated_at_ms, cand.deleted_at_ms);
  if (ne != ce) return ne > ce;
  if (cand.is_tombstone() != cur.is_tombstone()) return cand.is_tombstone();
  if (cand.deleted_at_ms != cur.deleted_at_ms) {
    return cand.deleted_at_ms > cur.deleted_at_ms;
  }
  if (cand.updated_at_ms != cur.updated_at_ms) {
    return cand.updated_at_ms > cur.updated_at_ms;
  }
  if (cand.norm_host != cur.norm_host) return cand.norm_host > cur.norm_host;
  if (cand.stable_tie_key != cur.stable_tie_key) {
    return cand.stable_tie_key > cur.stable_tie_key;
  }
  if (cand.extra_tie_key != cur.extra_tie_key) {
    return cand.extra_tie_key > cur.extra_tie_key;
  }
  if (cand.raw_id != cur.raw_id) return cand.raw_id > cur.raw_id;
  return cand.id > cur.id;
}

}  // namespace sync_boost_detail

// Single-phase same-ID LWW merge for `boosts`.
// Every live Boost is keyed by `id = BoostSyncIdForHost(norm_host)`, so same-
// host uniqueness and protocol ID uniqueness are identical by construction.
// - `local_tombs`: retains valid unexpired disk tombstones (migrating
//   confirmable legacy hostnames and verified same-batch single-label legacy
//   hostnames to `h-<sha256>`, while preserving opaque legacy IDs on disk).
// - `incoming`: live entries derive `id = BoostSyncIdForHost(norm_host)`;
//   tombstones require `CanonicalizeBoostTombstoneId(id)` or a verified
//   same-batch legacy hostname match.
// - `col_changed_since_export`: same-ID `prefer_local` snapshot protection on
//   exact timestamp ties (aligned with `archivedTabs`), setting `resync_needed`.
// - Output: `winners` sorted by `norm_host` asc; `tombstones` bounded to
//   30d / 500 via `ComputeRetainedTombstoneIndicesForMerge`.
inline SyncBoostMergeResult ResolveSyncBoostMerge(
    const std::vector<SyncBoostEntry>& local_live,
    const std::vector<SyncBoostEntry>& local_tombs,
    const std::vector<SyncBoostEntry>& incoming,
    int64_t now_ms,
    bool col_changed_since_export = false) {
  SyncBoostMergeResult result;
  std::map<std::string, SyncBoostEntry> live;
  std::map<std::string, SyncBoostEntry> tombs;
  std::vector<SyncBoostEntry> raw_tombs;
  raw_tombs.reserve(local_tombs.size());

  for (const SyncBoostEntry& t : local_tombs) {
    const int64_t del = sync_boost_detail::ClampSafeMs(t.deleted_at_ms);
    if (t.id.empty() || del <= 0) continue;
    SyncBoostEntry norm_t = t;
    const std::string cid = CanonicalizeBoostTombstoneId(t.id);
    if (!cid.empty()) {
      if (norm_t.raw_id.empty()) norm_t.raw_id = t.id;
      norm_t.id = cid;
    }
    const int64_t upd = sync_boost_detail::ClampSafeMs(t.updated_at_ms);
    norm_t.updated_at_ms = upd > 0 ? upd : del;
    norm_t.deleted_at_ms = del;
    norm_t.from_remote = false;
    raw_tombs.push_back(norm_t);
    if (IsSyncTombstoneExpired(del, now_ms)) continue;
    auto it = tombs.find(norm_t.id);
    if (it == tombs.end() ||
        sync_boost_detail::BatchDedupBeats(it->second, norm_t)) {
      tombs[norm_t.id] = std::move(norm_t);
    }
  }

  std::set<std::string> verified_legacy_hosts;
  auto collect_verified = [&](const std::vector<SyncBoostEntry>& entries) {
    for (const SyncBoostEntry& e : entries) {
      if (e.deleted_at_ms > 0 || e.norm_host.empty()) continue;
      const std::string nh = NormalizeBoostHost(e.norm_host);
      if (IsSingleLabelLegacyBoostHostCandidate(nh)) {
        verified_legacy_hosts.insert(nh);
      }
    }
  };
  collect_verified(local_live);
  collect_verified(incoming);
  if (!verified_legacy_hosts.empty()) {
    for (SyncBoostEntry& rt : raw_tombs) {
      if (verified_legacy_hosts.contains(rt.id)) {
        if (rt.raw_id.empty()) rt.raw_id = rt.id;
        rt.id = "h-" + Sha256Hex(rt.id);
      }
    }
    for (const std::string& old_id : verified_legacy_hosts) {
      auto it = tombs.find(old_id);
      if (it == tombs.end()) continue;
      SyncBoostEntry mig = std::move(it->second);
      tombs.erase(it);
      if (mig.raw_id.empty()) mig.raw_id = old_id;
      mig.id = "h-" + Sha256Hex(old_id);
      auto dst = tombs.find(mig.id);
      if (dst == tombs.end() ||
          sync_boost_detail::BatchDedupBeats(dst->second, mig)) {
        tombs[mig.id] = std::move(mig);
      }
    }
  }

  for (const SyncBoostEntry& b : local_live) {
    const std::string nh = NormalizeBoostHost(b.norm_host);
    if (nh.empty()) continue;
    const std::string hid = "h-" + Sha256Hex(nh);
    const int64_t upd = sync_boost_detail::ClampSafeMs(b.updated_at_ms);
    bool suppressed = false;
    for (const SyncBoostEntry& rt : raw_tombs) {
      if (rt.id == hid &&
          (rt.deleted_at_ms >= kSyncMaxSafeJsonInt ||
           CompareSyncLww(upd, 0, rt.updated_at_ms, rt.deleted_at_ms) ==
               SyncLwwWinner::kRemote)) {
        suppressed = true;
        break;
      }
    }
    if (suppressed) continue;
    tombs.erase(hid);
    SyncBoostEntry norm_b = b;
    norm_b.id = hid;
    norm_b.norm_host = nh;
    norm_b.updated_at_ms = upd;
    norm_b.deleted_at_ms = 0;
    norm_b.from_remote = false;
    auto it = live.find(hid);
    if (it == live.end() ||
        sync_boost_detail::BatchDedupBeats(it->second, norm_b)) {
      live[hid] = std::move(norm_b);
    }
  }

  std::vector<std::string> inc_order;
  std::map<std::string, SyncBoostEntry> inc_dedup;
  for (const SyncBoostEntry& inc : incoming) {
    const int64_t rd = sync_boost_detail::ClampSafeMs(inc.deleted_at_ms);
    const int64_t ru = sync_boost_detail::ClampSafeMs(inc.updated_at_ms);
    if (rd > 0) {
      std::string cid = CanonicalizeBoostTombstoneId(inc.id);
      if (cid.empty() && verified_legacy_hosts.contains(inc.id)) {
        cid = "h-" + Sha256Hex(inc.id);
      }
      if (cid.empty() || IsSyncTombstoneExpired(rd, now_ms)) {
        continue;
      }
      SyncBoostEntry t;
      t.id = cid;
      t.raw_id = inc.raw_id.empty() ? inc.id : inc.raw_id;
      t.updated_at_ms = ru > 0 ? ru : rd;
      t.deleted_at_ms = rd;
      t.source_index = inc.source_index;
      t.from_remote = true;
      auto it = inc_dedup.find(t.id);
      if (it == inc_dedup.end()) {
        inc_order.push_back(t.id);
        inc_dedup.emplace(t.id, std::move(t));
      } else if (sync_boost_detail::BatchDedupBeats(it->second, t)) {
        it->second = std::move(t);
      }
    } else {
      const std::string nh = NormalizeBoostHost(inc.norm_host);
      if (nh.empty()) continue;
      const std::string hid = "h-" + Sha256Hex(nh);
      SyncBoostEntry l = inc;
      l.id = hid;
      l.norm_host = nh;
      l.updated_at_ms = ru;
      l.deleted_at_ms = 0;
      l.from_remote = true;
      auto it = inc_dedup.find(hid);
      if (it == inc_dedup.end()) {
        inc_order.push_back(hid);
        inc_dedup.emplace(hid, std::move(l));
      } else if (sync_boost_detail::BatchDedupBeats(it->second, l)) {
        it->second = std::move(l);
      }
    }
  }

  for (const std::string& id : inc_order) {
    const SyncBoostEntry& r = inc_dedup[id];
    const auto lit = live.find(id);
    const auto tit = tombs.find(id);
    const bool has_local = lit != live.end() || tit != tombs.end();
    int64_t lu = lit != live.end() ? lit->second.updated_at_ms : 0;
    int64_t ld = 0;
    if (tit != tombs.end() &&
        CompareSyncLww(lu, ld, tit->second.updated_at_ms,
                       tit->second.deleted_at_ms) == SyncLwwWinner::kRemote) {
      lu = tit->second.updated_at_ms;
      ld = tit->second.deleted_at_ms;
    }
    if (ld >= kSyncMaxSafeJsonInt && !r.is_tombstone()) continue;
    const bool sat_remote_tomb =
        r.is_tombstone() && r.deleted_at_ms >= kSyncMaxSafeJsonInt;
    const bool prefer_local =
        !sat_remote_tomb && has_local && col_changed_since_export;
    if (CompareSyncLww(lu, ld, r.updated_at_ms, r.deleted_at_ms,
                       prefer_local) != SyncLwwWinner::kRemote) {
      if (prefer_local &&
          SyncLwwEffectiveTs(lu, ld) ==
              SyncLwwEffectiveTs(r.updated_at_ms, r.deleted_at_ms)) {
        result.resync_needed = true;
      }
      continue;
    }
    if (r.is_tombstone()) {
      live.erase(id);
      SyncBoostEntry td;
      td.id = id;
      td.updated_at_ms = r.updated_at_ms > 0 ? r.updated_at_ms : r.deleted_at_ms;
      td.deleted_at_ms = r.deleted_at_ms;
      td.from_remote = true;
      tombs[id] = std::move(td);
    } else {
      tombs.erase(id);
      live[id] = r;
    }
  }

  result.winners.reserve(live.size());
  for (auto& [id, entry] : live) {
    result.winners.push_back(std::move(entry));
  }
  std::sort(result.winners.begin(), result.winners.end(),
            [](const SyncBoostEntry& a, const SyncBoostEntry& b) {
              if (a.norm_host != b.norm_host) return a.norm_host < b.norm_host;
              return a.id < b.id;
            });

  std::vector<SyncBoostEntry> tvec;
  std::vector<int64_t> effs;
  std::vector<int64_t> dels;
  std::vector<std::string> tids;
  tvec.reserve(tombs.size());
  effs.reserve(tombs.size());
  dels.reserve(tombs.size());
  tids.reserve(tombs.size());
  for (auto& [id, td] : tombs) {
    effs.push_back(SyncLwwEffectiveTs(td.updated_at_ms, td.deleted_at_ms));
    dels.push_back(td.deleted_at_ms);
    tids.push_back(id);
    tvec.push_back(std::move(td));
  }
  for (size_t idx :
       ComputeRetainedTombstoneIndicesForMerge(effs, tids, dels, now_ms)) {
    result.tombstones.push_back(std::move(tvec[idx]));
  }
  return result;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOST_POLICY_H_
