#include "chrome/browser/ui/zan/zan_arc_import_autofill.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/scoped_observation.h"
#include "base/strings/cstring_view.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/autofill/personal_data_manager_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_autofill_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_form_history_policy.h"
#include "chrome/browser/webdata_services/web_data_service_factory.h"
#include "components/autofill/core/browser/country_type.h"
#include "components/autofill/core/browser/data_manager/addresses/address_data_manager.h"
#include "components/autofill/core/browser/data_manager/personal_data_manager.h"
#include "components/autofill/core/browser/data_model/addresses/autofill_profile.h"
#include "components/autofill/core/browser/data_model/addresses/autofill_structured_address_component.h"
#include "components/autofill/core/browser/field_types.h"
#include "components/autofill/core/browser/webdata/autocomplete/autocomplete_entry.h"
#include "components/autofill/core/browser/webdata/autofill_webdata_service.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/search_engines/template_url_data.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "url/gurl.h"

namespace zan {

ZanArcImport::AddressesReadData::AddressesReadData() = default;
ZanArcImport::AddressesReadData::~AddressesReadData() = default;

ZanArcImport::FormHistoryReadData::FormHistoryReadData() = default;
ZanArcImport::FormHistoryReadData::~FormHistoryReadData() = default;

// Waits for AddressDataManager initial load to finish, or aborts cleanly on timeout or Profile shutdown.
class ZanArcImport::AddressLoadWaiter : public autofill::AddressDataManager::Observer, public ProfileObserver {
 public:
  using Callback = base::OnceCallback<void(arc::AddressWaitOutcome)>;

  AddressLoadWaiter(Profile* profile, autofill::AddressDataManager* adm, Callback on_done)
      : adm_(adm), on_done_(std::move(on_done)) {
    profile_obs_.Observe(profile);
    adm_obs_.Observe(adm);
    timer_.Start(FROM_HERE, base::Seconds(arc::kAddressLoadTimeoutSeconds),
                 base::BindOnce(&AddressLoadWaiter::Finish, base::Unretained(this),
                                arc::AddressWaitOutcome::kTimedOut));
    adm->LoadProfiles();
  }
  ~AddressLoadWaiter() override = default;

  void OnAddressDataChanged() override {
    if (adm_ && adm_->has_initial_load_finished()) Finish(arc::AddressWaitOutcome::kReady);
  }
  void OnProfileWillBeDestroyed(Profile*) override { Finish(arc::AddressWaitOutcome::kProfileDestroyed); }

 private:
  void Finish(arc::AddressWaitOutcome outcome) {
    timer_.Stop();
    adm_obs_.Reset();
    profile_obs_.Reset();
    adm_ = nullptr;
    if (on_done_) std::move(on_done_).Run(outcome);
  }

