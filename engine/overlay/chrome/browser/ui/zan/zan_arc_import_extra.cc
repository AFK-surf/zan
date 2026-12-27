#include "chrome/browser/ui/zan/zan_arc_import_extra.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/functional/function_ref.h"
#include "base/memory/ref_counted.h"
#include "base/strings/cstring_view.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/extensions/updater/extension_updater.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/history/top_sites_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_default_browser_platform.h"
#include "chrome/browser/ui/zan/zan_arc_import_autofill.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"
#include "chrome/browser/ui/zan/zan_arc_import_extdata.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_indexeddb.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_site_permissions.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "components/history/core/browser/history_backend.h"
#include "components/history/core/browser/history_database.h"
#include "components/history/core/browser/history_db_task.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/history/core/browser/top_sites.h"
#include "components/history/core/browser/url_row.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/storage_partition.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/browser/extension_system.h"
#include "extensions/browser/pending_extension_manager.h"
#include "extensions/browser/updater/extension_downloader_types.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_urls.h"
#include "extensions/common/mojom/manifest.mojom-shared.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include "base/win/scoped_handle.h"
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/files/scoped_file.h"
#include "base/posix/eintr_wrapper.h"
#endif

namespace zan {

// What a worker read off Arc's files for one category, handed to the UI thread to store.
struct ZanArcImport::Read {
  history::URLRows rows;
  std::vector<arc::SegmentUsage> segment_usages;
  std::string error;
};

namespace {

#if BUILDFLAG(IS_MAC)
constexpr char kPlatform[] = "macos";
#elif BUILDFLAG(IS_WIN)
constexpr char kPlatform[] = "windows";
#else
constexpr char kPlatform[] = "other";
#endif

// Progress order, and each core category's key in the import's answer.
constexpr std::pair<const char*, const char*> kCategories[] = {
    {"spaces", "spaces"},       {"pinned", "pinned"},         {"favorites", "favorites"},
    {"bookmarks", "bookmarks"}, {"history", "history"},       {"openTabs", "openTabs"},
    {"passwords", "passwords"},
    {"addresses", "addresses"}, {"formHistory", "formHistory"}, {"cookies", "cookies"},       {"localStorage", "localStorageSites"},
    {"indexedDb", "indexedDbSites"}, {"sitePermissions", "sitePermissions"},
    {"archive", "archived"},    {"settings", "settings"},     {"boosts", "boosts"},
    {"atcRules", "atcRules"},   {"searchEngines", "searchEngines"}};

constexpr base::cstring_view kHistorySql =
    "SELECT url, title, visit_count, typed_count, last_visit_time FROM urls WHERE hidden = 0 AND "
    "last_visit_time >= ? ORDER BY last_visit_time DESC";
constexpr base::cstring_view kHistoryCountSql =
    "SELECT COUNT(*) FROM urls WHERE hidden = 0 AND last_visit_time >= ? AND "
    "(url LIKE 'http://%' OR url LIKE 'https://%')";
constexpr base::cstring_view kSegmentUsageSql =
    "SELECT u.url, su.time_slot, su.visit_count "
    "FROM segment_usage su "
    "JOIN segments s ON s.id = su.segment_id "
    "JOIN urls u ON u.id = s.url_id "
    "WHERE u.hidden = 0 AND su.time_slot >= ? AND su.visit_count > 0 "
    "ORDER BY su.time_slot DESC";
int64_t NowUs() {
  return base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
}

base::Time TimeOf(int64_t us) {
  return base::Time::FromDeltaSinceWindowsEpoch(base::Microseconds(us));
}

// Reject an incomplete, oversized, or changing file set (kLocked: one its browser holds). Only the temporary copy may
// recover a hot journal.
OpenDbStatus CopyDatabase(const base::FilePath& file, const base::FilePath& copy, size_t max_bytes = 0) {
  using Snapshot = std::map<base::FilePath::StringType, std::pair<int64_t, base::Time>>;
  auto inspect = [&]() -> std::optional<Snapshot> {
    Snapshot files;
    for (const auto* suffix : {FILE_PATH_LITERAL(""), FILE_PATH_LITERAL("-journal"), FILE_PATH_LITERAL("-wal")}) {
      const base::FilePath path(file.value() + suffix);
      if (base::IsLink(path)) return std::nullopt;
      if (*suffix && !base::PathExists(path)) continue;
      base::File::Info info;
      if (!base::GetFileInfo(path, &info) || info.is_directory || info.size < 0 ||
          (max_bytes > 0 && static_cast<size_t>(info.size) > max_bytes)) {
        return std::nullopt;
      }
      files.emplace(suffix, std::pair(info.size, info.last_modified));
    }
    return files;
  };
  const auto before = inspect();
  if (!before) return OpenDbStatus::kError;
  for (const auto& [suffix, stamp] : *before) {
    const base::FilePath from(file.value() + suffix), target(copy.value() + suffix);
    if (!base::CopyFile(from, target) || base::GetFileSize(target) != stamp.first) {
      return ProbeImportRegularFile(from) == OpenDbStatus::kLocked ? OpenDbStatus::kLocked : OpenDbStatus::kError;
    }
#if BUILDFLAG(IS_POSIX)
    if (!base::SetPosixFilePermissions(target, 0600)) return OpenDbStatus::kError;  // (in a 0700 folder already)
#endif
  }
  return before == inspect() ? OpenDbStatus::kOk : OpenDbStatus::kError;
}

// The extensions of one Arc profile, a `__MSG_` name read from the extension's own manifest and default locale.
void AddProfileExtensions(const base::FilePath& profile,
                          std::vector<arc::Extension>& out,
                          std::map<std::string, base::FilePath>* ext_profiles_out) {
  if (out.size() >= arc::kMaxExtensions) return;
  const size_t before = out.size();
  std::vector<arc::Extension> found;
  for (const auto* file : {FILE_PATH_LITERAL("Secure Preferences"), FILE_PATH_LITERAL("Preferences")}) {
    if (const std::optional<arc::Json> prefs = ReadArcJson(profile.Append(file))) arc::AddExtensions(*prefs, found);
  }
  arc::AppendUnique(found, out, [&](arc::Extension& e) {
    const base::FilePath rel = base::FilePath::FromUTF8Unsafe(e.path);
    if (rel.IsAbsolute() || rel.ReferencesParent()) return;
    const base::FilePath dir = profile.Append(FILE_PATH_LITERAL("Extensions")).Append(rel);
    const std::optional<arc::Json> manifest = ReadArcJson(dir.Append(FILE_PATH_LITERAL("manifest.json")));
    const std::string locale = manifest ? arc::StrOr(&*manifest, {"default_locale"}) : std::string();
    const std::optional<arc::Json> messages = arc::IsLocaleDir(locale)
                                                  ? ReadArcJson(dir.Append(FILE_PATH_LITERAL("_locales"))
                                                                    .AppendASCII(locale)
                                                                    .Append(FILE_PATH_LITERAL("messages.json")))
                                                  : std::nullopt;
    if (manifest) e.name = arc::LocalizedName(*manifest, messages ? &*messages : nullptr);
  });
  if (ext_profiles_out) {
    for (size_t i = before; i < out.size(); ++i) {
      ext_profiles_out->emplace(out[i].id, profile);
    }
  }
}

// Blocking: recent visits for `source` (`profile_dir` empty: every profile) as history rows.
std::unique_ptr<ZanArcImport::Read> ReadHistory(const arc::BrowserSource* source,
                                                base::FilePath root,
                                                std::string profile_dir) {
  auto read = std::make_unique<ZanArcImport::Read>();
  const int64_t now = NowUs();
  std::vector<arc::Visit> visits;
  if (arc::IsFirefoxFamily(*source)) {
    read->error = ReadFirefoxHistory(root, profile_dir, now, visits);
  } else if (arc::IsSafariFamily(*source)) {
    read->error = ReadSafariHistory(root, now, visits);
  } else {
    const base::FilePath user_data = SourceUserDataDir(*source, root);
    const std::vector<std::string> profiles =
        source->has_arc_proprietary && profile_dir.empty() ? ArcProfiles(user_data)
                                                           : std::vector<std::string>{profile_dir};
    for (const std::string& dir : profiles) {
      const base::FilePath history_db = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("History"));
      const int64_t since = now - arc::kHistoryDays * arc::kDayUs;
      std::vector<arc::Visit> profile_visits;
      std::vector<arc::SegmentUsage> profile_segments;
      const OpenDbStatus st = OpenArcDatabase(
          history_db, "History", /*max_bytes=*/0, [&](sql::Database& db) -> arc::QueryResult {
            profile_visits.clear();
            profile_segments.clear();
            sql::Statement s(db.GetUniqueStatement(kHistorySql));
            if (!s.is_valid()) return {false, 0, 0};
            s.BindInt64(0, since);
            size_t kept = 0, seen = 0;
            bool capped = false;
            while (s.Step()) {
              ++seen;
              const std::string url = s.ColumnString(0), title = s.ColumnString(1);
              if (auto v = arc::TakeVisit(url, title, s.ColumnInt64(2), s.ColumnInt64(3), s.ColumnInt64(4), now)) {
                profile_visits.push_back(std::move(*v));
                ++kept;
              }
              if (kept >= arc::kMaxHistory || seen >= arc::kMaxHistoryRowsRead) {
                capped = true;
                break;
              }
            }
            if (!capped && !s.Succeeded()) return {false, seen, 0};
            // Best-effort in the same DB handle / hot-journal copy: older or minimal databases without
            // `segments`/`segment_usage` fall back to synthesizing segments from `urls`.
            if (read->segment_usages.size() < arc::kMaxSegmentUsages && db.DoesTableExist("segments") &&
                db.DoesTableExist("segment_usage")) {
              sql::Statement seg_s(db.GetUniqueStatement(kSegmentUsageSql));
              if (seg_s.is_valid()) {
                seg_s.BindInt64(0, since);
                size_t seg_seen = 0;
                while (seg_s.Step()) {
                  if (auto u = arc::TakeSegmentUsage(seg_s.ColumnString(0), seg_s.ColumnInt64(1), seg_s.ColumnInt64(2),
                                                     now)) {
                    const GURL gurl(u->url);
                    if (gurl.is_valid()) {
                      u->url = gurl.spec();
                      profile_segments.push_back(std::move(*u));
                    }
                  }
                  if (read->segment_usages.size() + profile_segments.size() >= arc::kMaxSegmentUsages ||
                      ++seg_seen >= arc::kMaxSegmentUsageRowsRead) {
                    break;
                  }
                }
              }
            }
            return {true, seen, 0};
          });
      if (st == OpenDbStatus::kMissing) {
        continue;
      } else if (st == OpenDbStatus::kPermissionDenied) {
        read->error = "history_permission_denied";
      } else if (st != OpenDbStatus::kOk) {
        read->error = "history_read_failed";
      } else {
        for (arc::Visit& v : profile_visits) visits.push_back(std::move(v));
        for (arc::SegmentUsage& u : profile_segments) read->segment_usages.push_back(std::move(u));
      }
    }
  }
  std::stable_sort(visits.begin(), visits.end(),
                   [](const arc::Visit& a, const arc::Visit& b) { return a.time_us > b.time_us; });
  std::set<std::string> urls;
  for (const arc::Visit& v : visits) {
    const GURL url(v.url);
    if (!url.is_valid() || !urls.insert(url.spec()).second) continue;
    history::URLRow row(url);
    row.set_title(base::UTF8ToUTF16(v.title));
    row.set_visit_count(v.visits);
    row.set_typed_count(v.typed);
    row.set_last_visit(TimeOf(v.time_us));
    read->rows.push_back(std::move(row));
    if (read->rows.size() == arc::kMaxHistory) break;
  }
  return read;
}

// One serialized DB task per import. The visits table (not urls.last_visit_time,
// which AddPagesWithDetails leaves unchanged for existing URLs) is authoritative.
// Also seeds `segments` + `segment_usage` so TopSites reflects imported history immediately.
class ImportHistoryDBTask : public history::HistoryDBTask {
 public:
  ImportHistoryDBTask(std::unique_ptr<ZanArcImport::Read> read,
                      base::ScopedClosureRunner on_drop,
                      base::OnceCallback<void(int, bool, std::string)> done)
      : read_(std::move(read)), on_drop_(std::move(on_drop)), done_(std::move(done)) {}

