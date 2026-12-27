#include "chrome/browser/ui/zan/zan_sync_data.h"

#include <cmath>
#include <optional>
#include <string_view>
#include <utility>

#include "base/json/json_writer.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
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

base::ListValue ExportSpacesForProfile(const base::ListValue& all_spaces,
                                       const std::string& profile_id) {
  base::ListValue out;
  int order = 0;
  for (const base::Value& item : all_spaces) {
    const base::DictValue* sp = item.GetIfDict();
    if (!sp) continue;
    const std::string* id = sp->FindString("id");
    if (!id || id->empty()) continue;
    // Match ZanSharedStore ownership semantics: absent/empty `profileId`
    // belongs exclusively to `"Default"`, never to other profiles.
    const std::string* owner = sp->FindString("profileId");
    const std::string owner_id =
        (owner && !owner->empty()) ? *owner : std::string("Default");
    if (owner_id != profile_id) continue;
    base::DictValue e = sp->Clone();
    if (!e.FindInt("order")) e.Set("order", order);
    // Keep stable `0` when `updated_at_ms` is absent (real per-item edit
    // timestamps belong to `ZanSharedStore`/PR 2b; never stamp `now_ms`).
    EnsureIntMsField(e, "updated_at_ms", 0);
    SanitizeOptionalTimestamp(e, "deleted_at_ms");
    out.Append(std::move(e));
    ++order;
  }
  return out;
}

base::ListValue ExportLwwCollection(const base::ListValue& items,
                                    std::string_view collection) {
  base::ListValue out;
  int order = 0;
  for (const base::Value& item : items) {
    const base::DictValue* d = item.GetIfDict();
    if (!d) continue;
    const std::string* id = d->FindString("id");
    if (!id || id->empty()) continue;

    if (collection == "favorites" || collection == "pinnedTabs" ||
        collection == "archivedTabs") {
      const std::string* url = d->FindString("url");
      if (!url || !ShouldSyncUrl(*url)) continue;
    }
    if (collection == "pinnedTabs") {
      // Distinguish explicit local `spaceId` (must be non-empty string; never
      // fall back to stale `space_id`) from legacy items lacking `spaceId`.
      if (const base::Value* sp_val = d->Find("spaceId")) {
        if (!sp_val->is_string() || sp_val->GetString().empty()) continue;
      } else {
        const std::string* sp_snake = d->FindString("space_id");
        if (!sp_snake || sp_snake->empty()) continue;
      }
    }

    base::DictValue e = d->Clone();
    if (collection == "folders") {
      // `folders.title` is `opt_str` in schema.pion (never write JSON `null`).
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
      if (!e.FindInt("order")) e.Set("order", order);
    } else if (collection == "favorites") {
      SyncCanonicalStringFromLocal(*d, "spaceId", "space_id", e,
                                   /*emit_null_when_absent=*/true);
      SanitizeExportFavicon(*d, e);
      if (!e.FindInt("order")) e.Set("order", order);
    } else if (collection == "pinnedTabs") {
      if (const std::string* sp = d->FindString("spaceId");
          sp && !sp->empty()) {
        e.Set("space_id", SafeUtf8(*sp));
      }
      SyncCanonicalStringFromLocal(*d, "folderId", "folder_id", e,
                                   /*emit_null_when_absent=*/true);
      SanitizeExportFavicon(*d, e);
      if (!e.FindInt("order")) e.Set("order", order);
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
    }
    // Keep stable `0` when `updated_at_ms` is absent (never stamp `now_ms`).
    EnsureIntMsField(e, "updated_at_ms", 0);
    SanitizeOptionalTimestamp(e, "deleted_at_ms");
    out.Append(std::move(e));
    ++order;
  }
  return out;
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
                   ExportSpacesForProfile(input.spaces, input.profile_id));
    spaces_doc.Set("favorites",
                   ExportLwwCollection(input.favorites, "favorites"));
    spaces_doc.Set("folders", ExportLwwCollection(input.folders, "folders"));
    spaces_doc.Set("pinnedTabs",
                   ExportLwwCollection(input.pinned_tabs, "pinnedTabs"));
    spaces_doc.Set("archivedTabs",
                   ExportLwwCollection(input.archived_tabs, "archivedTabs"));
    spaces_doc.Set("boosts", ExportLwwCollection(input.boosts, "boosts"));
    root.Set("spaces", std::move(spaces_doc));
  }

  std::optional<std::string> out = base::WriteJsonWithOptions(
      root, base::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION);
  return out.value_or(std::string());
}

}  // namespace zan
