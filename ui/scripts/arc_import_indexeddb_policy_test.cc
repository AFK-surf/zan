// Offline tests of Chromium-family IndexedDB import policy: origin identifier parsing (ports, IPv6,
// subdomains, non-http schemes, malformed names), LevelDB+Blob/SQLite merging & Zan rollout backend
// selection, existing-site skipping, `Last Version` major-version gating, byte/file/site caps, honest
// reason codes, non-colliding temp names, real Chrome 159.0.8154.108 LevelDB+Blob & SQLite fixtures,
// and real-filesystem copy / atomic commit / rollback / stale-temp cleanup (pure standard C++20).
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_indexeddb_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

namespace fs = std::filesystem;
using namespace zan::arc;

namespace {

std::string FixturePath(std::string_view rel) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(rel);
}

std::string ReadTextFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  assert(in.is_open());
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void TestOriginIdentifierParsing() {
  // Standard http/https origins, subdomains, explicit & default-port normalization.
  const auto p1 = ParseOriginIdentifier("https_example.com_0");
  assert(p1 && p1->is_http_or_https && p1->origin_key == "https://example.com");

  const auto p2 = ParseOriginIdentifier("http_sub.a.example.com_8080");
  assert(p2 && p2->is_http_or_https && p2->origin_key == "http://sub.a.example.com:8080");

  const auto p3 = ParseOriginIdentifier("http_127.0.0.1_45124");
  assert(p3 && p3->is_http_or_https && p3->origin_key == "http://127.0.0.1:45124");

  const auto p4 = ParseOriginIdentifier("http_example.com_80");
  assert(p4 && p4->is_http_or_https && p4->origin_key == "http://example.com");

  const auto p5 = ParseOriginIdentifier("https_example.com_443");
  assert(p5 && p5->is_http_or_https && p5->origin_key == "https://example.com");

  // IPv6 escaped literals: "[__1]" -> "[::1]", "[2001_db8__1]" -> "[2001:db8::1]".
  const auto ipv6_1 = ParseOriginIdentifier("https_[__1]_8443");
  assert(ipv6_1 && ipv6_1->is_http_or_https && ipv6_1->origin_key == "https://[::1]:8443");

  const auto ipv6_2 = ParseOriginIdentifier("http_[2001_db8__1]_0");
  assert(ipv6_2 && ipv6_2->is_http_or_https && ipv6_2->origin_key == "http://[2001:db8::1]");

  // Non-http(s) schemes: valid identifiers with is_http_or_https == false.
  for (std::string_view non_http : {
           "chrome-extension_abcdefghijklmnopabcdefghijklmnop_0",
           "chrome_settings_0",
           "devtools_devtools_0",
           "file__0",
       }) {
    const auto p = ParseOriginIdentifier(non_http);
    assert(p && !p->is_http_or_https);
  }

  // Malformed names -> std::nullopt.
  for (std::string_view bad : {
           "",
           "no_port",
           "_example.com_0",
           "https__0",
           "https_example.com_99999",
           "https_example.com_01",
           "https_example.com_-1",
           "https_.._0",
           "https_a..b_0",
           "https_.example.com_0",
           "https_example.com._0",
           "https_a/b_0",
           "https_EXAMPLE.com_0",
           "https_[bad]_0",
           ".zan-import-123-0-leveldb",
       }) {
    assert(!ParseOriginIdentifier(bad).has_value());
  }
}

void TestClassificationAndTempNames() {
  const auto c_ldb = ClassifyIndexedDbEntry("https_example.com_0.indexeddb.leveldb");
  assert(c_ldb.kind == IndexedDbEntryKind::kLevelDb && c_ldb.origin_id == "https_example.com_0");

  const auto c_blob = ClassifyIndexedDbEntry("https_example.com_0.indexeddb.blob");
  assert(c_blob.kind == IndexedDbEntryKind::kBlob && c_blob.origin_id == "https_example.com_0");

  const auto c_sq = ClassifyIndexedDbEntry("https_example.com_0");
  assert(c_sq.kind == IndexedDbEntryKind::kSqlite && c_sq.origin_id == "https_example.com_0");

  for (std::string_view part : {"leveldb", "blob", "sqlite"}) {
    const std::string tmp = MakeIndexedDbTempName(123456789u, 0, part);
    assert(IsIndexedDbTempName(tmp));
    assert(ClassifyIndexedDbEntry(tmp).kind == IndexedDbEntryKind::kTemp);
    assert(!ParseOriginIdentifier(tmp).has_value());
  }

  // SQLite DB file naming per file_path_util.cc:39-49.
  assert(IsSqliteIndexedDbFile("0"));
  assert(IsSqliteIndexedDbFile("A6VJZMGPYKSFC2XBG3U6YFAMXZXXQRYMMXDZCDQAKEYEP6K6DREQ"));
  assert(!IsSqliteIndexedDbFile("A6VJZMGPYKSFC2XBG3U6YFAMXZXXQRYMMXDZCDQAKEYEP6K6DREQ-wal"));
  assert(!IsSqliteIndexedDbFile("LOCK"));
  assert(!IsSqliteIndexedDbFile("short"));
}

