#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"

#include <algorithm>
#include <cassert>
#include <initializer_list>
#include <iostream>
#include <iterator>
#include <set>
#include <string>
#include <string_view>
#include <utility>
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

  // A Store install whose list is refused goes by the bare prefix. Its list read, the same choice is its first profile
  // with data ("Profile0" is there and empty, so not listed), never one of the install beside it.
  const auto shut = MergeStoreProfiles(Listed(plain_ini), {SourceProfile{"", "Default"}});
  assert(shut.size() == 2 && shut[1].dir == "store-" && FindListedProfile(shut, "store-") == &shut[1]);
  const auto open = MergeStoreProfiles(Listed(plain_ini), {SourceProfile{"Profile1", "work"}});
  assert(FindListedProfile(open, "store-")->dir == "store-Profile1");
  assert(FindListedProfile(both, "store-Profile1") == &both[2] && FindListedProfile(both, "Profile0") == &both[0]);
  assert(FindListedProfile(both, "") == &both[0] && FindListedProfile(both, "Profile7") == nullptr);
  assert(FindListedProfile(plain_only, "store-") == nullptr && FindListedProfile({}, "") == nullptr);
}

void TestFolderNamedProfiles() {
  // Without Local State a browser living only in "Profile 1" (its "Default" deleted) must still be found.
  const std::vector<SourceProfile> all = FolderNamedProfiles();
  assert(all.front().dir == "Default");
  assert(std::any_of(all.begin(), all.end(), [](const SourceProfile& p) { return p.dir == "Profile 1"; }));
  for (const SourceProfile& p : all) assert(IsSafeProfileDir(p.dir) && !p.name.empty());
}

void TestPresentProfiles() {
  Json info;
  info.type = Json::Type::kDict;
  Json work = info;
  work.keys = {"name"};
  work.items = {Str("Work")};
  Json cache = info, profile = info, state = info;
  cache.keys = {"Default", "Profile 65"};
  cache.items = {info, work};
  profile.keys = {"info_cache"};
  profile.items = {cache};
  state.keys = {"profile"};
  state.items = {profile};
  // Chrome after 64 profiles came and went: only "Profile 65" is left on disk.
  const auto only_65 = [](const std::string& dir) { return dir == "Profile 65"; };
  // Its list unread, the browser is still there, its profile not yet known by any folder.
  const std::vector<SourceProfile> unread = PresentProfiles(nullptr, true, only_65);
  assert(unread.size() == 1 && unread[0].dir.empty() && !unread[0].name.empty());
  // Its list read, the profile is found by its real folder and name.
  const std::vector<SourceProfile> read = PresentProfiles(&state, false, only_65);
  assert(read.size() == 1 && read[0].dir == "Profile 65" && read[0].name == "Work");
  // No list at all, or one read that names nothing with data: the browser is not here.
  assert(PresentProfiles(nullptr, false, only_65).empty());
  assert(PresentProfiles(&state, false, [](const std::string&) { return false; }).empty());
  // A folder the guesses do reach needs no stand-in.
  const std::vector<SourceProfile> guessed =
      PresentProfiles(nullptr, true, [](const std::string& dir) { return dir == "Profile 1"; });
  assert(guessed.size() == 1 && guessed[0].dir == "Profile 1");
}

// A folder of files is told by all of them: in whatever order they come, a refused one is not hidden by one that opens.
void TestProbeFileSet() {
  using enum OpenDbStatus;
  const auto probe = [](std::vector<OpenDbStatus> files, size_t max_files) {
    return ProbeFileSet(max_files, [&, i = size_t{0}]() mutable {
      return i < files.size() ? std::optional(files[i++]) : std::nullopt;
    });
  };
  for (const OpenDbStatus refused : {kLocked, kPermissionDenied}) {
    assert(probe({kOk, refused}, 9) == refused && probe({refused, kOk}, 9) == refused);
    assert(probe({kMissing, kError, kOk, refused}, 9) == refused);
  }
  // One gone meanwhile says nothing; one that would not open for another reason is no success.
  assert(probe({kMissing, kOk}, 9) == kOk && probe({kMissing, kLocked}, 9) == kLocked);
  assert(probe({kError, kOk}, 9) == kOk && probe({kError, kMissing}, 9) == kError);
  assert(probe({}, 9) == kMissing && probe({kMissing}, 9) == kMissing);
  assert(probe({kOk, kOk}, 2) == kOk && probe({kOk, kOk, kOk}, 2) == kError);
}

