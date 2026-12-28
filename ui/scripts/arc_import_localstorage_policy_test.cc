// Offline tests of Chromium-family localStorage import policy: backend selection, LevelDB key parsing
// (VERSION/META/METAACCESS/data entries with NUL bytes in UTF-16LE keys), Blink StorageFormat byte validation,
// scheme filtering, existing-site skipping, 10 MiB per-site quota, global caps, honest reason codes, and
// real Chrome 159.0.8154.108 LevelDB + SQLite fixture parsing (automatic in CI on macOS; LevelDB WAL parsed
// directly in pure C++20 on all platforms).
#include <cassert>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"

#if defined(__APPLE__)
#include <sqlite3.h>
#endif

using namespace zan::arc;

namespace {

std::string Latin1Bytes(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 1);
  out.push_back('\x01');
  out.append(s);
  return out;
}

std::string Utf16LeBytes(std::initializer_list<uint16_t> units) {
  std::string out;
  out.reserve(1 + units.size() * 2);
  out.push_back('\x00');
  for (uint16_t u : units) {
    out.push_back(static_cast<char>(u & 0xFFu));
    out.push_back(static_cast<char>((u >> 8) & 0xFFu));
  }
  return out;
}

std::string FixturePath(std::string_view rel) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(rel);
}

void TestBackendSelection() {
  assert(ChooseLocalStorageBackend(false, false) == LocalStorageBackend::kNone);
  assert(ChooseLocalStorageBackend(false, true) == LocalStorageBackend::kLevelDb);
  assert(ChooseLocalStorageBackend(true, false) == LocalStorageBackend::kSqlite);
  // Both present -> SQLite is authoritative (promoted from .Migrating before LevelDB is deleted).
  assert(ChooseLocalStorageBackend(true, true) == LocalStorageBackend::kSqlite);
}

void TestLevelDbKeyParsing() {
  assert(ParseLevelDbKey("VERSION").kind == LevelDbKeyKind::kVersion);

  const auto meta = ParseLevelDbKey("META:https://example.com");
  assert(meta.kind == LevelDbKeyKind::kMeta && meta.storage_key == "https://example.com");

  const auto meta_access = ParseLevelDbKey("METAACCESS:https://example.com");
  assert(meta_access.kind == LevelDbKeyKind::kMetaAccess && meta_access.storage_key == "https://example.com");

  // Latin-1 script key: _<origin>\x00\x01foo
  std::string k_latin = "_https://example.com";
  k_latin.push_back('\0');
  k_latin.append(Latin1Bytes("foo"));
  const auto p_latin = ParseLevelDbKey(k_latin);
  assert(p_latin.kind == LevelDbKeyKind::kEntry && p_latin.storage_key == "https://example.com" &&
         p_latin.script_key == Latin1Bytes("foo"));

  // UTF-16LE script key containing multiple NUL bytes (format byte 0x00 + UTF-16LE high bytes 0x00).
  const std::string utf16_key = Utf16LeBytes({0x952E, 'z', 'h'});
  std::string k_utf16 = "_https://example.com";
  k_utf16.push_back('\0');
  k_utf16.append(utf16_key);
  const auto p_utf16 = ParseLevelDbKey(k_utf16);
  assert(p_utf16.kind == LevelDbKeyKind::kEntry && p_utf16.storage_key == "https://example.com" &&
         p_utf16.script_key == utf16_key);

  // Third-party partitioned StorageKey serialized with '^' markers.
  std::string k_3p = "_https://embed.example/^0https://top.example";
  k_3p.push_back('\0');
  k_3p.append(Latin1Bytes("tok"));
  const auto p_3p = ParseLevelDbKey(k_3p);
  assert(p_3p.kind == LevelDbKeyKind::kEntry && p_3p.storage_key == "https://embed.example/^0https://top.example" &&
         p_3p.script_key == Latin1Bytes("tok"));

  // Malformed keys -> kOther.
  assert(ParseLevelDbKey("").kind == LevelDbKeyKind::kOther);
  assert(ParseLevelDbKey("_").kind == LevelDbKeyKind::kOther);
  assert(ParseLevelDbKey("_\0abc").kind == LevelDbKeyKind::kOther);
  assert(ParseLevelDbKey("_https://example.com").kind == LevelDbKeyKind::kOther);
  assert(ParseLevelDbKey(std::string("_https://example.com\0", 21)).kind == LevelDbKeyKind::kOther);
}