  ~ImportHistoryDBTask() override = default;

  bool RunOnDBThread(history::HistoryBackend* backend, history::HistoryDatabase* db) override {
    if (!backend || !db) {
      error_ = "history_unavailable";
      return true;
    }
    auto latest = [backend](const history::URLRow& row) -> std::optional<base::Time> {
      auto result = backend->GetMostRecentVisitsForGurl(row.url(), 1, history::VisitQuery404sPolicy::kInclude404s);
      if (!result.success) {
        history::URLRow existing;
        if (backend->GetURL(row.url(), &existing)) return std::nullopt;
        return base::Time();
      }
      return result.visits.empty() ? base::Time() : result.visits.front().visit_time;
    };
    std::map<std::string, int64_t> fresh_prev_watermarks;
    bool wrote_fresh = false;
    count_ = arc::ImportVisits(
        read_->rows, latest,
        [backend, &wrote_fresh](const history::URLRows& fresh) {
          wrote_fresh = !fresh.empty();
          backend->AddPagesWithDetails(fresh, history::SOURCE_OS_MIGRATION_IMPORTED);
        },
        read_->error,
        [&](const history::URLRow& row, base::Time prev_time) {
          const int64_t prev_us = prev_time.is_null() ? 0 : prev_time.ToDeltaSinceWindowsEpoch().InMicroseconds();
          fresh_prev_watermarks.emplace(row.url().spec(), prev_us);
        });
    error_ = std::move(read_->error);

    auto write_segment_usages = [&](const std::vector<arc::SegmentUsage>& candidates,
                                    const std::map<std::string, int64_t>& watermarks) {
      const std::vector<arc::SegmentUsage> to_write = arc::SelectSegmentUsagesToWrite(
          candidates, watermarks,
          [db](const std::string& url_str) { return db->ComputeSegmentName(GURL(url_str)); },
          [db](const std::string& url_str) { return db->GetRowForURL(GURL(url_str), nullptr) != 0; },
          [db](const std::string& seg_name) { return db->GetSegmentNamed(seg_name) != 0; });
      for (const arc::SegmentUsage& u : to_write) {
        const GURL url(u.url);
        const history::URLID url_id = db->GetRowForURL(url, nullptr);
        if (!url_id) continue;
        const std::string seg_name = db->ComputeSegmentName(url);
        if (seg_name.empty()) continue;
        history::SegmentID seg_id = db->GetSegmentNamed(seg_name);
        if (!seg_id) seg_id = db->CreateSegment(url_id, seg_name);
        if (seg_id && db->UpdateSegmentVisitCount(seg_id, TimeOf(u.time_slot_us), u.visit_count)) {
          ++seeded_segments_;
        }
      }
    };

    std::set<std::string> covered_segments;
    if (!read_->segment_usages.empty()) {
      write_segment_usages(read_->segment_usages, fresh_prev_watermarks);
      for (const arc::SegmentUsage& u : read_->segment_usages) {
        const std::string seg_name = db->ComputeSegmentName(GURL(u.url));
        if (!seg_name.empty() && db->GetSegmentNamed(seg_name) != 0) {
          covered_segments.insert(seg_name);
        }
      }
    }
    // Synthesize fallback segments when the source had none (Firefox/Zen/Safari or minimal Chromium)
    // or fewer than 8 distinct segments (e.g. link-click-heavy profiles). Passing empty watermarks ensures
    // fallback rows only backfill segments missing from `db` and never double-count existing segments.
    if (covered_segments.size() < 8 && !read_->rows.empty()) {
      std::vector<arc::Visit> all_visits;
      all_visits.reserve(read_->rows.size());
      for (const history::URLRow& row : read_->rows) {
        all_visits.push_back(arc::Visit{
            row.url().spec(),
            base::UTF16ToUTF8(row.title()),
            row.visit_count(),
            row.typed_count(),
            row.last_visit().ToDeltaSinceWindowsEpoch().InMicroseconds(),
        });
      }
      const std::map<std::string, int64_t> empty_watermarks;
      write_segment_usages(arc::BuildFallbackSegmentUsages(all_visits), empty_watermarks);
    }

    // HistoryBackend::ScheduleCommit() is private; an empty AddPagesWithDetails() call schedules the
    // background SQLite transaction commit when this run only backfilled segments.
    if (!wrote_fresh && seeded_segments_ > 0) {
      backend->AddPagesWithDetails({}, history::SOURCE_OS_MIGRATION_IMPORTED);
    }
    return true;
  }

