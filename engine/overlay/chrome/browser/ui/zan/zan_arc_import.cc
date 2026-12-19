#include "chrome/browser/ui/zan/zan_arc_import.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/ref_counted.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/select_file_policy/chrome_select_file_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_autofill.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/prefs/pref_service.h"
#include "ui/shell_dialogs/selected_file_info.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_WIN)
#include "base/base_paths_win.h"
#include "base/path_service.h"
#endif

namespace zan {

struct ZanArcImport::Scan {
  raw_ptr<const arc::BrowserSource> source = &arc::DefaultSource();
  base::FilePath root;
  std::string profile_dir;
  std::string profile_name;
  base::ListValue detected_sources;
  arc::Plan plan;
  arc::assets::Assets assets;
  std::string spaces_error;
  std::vector<arc::Bookmark> bookmarks;
  std::string bookmarks_error;
  std::string search_engines_error;
  bool full_disk_access_required = false;
  std::vector<arc::Pref> prefs;
  base::DictValue extras;  // history, extensions and platform capabilities
  std::map<std::string, base::FilePath> ext_profiles;
};

namespace {

using bookmarks::BookmarkNode;
using Receipt = base::RefCountedData<base::DictValue>;
using JsonType = arc::Json::Type;
constexpr char kCardDismissed[] = "arcImportCardDismissed";  // in the Profile's Zan store

// base::Value -> arc::Json, at most `budget` nodes (the reader caps the depth).
bool ToJson(const base::Value& in, arc::Json& out, size_t& budget) {
  if (budget-- == 0) return false;
  if (in.is_bool() || in.is_int() || in.is_double() || in.is_string()) {
    out.type = in.is_bool() ? JsonType::kBool : in.is_string() ? JsonType::kString : JsonType::kNumber;
    out.boolean = in.is_bool() && in.GetBool();
    out.number = in.is_int() || in.is_double() ? in.GetDouble() : 0;
    out.string = in.is_string() ? in.GetString() : std::string();
  } else if (in.is_list()) {
    out.type = JsonType::kList;
    for (const base::Value& item : in.GetList()) {
      if (!ToJson(item, out.items.emplace_back(), budget)) return false;
    }
  } else if (in.is_dict()) {
    out.type = JsonType::kDict;
    for (const auto [key, item] : in.GetDict()) {
      out.keys.push_back(key);
      if (!ToJson(item, out.items.emplace_back(), budget)) return false;
    }
  }
  return true;
}

std::optional<arc::Json> Decode(std::string_view text) {
  if (text.empty()) return std::nullopt;
  auto value = base::JSONReader::Read(text, base::JSON_PARSE_RFC, arc::kMaxJsonDepth);
  arc::Json out;
  size_t budget = arc::kMaxJsonNodes;
  return value && ToJson(*value, out, budget) ? std::optional<arc::Json>(std::move(out))
                                               : std::nullopt;
}

}  // namespace

std::optional<arc::Json> DecodeArcJson(std::string_view text) {
  return Decode(text);
}

std::optional<arc::Json> ReadArcJson(const base::FilePath& path) {
  std::string text;
  return base::ReadFileToStringWithMaxSize(path, &text, arc::kMaxSourceBytes) ? Decode(text) : std::nullopt;
}

namespace {

// `store`: the source's MSIX Store package directory instead of its plain one (Windows only; empty when absent).
base::FilePath ResolveSourceRoot(const arc::BrowserSource& source, bool store = false) {
#if BUILDFLAG(IS_MAC)
  if (store) return {};
  if (arc::IsSafariFamily(source)) {
    return base::GetHomeDir().Append("Library").Append(source.mac_rel_dir);
  }
  return base::GetHomeDir().Append("Library/Application Support").Append(source.mac_rel_dir);
#elif BUILDFLAG(IS_WIN)
  if (arc::IsSafariFamily(source)) return {};
  if (source.win_base == arc::WinBase::kRoamingAppData && !store) {
    base::FilePath roaming;
    if (!base::PathService::Get(base::DIR_ROAMING_APP_DATA, &roaming)) return {};
    return roaming.Append(base::FilePath::FromUTF8Unsafe(source.win_rel_dir));
  }
  base::FilePath local;
  if (!base::PathService::Get(base::DIR_LOCAL_APP_DATA, &local)) return {};
  if ((store || source.win_base == arc::WinBase::kStoreOrLocalAppData || source.win_base == arc::WinBase::kStoreOnly) &&
      !source.win_store_prefix.empty()) {
    const std::wstring pattern = base::UTF8ToWide(std::string(source.win_store_prefix) + "*");
    base::FileEnumerator packages(local.Append(L"Packages"), false, base::FileEnumerator::DIRECTORIES, pattern);
    for (base::FilePath p = packages.Next(); !p.empty(); p = packages.Next()) {
      const base::FilePath candidate = p.Append(base::FilePath::FromUTF8Unsafe(arc::WinStoreCacheDir(source)))
                                           .Append(base::FilePath::FromUTF8Unsafe(source.win_rel_dir));
      const std::string_view marker_file = arc::WinStoreMarker(source);
      const base::FilePath marker = marker_file.empty()
                                        ? SourceUserDataDir(source, candidate)
                                        : candidate.Append(base::FilePath::FromUTF8Unsafe(marker_file));
      if (base::PathExists(marker)) return candidate;
    }
    if (source.win_base == arc::WinBase::kStoreOnly) return {};
  }
  if (store) return {};
  return local.Append(base::FilePath::FromUTF8Unsafe(source.win_rel_dir));
#else
  return {};
#endif
}

bool ProfileHasData(const base::FilePath& profile_path) {
  if (base::IsLink(profile_path) || !base::DirectoryExists(profile_path)) return false;
  for (const auto* file : {FILE_PATH_LITERAL("Bookmarks"), FILE_PATH_LITERAL("History"),
                           FILE_PATH_LITERAL("Login Data"), FILE_PATH_LITERAL("Cookies"),
                           FILE_PATH_LITERAL("Web Data"), FILE_PATH_LITERAL("Preferences"),
                           FILE_PATH_LITERAL("Secure Preferences")}) {
    const base::FilePath p = profile_path.Append(file);
    if (!base::IsLink(p) && base::PathExists(p)) return true;
  }
  const base::FilePath net_cookies =
      profile_path.Append(FILE_PATH_LITERAL("Network")).Append(FILE_PATH_LITERAL("Cookies"));
  if (!base::IsLink(net_cookies) && base::PathExists(net_cookies)) return true;
  const base::FilePath ls_sqlite = profile_path.Append(FILE_PATH_LITERAL("LocalStorage"));
  if (!base::IsLink(ls_sqlite) && base::PathExists(ls_sqlite)) return true;
  const base::FilePath ls_ldb =
      profile_path.Append(FILE_PATH_LITERAL("Local Storage")).Append(FILE_PATH_LITERAL("leveldb"));
  if (!base::IsLink(ls_ldb) && base::DirectoryExists(ls_ldb)) return true;
  const base::FilePath idb_dir = profile_path.Append(FILE_PATH_LITERAL("IndexedDB"));
  if (!base::IsLink(idb_dir) && base::DirectoryExists(idb_dir)) return true;
  const base::FilePath sessions_dir = profile_path.Append(FILE_PATH_LITERAL("Sessions"));
  if (!base::IsLink(sessions_dir) && base::DirectoryExists(sessions_dir)) return true;
  return false;
}

std::vector<arc::SourceProfile> ExistingProfiles(const arc::BrowserSource& source, const base::FilePath& user_data) {
  if (base::IsLink(user_data) || !base::DirectoryExists(user_data)) return {};
  const base::FilePath local_state = user_data.Append(FILE_PATH_LITERAL("Local State"));
  const std::optional<arc::Json> state = base::IsLink(local_state) ? std::nullopt : ReadArcJson(local_state);
  std::vector<arc::SourceProfile> out;
  for (arc::SourceProfile& p : arc::ParseProfiles(state ? &*state : nullptr)) {
    if (ProfileHasData(user_data.AppendASCII(p.dir))) out.push_back(std::move(p));
  }
  if (out.empty() && source.allow_root_profile && ProfileHasData(user_data)) {
    out.push_back(arc::SourceProfile{"", "Default"});
  }
  return out;
}

struct DetectedSource {
  raw_ptr<const arc::BrowserSource> source;
  std::vector<arc::SourceProfile> profiles;
};

// `first_only`: quiet NTP card probe stops at the first browser whose data directory exists without touching the rest.
std::vector<DetectedSource> DetectSources(bool first_only) {
  std::vector<DetectedSource> out;
  for (const arc::BrowserSource& s : arc::kBrowserSources) {
    const base::FilePath root = ResolveSourceRoot(s);
    if (root.empty() || base::IsLink(root)) continue;
    if (s.has_arc_proprietary) {
      const base::FilePath sidebar = root.Append(FILE_PATH_LITERAL("StorableSidebar.json"));
      if (!base::IsLink(sidebar) && base::PathExists(sidebar)) {
        out.push_back(DetectedSource{&s, {arc::SourceProfile{"", ""}}});
        if (first_only) break;
      }
      continue;
    }
    if (arc::IsFirefoxFamily(s)) {
      std::vector<arc::SourceProfile> profiles =
          arc::MergeStoreProfiles(ExistingFirefoxProfiles(root), ExistingFirefoxProfiles(ResolveSourceRoot(s, true)));
      if (!profiles.empty()) {
        out.push_back(DetectedSource{&s, std::move(profiles)});
        if (first_only) break;
      }
      continue;
    }
    if (arc::IsSafariFamily(s)) {
      if (SafariDirExists(root)) {
        out.push_back(DetectedSource{&s, {arc::SourceProfile{"", "Default"}}});
        if (first_only) break;
      }
      continue;
    }
    const base::FilePath user_data = SourceUserDataDir(s, root);
    if (base::IsLink(user_data) || !base::DirectoryExists(user_data)) continue;
    std::vector<arc::SourceProfile> profiles = ExistingProfiles(s, user_data);
    if (!profiles.empty()) {
      out.push_back(DetectedSource{&s, std::move(profiles)});
      if (first_only) break;
    }
  }
  return out;
}

base::ListValue EncodeDetectedSources(const std::vector<DetectedSource>& detected) {
  base::ListValue list;
  for (const DetectedSource& d : detected) {
    base::ListValue profs;
    for (const arc::SourceProfile& p : d.profiles) {
      profs.Append(base::DictValue().Set("id", p.dir).Set("name", p.name));
    }
    list.Append(base::DictValue()
                    .Set("id", d.source->id)
                    .Set("name", d.source->name)
                    .Set("family", arc::SourceFamilyName(*d.source))
                    .Set("hasArcData", d.source->has_arc_proprietary)
                    .Set("keychainService", d.source->mac_keychain_service)
                    .Set("profiles", std::move(profs)));
  }
  return list;
}

std::vector<arc::Pref> ReadSafePrefs(const base::FilePath& profile_path) {
  std::vector<arc::Pref> prefs;
  const base::FilePath pref_file = profile_path.Append(FILE_PATH_LITERAL("Preferences"));
  if (base::IsLink(pref_file)) return prefs;
  if (auto parsed = ReadArcJson(pref_file)) {
    prefs = arc::ParsePreferences(*parsed);
    std::erase_if(prefs, [](const arc::Pref& p) {  // a real local folder, no link
      const base::FilePath dir = base::FilePath::FromUTF8Unsafe(p.value.string);
      return p.kind == arc::PrefKind::kDirectory &&
             (!dir.IsAbsolute() || dir.ReferencesParent() || base::IsLink(dir) || !base::DirectoryExists(dir));
    });
  }
  return prefs;
}

// Blocking: reads `source`'s files (`source == nullptr`: auto-detect installed Chromium-family browsers).
std::unique_ptr<ZanArcImport::Scan> ReadScan(const arc::BrowserSource* source,
                                             base::FilePath custom_root,
                                             std::string profile_dir,
                                             bool detect_sources,
                                             bool quiet,
                                             bool extras,
                                             arc::Kinds kinds) {
  base::ListValue detected_list;
  std::string profile_name;
  if (detect_sources && custom_root.empty()) {
    const std::vector<DetectedSource> detected = DetectSources(quiet);
    if (!quiet) detected_list = EncodeDetectedSources(detected);
    if (!source) {
      if (detected.empty()) return nullptr;
      source = detected.front().source.get();
      if (!detected.front().profiles.empty()) {
        profile_dir = detected.front().profiles.front().dir;
        profile_name = detected.front().profiles.front().name;
      }
    } else if (!source->has_arc_proprietary) {
      for (const DetectedSource& d : detected) {
        if (d.source == source) {
          for (const arc::SourceProfile& p : d.profiles) {
            if (p.dir == profile_dir) profile_name = p.name;
          }
          if (profile_dir.empty() && !d.profiles.empty()) {
            profile_dir = d.profiles.front().dir;
            profile_name = d.profiles.front().name;
          }
        }
      }
    }
  }
  if (!source) source = &arc::DefaultSource();
  base::FilePath root = custom_root.empty() ? ResolveSourceRoot(*source) : custom_root;
  if (root.empty() || base::IsLink(root)) return nullptr;

  auto scan = std::make_unique<ZanArcImport::Scan>();
  scan->source = source;
  scan->root = root;
  scan->detected_sources = std::move(detected_list);

  if (source->has_arc_proprietary) {
    std::optional<arc::Json> sidebar = ReadArcJson(root.Append(FILE_PATH_LITERAL("StorableSidebar.json")));
    if (!sidebar) return nullptr;
    scan->plan = arc::ParseSidebar(*sidebar);
    scan->assets = arc::assets::Read(root, *sidebar, kinds, Decode);
    if (auto archive = ReadArcJson(root.Append(FILE_PATH_LITERAL("StorableArchiveItems.json")))) {
      arc::AddArchive(*archive, scan->plan);
    }
    // Every Arc profile's bookmarks ("Default", "Profile 1", ...: a fixed order).
    const base::FilePath user_data = SourceUserDataDir(*source, root);
    std::vector<base::FilePath> profiles;
    base::FileEnumerator dirs(user_data, false, base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = dirs.Next(); !p.empty(); p = dirs.Next()) {
      const std::string name = p.BaseName().AsUTF8Unsafe();
      if (name == "Default" || name.starts_with("Profile ")) profiles.push_back(p);
    }
    std::sort(profiles.begin(), profiles.end());
    std::set<std::string> seen;
    for (const base::FilePath& p : profiles) {
      if (auto marks = ReadArcJson(p.Append(FILE_PATH_LITERAL("Bookmarks")))) {
        arc::AddBookmarks(*marks, seen, scan->bookmarks);
      }
    }
    scan->prefs = ReadSafePrefs(user_data.Append(FILE_PATH_LITERAL("Default")));
    if (extras) scan->extras = ReadArcExtras(*source, root, "", quiet, &scan->ext_profiles);
    return scan;
  }

  if (arc::IsFirefoxFamily(*source)) {
    if (!profile_dir.empty() && !arc::IsSafeProfileDir(profile_dir)) return nullptr;
    std::vector<arc::SourceProfile> ff_profiles = ExistingFirefoxProfiles(root);
    if (custom_root.empty()) {
      ff_profiles =
          arc::MergeStoreProfiles(std::move(ff_profiles), ExistingFirefoxProfiles(ResolveSourceRoot(*source, true)));
    }
    if (profile_dir.empty() && !ff_profiles.empty()) {
      profile_dir = ff_profiles.front().dir;
      profile_name = ff_profiles.front().name;
    }
    if (custom_root.empty() && arc::IsStoreProfile(profile_dir)) {
      root = ResolveSourceRoot(*source, true);
      if (root.empty() || base::IsLink(root)) return nullptr;
      scan->root = root;
    }
    const base::FilePath profile_path = ResolveFirefoxProfileDir(root, profile_dir);
    if (profile_path.empty()) return nullptr;
    if (profile_name.empty()) {
      for (const arc::SourceProfile& p : ff_profiles) {
        if (p.dir == profile_dir) profile_name = p.name;
      }
    }
    scan->profile_dir = profile_dir;
    scan->profile_name = profile_name.empty() ? (profile_dir.empty() ? "Default" : profile_dir) : profile_name;
    if (!quiet) {
      FirefoxBookmarksRead bm = ReadFirefoxBookmarks(root, profile_dir);
      scan->bookmarks = std::move(bm.bookmarks);
      scan->bookmarks_error = std::move(bm.error);
      if (arc::HasZenWorkspaces(*source)) {
        ZenWorkspacesRead zw = ReadZenWorkspaces(root, profile_dir, Decode);
        scan->plan = std::move(zw.plan);
        scan->assets.icons = std::move(zw.icons);
        scan->spaces_error = std::move(zw.error);
      }
    }
    if (extras) scan->extras = ReadArcExtras(*source, root, profile_dir, quiet);
    return scan;
  }

  if (arc::IsSafariFamily(*source)) {
    if (!SafariDirExists(root)) return nullptr;
    scan->profile_dir.clear();
    scan->profile_name = "Default";
    SafariBookmarksRead bm = ReadSafariBookmarks(root);
    scan->bookmarks = std::move(bm.bookmarks);
    scan->bookmarks_error = std::move(bm.error);
    if (extras) scan->extras = ReadArcExtras(*source, root, "", quiet, nullptr, bm.permission_denied);
    const std::string* hist_err = scan->extras.FindString("historyError");
    const bool hist_denied = hist_err && *hist_err == "history_permission_denied";
    const int hist_count = scan->extras.FindInt("history").value_or(0);
    scan->full_disk_access_required =
        arc::SafariNeedsFullDiskAccess(bm.permission_denied, hist_denied, scan->bookmarks.size(), hist_count);
    return scan;
  }

  // Non-Arc Chromium browser: read only the chosen profile (Opera may also store profile files directly in root).
  if (profile_dir.empty() && !source->allow_root_profile) profile_dir = "Default";
  if (!profile_dir.empty() && !arc::IsSafeProfileDir(profile_dir)) return nullptr;
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, profile_dir);
  if (base::IsLink(user_data) || base::IsLink(profile_path) || !base::DirectoryExists(profile_path)) return nullptr;
  scan->profile_dir = profile_dir;
  if (profile_name.empty()) {
    for (const arc::SourceProfile& p : ExistingProfiles(*source, user_data)) {
      if (p.dir == profile_dir) profile_name = p.name;
    }
  }
  scan->profile_name = profile_name.empty() ? (profile_dir.empty() ? "Default" : profile_dir) : profile_name;
  std::set<std::string> seen;
  const base::FilePath bm_file = profile_path.Append(FILE_PATH_LITERAL("Bookmarks"));
  if (!base::IsLink(bm_file)) {
    if (auto marks = ReadArcJson(bm_file)) arc::AddBookmarks(*marks, seen, scan->bookmarks);
  }
  scan->prefs = ReadSafePrefs(profile_path);
  if (kinds.search_engines && !quiet) {
    scan->search_engines_error = ReadChromiumSearchEngines(*source, root, profile_dir, scan->assets.engines);
  }
  if (extras) scan->extras = ReadArcExtras(*source, root, profile_dir, quiet, &scan->ext_profiles);
  return scan;
}

void LookFor(const arc::BrowserSource* source,
             base::FilePath custom_root,
             std::string profile_dir,
             bool detect_sources,
             bool quiet,
             bool extras,
             arc::Kinds kinds,
             base::OnceCallback<void(std::unique_ptr<ZanArcImport::Scan>)> then) {
  auto [posted, rejected] = base::SplitOnceCallback(std::move(then));
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE,
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadScan, source, std::move(custom_root), std::move(profile_dir), detect_sources, quiet,
                         extras, kinds),
          std::move(posted))) {
    std::move(rejected).Run(nullptr);
  }
}

