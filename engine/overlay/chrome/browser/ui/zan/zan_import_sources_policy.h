#ifndef CHROME_BROWSER_UI_ZAN_ZAN_IMPORT_SOURCES_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_IMPORT_SOURCES_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Browser source catalog (Chromium & Firefox families), profile discovery parsing, and source-aware category filtering.
// Pure C++20 with no Chromium headers so offline ASan/UBSan tests run across macOS, Linux, and Windows.
namespace zan::arc {

enum class BrowserFamily {
  kChromium,
  kFirefox,
  kSafari,
};

enum class WinBase {
  kLocalAppData,
  kRoamingAppData,
  kStoreOrLocalAppData,
  kStoreOnly,
};

enum class IndexedDbVersionSource {
  kNone,
  // `<User Data>/Last Version` writes Chromium's major version as its first segment.
  kLastVersion,
  // `<profile>/Preferences` `extensions.last_opera_version` writes Chromium's major version (Opera).
  kPreferencesLastOperaVersion,
};

struct BrowserSource {
  std::string_view id;
  std::string_view name;
  BrowserFamily family;
  // Relative to ~/Library/Application Support on macOS.
  std::string_view mac_rel_dir;
  // Subdirectory holding Local State and profile dirs on macOS ("" when directly under mac_rel_dir).
  std::string_view mac_user_data_subdir;
  WinBase win_base;
  // Relative to win_base on Windows (also used under Packages/<prefix>*/WinStoreCacheDir() for Store apps).
  std::string_view win_rel_dir;
  // MSIX package family prefix under %LOCALAPPDATA%\Packages\ when win_base is Store-based; with kRoamingAppData,
  // the Store package is probed in addition to the plain directory and its profiles are listed alongside.
  std::string_view win_store_prefix;
  // Subdirectory holding Local State and profile dirs on Windows ("" when directly under win_rel_dir).
  std::string_view win_user_data_subdir;
  std::string_view mac_keychain_service;
  std::string_view mac_keychain_account;
  bool has_arc_proprietary;
  // True when single-profile installs may place Bookmarks/History/Login Data directly in user_data root (Opera).
  bool allow_root_profile;
  // Verified source of Chromium's major version for the conservative IndexedDB format compatibility gate.
  // Unverified or non-Chromium sources are kNone -> version_unknown (skipped).
  IndexedDbVersionSource idb_version_source;
};

// Primary-source citations for every entry:
// - Arc: existing zan_arc_import.cc:99-117; Firefox ChromeMigrationUtils.sys.mjs:356-368,384 &
//   ChromeProfileMigrator.sys.mjs:1461-1463. Indirect evidence (2026-12-18): Arc 1.177.0 (92859) ships the exact
//   same `ArcCore.framework` (`company.thebrowser.browser.framework`, `159.0.8154.59`) as Dia 1.62.0 (93607),
//   where `User Data/Last Version` was directly verified to write `159.0.8154.59` via M160 DowngradeManager;
//   Arc itself ignores `--user-data-dir` and isolated `$HOME`, so direct clean-profile verification was not obtained.
//   If `Last Version` is missing or malformed, CheckIndexedDbSourceVersion still falls back to version_unknown ->
//   kLastVersion.
// - Chrome / Chrome Beta / Chrome Canary / Chromium: Chromium M160 docs/user_data_dir.md and
//   components/os_crypt/common/keychain_password_mac.mm:34-40 (GOOGLE_CHROME_BRANDING vs Chromium).
//   `Last Version` writes `version_info::GetVersionNumber()` = Chromium `MAJOR.MINOR.BUILD.PATCH`
//   (M160 chrome/browser/downgrade/downgrade_manager.cc:233-237; re-verified 2026-12-18 on Chrome 159.0.8154.108)
//   -> kLastVersion.
// - Edge: Firefox ChromeMigrationUtils.sys.mjs:376,391 & ChromeProfileMigrator.sys.mjs:1317-1318;
//   Edge's major version tracks Chromium's milestone and writes it to `Last Version` via DowngradeManager
//   (re-verified 2026-12-18 on Edge 159.0.4402.55) -> kLastVersion.
// - Brave: paths from Firefox ChromeMigrationUtils.sys.mjs:369-371,385-387; Keychain ("Brave Safe Storage" / "Brave")
//   from brave/brave-core chromium_src/components/os_crypt/common/keychain_password_mac.mm:55-56,87.
//   `Last Version` keeps `PRODUCT_VERSION = "@MAJOR@.@MINOR@.@BUILD@.@PATCH@"` where `@MAJOR@` is
//   `chrome_version_major` (re-verified 2026-12-18 on Brave 1.101.63 / 159.1.101.63) -> kLastVersion.
// - Vivaldi: Firefox ChromeMigrationUtils.sys.mjs:381,399 & ChromeProfileMigrator.sys.mjs:1437-1438;
//   verified 2026-12-18 on Vivaldi 8.3.4191.57 (embedded Chromium 156.0.8078.151): `<User Data>/Last Version`
//   writes `156.0.8078.151` (same as `Default/Preferences` `extensions.last_chrome_version`) -> kLastVersion.
// - Opera: paths from Firefox ChromeMigrationUtils.sys.mjs:379,398; Keychain from ChromeProfileMigrator.sys.mjs:
//   1380-1381 & brave/brave-core keychain_password_mac.mm:52,83; both subdir profiles and root-level profile data
//   supported per Firefox OperaProfileMigrator.getSourceProfiles() (ChromeProfileMigrator.sys.mjs:1383-1392).
//   Verified 2026-12-18 on Opera 142.0.6098.45 (embedded Chromium 159.0.8154.59): `Last Version` is absent and
//   `profile.created_by_version` is Opera's own version (`142.0.6098.45`), while `<profile>/Preferences`
//   `extensions.last_opera_version` writes Chromium's version (`159.0.8154.59`) -> kPreferencesLastOperaVersion.
// - Dia: Zen Browser src/browser/components/migration/ChromeMigrationUtils-sys-mjs.patch:8-18 (Windows MSIX Store
//   package TheBrowserCompany.Dia_* only), line 26 (macOS ~/Library/Application Support/Dia/User Data), and
//   src/zen/migration/ZenProfileMigrators.sys.mjs:176-178 ("Dia Safe Storage" / "Dia").
//   Verified 2026-12-18 on Dia 1.62.0 (93607, embedded ArcCore.framework 159.0.8154.59): `User Data/Last Version`
//   writes `159.0.8154.59` -> kLastVersion.
// - Firefox: mozilla-central toolkit/xre/nsXREDirProvider.cpp:1592-1622 (MOZ_APP_VENDOR=Mozilla,
//   MOZ_APP_BASENAME=Firefox -> macOS ~/Library/Application Support/Firefox, Windows %APPDATA%\Mozilla\Firefox) and
//   Chromium M160 chrome/common/importer/firefox_importer_utils_mac.mm:16 & firefox_importer_utils_win.cc:75-80.
//   Firefox Developer Edition & Nightly share the same data directory and profiles.ini.
//   Microsoft Store package family `Mozilla.Firefox_n80bbvh6b1yt2` (mozilla-central toolkit/mozapps/defaultagent/
//   tests/gtest/DefaultAgentTest.cpp:122; identity = vendor `Mozilla` + store identity-name `Firefox` per
//   taskcluster/kinds/repackage-msix/kind.yml:60-89 & python/mozbuild/mozbuild/repackaging/msix.py:523). Packaged
//   Firefox still asks for FOLDERID_RoamingAppData (nsXREDirProvider.cpp:1172) and MSIX redirects new files there to
//   Packages\<family>\LocalCache\Roaming (learn.microsoft.com/windows/msix/desktop/desktop-to-uwp-behind-the-scenes,
//   "AppData operations"; Bugzilla 1878276 comment 0 shows the same layout for Store Thunderbird).
// - Zen: zen-browser/desktop surfer.json:4 ("appId": "zen" -> MOZ_APP_PROFILE=zen) + nsXREDirProvider.cpp:1602-1614
//   (macOS ~/Library/Application Support/zen, Windows %APPDATA%\zen).
// - LibreWolf: librewolf-community/browser/common source_files/browser/branding/librewolf/configure.sh:10
//   (MOZ_APP_PROFILE=librewolf) + nsXREDirProvider.cpp:1602-1614 (macOS ~/Library/Application Support/librewolf,
//   Windows %APPDATA%\librewolf).
// - Floorp: Floorp-Projects/Floorp-core browser/branding/official/configure.sh:6 (MOZ_APP_PROFILE=Floorp) +
//   nsXREDirProvider.cpp:1602-1614 (macOS ~/Library/Application Support/Floorp, Windows %APPDATA%\Floorp).
// - Safari: macOS only; Chromium M160 chrome/utility/importer/safari_importer.mm:179-183 and
//   Mozilla SafariProfileMigrator.sys.mjs:357 (~/Library/Safari/{Bookmarks.plist,History.db}).
inline constexpr std::array<BrowserSource, 15> kBrowserSources = {{
    {"arc", "Arc", BrowserFamily::kChromium, "Arc", "User Data", WinBase::kStoreOrLocalAppData, "Arc",
     "TheBrowserCompany.Arc_", "User Data", "Arc Safe Storage", "Arc", true, false,
     IndexedDbVersionSource::kLastVersion},
    {"chrome", "Chrome", BrowserFamily::kChromium, "Google/Chrome", "", WinBase::kLocalAppData, "Google\\Chrome", "",
     "User Data", "Chrome Safe Storage", "Chrome", false, false, IndexedDbVersionSource::kLastVersion},
    {"chrome-beta", "Chrome Beta", BrowserFamily::kChromium, "Google/Chrome Beta", "", WinBase::kLocalAppData,
     "Google\\Chrome Beta", "", "User Data", "Chrome Safe Storage", "Chrome", false, false,
     IndexedDbVersionSource::kLastVersion},
    {"chrome-canary", "Chrome Canary", BrowserFamily::kChromium, "Google/Chrome Canary", "", WinBase::kLocalAppData,
     "Google\\Chrome SxS", "", "User Data", "Chrome Safe Storage", "Chrome", false, false,
     IndexedDbVersionSource::kLastVersion},
    {"edge", "Microsoft Edge", BrowserFamily::kChromium, "Microsoft Edge", "", WinBase::kLocalAppData,
     "Microsoft\\Edge", "", "User Data", "Microsoft Edge Safe Storage", "Microsoft Edge", false, false,
     IndexedDbVersionSource::kLastVersion},
    {"brave", "Brave", BrowserFamily::kChromium, "BraveSoftware/Brave-Browser", "", WinBase::kLocalAppData,
     "BraveSoftware\\Brave-Browser", "", "User Data", "Brave Safe Storage", "Brave", false, false,
     IndexedDbVersionSource::kLastVersion},
    {"vivaldi", "Vivaldi", BrowserFamily::kChromium, "Vivaldi", "", WinBase::kLocalAppData, "Vivaldi", "", "User Data",
     "Vivaldi Safe Storage", "Vivaldi", false, false, IndexedDbVersionSource::kLastVersion},
    {"opera", "Opera", BrowserFamily::kChromium, "com.operasoftware.Opera", "", WinBase::kRoamingAppData,
     "Opera Software\\Opera Stable", "", "", "Opera Safe Storage", "Opera", false, true,
     IndexedDbVersionSource::kPreferencesLastOperaVersion},
    {"chromium", "Chromium", BrowserFamily::kChromium, "Chromium", "", WinBase::kLocalAppData, "Chromium", "",
     "User Data", "Chromium Safe Storage", "Chromium", false, false, IndexedDbVersionSource::kLastVersion},
    {"dia", "Dia", BrowserFamily::kChromium, "Dia", "User Data", WinBase::kStoreOnly, "Dia", "TheBrowserCompany.Dia_",
     "User Data", "Dia Safe Storage", "Dia", false, false, IndexedDbVersionSource::kLastVersion},
    {"firefox", "Firefox", BrowserFamily::kFirefox, "Firefox", "", WinBase::kRoamingAppData, "Mozilla\\Firefox",
     "Mozilla.Firefox_", "", "", "", false, false, IndexedDbVersionSource::kNone},
    {"zen", "Zen", BrowserFamily::kFirefox, "zen", "", WinBase::kRoamingAppData, "zen", "", "", "", "", false, false,
     IndexedDbVersionSource::kNone},
    {"librewolf", "LibreWolf", BrowserFamily::kFirefox, "librewolf", "", WinBase::kRoamingAppData, "librewolf", "", "",
     "", "", false, false, IndexedDbVersionSource::kNone},
    {"floorp", "Floorp", BrowserFamily::kFirefox, "Floorp", "", WinBase::kRoamingAppData, "Floorp", "", "", "", "",
     false, false, IndexedDbVersionSource::kNone},
    {"safari", "Safari", BrowserFamily::kSafari, "Safari", "", WinBase::kLocalAppData, "", "", "", "", "", false,
     false, IndexedDbVersionSource::kNone},
}};

inline bool IsFirefoxFamily(const BrowserSource& source) {
  return source.family == BrowserFamily::kFirefox;
}

inline bool HasZenWorkspaces(const BrowserSource& source) {
  return source.id == "zen";
}

inline bool IsSafariFamily(const BrowserSource& source) {
  return source.family == BrowserFamily::kSafari;
}

inline constexpr std::string_view SourceFamilyName(const BrowserSource& source) {
  switch (source.family) {
    case BrowserFamily::kChromium:
      return "chromium";
    case BrowserFamily::kFirefox:
      return "firefox";
    case BrowserFamily::kSafari:
      return "safari";
  }
  return "chromium";
}

inline const BrowserSource& DefaultSource() {
  return kBrowserSources[0];
}

inline const BrowserSource* FindSource(std::string_view id) {
  for (const BrowserSource& s : kBrowserSources) {
    if (s.id == id) return &s;
  }
  return nullptr;
}

inline std::string BookmarkFolderName(const BrowserSource& source) {
  return "Imported from " + std::string(source.name);
}

// Plain profile folder name under a Chromium User Data directory ("Default", "Profile 1", ...).
inline bool IsSafeProfileDir(std::string_view d) {
  return !d.empty() && d.size() <= 64 && d.front() != '.' &&
         std::all_of(d.begin(), d.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' ||
                  c == '-';
         });
}

