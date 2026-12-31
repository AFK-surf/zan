#include "chrome/browser/ui/zan/zan_sync_data.h"

#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_boost_policy.h"
#include "content/public/browser/web_contents.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr double kMaxExactJsonInt = 9007199254740991.0;  // 2^53 - 1

const char* CurrentSyncPlatformName() {
#if BUILDFLAG(IS_MAC)
  return "macos";
#elif BUILDFLAG(IS_WIN)
  return "windows";
#else
  return "linux";
#endif
}

std::string SafeUtf8(const std::string& s) {
  return base::IsStringUTF8(s) ? s : std::string();
}

// Converts finite exact-integer doubles within `[-2^53+1, 2^53-1]` to
// `int64_t` without UB; non-finite, out-of-range, or fractional values return
// `nullopt`.
std::optional<int64_t> SafeExactInt64(double v) {
  if (!std::isfinite(v) || v < -kMaxExactJsonInt || v > kMaxExactJsonInt ||
      std::trunc(v) != v) {
    return std::nullopt;
  }
  return static_cast<int64_t>(v);
}

int64_t SafePositiveInt64(int64_t v) {
  constexpr int64_t kMaxExact = 9007199254740991LL;
  if (v <= 0) return 0;
  return v > kMaxExact ? kMaxExact : v;
}

void EnsureIntMsField(base::DictValue& d,
                      std::string_view key,
                      int64_t fallback_ms) {
  const int64_t safe_fb = SafePositiveInt64(fallback_ms);
  if (const auto v = d.FindDouble(key)) {
    if (const auto n = SafeExactInt64(*v); n && *n > 0) {
      d.Set(key, static_cast<double>(*n));
      return;
    }
  }
  d.Set(key, static_cast<double>(safe_fb));
}

void SanitizeOptionalTimestamp(base::DictValue& d, std::string_view key) {
  if (!d.Find(key)) return;
  if (const auto v = d.FindDouble(key)) {
    if (const auto n = SafeExactInt64(*v); n && *n > 0) {
      d.Set(key, static_cast<double>(*n));
      return;
    }
  }
  d.Remove(key);
}

// Rebuilds canonical `snake_key` from Zan's live local `camel_key` so local
// moves/renames/unsets never get reverted by stale cloned `snake_key` values.
void SyncCanonicalStringFromLocal(const base::DictValue& src,
                                  std::string_view camel_key,
                                  std::string_view snake_key,
                                  base::DictValue& dst,
                                  bool emit_null_when_absent) {
  if (const std::string* v = src.FindString(camel_key); v && !v->empty()) {
    dst.Set(snake_key, SafeUtf8(*v));
    return;
  }
  if (emit_null_when_absent) {
    dst.Set(snake_key, base::Value());
  } else {
    dst.Remove(snake_key);
  }
}

// Filters both `faviconUrl` and `favicon_url` through `ShouldSyncUrl`,
// preferring local `faviconUrl` and stripping unsafe/internal URLs.
void SanitizeExportFavicon(const base::DictValue& src, base::DictValue& dst) {
  std::string fav;
  if (const std::string* v = src.FindString("faviconUrl"); v && !v->empty()) {
    fav = SafeUtf8(*v);
  } else if (const std::string* v2 = src.FindString("favicon_url");
             v2 && !v2->empty()) {
    fav = SafeUtf8(*v2);
  }
  dst.Remove("faviconUrl");
  dst.Remove("favicon_url");
  if (!fav.empty() && ShouldSyncUrl(fav)) {
    dst.Set("favicon_url", std::move(fav));
  }
}

base::DictValue MakeMinimalTombstone(const std::string& id,
                                     int64_t updated_at_ms,
                                     int64_t deleted_at_ms) {
  base::DictValue tomb;
  tomb.Set("id", SafeUtf8(id));
  tomb.Set("updated_at_ms",
           static_cast<double>(updated_at_ms > 0 ? updated_at_ms : deleted_at_ms));
  tomb.Set("deleted_at_ms", static_cast<double>(deleted_at_ms));
  return tomb;
}

std::string SyncItemKey(std::string_view collection, const base::DictValue& d) {
  if (collection == "boosts") {
    std::string raw_host;
    if (const std::string* host = d.FindString("host");
        host && !host->empty()) {
      raw_host = *host;
    } else if (const std::string* dom = d.FindString("domain");
               dom && !dom->empty()) {
      raw_host = *dom;
    }
    if (!raw_host.empty()) {
      if (const std::string hid = BoostSyncIdForHost(raw_host); !hid.empty()) {
        return hid;
      }
    }
  }
  if (const std::string* id = d.FindString("id"); id && !id->empty()) {
    if (collection == "boosts") {
      if (const std::string cid = CanonicalizeBoostTombstoneId(*id);
          !cid.empty()) {
        return cid;
      }
    }
    return *id;
  }
  return std::string();
}

void NormalizeExportOrders(base::ListValue& list) {
  std::vector<base::DictValue*> live_items;
  std::vector<std::optional<int64_t>> explicit_orders;
  for (base::Value& v : list) {
    base::DictValue* d = v.GetIfDict();
    if (!d || d->FindDouble("deleted_at_ms").value_or(0.0) > 0.0) continue;
    live_items.push_back(d);
    const auto raw = d->FindDouble("order");
    explicit_orders.push_back(raw ? SafeExactInt64(*raw) : std::nullopt);
  }
  const std::vector<int64_t> eff =
      ComputeSyncEffectiveOrderIndices(explicit_orders);
  for (size_t i = 0; i < live_items.size(); ++i) {
    live_items[i]->Set("order", static_cast<double>(eff[i]));
  }
}

bool HasTrimmedNonEmptyString(const base::DictValue& d, std::string_view key) {
  const std::string* s = d.FindString(key);
  if (!s) return false;
  return !base::TrimWhitespaceASCII(*s, base::TRIM_ALL).empty();
}

// Single-winner LWW dedup per `sync/pion/core/src/schema.pion:842-853`:
// higher `max(updated_at_ms, deleted_at_ms)` wins; on a tie, tombstone beats
// live. Preserves first-seen key order and emits exactly one record per ID.
struct ExportWinner {
  int64_t eff_ts = 0;
  bool is_tombstone = false;
  base::DictValue dict;
  std::optional<SyncBoostEntry> boost_entry;
};

SyncBoostEntry MakeExportBoostTombstoneEntry(const std::string& id,
                                             const base::DictValue& src,
                                             int64_t upd_ms,
                                             int64_t del_ms) {
  SyncBoostEntry b;
  b.id = id;
  const std::string* raw = src.FindString("id");
  b.raw_id = (raw && !raw->empty()) ? *raw : id;
  b.updated_at_ms = upd_ms > 0 ? upd_ms : del_ms;
  b.deleted_at_ms = del_ms;
  return b;
}

