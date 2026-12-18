#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/strings/string_number_conversions.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords.h"
#include "content/public/browser/storage_partition.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "net/cookies/cookie_constants.h"
#include "net/cookies/cookie_options.h"
#include "net/cookies/cookie_partition_key.h"
#include "net/cookies/cookie_util.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "url/gurl.h"

namespace zan {

namespace {

#if BUILDFLAG(IS_MAC)
constexpr arc::Os kOs = arc::Os::kMac;
#elif BUILDFLAG(IS_WIN)
constexpr arc::Os kOs = arc::Os::kWin;
#else
constexpr arc::Os kOs = arc::Os::kOther;
#endif

int64_t NowUs() {
  return base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
}

base::Time TimeOf(int64_t us) {
  return us > 0 ? base::Time::FromDeltaSinceWindowsEpoch(base::Microseconds(us)) : base::Time();
}

// Arc without an explicit profile reads "Default" only (merging multiple profiles would overwrite cookies).
std::string CookieProfileDir(const arc::BrowserSource& source, const std::string& profile_dir) {
  if (!profile_dir.empty()) return profile_dir;
  if (source.has_arc_proprietary || !source.allow_root_profile) return "Default";
  return "";
}

// Prefer `<profile>/Network/Cookies`; fall back to legacy `<profile>/Cookies` only when the former is absent.
// If `<profile>/Network/Cookies` fails with EPERM/EACCES, return it so the caller reports permission denied.
base::FilePath FindCookieDbPath(const base::FilePath& profile_path) {
  const base::FilePath modern =
      profile_path.Append(FILE_PATH_LITERAL("Network")).Append(FILE_PATH_LITERAL("Cookies"));
  base::File probe(modern, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (probe.IsValid() || probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) return modern;
  return profile_path.Append(FILE_PATH_LITERAL("Cookies"));
}

// Exact DB enum conversions matching Chromium M160 net/extras/sqlite/sqlite_persistent_cookie_store.cc:543-668.
net::CookieSameSite DbSameSite(int v) {
  return v == 0 ? net::CookieSameSite::NO_RESTRICTION
         : v == 1 ? net::CookieSameSite::LAX_MODE
         : v == 2 ? net::CookieSameSite::STRICT_MODE
                  : net::CookieSameSite::UNSPECIFIED;
}

net::CookiePriority DbPriority(int v) {
  return v == 0 ? net::CookiePriority::COOKIE_PRIORITY_LOW
         : v == 2 ? net::CookiePriority::COOKIE_PRIORITY_HIGH
                  : net::CookiePriority::COOKIE_PRIORITY_MEDIUM;
}

net::CookieSourceScheme DbSourceScheme(int v) {
  return (v < 0 || v > static_cast<int>(net::CookieSourceScheme::kMaxValue))
             ? net::CookieSourceScheme::kUnset
             : static_cast<net::CookieSourceScheme>(v);
}

net::CookieSourceType DbSourceType(int v) {
  return v == 1 ? net::CookieSourceType::kHTTP
         : v == 2 ? net::CookieSourceType::kScript
                  : net::CookieSourceType::kOther;
}

arc::CookieDedupKey DedupKeyOf(const net::CanonicalCookie& c) {
  const auto& pk = c.PartitionKey();
  return arc::CookieDedupKey{
      c.Name(),
      c.Domain(),
      c.Path(),
      pk ? pk->site().Serialize() : std::string(),
      pk ? pk->IsThirdParty() : false,
  };
}

bool ReadMetaAndColumns(sql::Database& db, int& version_out, std::vector<std::string>& cols_out) {
  version_out = 0;
  cols_out.clear();
  {
    sql::Statement meta(db.GetUniqueStatement("SELECT value FROM meta WHERE key = 'version'"));
    if (!meta.is_valid() || !meta.Step()) return false;
    if (!base::StringToInt(meta.ColumnString(0), &version_out)) return false;
  }
  {
    sql::Statement info(db.GetUniqueStatement("PRAGMA table_info(cookies)"));
    if (!info.is_valid()) return false;
    while (info.Step()) cols_out.push_back(info.ColumnString(1));
  }
  return !cols_out.empty();
}

arc::CookieDbStatus MapOpenStatus(OpenDbStatus s) {
  return s == OpenDbStatus::kOk                ? arc::CookieDbStatus::kOk
         : s == OpenDbStatus::kMissing         ? arc::CookieDbStatus::kMissing
         : s == OpenDbStatus::kPermissionDenied ? arc::CookieDbStatus::kPermissionDenied
                                               : arc::CookieDbStatus::kReadFailed;
}

struct WriteCounters {
  int written = 0;
  int rejected = 0;
};

}  // namespace

std::unique_ptr<net::CanonicalCookie> BuildCanonicalCookie(const arc::CookieRow& r, std::string_view value) {
  auto partition_key = net::CookiePartitionKey::FromStorage(r.top_frame_site_key, r.has_cross_site_ancestor);
  if (!partition_key.has_value()) return nullptr;
  return net::CanonicalCookie::FromStorage(
      r.name, std::string(value), r.host_key, r.path, TimeOf(r.creation_utc),
      r.has_expires ? TimeOf(r.expires_utc) : base::Time(), TimeOf(r.last_access_utc), TimeOf(r.last_update_utc),
      r.is_secure, r.is_httponly, DbSameSite(r.samesite), DbPriority(r.priority), std::move(partition_key.value()),
      DbSourceScheme(r.source_scheme), r.source_port, DbSourceType(r.source_type),
      net::CanonicalCookieFromStorageCallSite::kSqlitePersistentCookieStore);
}

CookieScanSummary CountArcCookies(const arc::BrowserSource& source,
                                  const base::FilePath& user_data,
                                  const std::string& profile_dir) {
  const base::FilePath profile = SourceProfilePath(user_data, CookieProfileDir(source, profile_dir));
  const base::FilePath db_path = FindCookieDbPath(profile);
  int64_t count = 0;
  bool unsupported = false;
  const int64_t now = NowUs();
  const OpenDbStatus open =
      OpenArcDatabase(db_path, "Cookie", arc::kMaxCookieDbBytes, [&](sql::Database& db) -> arc::QueryResult {
        int version = 0;
        std::vector<std::string> cols;
        if (!ReadMetaAndColumns(db, version, cols)) return {false, 0, 0};
        if (!arc::BuildCookieSelectSql(version, cols).has_value()) {
          unsupported = true;
          return {true, 0, 0};
        }
        const std::string count_sql = arc::BuildCookieCountSql(cols);
        if (count_sql.empty()) {
          unsupported = true;
          return {true, 0, 0};
        }
        sql::Statement st(db.GetUniqueStatement(count_sql));
        if (!st.is_valid()) return {false, 0, 0};
        st.BindInt64(0, now);
        if (!st.Step()) return {false, 0, 0};
        count = std::max<int64_t>(st.ColumnInt64(0), 0);
        return {st.Succeeded(), 1, 0};
      });
  if (open == OpenDbStatus::kMissing) return {0, ""};
  if (open == OpenDbStatus::kPermissionDenied) return {0, "cookies_permission_denied"};
  if (unsupported) return {0, "cookies_unsupported_version"};
  if (open != OpenDbStatus::kOk) return {0, "cookies_read_failed"};
  return {static_cast<int>(std::min<int64_t>(count, arc::kMaxCookies)), ""};
}

std::unique_ptr<ZanArcImport::CookiesRead> ReadArcCookiesWithKey(const arc::BrowserSource* source,
                                                                 const base::FilePath& root,
                                                                 const std::string& profile_dir,
                                                                 SharedSourceKey& shared_key) {
  auto read = std::make_unique<ZanArcImport::CookiesRead>();
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const base::FilePath profile = SourceProfilePath(user_data, CookieProfileDir(*source, profile_dir));
  const base::FilePath db_path = FindCookieDbPath(profile);

  int db_version = 0;
  bool unsupported = false;
  std::vector<arc::CookieRow> rows;
  const OpenDbStatus open =
      OpenArcDatabase(db_path, "Cookie", arc::kMaxCookieDbBytes, [&](sql::Database& db) -> arc::QueryResult {
        rows.clear();
        std::vector<std::string> cols;
        if (!ReadMetaAndColumns(db, db_version, cols)) return {false, 0, 0};
        const std::optional<std::string> sql = arc::BuildCookieSelectSql(db_version, cols);
        if (!sql) {
          unsupported = true;
          return {true, 0, 0};
        }
        sql::Statement s(db.GetUniqueStatement(*sql));
        if (!s.is_valid()) return {false, 0, 0};
        size_t n = 0;
        while (s.Step()) {
          ++n;
          arc::CookieRow r;
          r.creation_utc = s.ColumnInt64(0);
          r.host_key = s.ColumnString(1);
          r.top_frame_site_key = s.ColumnString(2);
          r.name = s.ColumnString(3);
          r.value = s.ColumnString(4);
          r.path = s.ColumnString(5);
          r.expires_utc = s.ColumnInt64(6);
          r.is_secure = s.ColumnBool(7);
          r.is_httponly = s.ColumnBool(8);
          r.last_access_utc = s.ColumnInt64(9);
          r.has_expires = s.ColumnBool(10);
          r.is_persistent = s.ColumnBool(11);
          r.priority = s.ColumnInt(12);
          r.encrypted_value = s.ColumnBlobAsString(13);
          r.samesite = s.ColumnInt(14);
          r.source_scheme = s.ColumnInt(15);
          r.source_port = s.ColumnInt(16);
          r.last_update_utc = s.ColumnInt64(17);
          r.source_type = s.ColumnInt(18);
          r.has_cross_site_ancestor = s.ColumnBool(19);
          rows.push_back(std::move(r));
          if (rows.size() >= arc::kMaxCookieRowsRead) return {true, n, 0};
        }
        return {s.Succeeded(), n, 0};
      });

  if (unsupported) {
    read->db_status = arc::CookieDbStatus::kUnsupportedVersion;
    return read;
  }
  read->db_status = MapOpenStatus(open);
  if (read->db_status != arc::CookieDbStatus::kOk) return read;

  const arc::OpenCookiesOutcome outcome = arc::OpenCookies(
      kOs, db_version, std::move(rows), NowUs(), &OPENSSL_cleanse,
      [&](arc::Secret& key, arc::Secret& mac_v11) { return shared_key.Get(key, &mac_v11); }, shared_key.cipher(),
      [&](const arc::CookieRow& r, std::string_view value) {
        std::unique_ptr<net::CanonicalCookie> cc = BuildCanonicalCookie(r, value);
        if (!cc) return false;
        read->cookies.push_back(std::move(cc));
        return true;
      },
      read->tally);
  read->key = outcome.key;
  if (outcome.unknown_high_version_format) {
    read->db_status = arc::CookieDbStatus::kUnsupportedVersion;
    read->cookies.clear();
  }
  return read;
}

void ZanArcImport::Cookies() {
  if (!cookies_) return LocalStorage();
  if (!core_error_.empty()) return CookiesDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    pending_cookies_.reset();
    return CookiesDone("error", 0, "profile_not_ready");
  }
  if (!pending_cookies_) return CookiesDone("error", 0, "cookies_unavailable");

