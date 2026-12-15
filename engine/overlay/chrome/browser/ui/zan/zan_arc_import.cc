#include "chrome/browser/ui/zan/zan_arc_import.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/memory/ref_counted.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/select_file_policy/chrome_select_file_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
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
  base::FilePath root;
  arc::Plan plan;
  std::vector<arc::Bookmark> bookmarks;
  std::vector<arc::Pref> prefs;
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

std::optional<arc::Json> ReadJson(const base::FilePath& path) {
  std::string text;
  std::optional<base::Value> value;
  if (base::ReadFileToStringWithMaxSize(path, &text, arc::kMaxSourceBytes)) {
    value = base::JSONReader::Read(text, base::JSON_PARSE_RFC, arc::kMaxJsonDepth);
  }
  arc::Json out;
  size_t budget = arc::kMaxJsonNodes;
  return value && ToJson(*value, out, budget) ? std::optional<arc::Json>(std::move(out))
                                               : std::nullopt;
}

base::FilePath DefaultArcRoot() {
#if BUILDFLAG(IS_MAC)
  return base::GetHomeDir().Append("Library/Application Support/Arc");
#elif BUILDFLAG(IS_WIN)
  // The Store package (TheBrowserCompany.Arc_<publisher id>), else %LOCALAPPDATA%\Arc.
  base::FilePath local;
  if (!base::PathService::Get(base::DIR_LOCAL_APP_DATA, &local)) return {};
  base::FileEnumerator packages(local.Append(L"Packages"), false,
                                base::FileEnumerator::DIRECTORIES, L"TheBrowserCompany.Arc_*");
  for (base::FilePath p = packages.Next(); !p.empty(); p = packages.Next()) {
    if (base::PathExists(p.Append(L"LocalCache\\Local\\Arc\\StorableSidebar.json"))) {
      return p.Append(L"LocalCache\\Local\\Arc");
    }
  }
  return local.Append(L"Arc");
#else
  return {};
#endif
}

// Blocking: reads Arc's files under `root` (Arc's own place when empty).
std::unique_ptr<ZanArcImport::Scan> ReadScan(base::FilePath root) {
  root = root.empty() ? DefaultArcRoot() : root;
  std::optional<arc::Json> sidebar;
  if (!root.empty()) sidebar = ReadJson(root.Append(FILE_PATH_LITERAL("StorableSidebar.json")));
  if (!sidebar) return nullptr;
  auto scan = std::make_unique<ZanArcImport::Scan>();
  scan->root = root;
  scan->plan = arc::ParseSidebar(*sidebar);
  if (auto archive = ReadJson(root.Append(FILE_PATH_LITERAL("StorableArchiveItems.json")))) {
    arc::AddArchive(*archive, scan->plan);
  }
  // Every Arc profile's bookmarks ("Default", "Profile 1", ...: a fixed order).
  const base::FilePath user_data = root.Append(FILE_PATH_LITERAL("User Data"));
  std::vector<base::FilePath> profiles;
  base::FileEnumerator dirs(user_data, false, base::FileEnumerator::DIRECTORIES);
  for (base::FilePath p = dirs.Next(); !p.empty(); p = dirs.Next()) {
    const std::string name = p.BaseName().AsUTF8Unsafe();
    if (name == "Default" || name.starts_with("Profile ")) profiles.push_back(p);
  }
  std::sort(profiles.begin(), profiles.end());
  std::set<std::string> seen;
  for (const base::FilePath& p : profiles) {
    if (auto marks = ReadJson(p.Append(FILE_PATH_LITERAL("Bookmarks")))) {
      arc::AddBookmarks(*marks, seen, scan->bookmarks);
    }
  }
  if (auto prefs = ReadJson(user_data.Append(FILE_PATH_LITERAL("Default"))
                                .Append(FILE_PATH_LITERAL("Preferences")))) {
    scan->prefs = arc::ParsePreferences(*prefs);
    std::erase_if(scan->prefs, [](const arc::Pref& p) {  // a real local folder, no link
      const base::FilePath dir = base::FilePath::FromUTF8Unsafe(p.value.string);
      return p.kind == arc::PrefKind::kDirectory &&
             (!dir.IsAbsolute() || dir.ReferencesParent() || base::IsLink(dir) || !base::DirectoryExists(dir));
    });
  }
  return scan;
}