SyncBoostEntry MakeExportBoostLiveEntry(const std::string& id,
                                        const std::string& norm_host,
                                        const base::DictValue& src,
                                        int64_t upd_ms) {
  auto text_of = [&](std::string_view k) -> std::string_view {
    const std::string* s = src.FindString(k);
    return s ? std::string_view(*s) : std::string_view();
  };
  const std::string* css = src.FindString("customCss");
  if (!css) css = src.FindString("css");
  base::DictValue rem = src.Clone();
  for (const char* k :
       {"id", "updated_at_ms", "deleted_at_ms", "host", "domain",
        "customCss", "css", "name", "enabled", "js"}) {
    rem.Remove(k);
  }
  SyncBoostEntry b;
  b.id = id;
  const std::string* raw = src.FindString("id");
  b.raw_id = (raw && !raw->empty()) ? *raw : id;
  b.norm_host = norm_host;
  b.stable_tie_key = MakeSyncBoostStableTieKey(
      text_of("name"), src.FindBool("enabled").value_or(true),
      css ? std::string_view(*css) : std::string_view(), text_of("js"));
  if (!rem.empty()) {
    b.extra_tie_key = base::WriteJson(rem).value_or(std::string());
  }
  b.updated_at_ms = upd_ms;
  b.deleted_at_ms = 0;
  return b;
}

void UpsertExportWinner(
    std::vector<std::string>& order,
    std::map<std::string, ExportWinner>& winners,
    const std::string& id,
    int64_t eff_ts,
    bool is_tombstone,
    base::DictValue dict,
    std::optional<SyncBoostEntry> boost_entry = std::nullopt) {
  auto it = winners.find(id);
  if (it == winners.end()) {
    order.push_back(id);
    winners.emplace(id, ExportWinner{eff_ts, is_tombstone, std::move(dict),
                                     std::move(boost_entry)});
    return;
  }
  bool replace = false;
  if (boost_entry.has_value() && it->second.boost_entry.has_value()) {
    if (sync_boost_detail::BatchDedupBeats(*it->second.boost_entry,
                                           *boost_entry)) {
      replace = true;
    } else if (!sync_boost_detail::BatchDedupBeats(*boost_entry,
                                                   *it->second.boost_entry)) {
      replace = base::WriteJson(dict).value_or(std::string()) >
                base::WriteJson(it->second.dict).value_or(std::string());
    }
  } else {
    replace = eff_ts > it->second.eff_ts ||
              (eff_ts == it->second.eff_ts && is_tombstone &&
               !it->second.is_tombstone);
  }
  if (replace) {
    it->second = ExportWinner{eff_ts, is_tombstone, std::move(dict),
                              std::move(boost_entry)};
  }
}

base::ListValue FinalizeExportWinners(
    const std::vector<std::string>& order,
    std::map<std::string, ExportWinner>& winners,
    bool normalize_orders) {
  base::ListValue out;
  for (const std::string& id : order) {
    auto it = winners.find(id);
    if (it != winners.end()) {
      out.Append(std::move(it->second.dict));
    }
  }
  if (normalize_orders) NormalizeExportOrders(out);
  return out;
}

std::set<std::string> CollectVerifiedLegacyBoostHosts(
    const base::ListValue& items,
    bool incoming_order) {
  std::set<std::string> verified;
  for (const base::Value& item : items) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) continue;
    if (const base::Value* dv = d->Find("deleted_at_ms");
        dv && !dv->is_none()) {
      continue;
    }
    const std::string* first =
        d->FindString(incoming_order ? "domain" : "host");
    const std::string* second =
        d->FindString(incoming_order ? "host" : "domain");
    std::string raw_host;
    if (first && !first->empty()) raw_host = *first;
    else if (second && !second->empty()) raw_host = *second;
    if (!raw_host.empty()) {
      const std::string nh = NormalizeBoostHost(raw_host);
      if (IsSingleLabelLegacyBoostHostCandidate(nh)) {
        verified.insert(nh);
      }
    }
  }
  return verified;
}

void MergePersistedTombstones(
    const base::ListValue* tombs,
    std::string_view collection,
    const std::string* filter_profile_id,
    std::vector<std::string>& winner_order,
    std::map<std::string, ExportWinner>& winners,
    const std::set<std::string>* verified_legacy_hosts = nullptr) {
  if (!tombs) return;
  for (const base::Value& tv : *tombs) {
    const base::DictValue* td = tv.GetIfDict();
    if (!td) continue;
    std::string id = SyncItemKey(collection, *td);
    if (id.empty()) continue;
    if (collection == "boosts" && !IsValidBoostSyncId(id) &&
        verified_legacy_hosts && verified_legacy_hosts->contains(id)) {
      id = "h-" + Sha256Hex(id);
    }
    if (filter_profile_id) {
      const std::string* owner = td->FindString("profileId");
      const std::string owner_id =
          (owner && !owner->empty()) ? *owner : std::string("Default");
      if (owner_id != *filter_profile_id) continue;
    }
    if (const auto del = td->FindDouble("deleted_at_ms")) {
      if (const auto del_ms = SafeExactInt64(*del); del_ms && *del_ms > 0) {
        if (collection == "boosts" && !IsValidBoostSyncId(id)) continue;
        int64_t upd_ms = 0;
        if (const auto upd = td->FindDouble("updated_at_ms")) {
          if (const auto n = SafeExactInt64(*upd); n && *n > 0) upd_ms = *n;
        }
        const int64_t eff = upd_ms > *del_ms ? upd_ms : *del_ms;
        std::optional<SyncBoostEntry> boost_entry;
        if (collection == "boosts") {
          boost_entry = MakeExportBoostTombstoneEntry(id, *td, upd_ms, *del_ms);
        }
        UpsertExportWinner(winner_order, winners, id, eff,
                           /*is_tombstone=*/true,
                           MakeMinimalTombstone(id, upd_ms, *del_ms),
                           std::move(boost_entry));
      }
    }
  }
}