  cookies_result_.Set("cookiesDenied", pending_cookies_->key == arc::KeyStatus::kDenied);
  cookies_result_.Set("cookiesSkipped", pending_cookies_->tally.Skipped());
  cookies_result_.Set("cookiesSkippedAppBound", pending_cookies_->tally.app_bound);
  cookies_result_.Set("cookiesSkippedContainer", pending_cookies_->tally.container_skipped);
  cookies_result_.Set("cookiesSkippedPartitioned", pending_cookies_->tally.partitioned_other_skipped);
  cookies_result_.Set("cookiesExpired", pending_cookies_->tally.expired);

  if (pending_cookies_->cookies.empty()) {
    const arc::CookiesResult res =
        arc::SummarizeCookies(pending_cookies_->db_status, pending_cookies_->key, pending_cookies_->tally);
    if (!res.error.empty()) cookies_result_.Set("cookiesError", res.error);
    pending_cookies_.reset();
    return CookiesDone(res.status, 0, res.error);
  }

  auto* partition = profile->GetDefaultStoragePartition();
  auto* manager = partition ? partition->GetCookieManagerForBrowserProcess() : nullptr;
  if (!manager) {
    pending_cookies_.reset();
    cookies_result_.Set("cookiesError", "cookies_unavailable");
    return CookiesDone("error", 0, "cookies_unavailable");
  }

