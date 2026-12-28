// Offline C++20 tests for Chromium `Web Data` custom search engine and autofill address import policy.
// Pure standard C++20 on Linux/Windows; on macOS (__APPLE__) links system sqlite3 to verify against the real
// Google Chrome 159.0.8154.108 fixture `ui/scripts/fixtures/chrome_webdata_v161_test.sqlite` (generated from a clean
// temporary `--user-data-dir` with 2 custom search engines via chrome://settings/searchEngines and 2 addresses via
// chrome.autofillPrivate.saveAddress, cleanly exited and VACUUMed; 166 KB, WebDatabase schema v161).
#include "chrome/browser/ui/zan/zan_arc_import_autofill_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__) && !defined(ZAN_DISABLE_APPLE_SQLITE)
#include <sqlite3.h>
#endif

namespace {

using namespace zan::arc;

void TestKeywordsSqlBuilder() {
  // Missing required column -> nullopt.
  assert(!BuildKeywordsSelectSql({"id", "keyword", "short_name", "url", "prepopulate_id"}).has_value());
  assert(!BuildKeywordsSelectSql({"keyword", "short_name", "url", "prepopulate_id", "is_active"}).has_value());

  // Minimal required columns only (no optional columns).
  const auto minimal = BuildKeywordsSelectSql({"id", "keyword", "short_name", "url", "prepopulate_id", "is_active"});
  assert(minimal.has_value());
  assert(minimal->find("prepopulate_id = 0 AND is_active = 1") != std::string::npos);
  assert(minimal->find("starter_pack_id") == std::string::npos);
  assert(minimal->find("created_by_policy") == std::string::npos);

  // Full M160/M159 column set includes starter_pack, policy, and Play API filters.
  const auto full = BuildKeywordsSelectSql({"id", "keyword", "short_name", "url", "prepopulate_id", "is_active",
                                            "starter_pack_id", "created_by_policy", "enforced_by_policy",
                                            "created_from_play_api", "url_hash"});
  assert(full.has_value());
  assert(full->find("starter_pack_id = 0") != std::string::npos);
  assert(full->find("created_by_policy = 0") != std::string::npos);
  assert(full->find("enforced_by_policy = 0") != std::string::npos);
  assert(full->find("created_from_play_api = 0") != std::string::npos);
}

void TestAddressSchemaClassification() {
  assert(ClassifyAddressSchema(true, true, false, false, false, false, false) == WebDataSchema::kModern);
  assert(ClassifyAddressSchema(true, true, true, true, true, true, true) == WebDataSchema::kModern);
  assert(ClassifyAddressSchema(false, false, true, true, false, false, false) == WebDataSchema::kSplitLegacy);
  assert(ClassifyAddressSchema(false, false, false, false, true, true, false) == WebDataSchema::kSplitLegacy);
  assert(ClassifyAddressSchema(false, false, true, true, true, true, false) == WebDataSchema::kSplitLegacy);
  assert(ClassifyAddressSchema(true, false, false, false, false, false, false) == WebDataSchema::kUnsupported);
  assert(ClassifyAddressSchema(false, true, false, false, false, false, false) == WebDataSchema::kUnsupported);
  assert(ClassifyAddressSchema(false, false, false, false, false, false, true) == WebDataSchema::kUnsupported);
  assert(ClassifyAddressSchema(false, false, false, false, false, false, false) == WebDataSchema::kNone);
}

void TestRecordTypesAndCleaning() {
  assert(IsSupportedAddressRecordType(0));   // kLocalOrSyncable
  assert(IsSupportedAddressRecordType(1));   // kAccount
  assert(!IsSupportedAddressRecordType(2));  // kAccountHome
  assert(!IsSupportedAddressRecordType(3));  // kAccountWork
  assert(!IsSupportedAddressRecordType(4));  // kAccountNameEmail
  assert(!IsSupportedAddressRecordType(-1));

  // Source kAccount (1) and kLocalOrSyncable (0) both map to kLocalOrSyncable (0) on write.
  assert(TargetAddressRecordType(kAddressRecordTypeLocalOrSyncable) == kAddressRecordTypeLocalOrSyncable);
  assert(TargetAddressRecordType(kAddressRecordTypeAccount) == kAddressRecordTypeLocalOrSyncable);
  assert(TargetAddressRecordType(99) == kAddressRecordTypeLocalOrSyncable);

  // Token cleaning: strips control chars, normalizes CRLF -> LF, rejects empty/non-positive type, clamps status.
  assert(!CleanAddressToken(0, "Lin", 0).has_value());
  assert(!CleanAddressToken(-5, "Lin", 0).has_value());
  assert(!CleanAddressToken(7, "   \r\n\t  ", 0).has_value());
  const auto street = CleanAddressToken(77, "  123 Market St\r\nSuite 4\x07  ", 4);
  assert(street.has_value() && street->value == "123 Market St\nSuite 4" && street->verification_status == 4);
  const auto clamped_hi = CleanAddressToken(7, "Lin", 99);
  assert(clamped_hi.has_value() && clamped_hi->verification_status == 0);
  const auto clamped_lo = CleanAddressToken(7, "Lin", -1);
  assert(clamped_lo.has_value() && clamped_lo->verification_status == 0);

  // UTF-8 safe truncation on oversized field.
  std::string long_val(kMaxAddressFieldBytes - 1, 'a');
  long_val += "\xE4\xB8\xAD";  // 3-byte UTF-8 char straddling boundary
  const auto trunc = CleanAddressToken(7, long_val, 1);
  assert(trunc.has_value() && trunc->value.size() == kMaxAddressFieldBytes - 1);

  // Record finalization: deduplicates types, uppercases country_code, drops empty guid/tokens.
  assert(!FinalizeAddressRecord(AddressRecord{"", "en", "", "", {*street}}).has_value());
  assert(!FinalizeAddressRecord(AddressRecord{"g1", "en", "", "", {}}).has_value());
  AddressRecord rec{"  g-1  ", "en\x01", " Work ", "", {AddressToken{7, "Lin", 4}, AddressToken{7, "Dup", 0}, AddressToken{36, "us", 4}}};
  const auto fin = FinalizeAddressRecord(std::move(rec));
  assert(fin.has_value());
  assert(fin->guid == "g-1" && fin->language_code == "en" && fin->label == "Work" && fin->country_code == "US");
  assert(fin->tokens.size() == 2);
}

void TestErrorCodesAndSelection() {
  assert(AddressErrorCode(WebDataStatus::kOk).empty());
  assert(AddressErrorCode(WebDataStatus::kMissing).empty());
  assert(AddressErrorCode(WebDataStatus::kPermissionDenied) == "addresses_permission_denied");
  assert(AddressErrorCode(WebDataStatus::kUnsupportedVersion) == "addresses_unsupported_version");
  assert(AddressErrorCode(WebDataStatus::kReadFailed) == "addresses_read_failed");
  assert(AddressErrorCode(WebDataStatus::kUnavailable) == "addresses_unavailable");
  assert(AddressErrorCode(WebDataStatus::kDisabled) == "addresses_disabled");

  assert(SearchEnginesErrorCode(WebDataStatus::kOk).empty());
  assert(SearchEnginesErrorCode(WebDataStatus::kMissing).empty());
  assert(SearchEnginesErrorCode(WebDataStatus::kPermissionDenied) == "search_engines_permission_denied");
  assert(SearchEnginesErrorCode(WebDataStatus::kUnsupportedVersion) == "search_engines_unsupported_version");
  assert(SearchEnginesErrorCode(WebDataStatus::kReadFailed) == "search_engines_read_failed");
  assert(SearchEnginesErrorCode(WebDataStatus::kUnavailable) == "search_not_ready");

  const auto ok_dec = SummarizeAddresses(WebDataStatus::kOk, 2, 0);
  assert(ok_dec.status == "done" && ok_dec.error.empty());
  const auto err_dec = SummarizeAddresses(WebDataStatus::kDisabled, 0, 0);
  assert(err_dec.status == "error" && err_dec.error == "addresses_disabled");

  // Load-waiter timeout and profile-destruction transitions.
  assert(kAddressLoadTimeoutSeconds == 10);
  assert(AddressWaitErrorCode(AddressWaitOutcome::kReady).empty());
  assert(AddressWaitErrorCode(AddressWaitOutcome::kTimedOut) == "addresses_unavailable");
  assert(AddressWaitErrorCode(AddressWaitOutcome::kProfileDestroyed) == "profile_not_ready");

  const auto def_sel = Select([](const char*) { return std::optional<bool>(); });
  assert(!def_sel.addresses && !def_sel.core.search_engines);
  const auto on_sel = Select([](std::string_view k) { return std::optional<bool>(k == "addresses" || k == "searchEngines"); });
  assert(on_sel.addresses && on_sel.core.search_engines);
}

#if defined(__APPLE__) && !defined(ZAN_DISABLE_APPLE_SQLITE)
std::string FixturePath(std::string_view filename) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(filename);
}