base::Value PrefValue(const arc::Json& j) {
  base::ListValue list;
  for (const arc::Json& item : j.items) list.Append(item.string);
  return j.type == JsonType::kList     ? base::Value(std::move(list))
         : j.type == JsonType::kBool   ? base::Value(j.boolean)
         : j.type == JsonType::kNumber ? base::Value(static_cast<int>(j.number))
                                       : base::Value(j.string);
}

// Bookmarks not yet bookmarked anywhere, under Other bookmarks > `folder_name`: how many (-1: not loaded).
int ImportBookmarks(bookmarks::BookmarkModel* model,
                    const std::vector<arc::Bookmark>& marks,
                    const std::string& folder_name) {
  if (marks.empty()) return 0;
  if (!model || !model->loaded()) return -1;
  auto folder = [model](const BookmarkNode* parent,
                        const std::u16string& title) -> const BookmarkNode* {
    for (const auto& child : parent->children()) {
      if (child->is_folder() && child->GetTitle() == title) return child.get();
    }
    return model->AddFolder(parent, parent->children().size(), title);
  };
  const std::u16string root_title = base::UTF8ToUTF16(folder_name);
  const BookmarkNode* top = nullptr;
  int added = 0;
  for (const arc::Bookmark& mark : marks) {
    const GURL url(mark.url);
    if (url.is_valid() && !model->IsBookmarked(url)) {
      const BookmarkNode* parent = top = top ? top : folder(model->other_node(), root_title);
      for (const std::string& name : mark.path) parent = folder(parent, base::UTF8ToUTF16(name));
      model->AddURL(parent, parent->children().size(), base::UTF8ToUTF16(mark.title), url);
      ++added;
    }
  }
  return added;
}

