#include "chrome/browser/ui/zan/zan_arc_import_proprietary.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/search_engines/template_url_service_factory.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#include "components/search_engines/template_url.h"
#include "components/search_engines/template_url_data.h"
#include "components/search_engines/template_url_service.h"
#include "sql/database.h"
#include "sql/sqlite_result_code_values.h"
#include "sql/statement.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace zan::arc::assets {
namespace {

using Path = base::FilePath;

struct Source {
  Path root;
#if BUILDFLAG(IS_MAC)
  base::File directory;
#endif

  std::string ReadText(const Path& path, bool boost) const;
};

std::string Source::ReadText(const Path& path, bool boost) const {
#if BUILDFLAG(IS_MAC)
  // Anchor at the selected directory. Its ancestors may be aliases (/var,
  // /tmp), but no descendant may be a symlink, even after enumeration.
  Path relative;
  if (!root.AppendRelativePath(path, &relative) || relative.IsAbsolute() || relative.ReferencesParent()) return {};
  int fd = openat(directory.GetPlatformFile(), relative.value().c_str(),
                  O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW_ANY);
  if (fd < 0) return {};
  base::File file(fd);
  struct stat info;
  if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) return {};
  const int64_t size = info.st_size;
#else
  if (base::IsLink(path)) return {};
  base::File file(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid() || base::IsLink(path)) return {};
  const int64_t size = file.GetLength();
#endif
  if (size <= 0 || size > static_cast<int64_t>(kMaxSourceBytes) ||
      (boost && !BoostFile(path.BaseName().AsUTF8Unsafe(), false, size))) return {};
  std::string text(static_cast<size_t>(size), '\0');
  if (!file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(text)) || !base::IsStringUTF8(text)) return {};
  return text;
}

void ReadBoosts(const Source& source, Decode decode, Boosts& out) {
  const Path dir = source.root.AppendASCII("boosts");
  if (base::IsLink(dir)) return;
  base::FileEnumerator children(dir, false, base::FileEnumerator::DIRECTORIES);
  std::set<Path> dirs;
  for (size_t i = 0; i < kMaxBoostDirs; ++i) {
    Path child = children.Next();
    if (child.empty()) break;
    if (!base::IsLink(child)) dirs.insert(child);
  }
  size_t bytes = 0;
  for (const Path& child : dirs) {
    auto config = decode(source.ReadText(child.AppendASCII("boost.config.json"), true));
    if (!config || !Stylesheet(StrOr(&*config, {"components", "contentStylesheet", "path"}))) continue;
    auto manifest = decode(source.ReadText(child.AppendASCII("manifest.json"), true));
    if (manifest) AddBoost(*config, *manifest, source.ReadText(child.AppendASCII("styles.css"), true), out, bytes);
    if (bytes >= kMaxBoostBytes || out.size() >= kMaxBoostDirs) break;
  }
}

bool RetryFromCopy(int code) {
  using Code = sql::SqliteResultCode;
  const Code primary = static_cast<Code>(code & 0xff);
  const Code extended = static_cast<Code>(code);
  return primary == Code::kBusy || primary == Code::kLocked ||
         extended == Code::kReadOnlyRecovery || extended == Code::kReadOnlyCantInit ||
         extended == Code::kReadOnlyRollback || extended == Code::kReadOnlyCantLock;
}

bool ReadKeywords(const Path& path, bool direct, bool& retry, std::vector<Engine>& rows) {
  sql::Database db(sql::DatabaseOptions().set_read_only(direct).set_exclusive_locking(false)
                       .set_mmap_enabled(false), "FirefoxImporter");
  db.set_error_callback(base::BindRepeating([](bool* retry_copy, int code, sql::Statement*) {
    *retry_copy = RetryFromCopy(code);
  }, &retry));
  if (!db.Open(path)) return false;
  std::string query =
      "SELECT keyword, short_name, url, prepopulate_id, is_active FROM keywords "
      "WHERE prepopulate_id = 0 AND is_active = 1 AND length(CAST(keyword AS BLOB)) BETWEEN 1 AND 256 "
      "AND length(CAST(url AS BLOB)) BETWEEN 1 AND 4096 "
      "AND length(CAST(coalesce(short_name,'') AS BLOB)) <= 4096 ";
  if (db.DoesColumnExist("keywords", "starter_pack_id")) query += "AND starter_pack_id = 0 ";
  if (db.DoesColumnExist("keywords", "created_by_policy")) query += "AND created_by_policy = 0 ";
  if (db.DoesColumnExist("keywords", "enforced_by_policy")) query += "AND enforced_by_policy = 0 ";
  if (db.DoesColumnExist("keywords", "created_from_play_api")) query += "AND created_from_play_api = 0 ";
  query += "ORDER BY id LIMIT 5000";
  sql::Statement s(db.GetReadonlyStatement(query));
  if (!s.is_valid()) return false;
  while (s.Step()) {
    Engine e{s.ColumnString(0), s.ColumnString(1), s.ColumnString(2)};
    if (!CustomSearch(s.ColumnInt64(3), e, s.ColumnInt64(4)) || !base::IsStringUTF8(e.keyword) ||
        !base::IsStringUTF8(e.name) || !base::IsStringUTF8(e.url)) continue;
    const GURL url(e.url);
    if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) continue;
    rows.push_back(std::move(e));
    if (rows.size() >= kMaxSearchEngines) return true;
  }
  return s.Succeeded();
}