void TestByteFormatValidation() {
  assert(!IsValidDomStorageBytes(""));
  assert(IsValidDomStorageBytes(Latin1Bytes("")));       // empty string encoded as [0x01]
  assert(IsValidDomStorageBytes(Latin1Bytes("hello")));  // Latin-1
  assert(IsValidDomStorageBytes(Utf16LeBytes({})));      // UTF-16 empty: [0x00]
  assert(IsValidDomStorageBytes(Utf16LeBytes({0x4F60, 0x597D})));
  // Odd UTF-16 payload length is corrupt.
  assert(!IsValidDomStorageBytes(std::string("\x00\x61", 2)));
  assert(!IsValidDomStorageBytes(std::string("\x00\x61\x00\x62", 4)));
  // Unknown format byte (> 1) is invalid.
  assert(!IsValidDomStorageBytes(std::string("\x02" "abc", 4)));
  assert(!IsValidDomStorageBytes(std::string("\xFF", 1)));
}

void TestFilteringQuotasAndLimits() {
  std::map<std::string, std::vector<LocalStorageEntry>> raw;
  raw["https://ok.example"] = {
      {Latin1Bytes("k1"), Latin1Bytes("v1")},
      {Latin1Bytes("bad"), std::string("\x00\x41", 2)},  // odd UTF-16 -> skipped
      {std::string("\x02" "badkey", 7), Latin1Bytes("v")},  // bad format -> skipped
  };
  raw["http://existing.example"] = {{Latin1Bytes("a"), Latin1Bytes("b")}};
  raw["chrome://settings"] = {{Latin1Bytes("a"), Latin1Bytes("b")}};
  raw["chrome-extension://abcdefghijklmnopabcdefghijklmnop"] = {{Latin1Bytes("a"), Latin1Bytes("b")}};
  raw["devtools://devtools"] = {{Latin1Bytes("a"), Latin1Bytes("b")}};
  raw["https://overquota.example"] = {{Latin1Bytes("big"), Latin1Bytes(std::string(200, 'x'))}};

  LocalStorageTally tally;
  LocalStorageLimits limits;
  limits.per_site_quota = 128;
  const std::set<std::string> existing = {"http://existing.example"};
  const auto out = FilterLocalStorageSites(std::move(raw), existing, tally, limits);

  assert(out.size() == 1);
  assert(out[0].serialized_key == "https://ok.example");
  assert(out[0].entries.size() == 1 && out[0].entries[0].key == Latin1Bytes("k1"));
  assert(tally.sites_existing == 1);
  assert(tally.sites_over_quota == 1);
  assert(tally.sites_skipped_scheme == 3);
  assert(tally.entries_invalid == 2);
  assert(!tally.limit_reached);

  // Global cap test (max_entries = 2).
  std::map<std::string, std::vector<LocalStorageEntry>> capped;
  capped["https://a.example"] = {{Latin1Bytes("1"), Latin1Bytes("v")}, {Latin1Bytes("2"), Latin1Bytes("v")}};
  capped["https://b.example"] = {{Latin1Bytes("3"), Latin1Bytes("v")}};
  LocalStorageTally cap_tally;
  LocalStorageLimits cap_limits;
  cap_limits.max_entries = 2;
  const auto capped_out = FilterLocalStorageSites(std::move(capped), {}, cap_tally, cap_limits);
  assert(capped_out.size() == 1 && capped_out[0].serialized_key == "https://a.example");
  assert(cap_tally.limit_reached);
}