// `{"__ops": {a: {"upsert": x}, b: {"upsert": y}}}`, empty lists left out.
base::DictValue Upserts(const char* a, base::ListValue x, const char* b = "",
                        base::ListValue y = base::ListValue()) {
  base::DictValue ops;
  if (!x.empty()) ops.Set(a, base::DictValue().Set("upsert", std::move(x)));
  if (!y.empty()) ops.Set(b, base::DictValue().Set("upsert", std::move(y)));
  return base::DictValue().Set("__ops", std::move(ops));
}

void Answer(ZanArcImport::ReplyCallback reply, std::unique_ptr<ZanArcImport::Scan> scan) {
  if (!scan) {
    std::move(reply).Run(false, base::Value("arc_not_found"));
    return;
  }
  const arc::Plan& plan = scan->plan;
  auto n = [](size_t v) { return static_cast<int>(v); };
  base::DictValue counts = std::move(scan->extras);
  counts.Merge(base::DictValue()
                   .Set("sourceId", scan->source->id)
                   .Set("sourceName", scan->source->name)
                   .Set("family", arc::SourceFamilyName(*scan->source))
                   .Set("profile", scan->profile_dir)
                   .Set("profileName", scan->profile_name)
                   .Set("hasArcData", scan->source->has_arc_proprietary)
                   .Set("keychainService", scan->source->mac_keychain_service)
                   .Set("spaces", n(plan.spaces.size())).Set("pinned", n(plan.pinned))
                   .Set("favorites", n(plan.favorites.size()))
                   .Set("archived", n(plan.today + plan.archived.size()))
                   .Set("bookmarks", n(scan->bookmarks.size()))
                   .Set("settings", n(scan->prefs.size())));
  if (!scan->bookmarks_error.empty()) counts.Set("bookmarksError", scan->bookmarks_error);
  if (!scan->spaces_error.empty()) counts.Set("spacesError", scan->spaces_error);
  if (!scan->search_engines_error.empty()) counts.Set("searchEnginesError", scan->search_engines_error);
  if (scan->full_disk_access_required) counts.Set("fullDiskAccessRequired", true);
  if (!scan->detected_sources.empty()) counts.Set("sources", std::move(scan->detected_sources));
  scan->assets.Count(counts);
  std::move(reply).Run(true, base::Value(std::move(counts)));
}