base::ListValue ExportSpacesForProfile(const base::ListValue& all_spaces,
                                       const base::DictValue& global_tombstones,
                                       const std::string& profile_id) {
  std::vector<std::string> winner_order;
  std::map<std::string, ExportWinner> winners;
  for (const base::Value& item : all_spaces) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp) continue;
    const std::string* id = sp->FindString("id");
    if (!id || id->empty()) continue;
    const std::string* owner = sp->FindString("profileId");
    const std::string owner_id =
        (owner && !owner->empty()) ? *owner : std::string("Default");
    if (owner_id != profile_id) continue;

    if (const auto del = sp->FindDouble("deleted_at_ms")) {
      if (const auto del_ms = SafeExactInt64(*del); del_ms && *del_ms > 0) {
        int64_t upd_ms = 0;
        if (const auto upd = sp->FindDouble("updated_at_ms")) {
          if (const auto n = SafeExactInt64(*upd); n && *n > 0) upd_ms = *n;
        }
        const int64_t eff = upd_ms > *del_ms ? upd_ms : *del_ms;
        UpsertExportWinner(winner_order, winners, *id, eff,
                           /*is_tombstone=*/true,
                           MakeMinimalTombstone(*id, upd_ms, *del_ms));
        continue;
      }
    }

    base::DictValue e = sp->Clone();
    EnsureIntMsField(e, "updated_at_ms", 0);
    SanitizeOptionalTimestamp(e, "deleted_at_ms");
    const int64_t upd_ms =
        SafeExactInt64(e.FindDouble("updated_at_ms").value_or(0.0)).value_or(0);
    UpsertExportWinner(winner_order, winners, *id, upd_ms,
                       /*is_tombstone=*/false, std::move(e));
  }
  MergePersistedTombstones(global_tombstones.FindList("spaces"), "spaces",
                           &profile_id, winner_order, winners);
  return FinalizeExportWinners(winner_order, winners,
                               /*normalize_orders=*/true);
}

base::ListValue ExportLwwCollection(const base::ListValue& items,
                                    const base::DictValue& profile_tombstones,
                                    std::string_view collection) {
  std::vector<std::string> winner_order;
  std::map<std::string, ExportWinner> winners;
  const std::set<std::string> verified_legacy_hosts =
      collection == "boosts"
          ? CollectVerifiedLegacyBoostHosts(items, /*incoming_order=*/false)
          : std::set<std::string>();
  for (const base::Value& item : items) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) continue;
    std::string id = SyncItemKey(collection, *d);
    if (id.empty()) continue;

    if (const auto del = d->FindDouble("deleted_at_ms")) {
      if (const auto del_ms = SafeExactInt64(*del); del_ms && *del_ms > 0) {
        if (collection == "boosts" && !IsValidBoostSyncId(id) &&
            verified_legacy_hosts.contains(id)) {
          id = "h-" + Sha256Hex(id);
        }
        if (collection == "boosts" && !IsValidBoostSyncId(id)) continue;
        int64_t upd_ms = 0;
        if (const auto upd = d->FindDouble("updated_at_ms")) {
          if (const auto n = SafeExactInt64(*upd); n && *n > 0) upd_ms = *n;
        }
        const int64_t eff = upd_ms > *del_ms ? upd_ms : *del_ms;
        std::optional<SyncBoostEntry> boost_entry;
        if (collection == "boosts") {
          boost_entry = MakeExportBoostTombstoneEntry(id, *d, upd_ms, *del_ms);
        }
        UpsertExportWinner(winner_order, winners, id, eff,
                           /*is_tombstone=*/true,
                           MakeMinimalTombstone(id, upd_ms, *del_ms),
                           std::move(boost_entry));
        continue;
      }
    }

    if (collection == "favorites" || collection == "pinnedTabs" ||
        collection == "archivedTabs") {
      const std::string* url = d->FindString("url");
      if (!url || !ShouldSyncUrl(*url)) continue;
    }
    std::optional<std::string> pinned_wire_space_id;
    if (collection == "pinnedTabs") {
      if (const base::Value* sp_val = d->Find("spaceId")) {
        if (!sp_val->is_string()) continue;
        pinned_wire_space_id = EncodeSyncPinnedTabSpaceId(sp_val->GetString());
      } else {
        const std::string* sp_snake = d->FindString("space_id");
        if (!sp_snake || sp_snake->empty()) continue;
        pinned_wire_space_id = EncodeSyncPinnedTabSpaceId(*sp_snake);
      }
      if (!pinned_wire_space_id) continue;
    }

    base::DictValue e = d->Clone();
    std::string boost_norm_host;
    if (collection == "folders") {
      if (const base::Value* name_val = d->Find("name")) {
        if (name_val->is_string() && !name_val->GetString().empty()) {
          e.Set("title", SafeUtf8(name_val->GetString()));
        } else {
          e.Remove("title");
        }
      } else if (const base::Value* title_val = e.Find("title")) {
        if (!title_val->is_string()) e.Remove("title");
      }
      SyncCanonicalStringFromLocal(*d, "spaceId", "space_id", e,
                                   /*emit_null_when_absent=*/true);
      SyncCanonicalStringFromLocal(*d, "parentId", "parent_id", e,
                                   /*emit_null_when_absent=*/true);
    } else if (collection == "favorites") {
      SyncCanonicalStringFromLocal(*d, "spaceId", "space_id", e,
                                   /*emit_null_when_absent=*/true);
      SanitizeExportFavicon(*d, e);
    } else if (collection == "pinnedTabs") {
      e.Set("space_id", SafeUtf8(*pinned_wire_space_id));
      SyncCanonicalStringFromLocal(*d, "folderId", "folder_id", e,
                                   /*emit_null_when_absent=*/true);
      SanitizeExportFavicon(*d, e);
    } else if (collection == "archivedTabs") {
      SyncCanonicalStringFromLocal(*d, "spaceId", "space_id", e,
                                   /*emit_null_when_absent=*/true);
      SanitizeExportFavicon(*d, e);
      e.Remove("archived_at_ms");
      if (const base::Value* at_val = d->Find("archivedAt")) {
        if (at_val->is_double() || at_val->is_int()) {
          if (const auto n = SafeExactInt64(at_val->GetDouble()); n && *n > 0) {
            e.Set("archived_at_ms", static_cast<double>(*n));
          }
        }
      } else if (const auto ts2 = d->FindDouble("archived_at_ms")) {
        if (const auto n = SafeExactInt64(*ts2); n && *n > 0) {
          e.Set("archived_at_ms", static_cast<double>(*n));
        }
      }
    } else if (collection == "boosts") {
      std::string norm_host;
      if (const std::string* host = d->FindString("host");
          host && !host->empty()) {
        norm_host = NormalizeBoostHost(*host);
      } else if (const std::string* dom = d->FindString("domain");
                 dom && !dom->empty()) {
        norm_host = NormalizeBoostHost(*dom);
      }
      if (norm_host.empty()) continue;
      boost_norm_host = norm_host;
      e.Set("id", BoostSyncIdForHost(norm_host));
      e.Set("host", norm_host);
      e.Set("domain", norm_host);
      // Mirror local desktop `customCss` -> protocol known key `css` (including
      // explicit empty string) so newer `css` edits always beat carried-forward
      // unknown `customCss` on peer devices. When both are absent in a full
      // desktop snapshot (e.g. Zap-only Boost recreated after delete), emit
      // explicit empty strings for both so older peer `customCss` cannot
      // resurrect via Pion unknown-field carry-forward.
      if (const std::string* custom_css = d->FindString("customCss")) {
        e.Set("css", *custom_css);
      } else if (const std::string* css = d->FindString("css")) {
        e.Set("customCss", *css);
      } else {
        e.Set("css", "");
        e.Set("customCss", "");
      }
    }
    EnsureIntMsField(e, "updated_at_ms", 0);
    SanitizeOptionalTimestamp(e, "deleted_at_ms");
    const int64_t upd_ms =
        SafeExactInt64(e.FindDouble("updated_at_ms").value_or(0.0)).value_or(0);
    std::optional<SyncBoostEntry> boost_entry;
    if (collection == "boosts") {
      boost_entry = MakeExportBoostLiveEntry(id, boost_norm_host, e, upd_ms);
    }
    UpsertExportWinner(winner_order, winners, id, upd_ms,
                       /*is_tombstone=*/false, std::move(e),
                       std::move(boost_entry));
  }
  MergePersistedTombstones(
      profile_tombstones.FindList(collection), collection, nullptr,
      winner_order, winners,
      collection == "boosts" ? &verified_legacy_hosts : nullptr);
  const bool ordered_col = collection == "folders" ||
                           collection == "favorites" ||
                           collection == "pinnedTabs";
  return FinalizeExportWinners(winner_order, winners, ordered_col);
}

}  // namespace