void TestLastVersionAndSourceCatalog() {
  assert(ParseChromiumMajorVersion("159.0.8154.108") == 159);
  assert(ParseChromiumMajorVersion("160.0.8195.19\r\n") == 160);
  assert(ParseChromiumMajorVersion("132.1.74.48") == 132);
  assert(!ParseChromiumMajorVersion("").has_value());
  assert(!ParseChromiumMajorVersion("160").has_value());
  assert(!ParseChromiumMajorVersion("160.0.").has_value());
  assert(!ParseChromiumMajorVersion("0160.0.1.0").has_value());
  assert(!ParseChromiumMajorVersion("160.0.1.2.3").has_value());
  assert(!ParseChromiumMajorVersion("abc.1.2.3").has_value());

  assert(CheckIndexedDbSourceVersion(true, "159.0.8154.108", 160) == IndexedDbStatus::kOk);
  assert(CheckIndexedDbSourceVersion(true, "160.0.8195.19", 160) == IndexedDbStatus::kOk);
  assert(CheckIndexedDbSourceVersion(true, "161.0.0.0", 160) == IndexedDbStatus::kSourceNewer);
  assert(CheckIndexedDbSourceVersion(true, std::nullopt, 160) == IndexedDbStatus::kSourceVersionUnknown);
  assert(CheckIndexedDbSourceVersion(true, "garbage", 160) == IndexedDbStatus::kSourceVersionUnknown);
  assert(CheckIndexedDbSourceVersion(false, "159.0.8154.108", 160) == IndexedDbStatus::kSourceVersionUnknown);

  // Verify browser source catalog `last_version_is_chromium_major` flags.
  assert(FindSource("chrome")->last_version_is_chromium_major);
  assert(FindSource("chrome-beta")->last_version_is_chromium_major);
  assert(FindSource("chrome-canary")->last_version_is_chromium_major);
  assert(FindSource("edge")->last_version_is_chromium_major);
  assert(FindSource("brave")->last_version_is_chromium_major);
  assert(FindSource("chromium")->last_version_is_chromium_major);
  assert(!FindSource("arc")->last_version_is_chromium_major);
  assert(!FindSource("vivaldi")->last_version_is_chromium_major);
  assert(!FindSource("opera")->last_version_is_chromium_major);
  assert(!FindSource("dia")->last_version_is_chromium_major);
}