  raw_ptr<autofill::AddressDataManager> adm_;
  base::ScopedObservation<Profile, ProfileObserver> profile_obs_{this};
  base::ScopedObservation<autofill::AddressDataManager, autofill::AddressDataManager::Observer> adm_obs_{this};
  base::OneShotTimer timer_;
  Callback on_done_;
};

void ZanArcImport::AddressWaiterDeleter::operator()(AddressLoadWaiter* p) const {
  delete p;
}

namespace {

constexpr base::cstring_view kKeywordsColsSql = "PRAGMA table_info(keywords)";
constexpr base::cstring_view kModernAddrColsSql = "PRAGMA table_info(addresses)";
constexpr base::cstring_view kModernTokColsSql = "PRAGMA table_info(address_type_tokens)";
constexpr base::cstring_view kLocalAddrColsSql = "PRAGMA table_info(local_addresses)";
constexpr base::cstring_view kLocalTokColsSql = "PRAGMA table_info(local_addresses_type_tokens)";
constexpr base::cstring_view kContactAddrColsSql = "PRAGMA table_info(contact_info)";
constexpr base::cstring_view kContactTokColsSql = "PRAGMA table_info(contact_info_type_tokens)";

constexpr base::cstring_view kModernAddrSelectSql =
    "SELECT guid, coalesce(language_code,''), coalesce(label,''), coalesce(record_type,0) FROM addresses LIMIT 1000";
constexpr base::cstring_view kModernTokSelectSql =
    "SELECT guid, type, coalesce(value,''), coalesce(verification_status,0) FROM address_type_tokens "
    "WHERE length(CAST(coalesce(value,'') AS BLOB)) BETWEEN 1 AND 4096 LIMIT 64000";

constexpr base::cstring_view kLocalAddrSelectSql =
    "SELECT guid, coalesce(language_code,''), coalesce(label,''), 0 FROM local_addresses LIMIT 1000";
constexpr base::cstring_view kLocalTokSelectSql =
    "SELECT guid, type, coalesce(value,''), coalesce(verification_status,0) FROM local_addresses_type_tokens "
    "WHERE length(CAST(coalesce(value,'') AS BLOB)) BETWEEN 1 AND 4096 LIMIT 64000";

constexpr base::cstring_view kContactAddrSelectSql =
    "SELECT guid, coalesce(language_code,''), coalesce(label,''), 1 FROM contact_info LIMIT 1000";
constexpr base::cstring_view kContactTokSelectSql =
    "SELECT guid, type, coalesce(value,''), coalesce(verification_status,0) FROM contact_info_type_tokens "
    "WHERE length(CAST(coalesce(value,'') AS BLOB)) BETWEEN 1 AND 4096 LIMIT 64000";

constexpr base::cstring_view kModernAddrCountSql =
    "SELECT COUNT(*) FROM addresses WHERE coalesce(record_type,0) IN (0, 1)";
constexpr base::cstring_view kLocalAddrCountSql = "SELECT COUNT(*) FROM local_addresses";
constexpr base::cstring_view kContactAddrCountSql = "SELECT COUNT(*) FROM contact_info";

constexpr base::cstring_view kAutofillColsSql = "PRAGMA table_info(autofill)";
constexpr base::cstring_view kAutofillCountSql =
    "SELECT COUNT(*) FROM autofill WHERE length(trim(coalesce(name,''))) > 0 AND length(trim(coalesce(value,''))) > 0";
constexpr base::cstring_view kAutofillSelectSql =
    "SELECT name, value, coalesce(date_created,0), coalesce(date_last_used,0), coalesce(count,1) "
    "FROM autofill ORDER BY date_last_used DESC LIMIT 100000";

constexpr base::cstring_view kMozFormHistoryColsSql = "PRAGMA table_info(moz_formhistory)";
constexpr base::cstring_view kMozFormHistoryCountSql =
    "SELECT COUNT(*) FROM moz_formhistory "
    "WHERE fieldname != 'searchbar-history' AND length(trim(coalesce(fieldname,''))) > 0 "
    "AND length(trim(coalesce(value,''))) > 0";
constexpr base::cstring_view kMozFormHistorySelectSql =
    "SELECT fieldname, value, coalesce(timesUsed,1), coalesce(firstUsed,0), coalesce(lastUsed,0) "
    "FROM moz_formhistory WHERE fieldname != 'searchbar-history' ORDER BY lastUsed DESC LIMIT 100000";

arc::FormHistoryStatus MapFormHistoryOpenStatus(OpenDbStatus st) {
  switch (st) {
    case OpenDbStatus::kOk:
      return arc::FormHistoryStatus::kOk;
    case OpenDbStatus::kMissing:
      return arc::FormHistoryStatus::kMissing;
    case OpenDbStatus::kPermissionDenied:
      return arc::FormHistoryStatus::kPermissionDenied;
    case OpenDbStatus::kLocked:
    case OpenDbStatus::kError:
      return arc::FormHistoryStatus::kReadFailed;
  }
  return arc::FormHistoryStatus::kReadFailed;
}

int CountQueryBounded(sql::Database& db, base::cstring_view sql, int64_t cap, bool& ok) {
  sql::Statement s(db.GetUniqueStatement(sql));
  if (!s.is_valid() || !s.Step()) {
    ok = false;
    return 0;
  }
  return static_cast<int>(std::clamp<int64_t>(s.ColumnInt64(0), 0, cap));
}

arc::WebDataStatus MapOpenStatus(OpenDbStatus st) {
  switch (st) {
    case OpenDbStatus::kOk:
      return arc::WebDataStatus::kOk;
    case OpenDbStatus::kMissing:
      return arc::WebDataStatus::kMissing;
    case OpenDbStatus::kPermissionDenied:
      return arc::WebDataStatus::kPermissionDenied;
    case OpenDbStatus::kLocked:
    case OpenDbStatus::kError:
      return arc::WebDataStatus::kReadFailed;
  }
  return arc::WebDataStatus::kReadFailed;
}

std::vector<std::string> TableColumns(sql::Database& db, base::cstring_view pragma_sql) {
  std::vector<std::string> cols;
  sql::Statement s(db.GetUniqueStatement(pragma_sql));
  if (!s.is_valid()) return cols;
  while (s.Step()) cols.push_back(s.ColumnString(1));
  return cols;
}

arc::WebDataSchema DetectAddressSchema(sql::Database& db) {
  return arc::ClassifyAddressSchema(db.DoesTableExist("addresses"), db.DoesTableExist("address_type_tokens"),
                                    db.DoesTableExist("local_addresses"), db.DoesTableExist("local_addresses_type_tokens"),
                                    db.DoesTableExist("contact_info"), db.DoesTableExist("contact_info_type_tokens"),
                                    db.DoesTableExist("autofill_profiles"));
}

std::vector<std::string> TargetProfiles(const arc::BrowserSource& source,
                                        const base::FilePath& user_data,
                                        const std::string& profile_dir) {
  if (source.has_arc_proprietary && profile_dir.empty()) return ArcProfiles(user_data);
  if (!profile_dir.empty()) return {profile_dir};
  return {source.allow_root_profile ? "" : "Default"};
}

bool ReadAddressTablePair(sql::Database& db,
                          base::cstring_view addr_cols_sql,
                          base::cstring_view tok_cols_sql,
                          base::cstring_view addr_sql,
                          base::cstring_view tok_sql,
                          bool require_record_type,
                          std::vector<arc::AddressRecord>& out,
                          bool& unsupported) {
  const auto acols = TableColumns(db, addr_cols_sql);
  const auto tcols = TableColumns(db, tok_cols_sql);
  if (!arc::HasRequiredColumns(acols, {"guid", "language_code", "label"}) ||
      (require_record_type && !arc::HasColumn(acols, "record_type")) ||
      !arc::HasRequiredColumns(tcols, {"guid", "type", "value", "verification_status"})) {
    unsupported = true;
    return false;
  }
  std::map<std::string, arc::AddressRecord> by_guid;
  {
    sql::Statement s(db.GetUniqueStatement(addr_sql));
    if (!s.is_valid()) return false;
    while (s.Step()) {
      const int rtype = s.ColumnInt(3);
      if (!arc::IsSupportedAddressRecordType(rtype)) continue;
      arc::AddressRecord rec;
      rec.guid = s.ColumnString(0);
      rec.language_code = s.ColumnString(1);
      rec.label = s.ColumnString(2);
      rec.record_type = rtype;
      if (!base::IsStringUTF8(rec.guid) || !base::IsStringUTF8(rec.language_code) || !base::IsStringUTF8(rec.label)) {
        continue;
      }
      if (by_guid.size() >= arc::kMaxAddresses) break;
      by_guid.try_emplace(rec.guid, std::move(rec));
    }
    if (!s.Succeeded()) return false;
  }
  if (by_guid.empty()) return true;
  {
    sql::Statement s(db.GetUniqueStatement(tok_sql));
    if (!s.is_valid()) return false;
    while (s.Step()) {
      const std::string guid = s.ColumnString(0);
      auto it = by_guid.find(guid);
      if (it == by_guid.end() || it->second.tokens.size() >= arc::kMaxAddressTokens) continue;
      const std::string val = s.ColumnString(2);
      if (!base::IsStringUTF8(val)) continue;
      if (auto tok = arc::CleanAddressToken(s.ColumnInt(1), val, s.ColumnInt(3))) {
        it->second.tokens.push_back(std::move(*tok));
      }
    }
    if (!s.Succeeded()) return false;
  }
  for (auto& [guid, rec] : by_guid) {
    if (out.size() >= arc::kMaxAddresses) break;
    if (auto clean = arc::FinalizeAddressRecord(std::move(rec))) out.push_back(std::move(*clean));
  }
  return true;
}

int CountQuery(sql::Database& db, base::cstring_view sql, bool& ok) {
  sql::Statement s(db.GetUniqueStatement(sql));
  if (!s.is_valid() || !s.Step()) {
    ok = false;
    return 0;
  }
  return static_cast<int>(std::clamp<int64_t>(s.ColumnInt64(0), 0, static_cast<int64_t>(arc::kMaxAddresses)));
}

}  // namespace

std::string ReadChromiumSearchEngines(const arc::BrowserSource& source,
                                      const base::FilePath& root,
                                      const std::string& profile_dir,
                                      std::vector<arc::assets::Engine>& out) {
  const base::FilePath user_data = SourceUserDataDir(source, root);
  const base::FilePath db_path = SourceProfilePath(user_data, profile_dir).Append(FILE_PATH_LITERAL("Web Data"));
  bool unsupported = false;
  std::vector<arc::assets::Engine> rows;
  const OpenDbStatus open =
      OpenArcDatabase(db_path, "FirefoxImporter", arc::kMaxWebDataBytes, [&](sql::Database& db) -> arc::QueryResult {
        rows.clear();
        unsupported = false;
        if (!db.DoesTableExist("keywords")) return {true, 0, 0};
        const auto query = arc::BuildKeywordsSelectSql(TableColumns(db, kKeywordsColsSql));
        if (!query) {
          unsupported = true;
          return {true, 0, 0};
        }
        sql::Statement s(db.GetReadonlyStatement(*query));
        if (!s.is_valid()) return {false, 0, 0};
        size_t seen = 0;
        while (s.Step()) {
          ++seen;
          arc::assets::Engine e{s.ColumnString(0), s.ColumnString(1), s.ColumnString(2)};
          if (!arc::assets::CustomSearch(s.ColumnInt64(3), e, s.ColumnInt64(4)) || !base::IsStringUTF8(e.keyword) ||
              !base::IsStringUTF8(e.name) || !base::IsStringUTF8(e.url)) {
            continue;
          }
          const GURL url(e.url);
          if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) continue;
          rows.push_back(std::move(e));
          if (rows.size() >= arc::assets::kMaxSearchEngines) return {true, seen, 0};
        }
        return {s.Succeeded(), seen, 0};
      });
  if (open != OpenDbStatus::kOk) return arc::SearchEnginesErrorCode(MapOpenStatus(open));
  if (unsupported) return arc::SearchEnginesErrorCode(arc::WebDataStatus::kUnsupportedVersion);
  std::set<std::u16string> seen_kw;
  for (auto& e : rows) {
    TemplateURLData data;
    data.SetKeyword(base::UTF8ToUTF16(e.keyword));
    if (data.keyword().empty() || !seen_kw.insert(data.keyword()).second) continue;
    out.push_back(std::move(e));
    if (out.size() >= arc::assets::kMaxSearchEngines) break;
  }
  return "";
}