SyncStoreSnapshotInput::SyncStoreSnapshotInput() = default;
SyncStoreSnapshotInput::SyncStoreSnapshotInput(SyncStoreSnapshotInput&&) =
    default;
SyncStoreSnapshotInput& SyncStoreSnapshotInput::operator=(
    SyncStoreSnapshotInput&&) = default;
SyncStoreSnapshotInput::~SyncStoreSnapshotInput() = default;

std::vector<SyncOpenTabInput> CollectOpenTabsForProfile(Profile* profile) {
  std::vector<SyncOpenTabInput> out;
  if (!profile || profile->ShutdownStarted() ||
      !ShouldSyncBrowserContext(profile->IsOffTheRecord(),
                                profile->IsGuestSession(),
                                profile->IsSystemProfile())) {
    return out;
  }
  Profile* original = profile->GetOriginalProfile();
  if (!original || original->ShutdownStarted()) return out;
  auto* collection = GlobalBrowserCollection::GetInstance();
  if (!collection) return out;
  collection->ForEach(
      [&](BrowserWindowInterface* window) {
        if (!window || window->IsDeleteScheduled() ||
            window->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
            window->GetProfile() != original) {
          return true;
        }
        TabStripModel* model = window->GetTabStripModel();
        if (!model) return true;
        for (int i = 0; i < model->count(); ++i) {
          content::WebContents* wc = model->GetWebContentsAt(i);
          if (!wc) continue;
          GURL url = wc->GetLastCommittedURL();
          if (!url.is_valid()) url = wc->GetVisibleURL();
          if (!url.is_valid()) continue;
          std::string url_str = url.spec();
          if (!ShouldSyncUrl(url_str)) continue;
          SyncOpenTabInput tab;
          tab.title = base::UTF16ToUTF8(wc->GetTitle());
          tab.url = std::move(url_str);
          tab.pinned = model->IsTabPinned(i);
          out.push_back(std::move(tab));
        }
        return true;
      },
      BrowserCollection::Order::kActivation);
  return out;
}

std::string BuildSyncOutboxJson(const SyncStoreSnapshotInput& input) {
  base::DictValue root;
  const char* platform = CurrentSyncPlatformName();
  const int64_t now_ms = SafePositiveInt64(input.now_ms);
  const std::string norm_email = NormalizeSyncAccountEmail(input.account_email);
  if (!norm_email.empty()) root.Set("account_email", norm_email);

  base::DictValue meta;
  meta.Set("schema_version", 1);
  meta.Set("device_id", SafeUtf8(input.device_id));
  meta.Set("device_name", input.device_name.empty()
                              ? "Zan Desktop"
                              : SafeUtf8(input.device_name));
  meta.Set("platform", platform);
  meta.Set("app_version", SafeUtf8(input.app_version));
  meta.Set("updated_at_ms", static_cast<double>(now_ms));
  root.Set("meta", std::move(meta));

  if (input.prefs.tabs) {
    base::DictValue tabs_doc;
    tabs_doc.Set("platform", platform);
    tabs_doc.Set("updated_at_ms", static_cast<double>(now_ms));
    base::ListValue tabs_list;
    for (const SyncOpenTabInput& t : input.open_tabs) {
      const std::string safe_url = SafeUtf8(t.url);
      if (safe_url.empty() || !ShouldSyncUrl(safe_url)) continue;
      base::DictValue td;
      td.Set("title", SafeUtf8(t.title));
      td.Set("url", safe_url);
      td.Set("updated_at_ms", static_cast<double>(now_ms));
      if (!t.space_id.empty()) td.Set("space_id", SafeUtf8(t.space_id));
      const std::string safe_fav = SafeUtf8(t.favicon_url);
      if (!safe_fav.empty() && ShouldSyncUrl(safe_fav)) {
        td.Set("favicon_url", safe_fav);
      }
      td.Set("pinned", t.pinned);
      if (const int64_t active_ms = SafePositiveInt64(t.last_active_ms);
          active_ms > 0) {
        td.Set("last_active_ms", static_cast<double>(active_ms));
      }
      tabs_list.Append(std::move(td));
    }
    tabs_doc.Set("tabs", std::move(tabs_list));
    root.Set("tabs", std::move(tabs_doc));
  }

  if (input.prefs.spaces) {
    base::DictValue spaces_doc;
    spaces_doc.Set("updated_at_ms", static_cast<double>(now_ms));
    spaces_doc.Set("spaces",
                   ExportSpacesForProfile(input.spaces, input.global_tombstones,
                                          input.profile_id));
    spaces_doc.Set("favorites",
                   ExportLwwCollection(input.favorites,
                                       input.profile_tombstones, "favorites"));
    spaces_doc.Set("folders",
                   ExportLwwCollection(input.folders, input.profile_tombstones,
                                       "folders"));
    spaces_doc.Set("pinnedTabs",
                   ExportLwwCollection(input.pinned_tabs,
                                       input.profile_tombstones, "pinnedTabs"));
    spaces_doc.Set(
        "archivedTabs",
        ExportLwwCollection(input.archived_tabs, input.profile_tombstones,
                            "archivedTabs"));
    spaces_doc.Set("boosts",
                   ExportLwwCollection(input.boosts, input.profile_tombstones,
                                       "boosts"));
    root.Set("spaces", std::move(spaces_doc));
  }

  if (input.prefs.history) {
    if (input.history_visits) root.Set("history_visits", input.history_visits->Clone());
    if (input.history_deletes) root.Set("history_deletes", input.history_deletes->Clone());
  }
  if (input.prefs.bookmarks && input.bookmarks) root.Set("bookmarks", input.bookmarks->Clone());
  if (input.prefs.extensions && input.extensions) root.Set("extensions", input.extensions->Clone());

  std::optional<std::string> out = base::WriteJsonWithOptions(
      root, base::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION);
  return out.value_or(std::string());
}