void TestSchemaAndSummaries() {
  assert(ValidateLocalStorageSqliteSchema(1, {"row_id", "storage_key", "total_size"},
                                          {"map_id", "value_compression_type", "key", "value"}));
  assert(!ValidateLocalStorageSqliteSchema(2, {"row_id", "storage_key"},
                                           {"map_id", "value_compression_type", "key", "value"}));
  assert(!ValidateLocalStorageSqliteSchema(1, {"row_id"}, {"map_id", "value_compression_type", "key", "value"}));
  assert(IsSupportedCompressionType(0) && IsSupportedCompressionType(1) && IsSupportedCompressionType(2));
  assert(!IsSupportedCompressionType(-1) && !IsSupportedCompressionType(3));

  assert(SummarizeLocalStorage(LocalStorageDbStatus::kMissing, {}).status == "done");
  assert(SummarizeLocalStorage(LocalStorageDbStatus::kPermissionDenied, {}).error == "local_storage_permission_denied");
  assert(SummarizeLocalStorage(LocalStorageDbStatus::kUnsupportedVersion, {}).error ==
         "local_storage_unsupported_version");
  assert(SummarizeLocalStorage(LocalStorageDbStatus::kReadFailed, {}).error == "local_storage_read_failed");
  LocalStorageTally write_fail;
  write_fail.entries_failed = 3;
  assert(SummarizeLocalStorage(LocalStorageDbStatus::kOk, write_fail).error == "local_storage_write_failed");
  LocalStorageTally ok;
  ok.sites_imported = 1;
  ok.entries_imported = 5;
  assert(SummarizeLocalStorage(LocalStorageDbStatus::kOk, ok).status == "done");

  // Scan-time existence probe decisions (never opens/copies DB during scan).
  const auto scan_sqlite = SummarizeLocalStorageScan(LocalStorageBackend::kSqlite, LocalStorageDbStatus::kOk);
  assert(scan_sqlite.available && scan_sqlite.error.empty());
  const auto scan_ldb = SummarizeLocalStorageScan(LocalStorageBackend::kLevelDb, LocalStorageDbStatus::kOk);
  assert(scan_ldb.available && scan_ldb.error.empty());
  const auto scan_missing = SummarizeLocalStorageScan(LocalStorageBackend::kNone, LocalStorageDbStatus::kMissing);
  assert(!scan_missing.available && scan_missing.error.empty());
  const auto scan_eperm = SummarizeLocalStorageScan(LocalStorageBackend::kNone, LocalStorageDbStatus::kPermissionDenied);
  assert(!scan_eperm.available && scan_eperm.error == "local_storage_permission_denied");
  const auto scan_err = SummarizeLocalStorageScan(LocalStorageBackend::kNone, LocalStorageDbStatus::kReadFailed);
  assert(!scan_err.available && scan_err.error == "local_storage_read_failed");
}

// Minimal pure-C++20 LevelDB WAL (.log) reader for verifying the real Chrome 159 LevelDB fixture
// on all three platforms without linking third_party/leveldatabase.
// LevelDB log format: 32 KiB blocks of records [crc32c:4][len:2][type:1][payload:len],
// where each logical record is a WriteBatch [seq:8][count:4] followed by `count` ops:
//   type=1 (kTypeValue): varint(key_len) key varint(val_len) val
//   type=0 (kTypeDeletion): varint(key_len) key
bool ReadVarint32(std::string_view s, size_t& pos, uint32_t& out) {
  out = 0;
  for (unsigned shift = 0; shift <= 28 && pos < s.size(); shift += 7) {
    const uint8_t b = static_cast<uint8_t>(s.at(pos++));
    out |= static_cast<uint32_t>(b & 0x7Fu) << shift;
    if ((b & 0x80u) == 0) return true;
  }
  return false;
}

std::map<std::string, std::string> ReadLevelDbLogFixture(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in.is_open());
  const std::string buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  assert(!buf.empty());

  constexpr size_t kBlockSize = 32768;
  std::map<std::string, std::string> kv;
  std::string logical;
  size_t off = 0;
  while (off + 7 <= buf.size()) {
    const size_t rem_in_block = kBlockSize - (off % kBlockSize);
    if (rem_in_block < 7) {
      off += rem_in_block;
      continue;
    }
    const uint16_t len = static_cast<uint16_t>(static_cast<uint8_t>(buf.at(off + 4))) |
                         (static_cast<uint16_t>(static_cast<uint8_t>(buf.at(off + 5))) << 8);
    const uint8_t type = static_cast<uint8_t>(buf.at(off + 6));
    off += 7;
    assert(off + len <= buf.size());
    const std::string_view chunk = std::string_view(buf).substr(off, len);
    off += len;
    if (type == 1 /*kFullType*/) {
      logical.assign(chunk);
    } else if (type == 2 /*kFirstType*/) {
      logical.assign(chunk);
      continue;
    } else if (type == 3 /*kMiddleType*/) {
      logical.append(chunk);
      continue;
    } else if (type == 4 /*kLastType*/) {
      logical.append(chunk);
    } else {
      continue;
    }
    // Parse WriteBatch.
    assert(logical.size() >= 12);
    const uint32_t count = static_cast<uint32_t>(static_cast<uint8_t>(logical.at(8))) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(logical.at(9))) << 8) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(logical.at(10))) << 16) |
                           (static_cast<uint32_t>(static_cast<uint8_t>(logical.at(11))) << 24);
    size_t pos = 12;
    for (uint32_t i = 0; i < count; ++i) {
      assert(pos < logical.size());
      const uint8_t tag = static_cast<uint8_t>(logical.at(pos++));
      uint32_t klen = 0;
      assert(ReadVarint32(logical, pos, klen) && pos + klen <= logical.size());
      std::string key = logical.substr(pos, klen);
      pos += klen;
      if (tag == 1) {
        uint32_t vlen = 0;
        assert(ReadVarint32(logical, pos, vlen) && pos + vlen <= logical.size());
        std::string val = logical.substr(pos, vlen);
        pos += vlen;
        kv[std::move(key)] = std::move(val);
      } else if (tag == 0) {
        kv.erase(key);
      } else {
        assert(false);
      }
    }
    assert(pos == logical.size());
  }
  return kv;
}