AddressScanSummary CountArcAddresses(const arc::BrowserSource& source,
                                     const base::FilePath& user_data,
                                     const std::string& profile_dir,
                                     bool quiet) {
  AddressScanSummary summary;
  if (quiet) return summary;  // Quiet NTP probe avoids opening/copying Web Data.
  arc::WebDataStatus worst = arc::WebDataStatus::kMissing;
  for (const std::string& dir : TargetProfiles(source, user_data, profile_dir)) {
    const base::FilePath db_path = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Web Data"));
    int count = 0;
    bool unsupported = false;
    const OpenDbStatus open =
        OpenArcDatabase(db_path, "FirefoxImporter", arc::kMaxWebDataBytes, [&](sql::Database& db) -> arc::QueryResult {
          count = 0;
          unsupported = false;
          const arc::WebDataSchema schema = DetectAddressSchema(db);
          if (schema == arc::WebDataSchema::kNone) return {true, 0, 0};
          if (schema == arc::WebDataSchema::kUnsupported) {
            unsupported = true;
            return {true, 0, 0};
          }
          bool ok = true;
          if (schema == arc::WebDataSchema::kModern) {
            count = CountQuery(db, kModernAddrCountSql, ok);
          } else {
            if (db.DoesTableExist("local_addresses")) count += CountQuery(db, kLocalAddrCountSql, ok);
            if (db.DoesTableExist("contact_info")) count += CountQuery(db, kContactAddrCountSql, ok);
          }
          return {ok, 1, 0};
        });
    if (open == OpenDbStatus::kMissing) continue;
    if (open != OpenDbStatus::kOk) {
      if (worst == arc::WebDataStatus::kMissing) worst = MapOpenStatus(open);
      continue;
    }
    if (unsupported) {
      if (worst == arc::WebDataStatus::kMissing) worst = arc::WebDataStatus::kUnsupportedVersion;
      continue;
    }
    worst = arc::WebDataStatus::kOk;
    summary.count = std::min(summary.count + count, static_cast<int>(arc::kMaxAddresses));
  }
  if (summary.count == 0 && worst != arc::WebDataStatus::kOk && worst != arc::WebDataStatus::kMissing) {
    summary.error = arc::AddressErrorCode(worst);
  }
  return summary;
}