void TestPlanningMergingExistingLimitsAndSummaries() {
  std::vector<IndexedDbDirStats> src = {
      // Origin with both LevelDB + Blob -> merged into 1 plan with 2 dirs.
      {"https_a.example_0.indexeddb.leveldb", true, false, 4, 1000},
      {"https_a.example_0.indexeddb.blob", true, false, 2, 500},
      // Origin with BOTH LevelDB and SQLite -> kLevelDbPrefer picks LevelDB only.
      {"https_both.example_0.indexeddb.leveldb", true, false, 3, 400},
      {"https_both.example_0", true, true, 1, 200},
      // Origin with SQLite only -> kLevelDbPrefer picks SQLite.
      {"https_sq.example_0", true, true, 2, 800},
      // Existing in Zan (via .blob alone) -> whole site skipped.
      {"https_exist.example_0.indexeddb.leveldb", true, false, 2, 100},
      // Non-http schemes -> sites_skipped_scheme.
      {"chrome-extension_abcdefghijklmnopabcdefghijklmnop_0.indexeddb.leveldb", true, false, 2, 100},
      {"file__0.indexeddb.leveldb", true, false, 2, 100},
      // Malformed -> sites_malformed.
      {"not_valid_dir", true, false, 1, 50},
      // Stale temp dir -> ignored silently.
      {".zan-import-999-0-leveldb", true, false, 1, 50},
      // Over per-site byte limit -> sites_over_limit.
      {"https_huge.example_0.indexeddb.leveldb", true, false, 2, 5000},
  };
  std::vector<std::string> target_existing = {"https_exist.example_0.indexeddb.blob"};

  IndexedDbTally tally;
  IndexedDbLimits limits;
  limits.max_site_bytes = 2000;
  const auto plans = PlanIndexedDbSites(src, target_existing, IndexedDbTargetMode::kLevelDbPrefer, 42, tally, limits);

  assert(plans.size() == 3);
  assert(plans[0].origin_key == "https://a.example" && plans[0].backend == IndexedDbBackend::kLevelDb &&
         plans[0].dirs.size() == 2);
  assert(plans[1].origin_key == "https://both.example" && plans[1].backend == IndexedDbBackend::kLevelDb &&
         plans[1].dirs.size() == 1);
  assert(plans[2].origin_key == "https://sq.example" && plans[2].backend == IndexedDbBackend::kSqlite &&
         plans[2].dirs.size() == 1);
  assert(tally.sites_existing == 1);
  assert(tally.sites_skipped_scheme == 2);
  assert(tally.sites_malformed == 1);
  assert(tally.sites_over_limit == 1);
  assert(!tally.limit_reached);

  // Target mode kSqliteOnly skips LevelDB-only origins and counts sites_skipped_backend.
  IndexedDbTally sq_tally;
  const auto sq_plans = PlanIndexedDbSites(src, target_existing, IndexedDbTargetMode::kSqliteOnly, 43, sq_tally, limits);
  assert(sq_plans.size() == 2);  // both.example (via sqlite) + sq.example
  assert(sq_tally.sites_skipped_backend == 2);  // a.example + huge.example

  // Global site cap sets limit_reached.
  IndexedDbTally cap_tally;
  IndexedDbLimits cap_limits;
  cap_limits.max_sites = 1;
  cap_limits.max_site_bytes = 10000;
  const auto cap_plans = PlanIndexedDbSites(src, target_existing, IndexedDbTargetMode::kLevelDbPrefer, 44, cap_tally, cap_limits);
  assert(cap_plans.size() == 1 && cap_tally.limit_reached);

  // Scan & Run summary reason codes.
  assert(SummarizeIndexedDbScan(true, IndexedDbStatus::kOk).available);
  assert(!SummarizeIndexedDbScan(false, IndexedDbStatus::kMissing).available);
  assert(SummarizeIndexedDbScan(false, IndexedDbStatus::kMissing).error.empty());
  assert(SummarizeIndexedDbScan(false, IndexedDbStatus::kPermissionDenied).error == "indexed_db_permission_denied");
  assert(SummarizeIndexedDbScan(false, IndexedDbStatus::kReadFailed).error == "indexed_db_read_failed");

  assert(SummarizeIndexedDb(IndexedDbStatus::kMissing, {}).status == "done");
  assert(SummarizeIndexedDb(IndexedDbStatus::kPermissionDenied, {}).error == "indexed_db_permission_denied");
  const auto res_newer = SummarizeIndexedDb(IndexedDbStatus::kSourceNewer, {});
  assert(res_newer.status == "skipped" && res_newer.error == "indexed_db_source_newer");
  const auto res_unknown = SummarizeIndexedDb(IndexedDbStatus::kSourceVersionUnknown, {});
  assert(res_unknown.status == "skipped" && res_unknown.error == "indexed_db_source_version_unknown");
  assert(SummarizeIndexedDb(IndexedDbStatus::kReadFailed, {}).error == "indexed_db_read_failed");
  assert(SummarizeIndexedDb(IndexedDbStatus::kCopyFailed, {}).error == "indexed_db_copy_failed");
  IndexedDbTally fail_t;
  fail_t.sites_failed = 2;
  assert(SummarizeIndexedDb(IndexedDbStatus::kOk, fail_t).error == "indexed_db_copy_failed");
}

// Pure standard C++20 filesystem helpers mirroring CopyArcIndexedDb's scan, copy, commit, rollback & cleanup.
IndexedDbDirStats ScanDirFs(const fs::path& dir) {
  IndexedDbDirStats st;
  st.name = dir.filename().string();
  for (const auto& entry : fs::recursive_directory_iterator(dir)) {
    if (entry.is_symlink() || entry.is_directory()) continue;
    const std::string base = entry.path().filename().string();
    if (base == "LOCK") continue;
    st.has_files = true;
    if (entry.path().parent_path() == dir && IsSqliteIndexedDbFile(base)) {
      st.has_sqlite_db_file = true;
    }
    st.file_count += 1;
    st.total_bytes += static_cast<size_t>(entry.file_size());
  }
  return st;
}

