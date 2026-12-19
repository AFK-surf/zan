#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"

#include <cassert>
#include <iostream>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace zan::arc;

Json Str(std::string s) {
  Json j;
  j.type = Json::Type::kString;
  j.string = std::move(s);
  return j;
}

Json Dict(std::initializer_list<std::pair<std::string, Json>> pairs) {
  Json j;
  j.type = Json::Type::kDict;
  for (const auto& [k, v] : pairs) {
    j.keys.push_back(k);
    j.items.push_back(v);
  }
  return j;
}

void TestCatalogIntegrity() {
  assert(kBrowserSources.size() == 15);
  assert(DefaultSource().id == "arc");
  assert(DefaultSource().has_arc_proprietary);

  std::set<std::string_view> ids;
  for (const BrowserSource& s : kBrowserSources) {
    assert(!s.id.empty());
    assert(!s.name.empty());
    assert(!s.mac_rel_dir.empty());
    if (IsSafariFamily(s)) {
      assert(!s.has_arc_proprietary);
      assert(s.win_rel_dir.empty());
      assert(s.mac_keychain_service.empty());
      assert(SourceFamilyName(s) == "safari");
    } else if (!IsFirefoxFamily(s)) {
      assert(!s.win_rel_dir.empty());
      assert(!s.mac_keychain_service.empty());
      assert(!s.mac_keychain_account.empty());
      assert(SourceFamilyName(s) == "chromium");
    } else {
      assert(!s.win_rel_dir.empty());
      assert(!s.has_arc_proprietary);
      assert(s.mac_keychain_service.empty());
      assert(s.win_base == WinBase::kRoamingAppData);
      assert(SourceFamilyName(s) == "firefox");
    }
    assert(ids.insert(s.id).second);
    assert(FindSource(s.id) == &s);
    if (s.id == "arc") {
      assert(s.has_arc_proprietary);
      assert(s.mac_keychain_service == "Arc Safe Storage");
      assert(s.mac_keychain_account == "Arc");
      assert(s.mac_user_data_subdir == "User Data");
      assert(s.win_base == WinBase::kStoreOrLocalAppData);
      assert(s.win_store_prefix == "TheBrowserCompany.Arc_");
    } else {
      assert(!s.has_arc_proprietary);
    }
  }
  assert(FindSource("unknown") == nullptr);
  assert(FindSource("") == nullptr);

  // Spot-check platform-specific layout nuances.
  const BrowserSource* chrome = FindSource("chrome");
  assert(chrome && chrome->mac_rel_dir == "Google/Chrome" && chrome->mac_user_data_subdir.empty());
  assert(chrome->win_base == WinBase::kLocalAppData && chrome->win_user_data_subdir == "User Data");
  assert(chrome->mac_keychain_service == "Chrome Safe Storage" && chrome->mac_keychain_account == "Chrome");
  assert(BookmarkFolderName(*chrome) == "Imported from Chrome");
  assert(BookmarkFolderName(DefaultSource()) == "Imported from Arc");

  const BrowserSource* canary = FindSource("chrome-canary");
  assert(canary && canary->win_rel_dir == "Google\\Chrome SxS");
  assert(canary->mac_rel_dir == "Google/Chrome Canary");

  const BrowserSource* opera = FindSource("opera");
  assert(opera && opera->win_base == WinBase::kRoamingAppData);
  assert(opera->mac_user_data_subdir.empty() && opera->win_user_data_subdir.empty());
  assert(opera->mac_rel_dir == "com.operasoftware.Opera");
  assert(opera->allow_root_profile);

  const BrowserSource* brave = FindSource("brave");
  assert(brave && brave->mac_keychain_service == "Brave Safe Storage" && brave->mac_keychain_account == "Brave");
  assert(!brave->allow_root_profile);

  const BrowserSource* dia = FindSource("dia");
  assert(dia && dia->mac_user_data_subdir == "User Data" && dia->win_user_data_subdir == "User Data");
  assert(dia->win_base == WinBase::kStoreOnly && dia->win_store_prefix == "TheBrowserCompany.Dia_");
  assert(dia->mac_keychain_service == "Dia Safe Storage" && dia->mac_keychain_account == "Dia");

  const BrowserSource* firefox = FindSource("firefox");
  assert(firefox && IsFirefoxFamily(*firefox) && firefox->mac_rel_dir == "Firefox" &&
         firefox->win_rel_dir == "Mozilla\\Firefox" && firefox->win_base == WinBase::kRoamingAppData);
  assert(BookmarkFolderName(*firefox) == "Imported from Firefox");

  const BrowserSource* zen = FindSource("zen");
  assert(zen && IsFirefoxFamily(*zen) && zen->mac_rel_dir == "zen" && zen->win_rel_dir == "zen" &&
         zen->win_base == WinBase::kRoamingAppData);
  assert(BookmarkFolderName(*zen) == "Imported from Zen");

  const BrowserSource* librewolf = FindSource("librewolf");
  assert(librewolf && IsFirefoxFamily(*librewolf) && librewolf->mac_rel_dir == "librewolf" &&
         librewolf->win_rel_dir == "librewolf");

  const BrowserSource* floorp = FindSource("floorp");
  assert(floorp && IsFirefoxFamily(*floorp) && floorp->mac_rel_dir == "Floorp" && floorp->win_rel_dir == "Floorp");

  const BrowserSource* safari = FindSource("safari");
  assert(safari && IsSafariFamily(*safari) && safari->mac_rel_dir == "Safari" && safari->win_rel_dir.empty());
  assert(BookmarkFolderName(*safari) == "Imported from Safari");
}