std::unique_ptr<ZanArcImport::AddressesReadData> ReadArcAddresses(const arc::BrowserSource* source,
                                                                  base::FilePath root,
                                                                  std::string profile_dir) {
  auto out = std::make_unique<ZanArcImport::AddressesReadData>();
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  arc::WebDataStatus worst = arc::WebDataStatus::kMissing;
  for (const std::string& dir : TargetProfiles(*source, user_data, profile_dir)) {
    const base::FilePath db_path = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Web Data"));
    std::vector<arc::AddressRecord> batch;
    bool unsupported = false;
    const OpenDbStatus open =
        OpenArcDatabase(db_path, "FirefoxImporter", arc::kMaxWebDataBytes, [&](sql::Database& db) -> arc::QueryResult {
          batch.clear();
          unsupported = false;
          const arc::WebDataSchema schema = DetectAddressSchema(db);
          if (schema == arc::WebDataSchema::kNone) return {true, 0, 0};
          if (schema == arc::WebDataSchema::kUnsupported) {
            unsupported = true;
            return {true, 0, 0};
          }
          bool ok = true;
          if (schema == arc::WebDataSchema::kModern) {
            ok = ReadAddressTablePair(db, kModernAddrColsSql, kModernTokColsSql, kModernAddrSelectSql,
                                      kModernTokSelectSql, true, batch, unsupported);
          } else {
            if (db.DoesTableExist("local_addresses") && db.DoesTableExist("local_addresses_type_tokens")) {
              ok &= ReadAddressTablePair(db, kLocalAddrColsSql, kLocalTokColsSql, kLocalAddrSelectSql,
                                         kLocalTokSelectSql, false, batch, unsupported);
            }
            if (ok && db.DoesTableExist("contact_info") && db.DoesTableExist("contact_info_type_tokens")) {
              ok &= ReadAddressTablePair(db, kContactAddrColsSql, kContactTokColsSql, kContactAddrSelectSql,
                                         kContactTokSelectSql, false, batch, unsupported);
            }
          }
          return {ok || unsupported, batch.size(), 0};
        });
    if (open == OpenDbStatus::kMissing) continue;
    if (open != OpenDbStatus::kOk) {
      if (worst == arc::WebDataStatus::kMissing) worst = MapOpenStatus(open);
      continue;
    }
    if (unsupported) {
      if (worst == arc::WebDataStatus::kMissing) worst = arc::WebDataStatus::kUnsupportedVersion;
      continue;
    }
    worst = arc::WebDataStatus::kOk;
    for (auto& rec : batch) {
      if (out->records.size() >= arc::kMaxAddresses) break;
      out->records.push_back(std::move(rec));
    }
  }
  out->status = out->records.empty() ? worst : arc::WebDataStatus::kOk;
  return out;
}

