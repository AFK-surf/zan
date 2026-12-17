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
#include "base/memory/ref_counted.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/select_file_policy/chrome_select_file_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"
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
  arc::assets::Assets assets;
  std::vector<arc::Bookmark> bookmarks;
  std::vector<arc::Pref> prefs;
  base::DictValue extras;  // history, extensions and platform capabilities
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

std::optional<arc::Json> ReadArcJson(const base::FilePath& path) {
  std::string text;
  return base::ReadFileToStringWithMaxSize(path, &text, arc::kMaxSourceBytes) ? Decode(text) : std::nullopt;
}

namespace {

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
std::unique_ptr<ZanArcImport::Scan> ReadScan(base::FilePath root, bool extras, arc::Kinds kinds) {
  root = root.empty() ? DefaultArcRoot() : root;
  std::optional<arc::Json> sidebar;
  if (!root.empty()) sidebar = ReadArcJson(root.Append(FILE_PATH_LITERAL("StorableSidebar.json")));
  if (!sidebar) return nullptr;
  auto scan = std::make_unique<ZanArcImport::Scan>();
  scan->root = root;
  scan->plan = arc::ParseSidebar(*sidebar);
  scan->assets = arc::assets::Read(root, *sidebar, kinds, Decode);
  if (auto archive = ReadArcJson(root.Append(FILE_PATH_LITERAL("StorableArchiveItems.json")))) {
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
    if (auto marks = ReadArcJson(p.Append(FILE_PATH_LITERAL("Bookmarks")))) {
      arc::AddBookmarks(*marks, seen, scan->bookmarks);
    }
  }
  if (auto prefs = ReadArcJson(user_data.Append(FILE_PATH_LITERAL("Default"))
                                   .Append(FILE_PATH_LITERAL("Preferences")))) {
    scan->prefs = arc::ParsePreferences(*prefs);
    std::erase_if(scan->prefs, [](const arc::Pref& p) {  // a real local folder, no link
      const base::FilePath dir = base::FilePath::FromUTF8Unsafe(p.value.string);
      return p.kind == arc::PrefKind::kDirectory &&
             (!dir.IsAbsolute() || dir.ReferencesParent() || base::IsLink(dir) || !base::DirectoryExists(dir));
    });
  }
  if (extras) scan->extras = ReadArcExtras(root);
  return scan;
}

void LookFor(base::FilePath root, bool extras, arc::Kinds kinds,
             base::OnceCallback<void(std::unique_ptr<ZanArcImport::Scan>)> then) {
  auto [posted, rejected] = base::SplitOnceCallback(std::move(then));
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&ReadScan, std::move(root), extras, kinds), std::move(posted))) {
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
  base::DictValue counts = std::move(scan->extras);
  counts.Merge(base::DictValue()
                   .Set("spaces", n(plan.spaces.size())).Set("pinned", n(plan.pinned))
                   .Set("favorites", n(plan.favorites.size()))
                   .Set("archived", n(plan.today + plan.archived.size()))
                   .Set("bookmarks", n(scan->bookmarks.size()))
                   .Set("settings", n(scan->prefs.size())));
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
  root_ = {};
  preview_.clear();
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
    root_ = scan->root;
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
                          content::WebContents* contents, ReplyCallback reply) {
  ZanSharedStore* store = ZanSharedStore::GetInstance();
  const bool busy = busy_ || (method == "arcImportExtensions" && updating_extensions_);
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
    Look(base::BindOnce(&ZanArcImport::Scanned, weak_factory_.GetWeakPtr(), std::move(reply)), true);
  } else if (method == "arcImportRun") {
    const auto selection = arc::Select([&params](const char* key) { return params.FindBool(key); });
    run_id_ = profile_id;
    run_profile_ = profile->GetWeakPtr();
    Begin(selection.core, selection.history, selection.passwords);
    auto run = base::BindOnce(&ZanArcImport::Run, weak_factory_.GetWeakPtr(), selection.core, profile_id,
                              favorites.Clone(),
                              base::BindOnce(&ZanArcImport::AfterCore, weak_factory_.GetWeakPtr(), std::move(reply)));
    auto start = base::BindOnce(&LookFor, root_, false, selection.core, std::move(run));
    if (selection.core.search_engines) arc::assets::WithSearchLoaded(profile, std::move(start));
    else std::move(start).Run();
  } else if (method == "arcImportExtensions") {
    QueueExtensions(params, profile, std::move(reply));
  } else if (method == "setDefaultBrowser") {
    SetDefaultBrowser(std::move(reply));
  } else if (method == "arcImportDismiss") {
    store->WriteProfile(profile_id, base::DictValue().Set(kCardDismissed, true), reinterpret_cast<uintptr_t>(this),
                        base::BindOnce([](ReplyCallback reply, bool ok, uint64_t, std::string error, base::DictValue) {
                          std::move(reply).Run(ok, ok ? base::Value(true) : base::Value(error));
                        }, std::move(reply)));
  } else {
    preview_.clear();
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
  Look(base::BindOnce(&ZanArcImport::Scanned, weak_factory_.GetWeakPtr(), std::move(pick_reply_)), true);
}

void ZanArcImport::FileSelectionCanceled() {
  ClearDialog();
  if (pick_reply_) std::move(pick_reply_).Run(false, base::Value("pick_cancelled"));
}

void ZanArcImport::Look(base::OnceCallback<void(std::unique_ptr<Scan>)> then, bool extras) {
  arc::Kinds preview;
  preview.boosts = preview.atc_rules = preview.search_engines = true;
  LookFor(root_, extras, preview, std::move(then));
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
  base::DictValue own = Upserts("folders", std::move(folders), "archivedTabs", std::move(archived));
  auto global = Upserts("spaces", std::move(spaces));
  if (!scan->assets.Apply(profile, global, own, state->data))
    Failed(state->data, "searchEngines", "search_not_ready");
  if (marks < 0) {
    Failed(state->data, "bookmarks", "bookmarks_not_ready");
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