void TestParseProfiles() {
  // Missing or empty Local State falls back to Default.
  const auto fallback = ParseProfiles(nullptr);
  assert(fallback.size() == 1 && fallback[0].dir == "Default" && fallback[0].name == "Default");

  const Json empty_state = Dict({{"profile", Dict({{"info_cache", Dict({})}})}});
  const auto fallback2 = ParseProfiles(&empty_state);
  assert(fallback2.size() == 1 && fallback2[0].dir == "Default" && fallback2[0].name == "Default");

  // Multiple profiles: Default comes first, rest sorted by dir, unsafe names rejected, shortcut_name fallback works.
  const Json state = Dict({
      {"profile",
       Dict({
           {"info_cache",
            Dict({
                {"Profile 2", Dict({{"shortcut_name", Str("Side Project")}})},
                {"../escape", Dict({{"name", Str("Bad")}})},
                {".hidden", Dict({{"name", Str("Hidden")}})},
                {"Profile 1", Dict({{"name", Str("Work")}})},
                {"Default", Dict({{"name", Str("Personal")}})},
                {"Profile 3", Dict({})},
            })},
       })},
  });
  const auto profiles = ParseProfiles(&state);
  assert(profiles.size() == 4);
  assert(profiles[0].dir == "Default" && profiles[0].name == "Personal");
  assert(profiles[1].dir == "Profile 1" && profiles[1].name == "Work");
  assert(profiles[2].dir == "Profile 2" && profiles[2].name == "Side Project");
  assert(profiles[3].dir == "Profile 3" && profiles[3].name == "Profile 3");

  assert(IsSafeProfileDir("Default"));
  assert(IsSafeProfileDir("Profile 1"));
  assert(!IsSafeProfileDir(""));
  assert(!IsSafeProfileDir("../etc"));
  assert(!IsSafeProfileDir("a/b"));
  assert(!IsSafeProfileDir(".hidden"));
}