void ZanArcImport::Addresses() {
  if (!addresses_) return FormHistory();
  if (!core_error_.empty()) return AddressesDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return AddressesDone("error", 0, "profile_not_ready");
  }
  SetProgress("addresses", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadArcAddresses, run_source_.get(), run_root_, run_profile_dir_),
          base::BindOnce(&ZanArcImport::AddressesRead, weak_factory_.GetWeakPtr()))) {
    addresses_result_.Set("addressesError", "addresses_unavailable");
    AddressesDone("error", 0, "addresses_unavailable");
  }
}

void ZanArcImport::AddressesRead(std::unique_ptr<AddressesReadData> data) {
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return AddressesDone("error", 0, "profile_not_ready");
  }
  if (!data) {
    addresses_result_.Set("addressesError", "addresses_read_failed");
    return AddressesDone("error", 0, "addresses_read_failed");
  }
  if (data->records.empty()) {
    const arc::WebDataDecision dec = arc::SummarizeAddresses(data->status, 0, 0);
    if (!dec.error.empty()) addresses_result_.Set("addressesError", dec.error);
    return AddressesDone(dec.status, 0, dec.error);
  }
  auto* pdm = autofill::PersonalDataManagerFactory::GetForBrowserContext(profile);
  if (!pdm) {
    addresses_result_.Set("addressesError", "addresses_unavailable");
    return AddressesDone("error", 0, "addresses_unavailable");
  }
  autofill::AddressDataManager& adm = pdm->address_data_manager();
  if (!adm.IsAutofillProfileEnabled()) {
    addresses_result_.Set("addressesError", "addresses_disabled");
    return AddressesDone("error", 0, "addresses_disabled");
  }
  pending_addresses_ = std::move(data);
  if (!adm.has_initial_load_finished()) {
    address_waiter_.reset(new AddressLoadWaiter(
        profile, &adm,
        base::BindOnce(
            [](base::WeakPtr<ZanArcImport> self, arc::AddressWaitOutcome outcome) {
              if (!self) return;
              const std::string err = arc::AddressWaitErrorCode(outcome);
              if (!err.empty()) {
                self->addresses_result_.Set("addressesError", err);
                self->AddressesDone("error", 0, err);
                return;
              }
              self->AddressesApply();
            },
            weak_factory_.GetWeakPtr())));
    return;
  }
  AddressesApply();
}