// Windows, Chrome's list of profiles in use or refused, its data in "Profile 65" and an empty "Default" beside it: the
// folder guessed is "Default", and what kept the list shut is still told, not "nothing to bring over".
void TestRefusedListWithEmptyGuess() {
  const std::vector<SourceProfile> guessed = PresentProfiles(
      nullptr, true, [](const std::string& dir) { return dir == "Default" || dir == "Profile 65"; });
  assert(guessed.size() == 1 && guessed[0].dir == "Default");
  for (const auto& [list, said] : {std::pair(OpenDbStatus::kLocked, AccessStatus::kSourceLocked),
                                   std::pair(OpenDbStatus::kPermissionDenied, AccessStatus::kPermissionDenied)}) {
    ScanAccessInput access;
    access.Record(list);
    access.Record(OpenDbStatus::kOk);  // ("Default"'s own files: opened, and empty)
    assert(ClassifyScanAccess(access) == said);
    access.any_positive_data = true;  // (something to bring over there: on to the pick)
    assert(ClassifyScanAccess(access) == AccessStatus::kNone);
  }
}

void TestAccessPolicy() {
  // Pane parsing: empty defaults to Safari FDA for legacy UI compatibility; unknown panes rejected.
  assert(ParseBrowserAccessPane("") == BrowserAccessPane::kAllFiles);
  assert(ParseBrowserAccessPane("all_files") == BrowserAccessPane::kAllFiles);
  assert(ParseBrowserAccessPane("files_and_folders") == BrowserAccessPane::kFilesAndFolders);
  assert(!ParseBrowserAccessPane("other").has_value());
  assert(std::string_view(kMacFilesAndFoldersUrlPrimary) ==
         "x-apple.systempreferences:com.apple.settings.PrivacySecurity.extension?Privacy_FilesAndFolders");

  // POSIX raw errno classification (does not merge EAGAIN/EISDIR/EROFS into permission denied).
  assert(ClassifyPosixFileError(ENOENT) == OpenDbStatus::kMissing);
  assert(ClassifyPosixFileError(EPERM) == OpenDbStatus::kPermissionDenied);
  assert(ClassifyPosixFileError(EACCES) == OpenDbStatus::kPermissionDenied);
  assert(ClassifyPosixFileError(EAGAIN) == OpenDbStatus::kError);
  assert(ClassifyPosixFileError(EISDIR) == OpenDbStatus::kError);
  assert(ClassifyPosixFileError(EROFS) == OpenDbStatus::kError);
  assert(ClassifyPosixFileError(ELOOP) == OpenDbStatus::kError);

  // Windows raw error classification (keeps sharing/lock violations distinct from ACL denial).
  assert(ClassifyWinFileError(2u) == OpenDbStatus::kMissing);
  assert(ClassifyWinFileError(3u) == OpenDbStatus::kMissing);
  assert(ClassifyWinFileError(5u) == OpenDbStatus::kPermissionDenied);
  assert(ClassifyWinFileError(32u) == OpenDbStatus::kLocked);
  assert(ClassifyWinFileError(33u) == OpenDbStatus::kLocked);
  assert(ClassifyWinFileError(87u) == OpenDbStatus::kError);

  // Scan access verdict across macOS Chrome/Safari and Windows/other platforms.
  assert(AccessStatusString(ClassifyScanAccess({.is_macos = true, .any_permission_denied = true})) ==
         "app_data_denied");
  assert(AccessStatusString(ClassifyScanAccess(
             {.is_macos = true, .is_safari = true, .any_permission_denied = true})) == "fda_required");
  // Partial readability wins so readable items remain importable.
  assert(AccessStatusString(ClassifyScanAccess(
             {.is_macos = true, .any_positive_data = true, .any_permission_denied = true})) == "");
  assert(AccessStatusString(ClassifyScanAccess(
             {.is_macos = true, .is_safari = true, .any_positive_data = true, .any_permission_denied = true})) == "");
  // Non-Safari macOS where another store opened cleanly (even empty) reports neutral permission_denied,
  // avoiding a false whole-source Files & Folders blame.
  assert(AccessStatusString(ClassifyScanAccess(
             {.is_macos = true, .any_store_opened = true, .any_permission_denied = true})) == "permission_denied");
  // Safari keeps fda_required even when another store returned 0 rows (matching SafariNeedsFullDiskAccess).
  assert(AccessStatusString(ClassifyScanAccess(
             {.is_macos = true, .is_safari = true, .any_store_opened = true, .any_permission_denied = true})) ==
         "fda_required");
  // Off macOS: lock vs ACL permission denied vs truly empty.
  assert(AccessStatusString(ClassifyScanAccess({.any_locked = true})) == "source_locked");
  assert(AccessStatusString(ClassifyScanAccess({.any_permission_denied = true})) == "permission_denied");
  assert(AccessStatusString(ClassifyScanAccess({.any_permission_denied = true, .any_locked = true})) ==
         "permission_denied");
  assert(AccessStatusString(ClassifyScanAccess({.is_macos = true, .any_store_opened = true})) == "");
  assert(AccessStatusString(ClassifyScanAccess({})) == "");
}