void TestFilterSelectionForSource() {
  const Selection all{
      Kinds{true, true, true, true, true, true, true, true},
      true,
      true,
      true,
      true,
      true,
      true,
      true,
  };

  // Arc keeps every category intact.
  const Selection arc_sel = FilterSelectionForSource(DefaultSource(), all);
  assert(arc_sel.core.spaces && arc_sel.core.favorites && arc_sel.core.bookmarks);
  assert(arc_sel.core.archive && arc_sel.core.settings && arc_sel.core.boosts);
  assert(arc_sel.core.atc_rules && arc_sel.core.search_engines);
  assert(arc_sel.history && arc_sel.passwords && arc_sel.addresses && arc_sel.cookies);

  // Non-Arc Chromium strips Arc-proprietary categories and keeps bookmarks, settings, history, passwords, addresses,
  // search engines, and site data.
  const BrowserSource* chrome = FindSource("chrome");
  assert(chrome != nullptr);
  const Selection chrome_sel = FilterSelectionForSource(*chrome, all);
  assert(!chrome_sel.core.spaces);
  assert(!chrome_sel.core.favorites);
  assert(!chrome_sel.core.archive);
  assert(!chrome_sel.core.boosts);
  assert(!chrome_sel.core.atc_rules);
  assert(chrome_sel.core.search_engines);
  assert(chrome_sel.core.bookmarks);
  assert(chrome_sel.core.settings);
  assert(chrome_sel.history);
  assert(chrome_sel.passwords);
  assert(chrome_sel.addresses);
  assert(chrome_sel.cookies);

  const Kinds arc_preview = PreviewKindsForSource(DefaultSource());
  assert(arc_preview.spaces && arc_preview.favorites && arc_preview.boosts && arc_preview.search_engines);

  const Kinds chrome_preview = PreviewKindsForSource(*chrome);
  assert(!chrome_preview.spaces && !chrome_preview.favorites && !chrome_preview.archive);
  assert(!chrome_preview.boosts && !chrome_preview.atc_rules && chrome_preview.search_engines);
  assert(chrome_preview.bookmarks && chrome_preview.settings);

  // Firefox-family sources keep bookmarks, history, passwords, cookies, and localStorage (addresses/search engines/IDB excluded).
  const BrowserSource* firefox = FindSource("firefox");
  assert(firefox != nullptr);
  const Selection ff_sel = FilterSelectionForSource(*firefox, all);
  assert(!ff_sel.core.spaces && !ff_sel.core.favorites && !ff_sel.core.archive && !ff_sel.core.settings);
  assert(!ff_sel.core.boosts && !ff_sel.core.atc_rules && !ff_sel.core.search_engines);
  assert(ff_sel.core.bookmarks && ff_sel.history && ff_sel.passwords && ff_sel.cookies && ff_sel.local_storage);
  assert(!ff_sel.addresses && !ff_sel.indexed_db);

  const Kinds ff_preview = PreviewKindsForSource(*firefox);
  assert(ff_preview.bookmarks && !ff_preview.settings && !ff_preview.spaces);

  // Safari (macOS only) keeps bookmarks, history, cookies, and localStorage.
  const BrowserSource* safari = FindSource("safari");
  assert(safari != nullptr);
  const Selection safari_sel = FilterSelectionForSource(*safari, all);
  assert(!safari_sel.core.spaces && !safari_sel.core.favorites && !safari_sel.core.archive &&
         !safari_sel.core.settings);
  assert(!safari_sel.core.boosts && !safari_sel.core.atc_rules && !safari_sel.core.search_engines);
  assert(safari_sel.core.bookmarks && safari_sel.history && safari_sel.cookies && safari_sel.local_storage);
  assert(!safari_sel.passwords && !safari_sel.indexed_db && !safari_sel.site_permissions);

  const Kinds safari_preview = PreviewKindsForSource(*safari);
  assert(safari_preview.bookmarks && !safari_preview.settings && !safari_preview.spaces);
}

// Profiles a profiles.ini lists, as ExistingFirefoxProfiles reports them ("" = the file is missing).
std::vector<SourceProfile> Listed(std::string_view ini) {
  std::vector<SourceProfile> out;
  for (const FirefoxProfile& p : ParseFirefoxProfilesIni(ini)) out.push_back(SourceProfile{p.id, p.name});
  return out;
}