void ZanArcImport::AddressesApply() {
  address_waiter_.reset();
  std::unique_ptr<AddressesReadData> data = std::move(pending_addresses_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return AddressesDone("error", 0, "profile_not_ready");
  }
  if (!data) return AddressesDone("done", 0, "");
  auto* pdm = autofill::PersonalDataManagerFactory::GetForBrowserContext(profile);
  if (!pdm) {
    addresses_result_.Set("addressesError", "addresses_unavailable");
    return AddressesDone("error", 0, "addresses_unavailable");
  }
  autofill::AddressDataManager& adm = pdm->address_data_manager();
  if (!adm.IsAutofillProfileEnabled()) {
    addresses_result_.Set("addressesError", "addresses_disabled");
    return AddressesDone("error", 0, "addresses_disabled");
  }
  const std::vector<const autofill::AutofillProfile*> existing = adm.GetProfiles();
  std::vector<autofill::AutofillProfile> added;
  int imported = 0;
  int skipped_existing = 0;
  for (const arc::AddressRecord& rec : data->records) {
    autofill::AutofillProfile ap(
        static_cast<autofill::AutofillProfile::RecordType>(arc::TargetAddressRecordType(rec.record_type)),
        autofill::AddressCountryCode(rec.country_code));
    if (!rec.language_code.empty()) ap.set_language_code(rec.language_code);
    if (!rec.label.empty()) ap.set_profile_label(rec.label);
    for (const arc::AddressToken& tok : rec.tokens) {
      const std::optional<autofill::FieldType> ft = autofill::ToSafeFieldType(tok.type);
      if (!ft || !autofill::AutofillProfile::kDatabaseStoredTypes.contains(*ft)) continue;
      ap.SetRawInfoWithVerificationStatus(*ft, base::UTF8ToUTF16(tok.value),
                                          static_cast<autofill::VerificationStatus>(tok.verification_status));
    }
    ap.FinalizeAfterImport();
    if (ap.IsEmpty(adm.app_locale())) continue;
    const bool dup_existing =
        std::ranges::any_of(existing, [&](const autofill::AutofillProfile* o) { return o && o->Compare(ap) == 0; });
    const bool dup_batch =
        std::ranges::any_of(added, [&](const autofill::AutofillProfile& o) { return o.Compare(ap) == 0; });
    if (dup_existing || dup_batch) {
      ++skipped_existing;
      continue;
    }
    adm.AddProfile(ap);
    added.push_back(std::move(ap));
    ++imported;
  }
  addresses_result_.Set("addresses", imported);
  addresses_result_.Set("addressesExisting", skipped_existing);
  const arc::WebDataDecision dec = arc::SummarizeAddresses(data->status, imported, skipped_existing);
  if (!dec.error.empty()) addresses_result_.Set("addressesError", dec.error);
  AddressesDone(dec.status, imported, dec.error);
}

void ZanArcImport::AddressesDone(std::string status, int count, std::string error) {
  address_waiter_.reset();
  pending_addresses_.reset();
  SetProgress("addresses", status.c_str(), count, error);
  FormHistory();
}

FormHistoryScanSummary CountArcFormHistory(const arc::BrowserSource& source,
                                           const base::FilePath& user_data,
                                           const std::string& profile_dir,
                                           bool quiet) {
  FormHistoryScanSummary summary;
  if (quiet) return summary;  // Quiet NTP probe avoids opening/copying Web Data.
  arc::FormHistoryStatus worst = arc::FormHistoryStatus::kMissing;
  for (const std::string& dir : TargetProfiles(source, user_data, profile_dir)) {
    const base::FilePath db_path = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Web Data"));
    int count = 0;
    bool unsupported = false;
    const OpenDbStatus open =
        OpenArcDatabase(db_path, "FirefoxImporter", arc::kMaxWebDataBytes, [&](sql::Database& db) -> arc::QueryResult {
          count = 0;
          unsupported = false;
          if (!db.DoesTableExist("autofill")) return {true, 0, 0};
          if (!arc::HasChromiumFormHistoryColumns(TableColumns(db, kAutofillColsSql))) {
            unsupported = true;
            return {true, 0, 0};
          }
          bool ok = true;
          count = CountQueryBounded(db, kAutofillCountSql, static_cast<int64_t>(arc::kMaxFormHistory), ok);
          return {ok, 1, 0};
        });
    if (open == OpenDbStatus::kMissing) continue;
    if (open != OpenDbStatus::kOk) {
      if (worst == arc::FormHistoryStatus::kMissing) worst = MapFormHistoryOpenStatus(open);
      continue;
    }
    if (unsupported) {
      if (worst == arc::FormHistoryStatus::kMissing) worst = arc::FormHistoryStatus::kUnsupportedVersion;
      continue;
    }
    worst = arc::FormHistoryStatus::kOk;
    summary.count = std::min(summary.count + count, static_cast<int>(arc::kMaxFormHistory));
  }
  if (summary.count == 0 && worst != arc::FormHistoryStatus::kOk && worst != arc::FormHistoryStatus::kMissing) {
    summary.error = arc::FormHistoryErrorCode(worst);
  }
  return summary;
}