struct SourceProfile {
  std::string dir;
  std::string name;
};

// MSIX redirects %LOCALAPPDATA% writes to LocalCache\Local and %APPDATA% writes to LocalCache\Roaming.
inline std::string_view WinStoreCacheDir(const BrowserSource& source) {
  return source.win_base == WinBase::kRoamingAppData ? "LocalCache\\Roaming" : "LocalCache\\Local";
}

// File whose presence makes a Store package folder count as the source's ("" = its User Data folder).
inline std::string_view WinStoreMarker(const BrowserSource& source) {
  if (source.has_arc_proprietary) return "StorableSidebar.json";
  return IsFirefoxFamily(source) ? "profiles.ini" : "";
}

// Profiles found in a Store package beside the plain directory carry this id prefix (Firefox's own ids are
// `profiles.ini` section names, which always start with "Profile").
inline constexpr std::string_view kStoreProfilePrefix = "store-";

inline bool IsStoreProfile(std::string_view id) {
  return id.starts_with(kStoreProfilePrefix);
}

inline std::string_view StoreProfileSection(std::string_view id) {
  return IsStoreProfile(id) ? id.substr(kStoreProfilePrefix.size()) : id;
}

// Plain-directory profiles first, then the Store package's; names are marked only when both installs have data.
inline std::vector<SourceProfile> MergeStoreProfiles(std::vector<SourceProfile> plain,
                                                     std::vector<SourceProfile> store) {
  const bool mark = !plain.empty();
  for (SourceProfile& p : store) {
    std::string id = std::string(kStoreProfilePrefix) + p.dir;
    if (!IsSafeProfileDir(id)) continue;
    plain.push_back(SourceProfile{std::move(id), mark ? p.name + " (Store)" : std::move(p.name)});
  }
  return plain;
}