std::vector<Engine> Keywords(const Path& profile) {
  if (base::IsLink(profile)) return {};
  const Path db = profile.AppendASCII("Web Data");
  if (!base::PathExists(db)) return {};
  const Path::StringType suffixes[] = {FILE_PATH_LITERAL(""), FILE_PATH_LITERAL("-journal"),
                                       FILE_PATH_LITERAL("-wal"), FILE_PATH_LITERAL("-shm")};
  for (const auto& suffix : suffixes) {
    if (base::IsLink(Path(db.value() + suffix))) return {};
  }
  bool retry = false;
  std::vector<Engine> rows;
  if (ReadKeywords(db, true, retry, rows)) return rows;
  base::ScopedTempDir temp;
  if (!retry || !temp.CreateUniqueTempDir()) return {};
  const Path copy = temp.GetPath().AppendASCII("Web Data");
  int64_t remaining = 256 * 1024 * 1024;
  for (const auto& suffix : suffixes) {
    const Path from(db.value() + suffix);
    if (!suffix.empty() && !base::PathExists(from)) continue;
    auto size = base::GetFileSize(from);
    if (!size || *size < 0 || *size > remaining || base::IsLink(from) ||
        !base::CopyFile(from, Path(copy.value() + suffix))) return {};
    remaining -= *size;
  }
  rows.clear();
  if (!ReadKeywords(copy, false, retry, rows)) return {};
  return rows;
}

void ReadSearch(const Source& source, Decode decode, std::vector<Engine>& engines) {
  const Path dir = source.root.AppendASCII("User Data");
  if (base::IsLink(dir)) return;
  auto state = decode(source.ReadText(dir.AppendASCII("Local State"), false));
  std::set<std::u16string> seen;
  for (const auto& name : Profiles(state ? &*state : nullptr)) {
    for (auto& e : Keywords(dir.Append(Path::FromUTF8Unsafe(name)))) {
      // Chromium removes whitespace and lowercases before indexing keywords.
      TemplateURLData data;
      data.SetKeyword(base::UTF8ToUTF16(e.keyword));
      if (data.keyword().empty() || !seen.insert(data.keyword()).second) continue;
      engines.push_back(std::move(e));
      if (engines.size() >= kMaxSearchEngines) return;
    }
  }
}

int ImportSearch(Profile* profile, const std::vector<Engine>& engines) {
  if (engines.empty()) return 0;
  auto* service = TemplateURLServiceFactory::GetForProfile(profile);
  if (!service || !service->loaded()) return -1;
  int added = 0;
  for (const Engine& e : engines) {
    TemplateURLData data;
    data.SetKeyword(base::UTF8ToUTF16(e.keyword));
    if (data.keyword().empty() ||
        !CanAddSearch(added, service->GetTemplateURLForKeyword(data.keyword()) != nullptr)) continue;
    data.SetShortName(base::UTF8ToUTF16(CleanTitle(e.name)));
    if (data.short_name().empty()) data.SetShortName(data.keyword());
    data.is_active = TemplateURLData::ActiveStatus::kTrue;
    data.SetURL(SearchUrlTemplate(e.url));
    auto engine = std::make_unique<TemplateURL>(data);
    if (engine->url_ref().IsValid(service->search_terms_data()) && service->Add(std::move(engine))) ++added;
  }
  return added;
}

base::DictValue Rule(const Route& route) {
  base::ListValue components, patterns;
  for (const auto& c : route.components) {
    auto match = base::DictValue().Set("_0", base::DictValue().Set("contains", base::DictValue()))
                     .Set("_1", c.pattern);
    components.Append(base::DictValue().Set("id", c.id)
                          .Set("componentType", base::DictValue().Set("urlMatch", std::move(match))));
    patterns.Append(c.pattern);
  }
  return base::DictValue().Set("id", route.id).Set("targetSpaceId", route.space)
      .Set("sourceComponents", std::move(components)).Set("patterns", std::move(patterns));
}

}  // namespace