// Windows Microsoft Store (MSIX) Firefox: `%LOCALAPPDATA%\Packages\Mozilla.Firefox_*\LocalCache\Roaming\
// Mozilla\Firefox` is probed beside `%APPDATA%\Mozilla\Firefox`. The profiles.ini text below is hand-written
// (synthetic) in the format Firefox writes (toolkit/profile/nsToolkitProfileService.cpp); packaged Firefox uses the
// same writer, so its profiles stay IsRelative=1 under its own redirected root. No Store install was available.
void TestWinStoreFirefox() {
  const BrowserSource* firefox = FindSource("firefox");
  assert(firefox->win_store_prefix == "Mozilla.Firefox_" && WinStoreCacheDir(*firefox) == "LocalCache\\Roaming");
  assert(WinStoreCacheDir(*FindSource("arc")) == "LocalCache\\Local");
  assert(WinStoreCacheDir(*FindSource("dia")) == "LocalCache\\Local");
  for (const BrowserSource& s : kBrowserSources) {
    if (s.id != "arc" && s.id != "dia" && s.id != "firefox") assert(s.win_store_prefix.empty());
  }

  const std::string_view plain_ini =
      "[Profile0]\nName=default-release\nIsRelative=1\nPath=Profiles/abcd.default-release\n\n"
      "[Install308046B0AF4A39CB]\nDefault=Profiles/abcd.default-release\nLocked=1\n";
  const std::string_view store_ini =
      "[Install6F193CCC56814779]\nDefault=Profiles/wxyz.default-release\nLocked=1\n\n"
      "[Profile1]\nName=default\nIsRelative=1\nPath=Profiles/efgh.default\nDefault=1\n\n"
      "[Profile0]\nName=default-release\nIsRelative=1\nPath=Profiles/wxyz.default-release\n";

  // Only the plain install: unchanged ids and names.
  const auto plain_only = MergeStoreProfiles(Listed(plain_ini), Listed(""));
  assert(plain_only.size() == 1 && plain_only[0].dir == "Profile0" && plain_only[0].name == "default-release");

  // Only the Store install: ids carry the prefix, names stay as Firefox shows them, default profile first.
  const auto store_only = MergeStoreProfiles(Listed(""), Listed(store_ini));
  assert(store_only.size() == 2);
  assert(store_only[0].dir == "store-Profile0" && store_only[0].name == "default-release");
  assert(store_only[1].dir == "store-Profile1" && store_only[1].name == "default");

  // Both: plain profiles first, then the Store's, told apart by name; same ini section ids never collide.
  const auto both = MergeStoreProfiles(Listed(plain_ini), Listed(store_ini));
  assert(both.size() == 3);
  assert(both[0].dir == "Profile0" && both[0].name == "default-release");
  assert(both[1].dir == "store-Profile0" && both[1].name == "default-release (Store)");
  assert(both[2].dir == "store-Profile1" && both[2].name == "default (Store)");
  std::set<std::string> ids;
  for (const SourceProfile& p : both) {
    assert(IsSafeProfileDir(p.dir) && ids.insert(p.dir).second);
    assert(IsStoreProfile(p.dir) == (p.dir != "Profile0"));
  }
  assert(StoreProfileSection(both[1].dir) == "Profile0" && StoreProfileSection(both[2].dir) == "Profile1");
  assert(StoreProfileSection("Profile0") == "Profile0");

  // Package folder present without profiles.ini (e.g. Firefox kept using the real %APPDATA% copy): the folder does
  // not count (profiles.ini is the marker) and nothing is added.
  assert(WinStoreMarker(*firefox) == "profiles.ini");
  assert(WinStoreMarker(*FindSource("arc")) == "StorableSidebar.json" && WinStoreMarker(*FindSource("dia")).empty());
  const auto empty_package = MergeStoreProfiles(Listed(plain_ini), Listed(""));
  assert(empty_package.size() == 1 && empty_package[0].dir == "Profile0");
  assert(MergeStoreProfiles(Listed(""), Listed("")).empty());

  // A prefixed id that would no longer be a safe profile dir is dropped rather than truncated.
  const auto long_id = MergeStoreProfiles({}, {SourceProfile{std::string(60, 'P'), "long"}});
  assert(long_id.empty());
}

}  // namespace

int main() {
  TestCatalogIntegrity();
  TestParseProfiles();
  TestFilterSelectionForSource();
  TestWinStoreFirefox();
  std::cout << "import_sources_policy_test: ok\n";
  return 0;
}
