// Offline tests of Chromium-family extension data import policy: extension ID validation (32 chars a-p),
// per-extension copy planning (Local Extension Settings, Sync Extension Settings, IndexedDB LevelDB+Blob & SQLite),
// already-installed and existing-target skipping, IndexedDB-only `Last Version` gating, per-extension & global caps,
// honest reason codes, real Chrome 159.0.8154.6 fixture enumeration, and real-filesystem copy / atomic commit /
// rollback / stale-temp cleanup (pure standard C++20).
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extdata_policy.h"

namespace fs = std::filesystem;
using namespace zan::arc;

namespace {

constexpr std::string_view kFixtureExtId = "jfaffcmpelfoodgcebdeickkdndpgjpj";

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

void TestExtensionIdValidation() {
  assert(IsExtensionId(kFixtureExtId));
  assert(IsExtensionId("abcdefghijklmnopabcdefghijklmnop"));
  assert(IsExtensionId("pppppppppppppppppppppppppppppppp"));
  for (std::string_view bad : {
           "",
           "abc",
           "abcdefghijklmnopabcdefghijklmno",    // 31 chars
           "abcdefghijklmnopabcdefghijklmnopa",  // 33 chars
           "abcdefghijklmnopabcdefghijklmnoq",   // 'q' out of a-p
           "Abcdefghijklmnopabcdefghijklmnop",   // uppercase
           "1bcdefghijklmnopabcdefghijklmnop",   // digit
           "../abcdefghijklmabcdefghijklmnop",   // path traversal
       }) {
    assert(!IsExtensionId(bad));
  }
  assert(ExtIndexedDbOriginId(kFixtureExtId) == "chrome-extension_jfaffcmpelfoodgcebdeickkdndpgjpj_0");
  assert(ExtIndexedDbLevelDbName(kFixtureExtId) ==
         "chrome-extension_jfaffcmpelfoodgcebdeickkdndpgjpj_0.indexeddb.leveldb");
  assert(ExtIndexedDbBlobName(kFixtureExtId) == "chrome-extension_jfaffcmpelfoodgcebdeickkdndpgjpj_0.indexeddb.blob");
}

ExtDataDirStats MakeStats(size_t files, size_t bytes, bool has_sq = false) {
  ExtDataDirStats st;
  st.exists = true;
  st.has_files = files > 0;
  st.has_sqlite_db_file = has_sq;
  st.file_count = files;
  st.total_bytes = bytes;
  return st;
}

void TestPlanningSkipsLimitsAndVersionGate() {
  const std::string id_ok = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  const std::string id_inst = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  const std::string id_exist = "cccccccccccccccccccccccccccccccc";
  const std::string id_huge = "dddddddddddddddddddddddddddddddd";
  const std::string id_sq = "eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee";

  std::vector<ExtDataSourceCandidate> cands;
  {
    ExtDataSourceCandidate c;
    c.id = id_ok;
    c.local_settings = MakeStats(3, 500);
    c.sync_settings = MakeStats(2, 300);
    c.idb_leveldb = MakeStats(3, 400);
    c.idb_blob = MakeStats(1, 100);
    cands.push_back(c);
  }
  {
    // Duplicate of id_ok -> ignored.
    ExtDataSourceCandidate c;
    c.id = id_ok;
    c.local_settings = MakeStats(1, 10);
    cands.push_back(c);
  }
  {
    // Already installed in Zan -> skipped & counted.
    ExtDataSourceCandidate c;
    c.id = id_inst;
    c.installed_in_zan = true;
    c.local_settings = MakeStats(2, 100);
    cands.push_back(c);
  }
  {
    // Existing target dir in Zan -> skipped & counted (even if only sync exists).
    ExtDataSourceCandidate c;
    c.id = id_exist;
    c.target_sync_exists = true;
    c.local_settings = MakeStats(2, 100);
    cands.push_back(c);
  }
  {
    // Invalid ID -> counted.
    ExtDataSourceCandidate c;
    c.id = "not-a-valid-extension-id";
    c.local_settings = MakeStats(1, 10);
    cands.push_back(c);
  }
  {
    // Over per-extension byte limit -> counted.
    ExtDataSourceCandidate c;
    c.id = id_huge;
    c.local_settings = MakeStats(2, 5000);
    cands.push_back(c);
  }
  {
    // SQLite-only extension IndexedDB.
    ExtDataSourceCandidate c;
    c.id = id_sq;
    c.idb_sqlite = MakeStats(2, 600, /*has_sq=*/true);
    cands.push_back(c);
  }

  ExtDataLimits limits;
  limits.max_ext_bytes = 2000;
  limits.max_total_bytes = 10000;

  ExtDataTally tally;
  const auto plans = PlanExtensionData(cands, IndexedDbStatus::kOk, IndexedDbTargetMode::kLevelDbPrefer, 77, tally,
                                       limits);
  assert(plans.size() == 2);
  assert(plans[0].id == id_ok && plans[0].items.size() == 4 && plans[0].file_count == 9 &&
         plans[0].total_bytes == 1300);
  assert(plans[1].id == id_sq && plans[1].items.size() == 1 &&
         plans[1].items[0].kind == ExtDataStoreKind::kIndexedDbSqlite);
  assert(tally.extensions_skipped_installed == 1);
  assert(tally.extensions_skipped_existing == 1);
  assert(tally.extensions_invalid_id == 1);
  assert(tally.extensions_over_limit == 1);
  assert(!tally.limit_reached);

  // Version gate: source newer skips extension IndexedDB ONLY; chrome.storage.{local,sync} still copy.
  ExtDataTally newer_tally;
  const auto newer_plans = PlanExtensionData(cands, IndexedDbStatus::kSourceNewer, IndexedDbTargetMode::kLevelDbPrefer,
                                             78, newer_tally, limits);
  assert(newer_plans.size() == 1);
  assert(newer_plans[0].id == id_ok && newer_plans[0].items.size() == 2);  // local + sync only
  assert(newer_tally.idb_skipped_version == 2);                            // id_ok + id_sq

  // Global extension count cap sets limit_reached.
  ExtDataLimits cap_limits;
  cap_limits.max_extensions = 1;
  cap_limits.max_ext_bytes = 2000;
  ExtDataTally cap_tally;
  const auto cap_plans = PlanExtensionData(cands, IndexedDbStatus::kOk, IndexedDbTargetMode::kLevelDbPrefer, 79,
                                           cap_tally, cap_limits);
  assert(cap_plans.size() == 1 && cap_tally.limit_reached);
}

void TestSummariesAndReasonCodes() {
  assert(SummarizeExtDataScan(true, ExtDataStatus::kOk).available);
  assert(!SummarizeExtDataScan(false, ExtDataStatus::kMissing).available);
  assert(SummarizeExtDataScan(false, ExtDataStatus::kMissing).error.empty());
  assert(SummarizeExtDataScan(false, ExtDataStatus::kPermissionDenied).error == "extension_data_permission_denied");
  assert(SummarizeExtDataScan(false, ExtDataStatus::kReadFailed).error == "extension_data_read_failed");

  assert(SummarizeExtData(ExtDataStatus::kPermissionDenied, IndexedDbStatus::kOk, {}).error ==
         "extension_data_permission_denied");
  assert(SummarizeExtData(ExtDataStatus::kReadFailed, IndexedDbStatus::kOk, {}).error == "extension_data_read_failed");
  assert(SummarizeExtData(ExtDataStatus::kCopyFailed, IndexedDbStatus::kOk, {}).error == "extension_data_copy_failed");

  ExtDataTally fail_t;
  fail_t.extensions_failed = 1;
  assert(SummarizeExtData(ExtDataStatus::kOk, IndexedDbStatus::kOk, fail_t).error == "extension_data_copy_failed");

  // Only IDB skipped due to newer version, 0 extensions imported -> top-level reason code set.
  ExtDataTally ver_only;
  ver_only.idb_skipped_version = 1;
  const auto s_ver = SummarizeExtData(ExtDataStatus::kOk, IndexedDbStatus::kSourceNewer, ver_only);
  assert(s_ver.error == "extension_data_source_newer" && s_ver.idb_error == "indexed_db_source_newer");

  // Local/sync imported while IDB skipped due to newer version -> error empty, idb_error populated.
  ExtDataTally ver_partial;
  ver_partial.extensions_imported = 1;
  ver_partial.idb_skipped_version = 1;
  const auto s_part = SummarizeExtData(ExtDataStatus::kOk, IndexedDbStatus::kSourceNewer, ver_partial);
  assert(s_part.error.empty() && s_part.idb_error == "indexed_db_source_newer");

  // Re-entrancy gate: rejects concurrent copy while in flight, allows retry after Finish().
  ExtDataCopyGate gate;
  assert(!gate.in_flight);
  assert(gate.TryBegin());
  assert(gate.in_flight);
  assert(!gate.TryBegin());
  gate.Finish();
  assert(!gate.in_flight);
  assert(gate.TryBegin());
  gate.Finish();
}

ExtDataDirStats ScanDirFs(const fs::path& dir) {
  ExtDataDirStats st;
  if (!fs::exists(dir) || !fs::is_directory(dir)) return st;
  st.exists = true;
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

void CleanupStaleTempsFs(const fs::path& dir) {
  if (!fs::exists(dir)) return;
  std::vector<fs::path> to_remove;
  for (const auto& entry : fs::directory_iterator(dir)) {
    if (IsIndexedDbTempName(entry.path().filename().string())) {
      to_remove.push_back(entry.path());
    }
  }
  for (const fs::path& p : to_remove) fs::remove_all(p);
}

fs::path StoreRootForKind(const fs::path& profile_root, ExtDataStoreKind kind) {
  if (kind == ExtDataStoreKind::kLocalSettings) return profile_root / "Local Extension Settings";
  if (kind == ExtDataStoreKind::kSyncSettings) return profile_root / "Sync Extension Settings";
  return profile_root / "IndexedDB";
}

bool CommitExtPlanFs(const fs::path& src_profile,
                     const fs::path& dst_profile,
                     const ExtDataPlan& plan,
                     bool inject_last_rename_failure = false) {
  std::vector<fs::path> staged;
  for (const ExtDataCopyItem& item : plan.items) {
    const fs::path src = StoreRootForKind(src_profile, item.kind) / item.src_name;
    const fs::path dst_root = StoreRootForKind(dst_profile, item.kind);
    fs::create_directories(dst_root);
    const fs::path tmp = dst_root / item.temp_name;
    staged.push_back(tmp);
    if (!CopyTreeExcludingLock(src, tmp)) {
      for (const fs::path& t : staged) fs::remove_all(t);
      return false;
    }
  }
  std::vector<fs::path> committed;
  bool ok = true;
  for (size_t i = 0; i < plan.items.size(); ++i) {
    const ExtDataCopyItem& item = plan.items.at(i);
    const fs::path dst_root = StoreRootForKind(dst_profile, item.kind);
    const fs::path tmp = dst_root / item.temp_name;
    const fs::path fin = dst_root / item.final_name;
    if ((inject_last_rename_failure && i + 1 == plan.items.size()) || fs::exists(fin)) {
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

void TestRealChromeFixtureAndFilesystemCopy() {
  const fs::path fix_root(FixturePath("chrome_extdata_test"));
  const std::string lv = ReadTextFile(fix_root / "Last Version");
  assert(ParseChromiumMajorVersion(lv) == 159);
  assert(CheckIndexedDbSourceVersion(IndexedDbVersionSource::kLastVersion, lv, 160) == IndexedDbStatus::kOk);
  assert(CheckIndexedDbSourceVersion(IndexedDbVersionSource::kLastVersion, lv, 158) == IndexedDbStatus::kSourceNewer);

  const fs::path src_profile = fix_root / "Default";
  ExtDataSourceCandidate cand;
  cand.id = std::string(kFixtureExtId);
  cand.local_settings = ScanDirFs(src_profile / "Local Extension Settings" / cand.id);
  cand.sync_settings = ScanDirFs(src_profile / "Sync Extension Settings" / cand.id);
  cand.idb_leveldb = ScanDirFs(src_profile / "IndexedDB" / ExtIndexedDbLevelDbName(cand.id));
  cand.idb_blob = ScanDirFs(src_profile / "IndexedDB" / ExtIndexedDbBlobName(cand.id));

  assert(cand.local_settings.file_count == 3);  // 000003.log, CURRENT, MANIFEST-000001 (LOCK skipped)
  assert(cand.sync_settings.file_count == 3);
  assert(cand.idb_leveldb.file_count == 3);
  assert(cand.idb_blob.file_count == 1);

  ExtDataTally tally;
  const auto plans = PlanExtensionData({cand}, IndexedDbStatus::kOk, IndexedDbTargetMode::kLevelDbPrefer, 2026, tally);
  assert(plans.size() == 1);
  assert(plans[0].id == kFixtureExtId);
  assert(plans[0].items.size() == 4);
  assert(plans[0].file_count == 10);

  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path scratch = fs::temp_directory_path() / ("zan_extdata_copy_test_" + std::to_string(stamp));
  fs::remove_all(scratch);
  const fs::path target_ok = scratch / "target_ok";
  const fs::path target_rb = scratch / "target_rb";
  fs::create_directories(target_ok / "Local Extension Settings" / ".zan-import-stale-0-ext-local");
  fs::create_directories(target_ok / "Local Extension Settings" / "kept_existing");
  CleanupStaleTempsFs(target_ok / "Local Extension Settings");
  assert(!fs::exists(target_ok / "Local Extension Settings" / ".zan-import-stale-0-ext-local"));
  assert(fs::exists(target_ok / "Local Extension Settings" / "kept_existing"));

  assert(CommitExtPlanFs(src_profile, target_ok, plans[0]));
  const std::vector<std::string> expected_ldb = {"000003.log", "CURRENT", "MANIFEST-000001"};
  assert(CollectRelFiles(target_ok / "Local Extension Settings" / cand.id) == expected_ldb);
  assert(CollectRelFiles(target_ok / "Sync Extension Settings" / cand.id) == expected_ldb);
  assert(CollectRelFiles(target_ok / "IndexedDB" / ExtIndexedDbLevelDbName(cand.id)) == expected_ldb);
  assert((CollectRelFiles(target_ok / "IndexedDB" / ExtIndexedDbBlobName(cand.id)) ==
          std::vector<std::string>{"1/00/2"}));
  assert(ReadTextFile(target_ok / "IndexedDB" / ExtIndexedDbBlobName(cand.id) / "1" / "00" / "2") ==
         "zan_ext_blob_payload_0123456789");

  // Inject failure on last rename -> all 4 stores rolled back cleanly.
  assert(!CommitExtPlanFs(src_profile, target_rb, plans[0], /*inject_last_rename_failure=*/true));
  assert(!fs::exists(target_rb / "Local Extension Settings" / cand.id));
  assert(!fs::exists(target_rb / "Sync Extension Settings" / cand.id));
  assert(!fs::exists(target_rb / "IndexedDB" / ExtIndexedDbLevelDbName(cand.id)));
  assert(!fs::exists(target_rb / "IndexedDB" / ExtIndexedDbBlobName(cand.id)));

  fs::remove_all(scratch);
}

}  // namespace

int main() {
  TestExtensionIdValidation();
  TestPlanningSkipsLimitsAndVersionGate();
  TestSummariesAndReasonCodes();
  TestRealChromeFixtureAndFilesystemCopy();
  std::cout << "arc_import_extdata_policy_test (real Chrome 159.0.8154.6 Local/Sync/IndexedDB fixture + fs copy/rollback): ok\n";
  return 0;
}