base::Value PrefValue(const arc::Json& j) {
  base::ListValue list;
  for (const arc::Json& item : j.items) list.Append(item.string);
  return j.type == JsonType::kList     ? base::Value(std::move(list))
         : j.type == JsonType::kBool   ? base::Value(j.boolean)
         : j.type == JsonType::kNumber ? base::Value(static_cast<int>(j.number))
                                       : base::Value(j.string);
}

// Bookmarks not yet bookmarked anywhere, under Other bookmarks > "Imported from Arc": how many (-1: not loaded).
int ImportBookmarks(bookmarks::BookmarkModel* model, const std::vector<arc::Bookmark>& marks) {
  if (marks.empty()) return 0;
  if (!model || !model->loaded()) return -1;
  auto folder = [model](const BookmarkNode* parent,
                        const std::u16string& title) -> const BookmarkNode* {
    for (const auto& child : parent->children()) {
      if (child->is_folder() && child->GetTitle() == title) return child.get();
    }
    return model->AddFolder(parent, parent->children().size(), title);
  };
  const BookmarkNode* top = nullptr;
  int added = 0;
  for (const arc::Bookmark& mark : marks) {
    const GURL url(mark.url);
    if (url.is_valid() && !model->IsBookmarked(url)) {
      const BookmarkNode* parent = top = top ? top : folder(model->other_node(), u"Imported from Arc");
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
  std::move(reply).Run(true, base::Value(base::DictValue()
                                             .Set("spaces", n(plan.spaces.size())).Set("pinned", n(plan.pinned))
                                             .Set("favorites", n(plan.favorites.size()))
                                             .Set("archived", n(plan.today + plan.archived.size()))
                                             .Set("bookmarks", n(scan->bookmarks.size()))
                                             .Set("settings", n(scan->prefs.size()))));
}

void Finish(scoped_refptr<Receipt> state, ZanArcImport::ReplyCallback reply) {
  const bool ok = !state->data.contains("error");
  std::move(reply).Run(ok, base::Value(std::move(state->data)));
}

// A write refused: its counts are not shown as come over.
void Written(scoped_refptr<Receipt> state, base::RepeatingClosure done, std::vector<std::string> counts, bool ok,
             uint64_t, std::string error, base::DictValue) {
  for (const std::string& key : ok ? std::vector<std::string>() : counts) state->data.Set(key, 0);
  if (!ok) state->data.Set("error", error);
  done.Run();
}

// After the Spaces: folders + archive, Favorites apart (a full row holds back nothing); none if Spaces were refused.
void WriteRest(uintptr_t origin, std::string profile_id, base::DictValue own, base::DictValue favs, bool has_favs,
               scoped_refptr<Receipt> state, ZanArcImport::ReplyCallback reply, bool ok, uint64_t,
               std::string error, base::DictValue) {
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  if (!ok || !store) {
    for (const char* key : {"spaces", "pinned", "favorites", "archived"}) state->data.Set(key, 0);
    state->data.Set("error", ok ? std::string("store_unavailable") : error);
    Finish(state, std::move(reply));
    return;
  }
  base::RepeatingClosure done =
      base::BarrierClosure(has_favs ? 2 : 1, base::BindOnce(&Finish, state, std::move(reply)));
  store->WriteProfile(profile_id, std::move(own), origin,
                      base::BindOnce(&Written, state, done, std::vector<std::string>{"pinned", "archived"}));
  if (has_favs) {
    store->WriteProfile(profile_id, std::move(favs), origin,
                        base::BindOnce(&Written, state, done, std::vector<std::string>{"favorites"}));
  }
}

}  // namespace

ZanArcImport::ZanArcImport() = default;

ZanArcImport::~ZanArcImport() {
  ClearDialog();
}

void ZanArcImport::ClearDialog() {
  if (dialog_) dialog_->ListenerDestroyed();
  dialog_.reset();
}

void ZanArcImport::Handle(const std::string& method, const base::DictValue& params, Profile* profile,
                          const std::string& profile_id,
                          const base::ListValue& favorites, gfx::NativeWindow window,
                          content::WebContents* contents, ReplyCallback reply) {
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  if (!store) {
    std::move(reply).Run(false, base::Value("unavailable"));
  } else if (method == "arcImportScan") {
    Look(base::BindOnce(&Answer, std::move(reply)));
  } else if (method == "arcImportRun") {  // looks again: nothing kept from an earlier look
    auto want = [&params](const char* key) { return params.FindBool(key).value_or(true); };  // all by default
    const arc::Kinds kinds{want("spaces"), want("favorites"), want("bookmarks"), want("archive"), want("settings")};
    Look(base::BindOnce(&ZanArcImport::Run, weak_factory_.GetWeakPtr(), kinds, profile->GetPath(), profile_id,
                        favorites.Clone(), std::move(reply)));
  } else if (method == "arcImportDismiss") {
    store->WriteProfile(profile_id, base::DictValue().Set(kCardDismissed, true), reinterpret_cast<uintptr_t>(this),
                        base::BindOnce([](ReplyCallback reply, bool ok, uint64_t, std::string error, base::DictValue) {
                          std::move(reply).Run(ok, ok ? base::Value(true) : base::Value(error));
                        }, std::move(reply)));
  } else if (pick_reply_) {
    std::move(reply).Run(false, base::Value("busy"));
  } else {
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
  root_ = file.path().DirName();  // this window's later looks read there
  if (pick_reply_) Look(base::BindOnce(&Answer, std::move(pick_reply_)));
}

void ZanArcImport::FileSelectionCanceled() {
  ClearDialog();
  if (pick_reply_) std::move(pick_reply_).Run(false, base::Value("pick_cancelled"));
}

void ZanArcImport::Look(base::OnceCallback<void(std::unique_ptr<Scan>)> then) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&ReadScan, root_), std::move(then));
}