// Profiles listed in Local State's `profile.info_cache`, with display names ("Default" first, then sorted by dir).
// Falls back to a single "Default" entry when Local State is missing or lists none.
inline std::vector<SourceProfile> ParseProfiles(const Json* local_state) {
  const Json* cache = local_state ? local_state->Path({"profile", "info_cache"}) : nullptr;
  std::map<std::string, std::string> by_dir;
  for (size_t i = 0; cache && cache->type == Json::Type::kDict && i < cache->keys.size(); ++i) {
    const std::string& d = cache->keys.at(i);
    if (!IsSafeProfileDir(d) || by_dir.size() >= 32) continue;
    const Json& entry = cache->items.at(i);
    std::string label = CleanTitle(StrOr(&entry, {"name"}));
    if (label.empty()) label = CleanTitle(StrOr(&entry, {"shortcut_name"}));
    if (label.empty()) label = d;
    by_dir.emplace(d, std::move(label));
  }
  if (by_dir.empty()) return {{"Default", "Default"}};
  std::vector<SourceProfile> out;
  out.reserve(by_dir.size());
  if (auto it = by_dir.find("Default"); it != by_dir.end()) {
    out.push_back(SourceProfile{it->first, it->second});
    by_dir.erase(it);
  }
  for (auto& [dir, name] : by_dir) {
    out.push_back(SourceProfile{dir, std::move(name)});
  }
  return out;
}