SyncInboxData::SyncInboxData() = default;
SyncInboxData::SyncInboxData(SyncInboxData&&) = default;
SyncInboxData& SyncInboxData::operator=(SyncInboxData&&) = default;
SyncInboxData::~SyncInboxData() = default;

namespace {

bool IsExactInt64Min(const base::Value* v, int64_t min_val) {
  if (!v || (!v->is_int() && !v->is_double())) return false;
  const auto n = SafeExactInt64(v->GetDouble());
  return n && *n >= min_val;
}

bool IsReqUtf8(const base::DictValue& d, std::string_view k) {
  const std::string* s = d.FindString(k);
  return s && base::IsStringUTF8(*s);
}

bool IsOptUtf8(const base::DictValue& d, std::string_view k, bool allow_null) {
  const base::Value* v = d.Find(k);
  return !v || (allow_null && v->is_none()) ||
         (v->is_string() && base::IsStringUTF8(v->GetString()));
}

bool IsOptInt64(const base::DictValue& d, std::string_view k, bool allow_null,
                int64_t min_val) {
  const base::Value* v = d.Find(k);
  return !v || (allow_null && v->is_none()) || IsExactInt64Min(v, min_val);
}

bool ParseSyncedScopesList(const base::ListValue& list, SyncScopeMask* out) {
  SyncScopeMask mask;
  for (const base::Value& item : list) {
    if (!item.is_string() || !base::IsStringUTF8(item.GetString())) return false;
    const std::string& s = item.GetString();
    if (s == "tabs") mask.tabs = true;
    else if (s == "history") mask.history = true;
    else if (s == "spaces") mask.spaces = true;
    else if (s == "bookmarks") mask.bookmarks = true;
    else if (s == "extensions") mask.extensions = true;
  }
  *out = mask;
  return true;
}

bool ValidateInboxOtherDevices(const base::ListValue& list) {
  for (const base::Value& item : list) {
    const base::DictValue* d = item.GetIfDict();
    const base::ListValue* tabs = d ? d->FindList("tabs") : nullptr;
    if (!d || !IsReqUtf8(*d, "device_id") || !IsReqUtf8(*d, "device_name") ||
        !IsReqUtf8(*d, "platform") || !IsExactInt64Min(d->Find("updated_at_ms"), 0) ||
        !tabs) {
      return false;
    }
    for (const base::Value& tab_val : *tabs) {
      const base::DictValue* t = tab_val.GetIfDict();
      if (!t || !IsReqUtf8(*t, "url") || !IsReqUtf8(*t, "title") ||
          !IsExactInt64Min(t->Find("updated_at_ms"), 0)) {
        return false;
      }
    }
  }
  return true;
}

bool ValidateInboxSpacesShape(const base::DictValue& doc) {
  if (!IsExactInt64Min(doc.Find("updated_at_ms"), 0)) return false;
  for (const char* k : {"spaces", "favorites", "folders", "pinnedTabs",
                        "archivedTabs", "boosts"}) {
    const base::ListValue* list = doc.FindList(k);
    if (!list) return false;
    for (const base::Value& item : *list) {
      const base::DictValue* d = item.GetIfDict();
      if (!d || !HasTrimmedNonEmptyString(*d, "id") || !IsReqUtf8(*d, "id")) {
        return false;
      }
    }
  }
  return true;
}

bool ValidateInboxHistoryVisits(const base::ListValue& list) {
  for (const base::Value& item : list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d || !IsReqUtf8(*d, "url") || !IsReqUtf8(*d, "title") ||
        !IsReqUtf8(*d, "visit_id") || !IsExactInt64Min(d->Find("visited_at_ms"), 0)) {
      return false;
    }
  }
  return true;
}

bool ValidateInboxHistoryDeletes(const base::ListValue& list) {
  for (const base::Value& item : list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d || !IsReqUtf8(*d, "url") ||
        !IsExactInt64Min(d->Find("deleted_at_ms"), 0)) {
      return false;
    }
  }
  return true;
}

bool ValidateInboxBookmarksDoc(const base::DictValue& doc) {
  const base::ListValue* list = doc.FindList("bookmarks");
  if (!IsExactInt64Min(doc.Find("updated_at_ms"), 0) || !list) return false;
  for (const base::Value& item : *list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d || !HasTrimmedNonEmptyString(*d, "id") || !IsReqUtf8(*d, "id") ||
        !IsOptInt64(*d, "updated_at_ms", false, 0) ||
        !IsOptInt64(*d, "deleted_at_ms", true, 1) ||
        !IsOptInt64(*d, "order", true, -9007199254740991LL) ||
        !IsOptUtf8(*d, "title", false) || !IsOptUtf8(*d, "url", true) ||
        !IsOptUtf8(*d, "parent_id", true)) {
      return false;
    }
  }
  return true;
}

bool ValidateInboxExtensionsDoc(const base::DictValue& doc) {
  const base::ListValue* list = doc.FindList("extensions");
  if (!IsExactInt64Min(doc.Find("updated_at_ms"), 0) || !list) return false;
  for (const base::Value& item : *list) {
    const base::DictValue* d = item.GetIfDict();
    const base::Value* ev = d ? d->Find("enabled") : nullptr;
    if (!d || !HasTrimmedNonEmptyString(*d, "id") || !IsReqUtf8(*d, "id") ||
        !IsOptInt64(*d, "updated_at_ms", false, 0) ||
        !IsOptInt64(*d, "deleted_at_ms", true, 1) || (ev && !ev->is_bool())) {
      return false;
    }
  }
  return true;
}