Assets Read(const Path& root, const Json& sidebar, const Kinds& kinds, Decode decode) {
  Assets out;
  if (base::IsLink(root)) return out;
#if BUILDFLAG(IS_MAC)
  int fd = open(root.value().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) return out;
  const Source source{root, base::File(fd)};
#else
  const Source source{root};
#endif
  if (kinds.spaces) out.icons = Icons(sidebar);
  if (kinds.settings) {
    if (auto windows = decode(source.ReadText(root.AppendASCII("StorableWindows.json"), false))) {
      out.width = Width(*windows, tabs::kVerticalTabStripUncollapsedMinWidth,
                         tabs::kVerticalTabStripUncollapsedMaxWidth);
    }
  }
  if (kinds.boosts) ReadBoosts(source, decode, out.boosts);
  if (kinds.atc_rules) {
    if (auto routing = decode(source.ReadText(root.AppendASCII("StorableLinkRouting.json"), false)))
      out.routes = Routes(*routing);
  }
  if (kinds.search_engines) ReadSearch(source, decode, out.engines);
  return out;
}

void WithSearchLoaded(Profile* profile, base::OnceClosure run) {
  auto* service = TemplateURLServiceFactory::GetForProfile(profile);
  if (!service || service->loaded()) {
    std::move(run).Run();
    return;
  }
  auto subscription = std::make_unique<base::CallbackListSubscription>();
  auto* slot = subscription.get();
  // Service teardown may discard the callback. Resume on the UI sequence
  // either way so Run can check its weak Profile and release the busy flag.
  base::ScopedClosureRunner resume(base::BindPostTaskToCurrentDefault(std::move(run)));
  *slot = service->RegisterOnLoadedCallback(base::BindOnce(
      [](std::unique_ptr<base::CallbackListSubscription>, base::ScopedClosureRunner next) {
        next.RunAndReset();
      }, std::move(subscription), std::move(resume)));
  service->Load();
}

void RepairSearch(Profile* profile) {
  WithSearchLoaded(profile, base::BindOnce([](base::WeakPtr<Profile> profile) {
    auto* service = profile ? TemplateURLServiceFactory::GetForProfile(profile.get()) : nullptr;
    if (!service || !service->loaded()) return;
    std::vector<std::pair<TemplateURL*, std::string>> fixes;
    for (TemplateURL* engine : service->GetTemplateURLs()) {
      if (engine->type() != TemplateURL::NORMAL || engine->prepopulate_id() != 0) continue;
      std::string url = SearchUrlTemplate(engine->url());
      if (url != engine->url()) fixes.emplace_back(engine, std::move(url));
    }
    for (auto& [engine, url] : fixes) {
      const std::u16string name = engine->short_name(), keyword = engine->keyword();
      service->ResetTemplateURL(engine, name, keyword, url);
    }
  }, profile->GetWeakPtr()));
}

void Assets::Count(base::DictValue& counts) const {
  counts.Set("boosts", static_cast<int>(boosts.size()));
  counts.Set("atcRules", static_cast<int>(routes.size()));
  counts.Set("searchEngines", static_cast<int>(engines.size()));
  if (width) counts.Set("settings", counts.FindInt("settings").value_or(0) + 1);
}

void Assets::SetIcon(const Space& space, base::DictValue& record) const {
  if (auto it = icons.find(space.arc_id); it != icons.end()) record.Set("icon", it->second);
}

bool Assets::Apply(Profile* profile, base::DictValue& global, base::DictValue& own,
                   base::DictValue& receipt) const {
  auto* prefs = profile->GetPrefs();
  if (width && prefs) {
    const auto* current = prefs->FindPreference(prefs::kVerticalTabsUncollapsedWidth);
    if (current && current->IsDefaultValue() && current->IsUserModifiable() &&
        current->GetType() == base::Value::Type::INTEGER &&
        !prefs->GetUserPrefValue(prefs::kVerticalTabsUncollapsedWidth)) {
      prefs->SetInteger(prefs::kVerticalTabsUncollapsedWidth, *width);
      receipt.Set("settings", receipt.FindInt("settings").value_or(0) + 1);
    }
  }
  int added = ImportSearch(profile, engines);
  receipt.Set("searchEngines", std::max(0, added));
  receipt.Set("atcRules", 0);
  receipt.Set("boosts", 0);
  receipt.Set("boostsSkipped", 0);
  if (!routes.empty()) {
    base::ListValue rules;
    for (const Route& r : routes) rules.Append(Rule(r));
    global.FindDict("__ops")->Set("atcRules", base::DictValue().Set("insert", std::move(rules)));
  }
  if (!boosts.empty()) {
    base::ListValue list;
    for (const auto& [host, b] : boosts) {
      list.Append(base::DictValue().Set("host", host).Set("enabled", b.enabled).Set("customCss", b.custom_css));
    }
    own.FindDict("__ops")->Set("boosts", base::DictValue().Set("insert", std::move(list)));
  }
  return added >= 0;
}

void RecordInserted(const base::DictValue& applied, base::DictValue& receipt) {
  for (const std::string field : {"boosts", "atcRules"}) {
    if (const auto* ids = applied.FindList("__inserted_" + field))
      receipt.Set(field, static_cast<int>(ids->size()));
  }
  if (const auto* ids = applied.FindList("__skipped_boosts"))
    receipt.Set("boostsSkipped", static_cast<int>(ids->size()));
}

}  // namespace zan::arc::assets