std::string ExpectedLongValue() {
  std::string s;
  for (int i = 0; i < 20; ++i) s.append("zan_local_storage_payload_0123456789_");
  return Latin1Bytes(s);
}

std::string ExpectedZhValue() {
  // "你好赞浏览器" in UTF-16LE with format byte 0x00.
  return Utf16LeBytes({0x4F60, 0x597D, 0x8D5E, 0x6D4F, 0x89C8, 0x5668});
}

std::string ExpectedZhKey() {
  // "键_zh" in UTF-16LE with format byte 0x00.
  return Utf16LeBytes({0x952E, '_', 'z', 'h'});
}

void TestRealChromeLevelDbFixture() {
  const auto kv = ReadLevelDbLogFixture(FixturePath("chrome_localstorage_leveldb_v1_test/000003.log"));
  bool saw_version = false;
  std::map<std::string, std::vector<LocalStorageEntry>> by_key;
  for (const auto& [raw_k, raw_v] : kv) {
    const ParsedLevelDbKey parsed = ParseLevelDbKey(raw_k);
    if (parsed.kind == LevelDbKeyKind::kVersion) {
      assert(raw_v == kLocalStorageLevelDbVersion);
      saw_version = true;
    } else if (parsed.kind == LevelDbKeyKind::kEntry) {
      by_key[std::string(parsed.storage_key)].push_back({std::string(parsed.script_key), raw_v});
    }
  }
  assert(saw_version);

  LocalStorageTally tally;
  const auto sites = FilterLocalStorageSites(std::move(by_key), {}, tally);
  assert(sites.size() == 1);
  assert(sites[0].serialized_key == "http://127.0.0.1:45123");
  assert(sites[0].entries.size() == 5 && tally.entries_invalid == 0);

  std::map<std::string, std::string> got;
  for (const auto& e : sites[0].entries) got[e.key] = e.value;
  assert(got[Latin1Bytes("ascii_key")] == Latin1Bytes("hello_zan_ls"));
  assert(got[Latin1Bytes("zh_key")] == ExpectedZhValue());
  assert(got[Latin1Bytes("empty_key")] == Latin1Bytes(""));
  assert(got[Latin1Bytes("long_key")] == ExpectedLongValue());
  assert(got[ExpectedZhKey()] == Latin1Bytes("zh_key_value"));
}

#if defined(__APPLE__)
// Reads Frame_Content_Size from a standalone ZSTD frame header (RFC 8878 §3.1.1.1.1) when Single_Segment_Flag=1
// and FCS_Field_Size=2 (as produced by Chromium's ZSTD_compress for our 741-byte payload).
uint64_t ZstdFrameContentSize(std::string_view frame) {
  assert(frame.size() >= 7);
  assert(static_cast<uint8_t>(frame.at(0)) == 0x28u && static_cast<uint8_t>(frame.at(1)) == 0xB5u &&
         static_cast<uint8_t>(frame.at(2)) == 0x2Fu && static_cast<uint8_t>(frame.at(3)) == 0xFDu);
  const uint8_t fhd = static_cast<uint8_t>(frame.at(4));
  const uint8_t fcs_flag = (fhd >> 6) & 0x3u;
  const bool single_segment = (fhd & 0x20u) != 0;
  const size_t pos = single_segment ? 5 : 6;
  if (fcs_flag == 1 && pos + 2 <= frame.size()) {
    const uint16_t raw = static_cast<uint16_t>(static_cast<uint8_t>(frame.at(pos))) |
                         (static_cast<uint16_t>(static_cast<uint8_t>(frame.at(pos + 1))) << 8);
    return static_cast<uint64_t>(raw) + 256u;
  }
  return 0;
}