bool ParseInboxProfileIndexDoc(const base::DictValue& doc,
                               RemoteProfileIndexSnapshot* out) {
  if (!out) return false;
  const std::optional<int> sv = doc.FindInt("schema_version");
  if (!sv || *sv != 1) return false;
  if (!IsExactInt64Min(doc.Find("updated_at_ms"), 0)) return false;
  const std::string* raw_primary = doc.FindString("primary_profile_id");
  if (!raw_primary || raw_primary->empty() || !base::IsStringUTF8(*raw_primary)) {
    return false;
  }
  const std::string primary_id =
      profile_shell_detail::ValidateStrictRemoteProfileId(*raw_primary);
  if (primary_id.empty()) return false;
  const base::ListValue* profiles_list = doc.FindList("profiles");
  const base::ListValue* owners_list = doc.FindList("space_owners");
  if (!profiles_list || !owners_list) return false;

  RemoteProfileIndexSnapshot parsed;
  parsed.valid = true;
  parsed.primary_profile_id = primary_id;

  auto read_ts_or_zero = [](const base::DictValue& d,
                            std::string_view key) -> int64_t {
    if (const base::Value* v = d.Find(key); v && (v->is_int() || v->is_double())) {
      if (const auto n = SafeExactInt64(v->GetDouble()); n && *n >= 0) return *n;
    }
    return 0;
  };

  std::unordered_map<std::string, std::string> seen_profile_ci;
  for (const base::Value& item : *profiles_list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d || !HasTrimmedNonEmptyString(*d, "id") || !IsReqUtf8(*d, "id") ||
        !IsOptInt64(*d, "updated_at_ms", false, 0) ||
        !IsOptInt64(*d, "deleted_at_ms", true, 1)) {
      return false;
    }
    const std::string pid =
        profile_shell_detail::ValidateStrictRemoteProfileId(*d->FindString("id"));
    if (pid.empty()) return false;
    const std::string lk = profile_shell_detail::AsciiLower(pid);
    if (auto it = seen_profile_ci.find(lk);
        it != seen_profile_ci.end() && it->second != pid) {
      return false;
    }
    seen_profile_ci.emplace(lk, pid);
    const int64_t del_ms = read_ts_or_zero(*d, "deleted_at_ms");
    std::string name;
    if (del_ms == 0) {
      if (!IsReqUtf8(*d, "name")) return false;
      name = *d->FindString("name");
    } else if (!IsOptUtf8(*d, "name", true)) {
      return false;
    }
    parsed.profiles.push_back(RemoteProfileCatalogEntry{
        .sync_profile_id = pid,
        .display_name = std::move(name),
        .updated_at_ms = read_ts_or_zero(*d, "updated_at_ms"),
        .deleted_at_ms = del_ms,
    });
  }

  std::unordered_map<std::string, std::string> seen_space_ci;
  for (const base::Value& item : *owners_list) {
    const base::DictValue* d = item.GetIfDict();
    if (!d || !HasTrimmedNonEmptyString(*d, "id") || !IsReqUtf8(*d, "id") ||
        !IsOptInt64(*d, "updated_at_ms", false, 0) ||
        !IsOptInt64(*d, "deleted_at_ms", true, 1)) {
      return false;
    }
    const std::string sid =
        profile_shell_detail::ValidateIndexSpaceId(*d->FindString("id"));
    if (sid.empty()) return false;
    const std::string lk = profile_shell_detail::AsciiLower(sid);
    if (auto it = seen_space_ci.find(lk);
        it != seen_space_ci.end() && it->second != sid) {
      return false;
    }
    seen_space_ci.emplace(lk, sid);
    const int64_t del_ms = read_ts_or_zero(*d, "deleted_at_ms");
    std::string owner_pid;
    if (del_ms == 0) {
      if (!HasTrimmedNonEmptyString(*d, "profile_id") ||
          !IsReqUtf8(*d, "profile_id")) {
        return false;
      }
      owner_pid = profile_shell_detail::ValidateStrictRemoteProfileId(
          *d->FindString("profile_id"));
      if (owner_pid.empty()) return false;
    } else if (!IsOptUtf8(*d, "profile_id", true)) {
      return false;
    }
    parsed.space_owners.push_back(RemoteSpaceOwnerEntry{
        .space_id = sid,
        .owner_profile_id = std::move(owner_pid),
        .updated_at_ms = read_ts_or_zero(*d, "updated_at_ms"),
        .deleted_at_ms = del_ms,
    });
  }

  *out = std::move(parsed);
  return true;
}

}  // namespace

SyncInboxData ParseSyncInboxData(const base::DictValue& root, bool strict) {
  SyncInboxData out;
  auto fail = [&](const char* err) {
    out.ok = false;
    out.error = err;
    return std::move(out);
  };
  if (strict && !IsExactInt64Min(root.Find("updated_at_ms"), 0)) {
    return fail("inbox_invalid_updated_at_ms");
  }
  if (const base::Value* ss = root.Find("synced_scopes")) {
    const base::ListValue* list = ss->GetIfList();
    if (!list || !ParseSyncedScopesList(*list, &out.synced_scopes)) {
      return fail("inbox_invalid_synced_scopes");
    }
  } else if (strict) {
    return fail("inbox_missing_synced_scopes");
  }
  if (strict) {
    const base::ListValue* od = root.FindList("other_devices");
    if (!od || !ValidateInboxOtherDevices(*od)) {
      return fail("inbox_invalid_other_devices");
    }
  }
  auto check_dict = [&](const char* key, bool (*fn)(const base::DictValue&),
                        bool& has, base::DictValue& dst) -> bool {
    const base::Value* v = root.Find(key);
    if (!v) return !strict;
    const base::DictValue* d = v->GetIfDict();
    if (!d || !fn(*d)) return false;
    has = true;
    dst = d->Clone();
    return true;
  };
  auto check_list = [&](const char* key, bool (*fn)(const base::ListValue&),
                        bool& has, base::ListValue& dst) -> bool {
    const base::Value* v = root.Find(key);
    if (!v) return !strict;
    const base::ListValue* l = v->GetIfList();
    if (!l || !fn(*l)) return false;
    has = true;
    dst = l->Clone();
    return true;
  };
  if (!check_dict("spaces", &ValidateInboxSpacesShape, out.has_spaces, out.spaces))
    return fail("inbox_invalid_spaces");
  if (!check_list("history_visits", &ValidateInboxHistoryVisits, out.has_history_visits, out.history_visits))
    return fail("inbox_invalid_history_visits");
  if (!check_list("history_deletes", &ValidateInboxHistoryDeletes, out.has_history_deletes, out.history_deletes))
    return fail("inbox_invalid_history_deletes");
  if (!check_dict("bookmarks", &ValidateInboxBookmarksDoc, out.has_bookmarks, out.bookmarks))
    return fail("inbox_invalid_bookmarks");
  if (!check_dict("extensions", &ValidateInboxExtensionsDoc, out.has_extensions, out.extensions))
    return fail("inbox_invalid_extensions");
  if (const base::Value* pi_val = root.Find("profile_index");
      pi_val && !pi_val->is_none()) {
    const base::DictValue* pi_dict = pi_val->GetIfDict();
    if (!pi_dict || !ParseInboxProfileIndexDoc(*pi_dict, &out.profile_index)) {
      return fail("inbox_invalid_profile_index");
    }
  }
  return out;
}