void Finish(scoped_refptr<Receipt> state, ZanArcImport::ReplyCallback reply) {
  const bool ok = !state->data.contains("error");
  std::move(reply).Run(ok, base::Value(std::move(state->data)));
}

// Record each failure separately: two independent writes can fail differently.
void Failed(base::DictValue& receipt, const std::string& key, const std::string& error) {
  receipt.Set(key, 0);
  receipt.EnsureList("failed")->Append(key);
  receipt.EnsureDict("errors")->Set(key, error.empty() ? "import_failed" : error);
  receipt.Set("error", error);
}

void Written(scoped_refptr<Receipt> state, base::RepeatingClosure done, std::vector<std::string> counts, bool ok,
             uint64_t, std::string error, base::DictValue applied) {
  if (ok) arc::assets::RecordInserted(applied, state->data);
  if (!ok) {
    for (const auto& key : counts) Failed(state->data, key, error);
  }
  done.Run();
}

// After the Spaces: folders + archive, Favorites apart (a full row holds back nothing); none if Spaces were refused.
void WriteRest(base::WeakPtr<Profile> profile, uintptr_t origin, std::string profile_id,
               base::DictValue own, base::DictValue favs, bool has_favs, scoped_refptr<Receipt> state,
               ZanArcImport::ReplyCallback reply, bool ok, uint64_t, std::string error, base::DictValue applied) {
  if (ok) arc::assets::RecordInserted(applied, state->data);
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  if (!ok || !store || !profile || profile->ShutdownStarted()) {
    for (const char* key : {"spaces", "pinned", "favorites", "archived", "boosts", "atcRules"}) {
      if (ok && (std::string_view(key) == "spaces" || std::string_view(key) == "atcRules")) continue;
      Failed(state->data, key, ok ? (store ? "profile_not_ready" : "store_unavailable") : error);
    }
    Finish(state, std::move(reply));
    return;
  }
  const auto* ops = own.FindDict("__ops");
  const bool has_own = ops && !ops->empty();
  if (!has_own && !has_favs) return Finish(state, std::move(reply));
  base::RepeatingClosure done =
      base::BarrierClosure(static_cast<size_t>(has_favs) + has_own, base::BindOnce(&Finish, state, std::move(reply)));
  if (has_own) {
    std::vector<std::string> keys;
    if (ops->contains("folders")) keys.emplace_back("pinned");
    if (ops->contains("boosts")) keys.emplace_back("boosts");
    if (ops->contains("archivedTabs")) keys.emplace_back("archived");
    store->WriteProfile(profile_id, std::move(own), origin, base::BindOnce(&Written, state, done, std::move(keys)));
  }
  if (has_favs && (!profile || profile->ShutdownStarted())) {
    Failed(state->data, "favorites", "profile_not_ready");
    done.Run();
  } else if (has_favs) {
    store->WriteProfile(profile_id, std::move(favs), origin,
                        base::BindOnce(&Written, state, done, std::vector<std::string>{"favorites"}));
  }
}

}  // namespace