  manager->GetAllCookies(mojo::WrapCallbackWithDropHandler(
      base::BindOnce(&ZanArcImport::CookiesExisting, weak_factory_.GetWeakPtr()),
      base::BindOnce(&ZanArcImport::CookiesDone, weak_factory_.GetWeakPtr(), std::string("error"), 0,
                     std::string("cookies_unavailable"))));
}

void ZanArcImport::CookiesExisting(const net::CookieList& existing) {
  std::unique_ptr<CookiesRead> read = std::move(pending_cookies_);
  Profile* profile = run_profile_.get();
  if (!read || !profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return CookiesDone("error", 0, "profile_not_ready");
  }
  auto* partition = profile->GetDefaultStoragePartition();
  auto* manager = partition ? partition->GetCookieManagerForBrowserProcess() : nullptr;
  if (!manager) {
    cookies_result_.Set("cookiesError", "cookies_unavailable");
    return CookiesDone("error", 0, "cookies_unavailable");
  }

  std::vector<arc::CookieDedupKey> in_keys, existing_keys;
  in_keys.reserve(read->cookies.size());
  existing_keys.reserve(existing.size());
  for (const auto& cc : read->cookies) in_keys.push_back(DedupKeyOf(*cc));
  for (const auto& cc : existing) existing_keys.push_back(DedupKeyOf(cc));

  const std::vector<bool> addable = arc::AddableCookies(in_keys, existing_keys);
  std::vector<std::unique_ptr<net::CanonicalCookie>> fresh;
  for (size_t i = 0; i < read->cookies.size(); ++i) {
    if (addable.at(i)) fresh.push_back(std::move(read->cookies.at(i)));
  }
  read->tally.existing = static_cast<int>(read->cookies.size() - fresh.size());
  cookies_result_.Set("cookiesExisting", read->tally.existing);

  if (fresh.empty()) {
    read->tally.imported = 0;
    const arc::CookiesResult res = arc::SummarizeCookies(read->db_status, read->key, read->tally);
    if (!res.error.empty()) cookies_result_.Set("cookiesError", res.error);
    return CookiesDone(res.status, 0, res.error);
  }

  auto counters = base::MakeRefCounted<base::RefCountedData<WriteCounters>>();
  const arc::CookieDbStatus db_status = read->db_status;
  const arc::KeyStatus key_status = read->key;
  const arc::CookieTally base_tally = read->tally;

  base::RepeatingClosure done = base::BarrierClosure(
      fresh.size(),
      base::BindOnce(
          [](base::WeakPtr<ZanArcImport> self, scoped_refptr<base::RefCountedData<WriteCounters>> c,
             arc::CookieDbStatus db_st, arc::KeyStatus key_st, arc::CookieTally t) {
            if (!self) return;
            t.imported = c->data.written;
            t.rejected = c->data.rejected;
            self->cookies_result_.Set("cookiesRejected", t.rejected);
            self->cookies_result_.Set("cookiesSkipped", t.Skipped());
            const arc::CookiesResult res = arc::SummarizeCookies(db_st, key_st, t);
            if (!res.error.empty()) self->cookies_result_.Set("cookiesError", res.error);
            self->CookiesDone(res.status, c->data.written, res.error);
          },
          weak_factory_.GetWeakPtr(), counters, db_status, key_status, base_tally));

  // Source URL + MakeAllInclusive match M160 DevTools NetworkHandler::SetCookie / SetCookies
  // (content/browser/devtools/protocol/network_handler.cc:2538-2548, 2609-2620) so Secure, HttpOnly,
  // SameSite=None, and CHIPS partitioned cookies are all accepted without altering last_access_time.
  const net::CookieOptions options = net::CookieOptions::MakeAllInclusive();
  for (const auto& cc : fresh) {
    const GURL source_url = net::cookie_util::SimulatedCookieSource(*cc, "https");
    manager->SetCanonicalCookie(
        *cc, source_url, options,
        mojo::WrapCallbackWithDropHandler(
            base::BindOnce(
                [](scoped_refptr<base::RefCountedData<WriteCounters>> c, base::RepeatingClosure barrier,
                   net::CookieAccessResult access_result) {
                  if (access_result.status.IsInclude()) ++c->data.written;
                  else ++c->data.rejected;
                  barrier.Run();
                },
                counters, done),
            base::BindOnce(
                [](scoped_refptr<base::RefCountedData<WriteCounters>> c, base::RepeatingClosure barrier) {
                  ++c->data.rejected;
                  barrier.Run();
                },
                counters, done)));
  }
}

void ZanArcImport::CookiesDone(std::string status, int count, std::string error) {
  SetProgress("cookies", status.c_str(), count, error);
  LocalStorage();
}

}  // namespace zan