FormHistoryScanSummary CountFirefoxFormHistory(const base::FilePath& root,
                                               const std::string& profile_dir,
                                               bool quiet) {
  FormHistoryScanSummary summary;
  if (quiet) return summary;  // Quiet NTP probe avoids opening/copying formhistory.sqlite.
  const base::FilePath prof = ResolveFirefoxProfileDir(root, profile_dir);
  if (prof.empty()) return summary;
  const base::FilePath db_path = prof.Append(FILE_PATH_LITERAL("formhistory.sqlite"));
  int count = 0;
  bool unsupported = false;
  const OpenDbStatus open =
      OpenArcDatabase(db_path, "FirefoxImporter", arc::kMaxFormHistoryDbBytes,
                      [&](sql::Database& db) -> arc::QueryResult {
                        count = 0;
                        unsupported = false;
                        if (!db.DoesTableExist("moz_formhistory")) return {true, 0, 0};
                        if (!arc::HasFirefoxFormHistoryColumns(TableColumns(db, kMozFormHistoryColsSql))) {
                          unsupported = true;
                          return {true, 0, 0};
                        }
                        bool ok = true;
                        count = CountQueryBounded(db, kMozFormHistoryCountSql,
                                                  static_cast<int64_t>(arc::kMaxFormHistory), ok);
                        return {ok, 1, 0};
                      });
  if (open == OpenDbStatus::kMissing) return summary;
  if (open != OpenDbStatus::kOk) {
    summary.error = arc::FormHistoryErrorCode(MapFormHistoryOpenStatus(open));
    return summary;
  }
  if (unsupported) {
    summary.error = arc::FormHistoryErrorCode(arc::FormHistoryStatus::kUnsupportedVersion);
    return summary;
  }
  summary.count = count;
  return summary;
}

std::unique_ptr<ZanArcImport::FormHistoryReadData> ReadArcFormHistory(const arc::BrowserSource* source,
                                                                      base::FilePath root,
                                                                      std::string profile_dir) {
  auto out = std::make_unique<ZanArcImport::FormHistoryReadData>();
  std::vector<arc::FormHistoryEntry> raw;
  arc::FormHistoryStatus worst = arc::FormHistoryStatus::kMissing;
  if (arc::IsFirefoxFamily(*source)) {
    const base::FilePath prof = ResolveFirefoxProfileDir(root, profile_dir);
    if (!prof.empty()) {
      const base::FilePath db_path = prof.Append(FILE_PATH_LITERAL("formhistory.sqlite"));
      bool unsupported = false;
      std::vector<arc::FormHistoryEntry> batch;
      size_t batch_read = 0, batch_skipped = 0;
      const OpenDbStatus open = OpenArcDatabase(
          db_path, "FirefoxImporter", arc::kMaxFormHistoryDbBytes, [&](sql::Database& db) -> arc::QueryResult {
            batch.clear();
            batch_read = 0;
            batch_skipped = 0;
            unsupported = false;
            if (!db.DoesTableExist("moz_formhistory")) return {true, 0, 0};
            if (!arc::HasFirefoxFormHistoryColumns(TableColumns(db, kMozFormHistoryColsSql))) {
              unsupported = true;
              return {true, 0, 0};
            }
            sql::Statement s(db.GetUniqueStatement(kMozFormHistorySelectSql));
            if (!s.is_valid()) return {false, 0, 0};
            while (s.Step()) {
              ++batch_read;
              const std::string fieldname = s.ColumnString(0);
              const std::string value = s.ColumnString(1);
              if (auto entry = arc::TakeFirefoxFormHistoryRow(fieldname, value, s.ColumnInt64(2), s.ColumnInt64(3),
                                                              s.ColumnInt64(4))) {
                batch.push_back(std::move(*entry));
              } else {
                ++batch_skipped;
              }
            }
            return {s.Succeeded(), batch_read, 0};
          });
      if (open == OpenDbStatus::kOk) {
        if (unsupported) {
          worst = arc::FormHistoryStatus::kUnsupportedVersion;
        } else {
          worst = arc::FormHistoryStatus::kOk;
          out->tally.total_read += batch_read;
          out->tally.skipped += batch_skipped;
          for (auto& e : batch) raw.push_back(std::move(e));
        }
      } else if (open != OpenDbStatus::kMissing) {
        worst = MapFormHistoryOpenStatus(open);
      }
    }
  } else {
    const base::FilePath user_data = SourceUserDataDir(*source, root);
    for (const std::string& dir : TargetProfiles(*source, user_data, profile_dir)) {
      const base::FilePath db_path = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Web Data"));
      bool unsupported = false;
      std::vector<arc::FormHistoryEntry> batch;
      size_t batch_read = 0, batch_skipped = 0;
      const OpenDbStatus open = OpenArcDatabase(
          db_path, "FirefoxImporter", arc::kMaxWebDataBytes, [&](sql::Database& db) -> arc::QueryResult {
            batch.clear();
            batch_read = 0;
            batch_skipped = 0;
            unsupported = false;
            if (!db.DoesTableExist("autofill")) return {true, 0, 0};
            if (!arc::HasChromiumFormHistoryColumns(TableColumns(db, kAutofillColsSql))) {
              unsupported = true;
              return {true, 0, 0};
            }
            sql::Statement s(db.GetUniqueStatement(kAutofillSelectSql));
            if (!s.is_valid()) return {false, 0, 0};
            while (s.Step()) {
              ++batch_read;
              const std::string name = s.ColumnString(0);
              const std::string value = s.ColumnString(1);
              if (auto entry = arc::TakeChromiumFormHistoryRow(name, value, s.ColumnInt64(2), s.ColumnInt64(3),
                                                               s.ColumnInt64(4))) {
                batch.push_back(std::move(*entry));
              } else {
                ++batch_skipped;
              }
            }
            return {s.Succeeded(), batch_read, 0};
          });
      if (open == OpenDbStatus::kMissing) continue;
      if (open != OpenDbStatus::kOk) {
        if (worst == arc::FormHistoryStatus::kMissing) worst = MapFormHistoryOpenStatus(open);
        continue;
      }
      if (unsupported) {
        if (worst == arc::FormHistoryStatus::kMissing) worst = arc::FormHistoryStatus::kUnsupportedVersion;
        continue;
      }
      worst = arc::FormHistoryStatus::kOk;
      out->tally.total_read += batch_read;
      out->tally.skipped += batch_skipped;
      for (auto& e : batch) raw.push_back(std::move(e));
    }
  }
  out->entries = arc::FinalizeFormHistoryEntries(std::move(raw), out->tally);
  out->status = out->entries.empty() ? worst : arc::FormHistoryStatus::kOk;
  return out;
}