ZanArcImport::ZanArcImport(base::RepeatingClosure on_progress) : on_progress_(std::move(on_progress)) {}

ZanArcImport::~ZanArcImport() {
  ClearDialog();
}

void ZanArcImport::ClearDialog() {
  if (dialog_) dialog_->ListenerDestroyed();
  dialog_.reset();
}

void ZanArcImport::ProfileChanged(Profile* active) {
  active_profile_ = active ? active->GetWeakPtr() : base::WeakPtr<Profile>();
  source_id_.clear();
  source_profile_ = {};
  source_ = &arc::DefaultSource();
  source_profile_dir_.clear();
  custom_root_ = false;
  root_ = {};
  preview_.clear();
  preview_ext_profiles_.clear();
  if (pick_reply_) FileSelectionCanceled();
}

void ZanArcImport::Replied(bool is_run, ReplyCallback reply, bool ok, const base::Value& result) {
  busy_ = false;
  // Switching away invalidates previews. A returning run still belongs to its original live instance.
  if (!arc::CanReply(is_run, active_profile_.get(), source_profile_.get(), run_profile_.get())) {
    std::move(reply).Run(false, base::Value("profile_not_ready"));
    return;
  }
  std::move(reply).Run(ok, result);
}

void ZanArcImport::Scanned(ReplyCallback reply, std::unique_ptr<Scan> scan) {
  if (source_profile_ && !source_profile_->ShutdownStarted() && scan) {
    source_ = scan->source;
    source_profile_dir_ = scan->profile_dir;
    root_ = scan->root;
    preview_ext_profiles_ = std::move(scan->ext_profiles);
    if (const auto* list = scan->extras.FindList("extensions")) {
      for (const auto& item : *list) {
        if (const auto* id = item.GetDict().FindString("id")) preview_.insert(*id);
      }
    }
  }
  Answer(std::move(reply), std::move(scan));
}