// The verdict on a look, from what each of its files answered as it was opened.
std::string_view VerdictOn(bool is_macos, std::initializer_list<OpenDbStatus> answers) {
  ScanAccessInput access;
  access.is_macos = is_macos;
  for (const OpenDbStatus answer : answers) access.Record(answer);
  return AccessStatusString(ClassifyScanAccess(access));
}

void TestRecordedAccess() {
  using enum OpenDbStatus;
  // macOS keeps a whole app's folder shut: every file there is refused, files that are not there say nothing.
  assert(VerdictOn(true, {kPermissionDenied, kMissing, kPermissionDenied}) == "app_data_denied");
  // One that opened, or could not be made sense of, before or after the refused one.
  assert(VerdictOn(true, {kOk, kPermissionDenied}) == "permission_denied");
  assert(VerdictOn(true, {kPermissionDenied, kOk}) == "permission_denied");
  assert(VerdictOn(true, {kPermissionDenied, kError}) == "app_data_denied");
  // Windows: a running browser holds only some of its files, whichever of them that is.
  assert(VerdictOn(false, {kOk, kLocked, kMissing}) == "source_locked");
  assert(VerdictOn(false, {kLocked, kOk}) == "source_locked");
  assert(VerdictOn(false, {kLocked, kPermissionDenied}) == "permission_denied");
  // Nothing in the way: an empty browser is empty.
  assert(VerdictOn(true, {kOk, kMissing, kError}) == "");
  assert(VerdictOn(false, {}) == "");
  assert(IsRefused(kPermissionDenied) && IsRefused(kLocked));
  assert(!IsRefused(kOk) && !IsRefused(kMissing) && !IsRefused(kError));
}

void TestMacAppName() {
  // System Settings lists an app's folder by the app's own name, which is not always the short one Zan shows.
  const std::pair<std::string_view, std::string_view> own[] = {
      {"chrome", "Google Chrome"},
      {"chrome-beta", "Google Chrome Beta"},
      {"chrome-canary", "Google Chrome Canary"},
      {"brave", "Brave Browser"},
  };
  for (const auto& [id, name] : own) assert(MacAppName(*FindSource(id)) == name);
  for (const BrowserSource& s : kBrowserSources) {
    if (std::none_of(std::begin(own), std::end(own), [&](const auto& o) { return o.first == s.id; })) {
      assert(MacAppName(s) == s.name);
    }
  }
}

}  // namespace

int main() {
  TestCatalogIntegrity();
  TestParseProfiles();
  TestFilterSelectionForSource();
  TestWinStoreFirefox();
  TestFolderNamedProfiles();
  TestPresentProfiles();
  TestProbeFileSet();
  TestRefusedListWithEmptyGuess();
  TestAccessPolicy();
  TestRecordedAccess();
  TestMacAppName();
  std::cout << "import_sources_policy_test: ok\n";
  return 0;
}