void ZanArcImport::FormHistory() {
  if (!form_history_) return OpenTabs();
  if (!core_error_.empty()) return FormHistoryDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return FormHistoryDone("error", 0, "profile_not_ready");
  }
  SetProgress("formHistory", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadArcFormHistory, run_source_.get(), run_root_, run_profile_dir_),
          base::BindOnce(&ZanArcImport::FormHistoryRead, weak_factory_.GetWeakPtr()))) {
    form_history_result_.Set("formHistoryError", "form_history_unavailable");
    FormHistoryDone("error", 0, "form_history_unavailable");
  }
}

void ZanArcImport::FormHistoryRead(std::unique_ptr<FormHistoryReadData> data) {
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return FormHistoryDone("error", 0, "profile_not_ready");
  }
  if (!data) {
    form_history_result_.Set("formHistoryError", "form_history_read_failed");
    return FormHistoryDone("error", 0, "form_history_read_failed");
  }
  const int skipped = static_cast<int>(data->tally.skipped);
  form_history_result_.Set("formHistorySkipped", skipped);
  if (data->entries.empty()) {
    const arc::WebDataDecision dec = arc::SummarizeFormHistory(data->status, 0, skipped);
    if (!dec.error.empty()) form_history_result_.Set("formHistoryError", dec.error);
    return FormHistoryDone(dec.status, 0, dec.error);
  }
  scoped_refptr<autofill::AutofillWebDataService> web_data =
      WebDataServiceFactory::GetAutofillWebDataForProfile(profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!web_data) {
    form_history_result_.Set("formHistoryError", "form_history_unavailable");
    return FormHistoryDone("error", 0, "form_history_unavailable");
  }
  std::vector<autofill::AutocompleteEntry> entries;
  entries.reserve(data->entries.size());
  for (const arc::FormHistoryEntry& e : data->entries) {
    entries.emplace_back(autofill::AutocompleteKey(base::UTF8ToUTF16(e.name), base::UTF8ToUTF16(e.value)),
                         base::Time::FromTimeT(e.date_created_s), base::Time::FromTimeT(e.date_last_used_s));
  }
  web_data->UpdateAutocompleteEntries(entries);
  const int imported = static_cast<int>(entries.size());
  form_history_result_.Set("formHistory", imported);
  const arc::WebDataDecision dec = arc::SummarizeFormHistory(data->status, imported, skipped);
  if (!dec.error.empty()) form_history_result_.Set("formHistoryError", dec.error);
  FormHistoryDone(dec.status, imported, dec.error);
}

void ZanArcImport::FormHistoryDone(std::string status, int count, std::string error) {
  SetProgress("formHistory", status.c_str(), count, error);
  OpenTabs();
}

}  // namespace zan