SyncInboxData ReadSyncInboxStrictBlocking(const base::FilePath& user_data_dir,
                                          std::string_view profile_id) {
  SyncInboxData res;
  res.ok = false;
  auto fail = [&](const char* e) {
    res.error = e;
    return std::move(res);
  };
  const std::string slug = MapProfileDirToSyncSlug(profile_id);
  if (user_data_dir.empty() || slug.empty()) return fail("invalid_profile");
  const base::FilePath inbox_path = user_data_dir.AppendASCII("sync")
                                        .AppendASCII("profiles")
                                        .AppendASCII(slug)
                                        .AppendASCII("inbox.json");
  base::File file(inbox_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) return fail("inbox_unreadable");
  const int64_t length = file.GetLength();
  if (!IsValidStrictSyncInboxByteLength(length))
    return fail(length == 0 ? "inbox_empty" : "inbox_read_failed");
  std::string raw(static_cast<size_t>(length), '\0');
  if (!file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(raw)))
    return fail("inbox_read_failed");
  if (!IsSafeSyncJsonPayload(raw)) return fail("inbox_unsafe_payload");
  std::optional<base::DictValue> root =
      base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!root) return fail("inbox_invalid_json");
  SyncInboxData parsed = ParseSyncInboxData(*root, /*strict=*/true);
  if (parsed.ok) {
    parsed.other_devices =
        std::move(ParseOtherDevicesFromInboxJson(raw).other_devices);
  }
  return parsed;
}

namespace {

void ApplyCanonicalString(const base::DictValue& src,
                          std::string_view snake_key,
                          std::string_view camel_key,
                          base::DictValue& dst) {
  const base::Value* v = src.Find(snake_key);
  if (!v) return;
  if (v->is_none()) {
    dst.Remove(camel_key);
    dst.Remove(snake_key);
  } else if (v->is_string()) {
    dst.Set(camel_key, SafeUtf8(v->GetString()));
  }
}

void ApplyCanonicalFavicon(const base::DictValue& src, base::DictValue& dst) {
  const base::Value* snake = src.Find("favicon_url");
  if (snake) {
    if (snake->is_none()) {
      dst.Remove("faviconUrl");
      dst.Remove("favicon_url");
      return;
    }
    if (snake->is_string()) {
      const std::string fav = SafeUtf8(snake->GetString());
      dst.Remove("faviconUrl");
      dst.Remove("favicon_url");
      if (!fav.empty() && ShouldSyncUrl(fav)) {
        dst.Set("faviconUrl", fav);
        dst.Set("favicon_url", fav);
      }
      return;
    }
  }
  if (const std::string* camel = dst.FindString("faviconUrl")) {
    const std::string fav = SafeUtf8(*camel);
    if (fav.empty() || !ShouldSyncUrl(fav)) {
      dst.Remove("faviconUrl");
    }
  }
}

bool ValidateKnownFields(const base::DictValue& d,
                         std::string_view collection) {
  auto opt_str = [&](std::string_view k) {
    const base::Value* v = d.Find(k);
    return !v || v->is_string();
  };
  auto opt_null_str = [&](std::string_view k) {
    const base::Value* v = d.Find(k);
    return !v || v->is_none() || v->is_string();
  };
  auto opt_bool = [&](std::string_view k) {
    const base::Value* v = d.Find(k);
    return !v || v->is_bool();
  };
  if (const base::Value* ov = d.Find("order"); ov && !ov->is_none()) {
    if ((!ov->is_double() && !ov->is_int()) ||
        !SafeExactInt64(ov->GetDouble()).has_value()) {
      return false;
    }
  }
  if (collection == "spaces") {
    const base::Value* th = d.Find("theme");
    const bool ok_theme = !th || th->is_none() || th->is_string() ||
                          th->GetIfDict() != nullptr;
    return opt_str("name") && opt_null_str("icon") && opt_null_str("color") &&
           ok_theme;
  }
  if (collection == "favorites") {
    return opt_str("title") && opt_str("url") && opt_null_str("space_id") &&
           opt_null_str("favicon_url");
  }
  if (collection == "folders") {
    return opt_str("title") && opt_null_str("space_id") &&
           opt_null_str("parent_id") && opt_bool("collapsed");
  }
  if (collection == "pinnedTabs") {
    return opt_str("title") && opt_null_str("url") &&
           opt_null_str("space_id") && opt_null_str("folder_id") &&
           opt_null_str("favicon_url");
  }
  if (collection == "archivedTabs") {
    if (const base::Value* ts = d.Find("archived_at_ms");
        ts && !ts->is_none()) {
      if (!ts->is_double() && !ts->is_int()) return false;
      const auto n = SafeExactInt64(ts->GetDouble());
      if (!n || *n < 0) return false;
    }
    return opt_str("title") && opt_str("url") && opt_null_str("space_id");
  }
  if (collection == "boosts") {
    return opt_str("name") && opt_str("domain") && opt_str("css") &&
           opt_str("js") && opt_bool("enabled");
  }
  return true;
}

std::optional<base::ListValue> NormalizeIncomingListStrict(
    const base::ListValue& items,
    std::string_view collection,
    base::ListValue* out_legacy_boost_tombstones = nullptr) {
  const std::set<std::string> verified_legacy_hosts =
      collection == "boosts"
          ? CollectVerifiedLegacyBoostHosts(items, /*incoming_order=*/true)
          : std::set<std::string>();
  base::ListValue out;
  for (const base::Value& item : items) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) return std::nullopt;
    if (!HasTrimmedNonEmptyString(*d, "id")) return std::nullopt;
    const std::string* id = d->FindString("id");
    if (!base::IsStringUTF8(*id)) return std::nullopt;