  void DoneRunOnMainThread() override {
    on_drop_.ReplaceClosure({});
    std::move(done_).Run(count_, seeded_segments_ > 0, std::move(error_));
  }

 private:
  std::unique_ptr<ZanArcImport::Read> read_;
  base::ScopedClosureRunner on_drop_;
  base::OnceCallback<void(int, bool, std::string)> done_;
  int count_ = 0;
  int seeded_segments_ = 0;
  std::string error_;
};

bool HasRegularFile(const base::FilePath& path) {
  return !path.empty() && !base::IsLink(path) && base::PathExists(path);
}

bool HasAnyFirefoxDataFile(const base::FilePath& root, std::string_view profile_dir) {
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_dir);
  if (dir.empty() || base::IsLink(dir)) return false;
  for (const auto* file : {FILE_PATH_LITERAL("places.sqlite"), FILE_PATH_LITERAL("cookies.sqlite"),
                           FILE_PATH_LITERAL("logins.json"), FILE_PATH_LITERAL("formhistory.sqlite"),
                           FILE_PATH_LITERAL("zen-sessions.jsonlz4")}) {
    if (HasRegularFile(dir.Append(file))) return true;
  }
  return false;
}

bool HasAnyChromiumDataFile(const base::FilePath& user_data, const std::vector<std::string>& profiles) {
  for (const std::string& dir : profiles) {
    const base::FilePath profile = SourceProfilePath(user_data, dir);
    if (base::IsLink(profile)) continue;
    for (const auto* file : {FILE_PATH_LITERAL("History"), FILE_PATH_LITERAL("Login Data"),
                             FILE_PATH_LITERAL("Cookies"), FILE_PATH_LITERAL("Web Data"),
                             FILE_PATH_LITERAL("Bookmarks"), FILE_PATH_LITERAL("Preferences"),
                             FILE_PATH_LITERAL("Secure Preferences")}) {
      if (HasRegularFile(profile.Append(file))) return true;
    }
    if (HasRegularFile(profile.Append(FILE_PATH_LITERAL("Network")).Append(FILE_PATH_LITERAL("Cookies")))) return true;
  }
  return false;
}

#if BUILDFLAG(IS_WIN)
using ScopedOsFile = base::win::ScopedHandle;
#else
using ScopedOsFile = base::ScopedFD;
#endif

// Kept for the look being made, if any.
OpenDbStatus Noted(OpenDbStatus status) {
  if (ScanReads* reads = ScanReads::Current()) reads->access.Record(status);
  return status;
}

OpenDbStatus LastFileError() {
#if BUILDFLAG(IS_WIN)
  return arc::ClassifyWinFileError(::GetLastError());
#else
  return arc::ClassifyPosixFileError(errno);
#endif
}