void ZanArcImport::Run(arc::Kinds kinds, base::FilePath profile_path, std::string profile_id,
                       base::ListValue favorites, ReplyCallback reply, std::unique_ptr<Scan> scan) {
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  Profile* profile = pm ? pm->GetProfileByPath(profile_path) : nullptr;
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  if (!scan || !profile || !store) {
    std::move(reply).Run(false, base::Value(scan ? "profile_not_ready" : "arc_not_found"));
    return;
  }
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
    spaces.Append(std::move(sp));
    for (const arc::Folder& f : space.folders) {
      base::ListValue items;
      for (const arc::Tab& t : f.tabs) items.Append(tab(t));
      pinned += static_cast<int>(f.tabs.size());
      folders.Append(base::DictValue().Set("id", f.id).Set("name", f.name).Set("spaceId", space.id)
                         .Set("collapsed", f.name != "Pinned").Set("items", std::move(items)));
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
  const int marks = ImportBookmarks(BookmarkModelFactory::GetForBrowserContext(profile), scan->bookmarks);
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
  // The empty tab's card is put away with a whole import (not while bookmarks wait for their model).
  base::DictValue own = Upserts("folders", std::move(folders), "archivedTabs", std::move(archived));
  if (marks >= 0) own.Set(kCardDismissed, true);
  if (marks < 0) state->data.Set("error", "bookmarks_not_ready");
  const uintptr_t origin = reinterpret_cast<uintptr_t>(this);
  const bool has_favs = !favs.empty();
  ZanSharedStore::WriteCallback rest =
      base::BindOnce(&WriteRest, origin, profile_id, std::move(own), Upserts("favorites", std::move(favs)),
                     has_favs, state, std::move(reply));
  if (spaces.empty()) {
    std::move(rest).Run(true, 0, std::string(), base::DictValue());
  } else {
    store->WriteGlobal(Upserts("spaces", std::move(spaces)), origin, std::move(rest));
  }
}

}  // namespace zan