void TestRealChromeSqliteFixture() {
  const std::string path = "file:" + FixturePath("chrome_localstorage_sqlite_v1_test.sqlite") + "?immutable=1";
  sqlite3* db = nullptr;
  assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, nullptr) == SQLITE_OK);

  sqlite3_stmt* st = nullptr;
  assert(sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = 'version'", -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_step(st) == SQLITE_ROW);
  const int version = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  assert(version == 1);

  auto read_cols = [&](const char* sql) {
    std::vector<std::string> cols;
    sqlite3_stmt* s = nullptr;
    assert(sqlite3_prepare_v2(db, sql, -1, &s, nullptr) == SQLITE_OK);
    while (sqlite3_step(s) == SQLITE_ROW) {
      cols.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(s, 1)));
    }
    sqlite3_finalize(s);
    return cols;
  };
  assert(ValidateLocalStorageSqliteSchema(version, read_cols("PRAGMA table_info(maps)"),
                                          read_cols("PRAGMA table_info(map_entries)")));

  auto col_blob = [](sqlite3_stmt* s, int idx) -> std::string {
    const void* p = sqlite3_column_blob(s, idx);
    const int n = sqlite3_column_bytes(s, idx);
    return p ? std::string(static_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
  };

  assert(sqlite3_prepare_v2(
             db,
             "SELECT m.storage_key, e.value_compression_type, e.key, e.value "
             "FROM maps m JOIN map_entries e ON m.row_id = e.map_id",
             -1, &st, nullptr) == SQLITE_OK);
  std::map<std::string, std::pair<int, std::string>> entries;
  std::string origin;
  while (sqlite3_step(st) == SQLITE_ROW) {
    origin = col_blob(st, 0);
    const int comp = sqlite3_column_int(st, 1);
    assert(IsSupportedCompressionType(comp));
    entries[col_blob(st, 2)] = {comp, col_blob(st, 3)};
  }
  sqlite3_finalize(st);
  sqlite3_close(db);

  assert(origin == "http://127.0.0.1:45123/");
  assert(IsHttpOrHttpsStorageKey(origin));
  assert(entries.size() == 5);

  assert(entries[Latin1Bytes("ascii_key")].first == 0 &&
         entries[Latin1Bytes("ascii_key")].second == Latin1Bytes("hello_zan_ls"));
  assert(entries[Latin1Bytes("zh_key")].first == 0 && entries[Latin1Bytes("zh_key")].second == ExpectedZhValue());
  assert(entries[Latin1Bytes("empty_key")].first == 0 && entries[Latin1Bytes("empty_key")].second == Latin1Bytes(""));
  assert(entries[ExpectedZhKey()].first == 0 && entries[ExpectedZhKey()].second == Latin1Bytes("zh_key_value"));
  // long_key (>= 350 bytes) is ZSTD-compressed (value_compression_type = 1) with exact frame content size = 741 bytes.
  assert(entries[Latin1Bytes("long_key")].first == 1);
  assert(ZstdFrameContentSize(entries[Latin1Bytes("long_key")].second) == ExpectedLongValue().size());
}
#endif

}  // namespace

int main() {
  TestBackendSelection();
  TestLevelDbKeyParsing();
  TestByteFormatValidation();
  TestFilteringQuotasAndLimits();
  TestSchemaAndSummaries();
  TestRealChromeLevelDbFixture();
#if defined(__APPLE__)
  TestRealChromeSqliteFixture();
  std::cout << "arc_import_localstorage_policy_test (real Chrome 159 LevelDB + SQLite fixtures): 5/5 LevelDB + 5/5 SQLite ok\n";
#endif
  std::cout << "arc_import_localstorage_policy_test: ok\n";
  return 0;
}