// Non-Arc Chromium sources support bookmarks, settings, history, passwords, addresses, search engines, and site data.
// Firefox-family sources support bookmarks, history, passwords, cookies, and localStorage
// (Zen also supports Spaces & Favorites; IndexedDB excluded).
// Arc retains every category including Spaces, Favorites, Archive, Boosts, ATC rules, addresses, and search engines.
inline Selection FilterSelectionForSource(const BrowserSource& source, Selection sel) {
  if (source.has_arc_proprietary) {
    sel.open_tabs = false;  // Arc uses its own Spaces/pinned-tab importer.
    return sel;
  }
  if (!HasZenWorkspaces(source)) {
    sel.core.spaces = false;
    sel.core.favorites = false;
  }
  sel.core.archive = false;
  sel.core.boosts = false;
  sel.core.atc_rules = false;
  if (IsFirefoxFamily(source)) {
    sel.core.settings = false;
    sel.core.search_engines = false;
    sel.addresses = false;
    sel.indexed_db = false;
    sel.site_permissions = false;
  } else if (IsSafariFamily(source)) {
    sel.core.settings = false;
    sel.core.search_engines = false;
    sel.addresses = false;
    sel.open_tabs = false;
    sel.passwords = false;
    sel.cookies = false;
    sel.local_storage = false;
    sel.indexed_db = false;
    sel.site_permissions = false;
  }
  return sel;
}

inline Kinds PreviewKindsForSource(const BrowserSource& source) {
  if (source.has_arc_proprietary) {
    Kinds k;
    k.boosts = k.atc_rules = k.search_engines = true;
    return k;
  }
  if (IsFirefoxFamily(source) || IsSafariFamily(source)) {
    const bool zen = HasZenWorkspaces(source);
    return Kinds{zen, zen, true, false, false, false, false, false};
  }
  return Kinds{false, false, true, false, true, false, false, true};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_IMPORT_SOURCES_POLICY_H_