void ZanArcImport::Handle(const std::string& method, const base::DictValue& params, Profile* profile,
                          const std::string& profile_id,
                          const base::ListValue& favorites, gfx::NativeWindow window,
                          content::WebContents* contents, ReplyCallback reply,
                          OpenTabsWriter open_tabs_writer) {
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  const bool busy =
      busy_ || (method == "arcImportExtensions" && (updating_extensions_ || copying_extension_data_.in_flight));
  if (busy || !store || !g_browser_process || g_browser_process->IsShuttingDown() ||
      !profile || profile->ShutdownStarted()) {
    std::move(reply).Run(false, base::Value(busy ? "busy" : "unavailable"));
    return;
  }
  if (profile_id != source_id_ || source_profile_.get() != profile) {
    ProfileChanged(profile);
    source_id_ = profile_id;
    source_profile_ = profile->GetWeakPtr();
  }
  busy_ = true;
  reply = base::BindOnce(&ZanArcImport::Replied, weak_factory_.GetWeakPtr(), method == "arcImportRun",
                         std::move(reply));
  if (method == "arcImportScan") {
    preview_.clear();
    preview_ext_profiles_.clear();
    const bool quiet = params.FindBool("quiet").value_or(false);
    const std::string* req_src = params.FindString("source");
    const std::string* req_prof = params.FindString("profile");
    const arc::BrowserSource* target = nullptr;
    std::string profile_dir;
    if (req_src && !req_src->empty()) {
      target = arc::FindSource(*req_src);
      if (!target) {
        std::move(reply).Run(false, base::Value("unknown_source"));
        return;
      }
      if (req_prof && !req_prof->empty()) {
        if (!arc::IsSafeProfileDir(*req_prof)) {
          std::move(reply).Run(false, base::Value("invalid_profile"));
          return;
        }
        profile_dir = *req_prof;
      }
      custom_root_ = false;
      root_ = {};
    } else if (custom_root_) {
      target = &arc::DefaultSource();
    }
    Look(target, std::move(profile_dir), !custom_root_, quiet,
         base::BindOnce(&ZanArcImport::Scanned, weak_factory_.GetWeakPtr(), std::move(reply)), true);
  } else if (method == "arcImportRun") {
    const std::string* req_src = params.FindString("source");
    const std::string* req_prof = params.FindString("profile");
    const arc::BrowserSource* target = source_.get();
    std::string profile_dir = source_profile_dir_;
    if (req_src && !req_src->empty()) {
      target = arc::FindSource(*req_src);
      if (!target) {
        std::move(reply).Run(false, base::Value("unknown_source"));
        return;
      }
      profile_dir.clear();
    }
    if (req_prof && !req_prof->empty()) {
      if (!arc::IsSafeProfileDir(*req_prof)) {
        std::move(reply).Run(false, base::Value("invalid_profile"));
        return;
      }
      profile_dir = *req_prof;
    }
    if (target->has_arc_proprietary) profile_dir.clear();
    const auto selection = arc::FilterSelectionForSource(
        *target, arc::Select([&params](const char* key) { return params.FindBool(key); }));
    run_id_ = profile_id;
    run_profile_ = profile->GetWeakPtr();
    run_source_ = target;
    run_profile_dir_ = profile_dir;
    Begin(selection.core, selection.history, selection.passwords, selection.cookies, selection.local_storage,
          selection.indexed_db, selection.site_permissions, selection.addresses, selection.form_history,
          selection.open_tabs);
    run_open_tabs_writer_ = selection.open_tabs ? std::move(open_tabs_writer) : OpenTabsWriter();
    auto run = base::BindOnce(&ZanArcImport::Run, weak_factory_.GetWeakPtr(), selection.core, profile_id,
                              favorites.Clone(),
                              base::BindOnce(&ZanArcImport::AfterCore, weak_factory_.GetWeakPtr(), std::move(reply)));
    const base::FilePath custom = (custom_root_ && target->has_arc_proprietary) ? root_ : base::FilePath();
    auto start = base::BindOnce(&LookFor, target, custom, profile_dir, false, false, false, selection.core,
                                std::move(run));
    if (selection.core.search_engines) arc::assets::WithSearchLoaded(profile, std::move(start));
    else std::move(start).Run();
  } else if (method == "arcImportExtensions") {
    QueueExtensions(params, profile, std::move(reply));
  } else if (method == "setDefaultBrowser") {
    SetDefaultBrowser(std::move(reply));
  } else if (method == "arcImportOpenFullDiskAccess") {
    const bool opened = OpenSafariFullDiskAccessSettings();
    std::move(reply).Run(opened, base::Value(base::DictValue().Set("opened", opened)));
  } else if (method == "arcImportDismiss") {
    store->WriteProfile(profile_id, base::DictValue().Set(kCardDismissed, true), reinterpret_cast<uintptr_t>(this),
                        base::BindOnce([](ReplyCallback reply, bool ok, uint64_t, std::string error, base::DictValue) {
                          std::move(reply).Run(ok, ok ? base::Value(true) : base::Value(error));
                        }, std::move(reply)));
  } else {
    preview_.clear();
    preview_ext_profiles_.clear();
    ClearDialog();
    dialog_ = ui::SelectFileDialog::Create(this, std::make_unique<ChromeSelectFilePolicy>(contents));
    if (!dialog_) {
      std::move(reply).Run(false, base::Value("dialog_unavailable"));
      return;
    }
    pick_reply_ = std::move(reply);
    ui::SelectFileDialog::FileTypeInfo types;
    types.extensions = {{FILE_PATH_LITERAL("json")}};
    dialog_->SelectFile(ui::SelectFileDialog::SELECT_OPEN_FILE, u"Choose Arc's StorableSidebar.json",
                        base::FilePath(), &types, 1, base::FilePath::StringType(), window);
  }
}