// Opens a regular file (no link in its last component, at most `max_bytes` when not 0), checked on the open handle.
OpenDbStatus OpenRegularFile(const base::FilePath& path, size_t max_bytes, ScopedOsFile& file) {
#if BUILDFLAG(IS_WIN)
  const HANDLE handle = ::CreateFileW(
      path.value().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  // (a folder opens too, to be told below from a file it was refused)
  if (handle == INVALID_HANDLE_VALUE) return LastFileError();
  file.Set(handle);
  BY_HANDLE_FILE_INFORMATION info{};
  if (!::GetFileInformationByHandle(file.get(), &info) ||
      (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
    return OpenDbStatus::kError;
  }
  const uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
#else
  // (O_NONBLOCK: a pipe left under the file's name does not hold the look up)
  const int fd = HANDLE_EINTR(::open(path.value().c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
  if (fd < 0) return LastFileError();
  file.reset(fd);
  struct stat st {};
  if (::fstat(file.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0) return OpenDbStatus::kError;
  const uint64_t size = static_cast<uint64_t>(st.st_size);
#endif
  return max_bytes > 0 && size > max_bytes ? OpenDbStatus::kError : OpenDbStatus::kOk;
}

constinit thread_local ScanReads* g_scan_reads = nullptr;

}  // namespace

ScanReads::ScanReads() : current_(&g_scan_reads, this) {}

ScanReads::~ScanReads() = default;

ScanReads* ScanReads::Current() {
  return g_scan_reads;
}

OpenDbStatus ProbeImportRegularFile(const base::FilePath& path, bool note_ok) {
  ScopedOsFile file;
  const OpenDbStatus st = OpenRegularFile(path, /*max_bytes=*/0, file);
  return st != OpenDbStatus::kOk || note_ok ? Noted(st) : st;
}

OpenDbStatus ReadFileBytesExact(const base::FilePath& path, size_t max_bytes, std::string& out) {
  out.clear();
  ScopedOsFile file;
  if (const OpenDbStatus st = OpenRegularFile(path, max_bytes, file); st != OpenDbStatus::kOk) return Noted(st);
  std::string text;
  std::array<char, 65536> buf;
  while (true) {
#if BUILDFLAG(IS_WIN)
    DWORD got = 0;
    // (where another program's byte-range lock shows: the open itself passes it)
    if (!::ReadFile(file.get(), buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) return Noted(LastFileError());
#else
    const ssize_t got = HANDLE_EINTR(::read(file.get(), buf.data(), buf.size()));
    if (got < 0) return Noted(LastFileError());
#endif
    if (got == 0) break;
    const size_t n = static_cast<size_t>(got);
    if (max_bytes > 0 && n > max_bytes - text.size()) return OpenDbStatus::kError;  // (grown since it was opened)
    text.append(buf.data(), n);
  }
  out = std::move(text);
  return Noted(OpenDbStatus::kOk);
}

OpenDbStatus OpenArcDatabase(const base::FilePath& file,
                             sql::Database::Tag tag,
                             size_t max_bytes,
                             base::FunctionRef<arc::QueryResult(sql::Database&)> fn) {
  for (const base::FilePath& path :
       {file, base::FilePath(file.value() + FILE_PATH_LITERAL("-journal")),
        base::FilePath(file.value() + FILE_PATH_LITERAL("-wal")), file.DirName(), file.DirName().DirName(),
        file.DirName().DirName().DirName()}) {
    if (!path.empty() && base::IsLink(path)) return OpenDbStatus::kError;
  }
  {
    ScopedOsFile probe;  // (closed again before SQLite opens it)
    if (const OpenDbStatus st = Noted(OpenRegularFile(file, max_bytes, probe)); st != OpenDbStatus::kOk) return st;
  }

  auto run_on = [&](const base::FilePath& path, bool copy) -> arc::QueryResult {
    auto code = base::MakeRefCounted<base::RefCountedData<int>>(0);
    sql::Database db(sql::DatabaseOptions().set_read_only(!copy).set_exclusive_locking(false).set_mmap_enabled(false),
                     tag);
    db.set_error_callback(base::BindRepeating(
        [](scoped_refptr<base::RefCountedData<int>> last, int error, sql::Statement*) { last->data = error; }, code));
    if (!db.Open(path)) return {false, 0, code->data};
    arc::QueryResult r = fn(db);
    if (!r.complete && r.code == 0) r.code = code->data;
    return r;
  };

  base::ScopedTempDir dir;
  base::FilePath copy;
  bool busy = false;
  OpenDbStatus copied = OpenDbStatus::kError;
  const bool ok = arc::ReadWithFallback(
      [&](bool retry) {
        const arc::QueryResult result = run_on(retry ? copy : file, retry);
        if (!retry) busy = result.Busy();
        return result;
      },
      [&] {
        if (!dir.CreateUniqueTempDir()) return false;
        copy = dir.GetPath().Append(FILE_PATH_LITERAL("db"));
        copied = CopyDatabase(file, copy, max_bytes);
        return copied == OpenDbStatus::kOk;
      });
  if (ok) return OpenDbStatus::kOk;
  const bool locked = copied == OpenDbStatus::kLocked || (busy && copied != OpenDbStatus::kOk);
  return locked ? Noted(OpenDbStatus::kLocked) : OpenDbStatus::kError;
}

base::FilePath SourceUserDataDir(const arc::BrowserSource& source, const base::FilePath& root) {
#if BUILDFLAG(IS_WIN)
  const std::string_view sub = source.win_user_data_subdir;
#else
  const std::string_view sub = source.mac_user_data_subdir;
#endif
  return sub.empty() ? root : root.AppendASCII(sub);
}

base::FilePath SourceProfilePath(const base::FilePath& user_data, const std::string& dir) {
  return dir.empty() ? user_data : user_data.AppendASCII(dir);
}

std::vector<std::string> ArcProfiles(const base::FilePath& user_data) {
  const std::optional<arc::Json> state = ReadArcJson(user_data.Append(FILE_PATH_LITERAL("Local State")));
  return arc::ProfileDirs(state ? &*state : nullptr);
}

base::DictValue ReadArcExtras(const arc::BrowserSource& source,
                              const base::FilePath& root,
                              const std::string& profile_dir,
                              bool quiet,
                              std::map<std::string, base::FilePath>* ext_profiles_out,
                              bool safari_bookmarks_denied) {
  if (arc::IsFirefoxFamily(source)) {
    const FirefoxHistoryScan hist = quiet ? FirefoxHistoryScan{} : CountFirefoxHistory(root, profile_dir, NowUs());
    const FirefoxPasswordsScan pw = quiet ? FirefoxPasswordsScan{} : CountFirefoxPasswords(root, profile_dir);
    const CookieScanSummary cookies = quiet ? CookieScanSummary{} : CountFirefoxCookies(root, profile_dir);
    const LocalStorageScanSummary ls = ProbeFirefoxLocalStorage(root, profile_dir);
    const FormHistoryScanSummary fh = CountFirefoxFormHistory(root, profile_dir, quiet);
    const OpenTabsScanSummary ot = ProbeOpenTabs(source, root, profile_dir);
    base::DictValue result;
    if (quiet && (HasAnyFirefoxDataFile(root, profile_dir) || ls.available || ot.available)) {
      result.Set("hasData", true);
    }
    if (!hist.error.empty()) result.Set("historyError", hist.error);
    result.Set("historyEstimated", true);
    result.Set("history", hist.count);
    result.Set("openTabsAvailable", ot.available);
    if (!ot.error.empty()) result.Set("openTabsError", ot.error);
    result.Set("passwords", pw.count);
    result.Set("passwordsAvailable", pw.available);
    if (!pw.error.empty()) result.Set("passwordsError", pw.error);
    result.Set("formHistory", fh.count);
    if (!fh.error.empty()) result.Set("formHistoryError", fh.error);
    result.Set("cookies", cookies.count);
    result.Set("cookiesAvailable", cookies.count > 0);
    if (!cookies.error.empty()) result.Set("cookiesError", cookies.error);
    result.Set("localStorageAvailable", ls.available);
    if (!ls.error.empty()) result.Set("localStorageError", ls.error);
    result.Set("indexedDbAvailable", false);
    result.Set("sitePermissions", 0);
    result.Set("extensionDataAvailable", false);
    result.Set("extensions", base::ListValue());
    result.Set("platform", kPlatform);
    result.Set("isDefaultBrowser", ProbeDefaultBrowserBlocking() == DefaultBrowserProbeResult::kIsDefault);
    return result;
  }
  if (arc::IsSafariFamily(source)) {
    const SafariHistoryScan hist = quiet ? SafariHistoryScan{} : CountSafariHistory(root, NowUs());
    // Conservative macOS 14+ App Data protection guard (not verified on a real macOS host without FDA):
    // touching `~/Library/Containers/com.apple.Safari/...` without Full Disk Access can trigger a system
    // App Data prompt on every quiet NTP probe or ungranted scan. Only read the container once
    // `~/Library/Safari` Bookmarks and History are confirmed readable in a non-quiet scan.
    const bool read_container =
        arc::SafariMayReadContainer(quiet, safari_bookmarks_denied, hist.permission_denied);
    const CookieScanSummary cookies = read_container ? CountSafariCookies(root, NowUs()) : CookieScanSummary{};
    const LocalStorageScanSummary ls = read_container ? ProbeSafariLocalStorage(root) : LocalStorageScanSummary{};
    base::DictValue result;
    if (quiet && !safari_bookmarks_denied &&
        (HasRegularFile(root.Append(FILE_PATH_LITERAL("Bookmarks.plist"))) ||
         HasRegularFile(root.Append(FILE_PATH_LITERAL("History.db"))))) {
      result.Set("hasData", true);
    }
    if (!hist.error.empty()) result.Set("historyError", hist.error);
    result.Set("historyEstimated", true);
    result.Set("history", hist.count);
    result.Set("passwords", 0);
    result.Set("passwordsAvailable", false);
    result.Set("formHistory", 0);
    result.Set("cookies", cookies.count);
    result.Set("cookiesAvailable", cookies.count > 0);
    if (!cookies.error.empty()) result.Set("cookiesError", cookies.error);
    result.Set("localStorageAvailable", ls.available);
    if (!ls.error.empty()) result.Set("localStorageError", ls.error);
    result.Set("indexedDbAvailable", false);
    result.Set("sitePermissions", 0);
    result.Set("extensions", base::ListValue());
    result.Set("platform", kPlatform);
    result.Set("isDefaultBrowser", ProbeDefaultBrowserBlocking() == DefaultBrowserProbeResult::kIsDefault);
    return result;
  }
  const base::FilePath user_data = SourceUserDataDir(source, root);
  const std::vector<std::string> profiles =
      source.has_arc_proprietary && profile_dir.empty() ? ArcProfiles(user_data)
                                                        : std::vector<std::string>{profile_dir};
  int64_t history = 0;
  OpenDbStatus failed = OpenDbStatus::kOk;
  std::vector<arc::Extension> found;
  if (!quiet) {
    const int64_t since = NowUs() - arc::kHistoryDays * arc::kDayUs;
    for (const std::string& dir : profiles) {
      const base::FilePath profile = SourceProfilePath(user_data, dir);
      int64_t count = 0;
      const OpenDbStatus st = OpenArcDatabase(
          profile.Append(FILE_PATH_LITERAL("History")), "History", /*max_bytes=*/0,
          [&](sql::Database& db) -> arc::QueryResult {
            sql::Statement s(db.GetUniqueStatement(kHistoryCountSql));
            if (!s.is_valid()) return {false, 0, 0};
            s.BindInt64(0, since);
            count = s.Step() ? std::max<int64_t>(s.ColumnInt64(0), 0) : 0;
            return {s.Succeeded(), 0, 0};
          });
      if (st == OpenDbStatus::kOk) history += count;
      else if (st != OpenDbStatus::kMissing && failed != OpenDbStatus::kPermissionDenied) failed = st;
      AddProfileExtensions(profile, found, ext_profiles_out);
    }
  }
  base::ListValue extensions;
  for (const arc::Extension& e : arc::FinishExtensions(std::move(found))) {
    extensions.Append(base::DictValue().Set("id", e.id).Set("name", e.name));
  }
  base::DictValue result;
  if (history == 0 && failed != OpenDbStatus::kOk) {
    result.Set("historyError",
               failed == OpenDbStatus::kPermissionDenied ? "history_permission_denied" : "history_read_failed");
  }
  // This preview counts source rows before URL normalization and destination filtering.
  result.Set("historyEstimated", true);
  result.Set("history", static_cast<int>(std::min<int64_t>(history, arc::kMaxHistory)));
  const PasswordScanSummary passwords =
      quiet ? PasswordScanSummary{} : CountArcPasswords(user_data, profiles);  // (no key is asked for)
  result.Set("passwords", passwords.count);
  result.Set("passwordsAvailable", passwords.count > 0 && std::string_view(kPlatform) != "other");
  if (!passwords.error.empty()) result.Set("passwordsError", passwords.error);
  const AddressScanSummary addresses = CountArcAddresses(source, user_data, profile_dir, quiet);
  result.Set("addresses", addresses.count);
  if (!addresses.error.empty()) result.Set("addressesError", addresses.error);
  const FormHistoryScanSummary form_history = CountArcFormHistory(source, user_data, profile_dir, quiet);
  result.Set("formHistory", form_history.count);
  if (!form_history.error.empty()) result.Set("formHistoryError", form_history.error);
  const CookieScanSummary cookies =
      quiet ? CookieScanSummary{} : CountArcCookies(source, user_data, profile_dir);  // (no key is asked for)
  result.Set("cookies", cookies.count);
  result.Set("cookiesAvailable", cookies.count > 0 && std::string_view(kPlatform) != "other");
  if (!cookies.error.empty()) result.Set("cookiesError", cookies.error);
  const LocalStorageScanSummary ls = ProbeArcLocalStorage(source, user_data, profile_dir);  // (existence probe only)
  result.Set("localStorageAvailable", ls.available);
  if (!ls.error.empty()) result.Set("localStorageError", ls.error);
  const IndexedDbScanSummary idb = ProbeArcIndexedDb(source, user_data, profile_dir);  // (existence probe only)
  result.Set("indexedDbAvailable", idb.available);
  if (!idb.error.empty()) result.Set("indexedDbError", idb.error);
  const SitePermissionsScanSummary sp =
      quiet ? SitePermissionsScanSummary{} : CountArcSitePermissions(source, user_data, profile_dir);
  result.Set("sitePermissions", sp.count);
  if (!sp.error.empty()) result.Set("sitePermissionsError", sp.error);
  const ExtDataScanSummary ext_data =
      quiet ? ExtDataScanSummary{} : ProbeArcExtensionData(source, user_data, profiles);  // (existence probe only)
  result.Set("extensionDataAvailable", ext_data.available);
  if (!ext_data.error.empty()) result.Set("extensionDataError", ext_data.error);
  const OpenTabsScanSummary ot = ProbeOpenTabs(source, root, profile_dir);  // (existence probe only)
  result.Set("openTabsAvailable", ot.available);
  if (!ot.error.empty()) result.Set("openTabsError", ot.error);
  if (quiet && (HasAnyChromiumDataFile(user_data, profiles) || ls.available || idb.available || ot.available)) {
    result.Set("hasData", true);
  }
  result.Set("extensions", std::move(extensions));
  result.Set("platform", kPlatform);
  result.Set("isDefaultBrowser", ProbeDefaultBrowserBlocking() == DefaultBrowserProbeResult::kIsDefault);
  return result;
}

base::DictValue UnreadExtras() {
  return base::DictValue()
      .Set("platform", kPlatform)
      .Set("isDefaultBrowser", ProbeDefaultBrowserBlocking() == DefaultBrowserProbeResult::kIsDefault);
}

std::optional<base::ListValue> ZanArcImport::Progress(const std::string& profile_id) const {
  if (profile_id != run_id_ || progress_.empty() ||
      !arc::CanReply(true, active_profile_.get(), source_profile_.get(), run_profile_.get())) {
    return std::nullopt;
  }
  return Categories();
}

base::ListValue ZanArcImport::Categories() const {
  base::ListValue list;
  for (const auto& item : kCategories) {
    if (const auto it = progress_.find(item.first); it != progress_.end()) list.Append(it->second.Clone());
  }
  return list;
}

void ZanArcImport::SetProgress(const std::string& category, const char* status, int count, const std::string& error) {
  base::DictValue entry = base::DictValue().Set("category", category).Set("status", status).Set("count", count);
  if (!error.empty()) entry.Set("error", error);
  progress_[category] = std::move(entry);
  if (on_progress_) on_progress_.Run();  // (posts the snapshot: nothing here runs inside it)
}

void ZanArcImport::Begin(const arc::Kinds& kinds,
                         bool history,
                         bool passwords,
                         bool cookies,
                         bool local_storage,
                         bool indexed_db,
                         bool site_permissions,
                         bool addresses,
                         bool form_history,
                         bool open_tabs) {
  history_weak_factory_.InvalidateWeakPtrs();
  history_task_tracker_.TryCancelAll();
  progress_.clear();
  imported_site_origins_.clear();
  history_ = history;
  const std::pair<const char*, bool> on[] = {{"spaces", kinds.spaces},       {"pinned", kinds.spaces},
                                             {"favorites", kinds.favorites}, {"bookmarks", kinds.bookmarks},
                                             {"archive", kinds.archive},     {"settings", kinds.settings},
                                             {"boosts", kinds.boosts},       {"atcRules", kinds.atc_rules},
                                             {"searchEngines", kinds.search_engines}};
  for (const auto& [category, wanted] : on) SetProgress(category, wanted ? "running" : "skipped");
  if (!history) SetProgress("history", "skipped");
  passwords_ = passwords;
  cookies_ = cookies;
  local_storage_ = local_storage;
  indexed_db_ = indexed_db;
  site_permissions_ = site_permissions;
  addresses_ = addresses;
  form_history_ = form_history;
  open_tabs_ = open_tabs;
  run_open_tabs_writer_.Reset();
  pending_profile_obs_.Reset();
  pending_store_.reset();
  pending_logins_.clear();
  pending_cookies_.reset();
  pending_local_storage_.reset();
  address_waiter_.reset();
  pending_addresses_.reset();
  passwords_result_ =
      base::DictValue().Set("passwordsDenied", false).Set("passwordsSkipped", 0).Set("passwordsSkippedAppBound", 0);
  cookies_result_ = base::DictValue()
                        .Set("cookiesDenied", false)
                        .Set("cookiesSkipped", 0)
                        .Set("cookiesSkippedAppBound", 0)
                        .Set("cookiesSkippedContainer", 0)
                        .Set("cookiesSkippedPartitioned", 0)
                        .Set("cookiesExisting", 0)
                        .Set("cookiesExpired", 0)
                        .Set("cookiesRejected", 0);
  local_storage_result_ = base::DictValue()
                              .Set("localStorageSites", 0)
                              .Set("localStorageEntries", 0)
                              .Set("localStorageExisting", 0)
                              .Set("localStorageOverQuota", 0)
                              .Set("localStorageSkipped", 0)
                              .Set("localStorageFailed", 0)
                              .Set("localStorageLimitReached", false)
                              .Set("localStorageLegacy", false);
  indexed_db_result_ = base::DictValue()
                           .Set("indexedDbSites", 0)
                           .Set("indexedDbExisting", 0)
                           .Set("indexedDbSkipped", 0)
                           .Set("indexedDbFailed", 0)
                           .Set("indexedDbNonDefaultSkipped", 0)
                           .Set("indexedDbLimitReached", false);
  site_permissions_result_ = base::DictValue()
                                 .Set("sitePermissions", 0)
                                 .Set("sitePermissionsExisting", 0)
                                 .Set("sitePermissionsSkipped", 0);
  addresses_result_ = base::DictValue().Set("addresses", 0).Set("addressesExisting", 0);
  form_history_result_ = base::DictValue().Set("formHistory", 0).Set("formHistorySkipped", 0);
  open_tabs_result_ = base::DictValue().Set("openTabsPinned", 0).Set("openTabsSkipped", 0).Set("openTabsTruncated", 0);
  if (!passwords) SetProgress("passwords", "skipped");
  if (!addresses) SetProgress("addresses", "skipped");
  if (!form_history) SetProgress("formHistory", "skipped");
  if (!cookies) SetProgress("cookies", "skipped");
  if (!local_storage) SetProgress("localStorage", "skipped");
  if (!indexed_db) SetProgress("indexedDb", "skipped");
  if (!site_permissions) SetProgress("sitePermissions", "skipped");
  if (!open_tabs) SetProgress("openTabs", "skipped");
}

void ZanArcImport::AfterCore(ReplyCallback reply, bool ok, const base::Value& result) {
  run_reply_ = std::move(reply);
  run_result_ = result.is_dict() ? result.GetDict().Clone() : base::DictValue();
  const auto failed = run_result_.Extract("failed");
  const auto* errors = run_result_.FindDict("errors");
  const std::string* reason = run_result_.FindString("error");
  const std::string error = result.is_string()           ? result.GetString()
                            : reason && !reason->empty() ? *reason
                                                         : "import_failed";
  for (const auto& [category, key] : kCategories) {
    const auto it = progress_.find(category);
    const std::string* st = it != progress_.end() ? it->second.FindString("status") : nullptr;
    if (!st || *st != "running") continue;
    const bool bad = !ok && (!failed || !failed->is_list() || failed->GetList().contains(key));
    const auto* detail = errors ? errors->FindString(key) : nullptr;
    SetProgress(category, bad ? "error" : "done", run_result_.FindInt(key).value_or(0),
                bad ? (detail ? *detail : error) : "");
  }
  core_error_ = result.is_dict() ? std::string() : error;  // (then nothing more is read)
  if (!history_) return Secrets();
  if (!result.is_dict()) return Stored(0, false, error);
  if (!run_profile_ || run_profile_->ShutdownStarted()) return Stored(0, false, "profile_not_ready");
  SetProgress("history", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadHistory, run_source_.get(), run_root_, run_profile_dir_),
          base::BindOnce(&ZanArcImport::Store, weak_factory_.GetWeakPtr()))) {
    Stored(0, false, "history_unavailable");
  }
}

void ZanArcImport::Store(std::unique_ptr<Read> read) {
  if (!run_profile_ || run_profile_->ShutdownStarted()) return Stored(0, false, "profile_not_ready");
  if (read->rows.empty() && read->segment_usages.empty()) return Stored(0, false, read->error);
  auto* service = HistoryServiceFactory::GetForProfile(run_profile_.get(), ServiceAccessType::EXPLICIT_ACCESS);
  if (!service) return Stored(0, false, "history_unavailable");
  service->EnsureBackendInitScheduled();
  // The backend can destroy the queued task without running it. Both paths
  // deliver on the UI sequence and `history_weak_factory_` invalidates canceled runs.
  base::ScopedClosureRunner on_drop(base::BindPostTaskToCurrentDefault(base::BindOnce(
      &ZanArcImport::Stored, history_weak_factory_.GetWeakPtr(), 0, false, std::string("history_unavailable"))));
  service->ScheduleDBTask(
      FROM_HERE,
      std::make_unique<ImportHistoryDBTask>(std::move(read), std::move(on_drop),
                                            base::BindOnce(&ZanArcImport::Stored, history_weak_factory_.GetWeakPtr())),
      &history_task_tracker_);
}

void ZanArcImport::Stored(int count, bool refresh_top_sites, std::string error) {
  if ((count > 0 || refresh_top_sites) && run_profile_ && !run_profile_->ShutdownStarted()) {
    if (scoped_refptr<history::TopSites> top_sites = TopSitesFactory::GetForProfile(run_profile_.get())) {
      top_sites->SyncWithHistory();
    }
  }
  SetProgress("history", error.empty() ? "done" : "error", count, error);
  Secrets();
}

void ZanArcImport::FinishRun() {
  std::vector<std::string_view> expected;
  expected.reserve(std::size(kCategories));
  for (const auto& [category, key] : kCategories) expected.push_back(category);
  std::map<std::string, std::string> statuses;
  for (const auto& [cat, entry] : progress_) {
    if (const auto* st = entry.FindString("status")) statuses.emplace(cat, *st);
  }
  for (std::string_view missing : arc::MissingTerminalCategories(expected, statuses)) {
    progress_[std::string(missing)] = base::DictValue()
                                          .Set("category", missing)
                                          .Set("status", "error")
                                          .Set("count", 0)
                                          .Set("error", "import_failed");
  }
  arc::Outcome outcome;
  base::DictValue result;
  for (const auto& [category, key] : kCategories) {
    const auto it = progress_.find(category);
    if (it == progress_.end()) {
      result.Set(key, 0);
      outcome.Record("error", 0);
      result.EnsureList("failed")->Append(category);
      if (!result.contains("error")) result.Set("error", "import_failed");
      continue;
    }
    const auto& entry = it->second;
    const int count = entry.FindInt("count").value_or(0);
    const std::string* status_ptr = entry.FindString("status");
    const std::string_view status = status_ptr ? std::string_view(*status_ptr) : std::string_view("error");
    result.Set(key, count);
    outcome.Record(status, count);
    // ("denied" keeps its error code in `categories` only: the person said no, nothing failed)
    if (status == "error") {
      const auto* error = entry.FindString("error");
      result.EnsureList("failed")->Append(category);
      if (!result.contains("error")) result.Set("error", error && !error->empty() ? *error : "import_failed");
    }
  }
  result.Set("boostsSkipped", run_result_.FindInt("boostsSkipped").value_or(0));
  if (const auto* bm_err = run_result_.FindString("bookmarksError"); bm_err && !bm_err->empty()) {
    result.Set("bookmarksError", *bm_err);
  }
  if (const auto* se_err = run_result_.FindString("searchEnginesError"); se_err && !se_err->empty()) {
    result.Set("searchEnginesError", *se_err);
  }
  if (const auto it = progress_.find("history"); it != progress_.end()) {
    const auto* status = it->second.FindString("status");
    const auto* hist_err = it->second.FindString("error");
    if (status && *status == "error" && hist_err && !hist_err->empty()) {
      result.Set("historyError", *hist_err);
    }
  }
  result.Merge(passwords_result_.Clone());
  result.Merge(cookies_result_.Clone());
  result.Merge(local_storage_result_.Clone());
  result.Merge(indexed_db_result_.Clone());
  result.Merge(site_permissions_result_.Clone());
  result.Merge(addresses_result_.Clone());
  result.Merge(form_history_result_.Clone());
  result.Merge(open_tabs_result_.Clone());
  result.Set("siteDataSites", static_cast<int>(imported_site_origins_.size()));
  result.Set("categories", Categories());
  result.Set("partial", outcome.Partial());
  result.Set("ok", !outcome.failed);
  run_result_ = std::move(result);
  auto* store = ZanSharedStore::GetInstance();
  if (!outcome.Dismiss() || !store || !run_profile_ || run_profile_->ShutdownStarted()) {
    Respond(false, 0, {}, {});
    return;
  }
  store->WriteProfile(run_id_, base::DictValue().Set("arcImportCardDismissed", true), reinterpret_cast<uintptr_t>(this),
                      base::BindOnce(&ZanArcImport::Respond, weak_factory_.GetWeakPtr()));
}

void ZanArcImport::Respond(bool dismissed, uint64_t, std::string, base::DictValue) {
  run_result_.Set("cardDismissed", dismissed);
  const bool ok = run_result_.FindBool("ok").value_or(false);
  std::move(run_reply_).Run(ok, base::Value(std::move(run_result_)));
}

void ZanArcImport::QueueExtensions(const base::DictValue& params, Profile* profile, ReplyCallback reply) {
  if (!copying_extension_data_.TryBegin()) {
    std::move(reply).Run(false, base::Value("extension_data_busy"));
    return;
  }
  base::ScopedClosureRunner copy_guard(base::BindOnce(
      [](base::WeakPtr<ZanArcImport> self) {
        if (self) self->copying_extension_data_.Finish();
      },
      weak_factory_.GetWeakPtr()));
  const base::ListValue* list = params.FindList("ids");
  std::vector<std::string> ids;
  bool strings = list != nullptr;
  for (size_t i = 0; list && i < list->size(); ++i) {
    strings = strings && (*list)[i].is_string();
    if ((*list)[i].is_string()) ids.push_back((*list)[i].GetString());
  }
  std::string error = strings ? arc::CheckInstallIds(ids) : "invalid_extension_id";
  if (error.empty() && profile->lifecycle_state() != Profile::LifecycleState::kRegistered) error = "profile_not_ready";
  if (error.empty() && !arc::Offered(preview_, ids)) error = "extension_not_offered";
  if (!error.empty()) {
    std::move(reply).Run(false, base::Value(error));
    return;
  }
  // ExtensionService starts the enabled updater before signalling readiness.
  auto* system = extensions::ExtensionSystem::Get(profile);
  extensions::PendingExtensionManager* pending = extensions::PendingExtensionManager::Get(profile);
  extensions::ExtensionUpdater* updater = extensions::ExtensionUpdater::Get(profile);
  extensions::ExtensionRegistry* registry = extensions::ExtensionRegistry::Get(profile);
  if (!system || !system->is_ready() || !pending || !updater || !updater->enabled() || !registry) {
    std::move(reply).Run(false, base::Value("extensions_unavailable"));
    return;
  }

  // Copy extension data on a blocking worker BEFORE queuing Web Store installs so Chromium never
  // opens a live LevelDB store concurrently with our copy, and already-installed extensions are skipped.
  const base::FilePath user_data = SourceUserDataDir(*source_, root_);
  const base::FilePath fallback_profile = SourceProfilePath(user_data, source_profile_dir_);
  std::vector<ExtDataCopyRequest> requests;
  requests.reserve(ids.size());
  for (const std::string& id : ids) {
    const bool installed =
        registry->GetExtensionById(id, extensions::ExtensionRegistry::EVERYTHING) != nullptr ||
        pending->IsIdPending(id);
    const auto it = preview_ext_profiles_.find(id);
    const base::FilePath src_profile = it != preview_ext_profiles_.end() ? it->second : fallback_profile;
    requests.push_back(ExtDataCopyRequest{id, src_profile, installed});
  }
  auto* partition = profile->GetDefaultStoragePartition();
  const base::FilePath target_idb_dir =
      partition && !partition->GetPath().empty() ? partition->GetPath().Append(FILE_PATH_LITERAL("IndexedDB"))
                                                 : base::FilePath();
  const arc::IndexedDbTargetMode target_mode = ActiveZanIndexedDbMode();
  const int zan_major = version_info::GetMajorVersionNumberAsInt();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&CopyArcExtensionData, source_.get(), user_data, std::move(requests), profile->GetPath(),
                     target_idb_dir, target_mode, zan_major),
      base::BindOnce(&ZanArcImport::OnExtensionDataCopied, weak_factory_.GetWeakPtr(), profile->GetWeakPtr(),
                     std::move(copy_guard), std::move(reply)));
}

void ZanArcImport::OnExtensionDataCopied(base::WeakPtr<Profile> profile_weak,
                                         base::ScopedClosureRunner copy_guard,
                                         ReplyCallback reply,
                                         std::unique_ptr<ExtDataRunData> data) {
  copy_guard.RunAndReset();
  Profile* profile = profile_weak.get();
  if (!profile || profile->ShutdownStarted() ||
      profile->lifecycle_state() != Profile::LifecycleState::kRegistered) {
    std::move(reply).Run(false, base::Value("profile_not_ready"));
    return;
  }
  auto* system = extensions::ExtensionSystem::Get(profile);
  extensions::PendingExtensionManager* pending = extensions::PendingExtensionManager::Get(profile);
  extensions::ExtensionUpdater* updater = extensions::ExtensionUpdater::Get(profile);
  extensions::ExtensionRegistry* registry = extensions::ExtensionRegistry::Get(profile);
  if (!system || !system->is_ready() || !pending || !updater || !updater->enabled() || !registry) {
    std::move(reply).Run(false, base::Value("extensions_unavailable"));
    return;
  }
  if (!data) {
    data = std::make_unique<ExtDataRunData>();
    data->status = arc::ExtDataStatus::kCopyFailed;
  }

  // From the Chrome Web Store's update URL, as an acknowledged external install (so it stays on), then fetched now.
  extensions::ExtensionUpdater::CheckParams check;
  check.install_immediately = true;
  check.fetch_priority = extensions::DownloadFetchPriority::kForeground;
  for (const std::string& id : data->install_ids) {
    if (!registry->GetExtensionById(id, extensions::ExtensionRegistry::EVERYTHING) && !pending->IsIdPending(id) &&
        pending->AddFromExternalUpdateUrl(id, std::string(), extension_urls::GetWebstoreUpdateUrl(),
                                          extensions::mojom::ManifestLocation::kExternalPrefDownload,
                                          extensions::Extension::FROM_WEBSTORE, /*mark_acknowledged=*/true)) {
      check.ids.push_back(id);
    }
  }
  const int queued = static_cast<int>(check.ids.size());
  if (queued > 0) {
    // Consume submitted choices before calling into the updater. A second click
    // cannot enqueue them again, even if CheckNow finishes synchronously.
    for (const auto& id : check.ids) {
      preview_.erase(id);
      preview_ext_profiles_.erase(id);
    }
    if (source_profile_.get() == profile && !profile->ShutdownStarted() &&
        profile->lifecycle_state() == Profile::LifecycleState::kRegistered && g_browser_process &&
        !g_browser_process->IsShuttingDown() && system->is_ready() && updater->enabled()) {
      updating_extensions_ = true;
      // Also release the guard if the updater drops its callback during shutdown.
      base::ScopedClosureRunner reset(base::BindOnce(
          [](base::WeakPtr<ZanArcImport> self) {
            if (self) self->updating_extensions_ = false;
          },
          weak_factory_.GetWeakPtr()));
      check.callback = base::BindOnce([](base::ScopedClosureRunner) {}, std::move(reset));
      updater->CheckNow(std::move(check));
    }
  }
  const arc::ExtDataSummary summary = arc::SummarizeExtData(data->status, data->idb_version_status, data->tally);
  base::DictValue out;
  out.Set("queued", queued);
  out.Set("extensionDataImported", data->tally.extensions_imported);
  out.Set("extensionDataSkippedInstalled", data->tally.extensions_skipped_installed);
  out.Set("extensionDataSkippedExisting", data->tally.extensions_skipped_existing);
  out.Set("extensionDataSkipped", data->tally.SkippedOther());
  out.Set("extensionDataFailed", data->tally.extensions_failed);
  out.Set("extensionDataLimitReached", data->tally.limit_reached);
  if (!summary.error.empty()) out.Set("extensionDataError", summary.error);
  if (!summary.idb_error.empty()) out.Set("extensionDataIdbError", summary.idb_error);
  std::move(reply).Run(true, base::Value(std::move(out)));
}

}  // namespace zan