    // `updated_at_ms` is `opt_i64` in `schema.pion`: explicit `null` MUST fail
    // closed; only an absent key defaults to 0.
    int64_t upd_ms = 0;
    if (const base::Value* uv = d->Find("updated_at_ms")) {
      if (!uv->is_double() && !uv->is_int()) return std::nullopt;
      const auto n = SafeExactInt64(uv->GetDouble());
      if (!n || *n < 0) return std::nullopt;
      upd_ms = *n;
    }

    // Validate all schema.pion known fields BEFORE tombstone & ShouldSyncUrl.
    if (!ValidateKnownFields(*d, collection)) return std::nullopt;

    // `deleted_at_ms` is `opt_null_i64` in `schema.pion`: absent or `null` is
    // live; any non-null value MUST be a positive exact integer.
    if (const base::Value* dv = d->Find("deleted_at_ms");
        dv && !dv->is_none()) {
      if (!dv->is_double() && !dv->is_int()) return std::nullopt;
      const auto del_ms = SafeExactInt64(dv->GetDouble());
      if (!del_ms || *del_ms <= 0) return std::nullopt;
      if (collection == "boosts") {
        std::string cid = CanonicalizeBoostTombstoneId(*id);
        if (cid.empty() && verified_legacy_hosts.contains(*id)) {
          cid = "h-" + Sha256Hex(*id);
        }
        if (cid.empty()) {
          if (out_legacy_boost_tombstones &&
              IsSingleLabelLegacyBoostHostCandidate(*id)) {
            out_legacy_boost_tombstones->Append(
                MakeMinimalTombstone(*id, upd_ms, *del_ms));
          }
          continue;
        }
        out.Append(MakeMinimalTombstone(cid, upd_ms, *del_ms));
        continue;
      }
      out.Append(MakeMinimalTombstone(*id, upd_ms, *del_ms));
      continue;
    }

    if (collection == "pinnedTabs") {
      if (!HasTrimmedNonEmptyString(*d, "url") ||
          !HasTrimmedNonEmptyString(*d, "space_id")) {
        return std::nullopt;
      }
    }
    if (collection == "favorites" || collection == "pinnedTabs" ||
        collection == "archivedTabs") {
      if (!HasTrimmedNonEmptyString(*d, "url")) return std::nullopt;
      const std::string* url = d->FindString("url");
      if (!ShouldSyncUrl(*url)) continue;
    }

    base::DictValue e = d->Clone();
    e.Remove("deleted_at_ms");
    e.Set("updated_at_ms", static_cast<double>(upd_ms));
    if (collection == "folders") {
      ApplyCanonicalString(*d, "title", "name", e);
      ApplyCanonicalString(*d, "space_id", "spaceId", e);
      ApplyCanonicalString(*d, "parent_id", "parentId", e);
    } else if (collection == "favorites") {
      ApplyCanonicalString(*d, "space_id", "spaceId", e);
      ApplyCanonicalFavicon(*d, e);
    } else if (collection == "pinnedTabs") {
      const std::string* wire_sp = d->FindString("space_id");
      const std::optional<std::string> local_sp =
          wire_sp ? DecodeSyncPinnedTabSpaceId(*wire_sp) : std::nullopt;
      if (!local_sp) return std::nullopt;
      e.Set("spaceId", SafeUtf8(*local_sp));
      e.Remove("space_id");
      ApplyCanonicalString(*d, "folder_id", "folderId", e);
      ApplyCanonicalFavicon(*d, e);
    } else if (collection == "archivedTabs") {
      ApplyCanonicalString(*d, "space_id", "spaceId", e);
      ApplyCanonicalFavicon(*d, e);
      if (const base::Value* ts = d->Find("archived_at_ms")) {
        if (ts->is_none()) {
          e.Remove("archivedAt");
          e.Remove("archived_at_ms");
        } else {
          const auto n = SafeExactInt64(ts->GetDouble());
          if (n && *n > 0) {
            e.Set("archivedAt", static_cast<double>(*n));
          } else {
            e.Remove("archivedAt");
            e.Remove("archived_at_ms");
          }
        }
      }
    } else if (collection == "boosts") {
      // `schema.pion` has no `id -> domain` fallback; require `domain` or
      // desktop `host` so UUID `id`s are never misparsed as hostnames.
      std::string raw_host;
      if (const std::string* dom = d->FindString("domain");
          dom && !dom->empty()) {
        raw_host = *dom;
      } else if (const std::string* host = d->FindString("host");
                 host && !host->empty()) {
        raw_host = *host;
      }
      if (raw_host.empty()) continue;
      const std::string norm_host = NormalizeBoostHost(raw_host);
      if (norm_host.empty()) continue;
      e.Set("id", BoostSyncIdForHost(norm_host));
      e.Set("host", norm_host);
      e.Set("domain", norm_host);
      // Protocol known key `css` is authoritative on import (including explicit
      // `""`), preventing older carried-forward unknown `customCss` from
      // overriding newer `css` edits.
      if (const std::string* css = d->FindString("css")) {
        e.Set("customCss", *css);
      } else if (const std::string* custom_css = d->FindString("customCss")) {
        e.Set("css", *custom_css);
      }
    }
    out.Append(std::move(e));
  }
  return out;
}

}  // namespace

std::optional<base::DictValue> PrepareSyncInboxSpacesPatch(
    const base::DictValue& inbox_spaces) {
  // Align with `schema.pion:758-764` (`parse_inbox_spaces`): require top-level
  // `updated_at_ms` (exact non-neg safe int) and all 6 required list keys.
  const base::Value* top_upd = inbox_spaces.Find("updated_at_ms");
  if (!top_upd || (!top_upd->is_double() && !top_upd->is_int())) {
    return std::nullopt;
  }
  const auto top_upd_ms = SafeExactInt64(top_upd->GetDouble());
  if (!top_upd_ms || *top_upd_ms < 0) return std::nullopt;

  base::DictValue patch;
  for (const char* key : {"spaces", "favorites", "folders", "pinnedTabs",
                          "archivedTabs", "boosts"}) {
    const base::Value* val = inbox_spaces.Find(key);
    if (!val) return std::nullopt;
    const base::ListValue* list = val->GetIfList();
    if (!list) return std::nullopt;
    if (list->empty()) continue;
    base::ListValue legacy_boost_tombstones;
    std::optional<base::ListValue> normalized = NormalizeIncomingListStrict(
        *list, key,
        std::string_view(key) == "boosts" ? &legacy_boost_tombstones : nullptr);
    if (!normalized) return std::nullopt;
    if (!normalized->empty()) patch.Set(key, std::move(*normalized));
    if (!legacy_boost_tombstones.empty()) {
      patch.Set("__boost_legacy_tombstones",
                std::move(legacy_boost_tombstones));
    }
  }
  return patch;
}

}  // namespace zan