void ZanArcImport::FileSelected(const ui::SelectedFileInfo& file, int) {
  ClearDialog();
  if (!pick_reply_) return;
  if (!source_profile_ || source_profile_->ShutdownStarted()) return FileSelectionCanceled();
  root_ = file.path().DirName();
  custom_root_ = true;
  source_ = &arc::DefaultSource();
  source_profile_dir_.clear();
  Look(&arc::DefaultSource(), "", false, false,
       base::BindOnce(&ZanArcImport::Scanned, weak_factory_.GetWeakPtr(), std::move(pick_reply_)), true);
}

void ZanArcImport::FileSelectionCanceled() {
  ClearDialog();
  if (pick_reply_) std::move(pick_reply_).Run(false, base::Value("pick_cancelled"));
}

void ZanArcImport::Look(const arc::BrowserSource* source,
                        std::string profile_dir,
                        bool detect_sources,
                        bool quiet,
                        base::OnceCallback<void(std::unique_ptr<Scan>)> then,
                        bool extras) {
  const arc::Kinds preview = source ? arc::PreviewKindsForSource(*source)
                                    : arc::PreviewKindsForSource(arc::DefaultSource());
  const base::FilePath custom = (custom_root_ && (!source || source->has_arc_proprietary)) ? root_ : base::FilePath();
  LookFor(source, custom, std::move(profile_dir), detect_sources, quiet, extras, preview, std::move(then));
}