std::vector<std::string> CollectRelFiles(const fs::path& dir) {
  std::vector<std::string> out;
  for (const auto& entry : fs::recursive_directory_iterator(dir)) {
    if (entry.is_regular_file()) {
      out.push_back(fs::relative(entry.path(), dir).generic_string());
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

bool CopyTreeExcludingLock(const fs::path& src, const fs::path& dst) {
  fs::create_directories(dst);
  for (const auto& entry : fs::recursive_directory_iterator(src)) {
    if (entry.is_symlink()) return false;
    if (entry.is_directory()) continue;
    if (entry.path().filename() == "LOCK") continue;
    const fs::path rel = fs::relative(entry.path(), src);
    const fs::path target = dst / rel;
    fs::create_directories(target.parent_path());
    fs::copy_file(entry.path(), target, fs::copy_options::overwrite_existing);
  }
  return true;
}

void CleanupStaleTempsFs(const fs::path& target_idb_dir) {
  if (!fs::exists(target_idb_dir)) return;
  std::vector<fs::path> to_remove;
  for (const auto& entry : fs::directory_iterator(target_idb_dir)) {
    if (IsIndexedDbTempName(entry.path().filename().string())) {
      to_remove.push_back(entry.path());
    }
  }
  for (const fs::path& p : to_remove) fs::remove_all(p);
}

bool CommitSiteFs(const fs::path& src_idb, const fs::path& target_idb, const IndexedDbSitePlan& plan,
                  bool inject_second_rename_failure = false) {
  std::vector<fs::path> staged;
  for (const IndexedDbDirCopy& d : plan.dirs) {
    const fs::path tmp = target_idb / d.temp_name;
    staged.push_back(tmp);
    if (!CopyTreeExcludingLock(src_idb / d.src_name, tmp)) {
      for (const fs::path& t : staged) fs::remove_all(t);
      return false;
    }
  }
  std::vector<fs::path> committed;
  bool ok = true;
  for (size_t i = 0; i < plan.dirs.size(); ++i) {
    const IndexedDbDirCopy& d = plan.dirs.at(i);
    const fs::path tmp = target_idb / d.temp_name;
    const fs::path fin = target_idb / d.final_name;
    if ((inject_second_rename_failure && i == 1) || fs::exists(fin)) {
      ok = false;
      break;
    }
    fs::rename(tmp, fin);
    committed.push_back(fin);
  }
  if (!ok) {
    for (const fs::path& fin : committed) fs::remove_all(fin);
    for (const fs::path& tmp : staged) fs::remove_all(tmp);
    return false;
  }
  return true;
}

void TestRealChromeFixturesAndFilesystemCopy() {
  // 1. Real Chrome 159.0.8154.108 LevelDB + Blob fixture.
  const fs::path ldb_root(FixturePath("chrome_indexeddb_leveldb_test"));
  const std::string ldb_lv = ReadTextFile(ldb_root / "Last Version");
  assert(ParseChromiumMajorVersion(ldb_lv) == 159);
  assert(CheckIndexedDbSourceVersion(true, ldb_lv, 160) == IndexedDbStatus::kOk);
  assert(CheckIndexedDbSourceVersion(true, ldb_lv, 158) == IndexedDbStatus::kSourceNewer);

  const fs::path ldb_idb = ldb_root / "Default" / "IndexedDB";
  std::vector<IndexedDbDirStats> ldb_stats;
  for (const auto& entry : fs::directory_iterator(ldb_idb)) {
    if (entry.is_directory()) ldb_stats.push_back(ScanDirFs(entry.path()));
  }
  IndexedDbTally ldb_tally;
  const auto ldb_plans = PlanIndexedDbSites(ldb_stats, {}, IndexedDbTargetMode::kLevelDbPrefer, 1001, ldb_tally);
  assert(ldb_plans.size() == 1);
  assert(ldb_plans[0].origin_key == "http://127.0.0.1:45124");
  assert(ldb_plans[0].backend == IndexedDbBackend::kLevelDb);
  assert(ldb_plans[0].dirs.size() == 2);
  assert(ldb_plans[0].dirs[0].src_name == "http_127.0.0.1_45124.indexeddb.leveldb");
  assert(ldb_plans[0].dirs[1].src_name == "http_127.0.0.1_45124.indexeddb.blob");
  assert(ldb_plans[0].file_count == 4);  // 000003.log, CURRENT, MANIFEST-000001 (LOCK skipped) + blob/1/00/2

  // 2. Real Chrome 159.0.8154.108 SQLite fixture.
  const fs::path sq_root(FixturePath("chrome_indexeddb_sqlite_test"));
  const std::string sq_lv = ReadTextFile(sq_root / "Last Version");
  assert(ParseChromiumMajorVersion(sq_lv) == 159);
  const fs::path sq_idb = sq_root / "Default" / "IndexedDB";
  std::vector<IndexedDbDirStats> sq_stats;
  for (const auto& entry : fs::directory_iterator(sq_idb)) {
    if (entry.is_directory()) sq_stats.push_back(ScanDirFs(entry.path()));
  }
  IndexedDbTally sq_tally;
  const auto sq_plans = PlanIndexedDbSites(sq_stats, {}, IndexedDbTargetMode::kLevelDbPrefer, 1002, sq_tally);
  assert(sq_plans.size() == 1);
  assert(sq_plans[0].origin_key == "http://127.0.0.1:45124");
  assert(sq_plans[0].backend == IndexedDbBackend::kSqlite);
  assert(sq_plans[0].dirs.size() == 1);
  assert(sq_plans[0].dirs[0].src_name == "http_127.0.0.1_45124");
  assert(sq_plans[0].file_count == 2);  // SHA-256 Base32 DB file + -wal

  // 3. Real filesystem copy, atomic rename, failure rollback, and stale temp cleanup.
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path scratch = fs::temp_directory_path() / ("zan_idb_copy_test_" + std::to_string(stamp));
  fs::remove_all(scratch);
  const fs::path target_ldb = scratch / "target_ldb";
  const fs::path target_sq = scratch / "target_sq";
  const fs::path target_rb = scratch / "target_rb";
  fs::create_directories(target_ldb);
  fs::create_directories(target_sq);
  fs::create_directories(target_rb);

  // Stale temp dir + existing unrelated origin dir: cleanup removes only `.zan-import-*`.
  fs::create_directories(target_ldb / ".zan-import-stale-0-leveldb");
  {
    std::ofstream f(target_ldb / ".zan-import-stale-0-leveldb" / "junk");
    f << "stale";
  }
  fs::create_directories(target_ldb / "https_keep.example_0.indexeddb.leveldb");
  CleanupStaleTempsFs(target_ldb);
  assert(!fs::exists(target_ldb / ".zan-import-stale-0-leveldb"));
  assert(fs::exists(target_ldb / "https_keep.example_0.indexeddb.leveldb"));

  // Commit LevelDB + Blob fixture: LOCK excluded, blob payload intact, no temp dirs left behind.
  assert(CommitSiteFs(ldb_idb, target_ldb, ldb_plans[0]));
  const auto got_ldb_files = CollectRelFiles(target_ldb / "http_127.0.0.1_45124.indexeddb.leveldb");
  assert((got_ldb_files == std::vector<std::string>{"000003.log", "CURRENT", "MANIFEST-000001"}));
  const auto got_blob_files = CollectRelFiles(target_ldb / "http_127.0.0.1_45124.indexeddb.blob");
  assert((got_blob_files == std::vector<std::string>{"1/00/2"}));
  assert(ReadTextFile(target_ldb / "http_127.0.0.1_45124.indexeddb.blob" / "1" / "00" / "2") ==
         "hello_zan_indexeddb_blob_payload_0123456789");

  // Commit SQLite fixture: both DB file and -wal present.
  assert(CommitSiteFs(sq_idb, target_sq, sq_plans[0]));
  const auto got_sq_files = CollectRelFiles(target_sq / "http_127.0.0.1_45124");
  assert((got_sq_files == std::vector<std::string>{
                              "A6VJZMGPYKSFC2XBG3U6YFAMXZXXQRYMMXDZCDQAKEYEP6K6DREQ",
                              "A6VJZMGPYKSFC2XBG3U6YFAMXZXXQRYMMXDZCDQAKEYEP6K6DREQ-wal"}));

  // Inject failure on 2nd rename (.blob) after 1st (.leveldb) committed -> rollback leaves empty target.
  assert(!CommitSiteFs(ldb_idb, target_rb, ldb_plans[0], /*inject_second_rename_failure=*/true));
  assert(fs::is_empty(target_rb));

  fs::remove_all(scratch);
}

}  // namespace

int main() {
  TestOriginIdentifierParsing();
  TestClassificationAndTempNames();
  TestLastVersionAndSourceCatalog();
  TestPlanningMergingExistingLimitsAndSummaries();
  TestRealChromeFixturesAndFilesystemCopy();
  std::cout << "arc_import_indexeddb_policy_test (real Chrome 159.0.8154.108 LevelDB+Blob & SQLite fixtures + fs copy/rollback): ok\n";
  return 0;
}