std::string ColStr(sqlite3_stmt* st, int idx) {
  const unsigned char* p = sqlite3_column_text(st, idx);
  const int n = sqlite3_column_bytes(st, idx);
  return p ? std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
}

void TestRealChromeWebDataFixture() {
  const std::string path = FixturePath("chrome_webdata_v161_test.sqlite");
  sqlite3* db = nullptr;
  assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);

  sqlite3_stmt* st = nullptr;
  assert(sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = 'version'", -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_step(st) == SQLITE_ROW);
  assert(sqlite3_column_int(st, 0) == 161);
  sqlite3_finalize(st);

  // 1. Search engines: only the 2 user-added custom engines; prepopulated & starter-pack rows filtered out.
  std::vector<std::string> kw_cols;
  assert(sqlite3_prepare_v2(db, "PRAGMA table_info(keywords)", -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) kw_cols.push_back(ColStr(st, 1));
  sqlite3_finalize(st);
  const auto kw_sql = BuildKeywordsSelectSql(kw_cols);
  assert(kw_sql.has_value());

  std::map<std::string, assets::Engine> engines;
  assert(sqlite3_prepare_v2(db, kw_sql->c_str(), -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) {
    assets::Engine e{ColStr(st, 0), ColStr(st, 1), ColStr(st, 2)};
    if (assets::CustomSearch(sqlite3_column_int64(st, 3), e, sqlite3_column_int64(st, 4))) {
      engines.emplace(e.keyword, std::move(e));
    }
  }
  sqlite3_finalize(st);
  assert(engines.size() == 2);
  assert(engines.at("docs").name == "Example Docs");
  assert(engines.at("docs").url == "https://docs.example.com/search?q={searchTerms}");
  assert(engines.at("cs").name == "Code Search");
  assert(engines.at("cs").url == "https://code.example.org/?q={searchTerms}");
  assert(!engines.contains("google.com") && !engines.contains("@bookmarks"));

  // 2. Addresses: modern v134+ schema (`addresses` + `address_type_tokens`), exact 2 profiles.
  std::set<std::string> tables;
  assert(sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type = 'table'", -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) tables.insert(ColStr(st, 0));
  sqlite3_finalize(st);
  assert(ClassifyAddressSchema(tables.contains("addresses"), tables.contains("address_type_tokens"),
                               tables.contains("local_addresses"), tables.contains("local_addresses_type_tokens"),
                               tables.contains("contact_info"), tables.contains("contact_info_type_tokens"),
                               tables.contains("autofill_profiles")) == WebDataSchema::kModern);

  std::map<std::string, AddressRecord> by_guid;
  assert(sqlite3_prepare_v2(
             db, "SELECT guid, coalesce(language_code,''), coalesce(label,''), coalesce(record_type,0) FROM addresses",
             -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) {
    assert(IsSupportedAddressRecordType(sqlite3_column_int(st, 3)));
    AddressRecord rec;
    rec.guid = ColStr(st, 0);
    rec.language_code = ColStr(st, 1);
    rec.label = ColStr(st, 2);
    by_guid.emplace(rec.guid, std::move(rec));
  }
  sqlite3_finalize(st);
  assert(by_guid.size() == 2);

  assert(sqlite3_prepare_v2(
             db, "SELECT guid, type, coalesce(value,''), coalesce(verification_status,0) FROM address_type_tokens", -1,
             &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) {
    auto it = by_guid.find(ColStr(st, 0));
    if (it == by_guid.end()) continue;
    if (auto tok = CleanAddressToken(sqlite3_column_int(st, 1), ColStr(st, 2), sqlite3_column_int(st, 3))) {
      it->second.tokens.push_back(std::move(*tok));
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(db);

  std::map<std::string, AddressRecord> by_country;
  for (auto& [guid, rec] : by_guid) {
    auto fin = FinalizeAddressRecord(std::move(rec));
    assert(fin.has_value());
    by_country.emplace(fin->country_code, std::move(*fin));
  }
  assert(by_country.size() == 2 && by_country.contains("US") && by_country.contains("JP"));
  auto find_val = [](const AddressRecord& r, int t) -> std::string {
    for (const auto& tok : r.tokens) {
      if (tok.type == t) return tok.value;
    }
    return "";
  };
  assert(find_val(by_country.at("US"), 7) == "Lin Chen");
  assert(find_val(by_country.at("US"), 9) == "lin@example.com");
  assert(find_val(by_country.at("JP"), 7) == "Kenji Sato");
  assert(find_val(by_country.at("JP"), 9) == "kenji@example.org");
  std::cout << "arc_import_autofill_policy_test (real Chrome 159 v161 Web Data): 2/2 search engines + 2/2 addresses ok\n";
}
#endif

}  // namespace

int main() {
  TestKeywordsSqlBuilder();
  TestAddressSchemaClassification();
  TestRecordTypesAndCleaning();
  TestErrorCodesAndSelection();
#if defined(__APPLE__) && !defined(ZAN_DISABLE_APPLE_SQLITE)
  TestRealChromeWebDataFixture();
#endif
  std::cout << "arc_import_autofill_policy_test: ok\n";
  return 0;
}