void ZanArcImport::Run(arc::Kinds kinds, std::string profile_id,
                       base::ListValue favorites, ReplyCallback reply, std::unique_ptr<Scan> scan) {
  Profile* profile = run_profile_.get();
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  if (!scan || !profile || profile->ShutdownStarted() || !store) {
    std::move(reply).Run(false, base::Value(scan ? "profile_not_ready" : "arc_not_found"));
    return;
  }
  run_root_ = scan->root;
  arc::KeepOnly(kinds, scan->plan, scan->bookmarks, scan->prefs);
  const arc::Plan& plan = scan->plan;
  auto tab = [](const arc::Tab& t) {
    return base::DictValue().Set("id", t.id).Set("url", t.url).Set("title", t.title);
  };
  const double now = base::Time::Now().InMillisecondsFSinceUnixEpoch();
  base::ListValue spaces, folders, archived, favs;
  int pinned = 0;
  for (const arc::Space& space : plan.spaces) {
    base::DictValue sp = base::DictValue().Set("id", space.id).Set("name", space.name).Set("profileId", profile_id);
    base::ListValue points;
    for (const SpaceThemePoint& p : space.theme.points) {
      points.Append(base::DictValue().Set("x", p.x).Set("y", p.y).Set("color", p.color));
    }
    if (!points.empty()) {  // the shape updateSpaceTheme keeps
      sp.Set("theme", base::DictValue().Set("points", std::move(points)).Set("mode", space.theme.mode)
                          .Set("grain", space.theme.grain).Set("intensity", space.theme.intensity));
      sp.Set("accentColor", SpaceThemeAccent(space.theme));
    }
    scan->assets.SetIcon(space, sp);
    spaces.Append(std::move(sp));
    for (const arc::Folder& f : space.folders) {
      base::ListValue items;
      for (const arc::Tab& t : f.tabs) items.Append(tab(t));
      pinned += static_cast<int>(f.tabs.size());
      base::DictValue fd = base::DictValue()
                               .Set("id", f.id)
                               .Set("name", f.name)
                               .Set("spaceId", space.id)
                               .Set("collapsed", f.name != "Pinned")
                               .Set("items", std::move(items));
      if (!f.parent_id.empty()) fd.Set("parentId", f.parent_id);
      folders.Append(std::move(fd));
    }
  }
  for (const arc::Tab& t : plan.archived) {
    archived.Append(tab(t).Set("spaceId", t.space_id).Set("archivedAt", t.at_ms > 0 ? t.at_ms : now));
  }
  // Favorites: FavoriteIdForUrl's ids; new ones only take free slots (the store refuses past the cap).
  std::set<std::string> have;
  for (const base::Value& item : favorites) {
    const std::string* id = item.is_dict() ? item.GetDict().FindString("id") : nullptr;
    if (id) have.insert(*id);
  }
  size_t room = kMaxEssentialsPerProfile - std::min(favorites.size(), kMaxEssentialsPerProfile);
  for (const arc::Tab& t : plan.favorites) {
    const std::string id = arc::StableId("fav-", t.url);
    if (have.contains(id) || (room > 0 && room--)) favs.Append(tab(t).Set("id", id));
  }
  const int marks = ImportBookmarks(BookmarkModelFactory::GetForBrowserContext(profile), scan->bookmarks,
                                    arc::BookmarkFolderName(*scan->source));
  // Preferences: only over Zan's default value, of the same type and editable under policy.
  int applied = 0;
  PrefService* prefs = profile->GetPrefs();
  for (const arc::Pref& pref : prefs ? scan->prefs : std::vector<arc::Pref>()) {
    base::Value value = PrefValue(pref.value);
    const PrefService::Preference* current = prefs->FindPreference(pref.path);
    if (current && current->IsUserModifiable() && current->GetType() == value.type() &&
        current->IsDefaultValue()) {
      prefs->Set(pref.path, std::move(value));
      ++applied;
    }
  }
  auto n = [](size_t v) { return static_cast<int>(v); };
  auto state = base::MakeRefCounted<Receipt>(base::DictValue()
                                                 .Set("spaces", n(spaces.size())).Set("pinned", pinned)
                                                 .Set("favorites", n(favs.size())).Set("archived", n(archived.size()))
                                                 .Set("bookmarks", std::max(marks, 0)).Set("settings", applied));
  base::DictValue own = Upserts("folders", std::move(folders), "archivedTabs", std::move(archived));
  auto global = Upserts("spaces", std::move(spaces));
  const bool search_ok = scan->assets.Apply(profile, global, own, state->data);
  if (kinds.search_engines && !scan->search_engines_error.empty()) {
    Failed(state->data, "searchEngines", scan->search_engines_error);
    state->data.Set("searchEnginesError", scan->search_engines_error);
  } else if (!search_ok) {
    Failed(state->data, "searchEngines", "search_not_ready");
    state->data.Set("searchEnginesError", "search_not_ready");
  }
  if ((kinds.spaces || kinds.favorites) && !scan->spaces_error.empty()) {
    if (kinds.spaces) Failed(state->data, "spaces", scan->spaces_error);
    if (kinds.favorites) Failed(state->data, "favorites", scan->spaces_error);
    state->data.Set("spacesError", scan->spaces_error);
  }
  if (kinds.bookmarks && !scan->bookmarks_error.empty()) {
    Failed(state->data, "bookmarks", scan->bookmarks_error);
    state->data.Set("bookmarksError", scan->bookmarks_error);
  } else if (marks < 0) {
    Failed(state->data, "bookmarks", "bookmarks_not_ready");
    state->data.Set("bookmarksError", "bookmarks_not_ready");
  }
  const uintptr_t origin = reinterpret_cast<uintptr_t>(this);
  const bool has_favs = !favs.empty();
  ZanSharedStore::WriteCallback rest =
      base::BindOnce(&WriteRest, run_profile_, origin, profile_id, std::move(own), Upserts("favorites", std::move(favs)),
                     has_favs, state, std::move(reply));
  if (global.FindDict("__ops")->empty()) {
    std::move(rest).Run(true, 0, std::string(), base::DictValue());
  } else {
    store->WriteGlobal(std::move(global), origin, std::move(rest));
  }
}

}  // namespace zan
