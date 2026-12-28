// Offline tests of Chromium-family cookie import policy: v23/v24 prefix & SHA256(host_key) verification,
// bad rows, expiry, session cookies, deduplication keys, Windows v20 app-bound skipping, unknown high-version
// rejection, honest error codes, and wiping. Pure C++20 on Linux/Windows; on macOS (__APPLE__) uses system
// CommonCrypto + sqlite3 to decrypt real Chrome 159 v10 (saltysalt) and v11 (pepper) fixtures automatically in CI.
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"

#if defined(__APPLE__)
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonKeyDerivation.h>
#include <sqlite3.h>
#endif

using namespace zan::arc;

namespace {

size_t g_wipe_calls = 0;

void CheckedWipe(void* p, size_t n) {
#pragma clang unsafe_buffer_usage begin
  const std::span<unsigned char> bytes(static_cast<unsigned char*>(p), n);
#pragma clang unsafe_buffer_usage end
  for (unsigned char& b : bytes) *static_cast<volatile unsigned char*>(&b) = 0;
  for (unsigned char b : bytes) assert(b == 0);
  ++g_wipe_calls;
}

struct FakeCipher {
  bool Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t, std::span<char> out) {
    for (size_t i = 0; i < out.size(); ++i) {
      out[i] = static_cast<char>(secret.at(i % secret.size()) ^ salt.at(i % salt.size()) ^ static_cast<char>(i + 1));
    }
    return true;
  }
  static std::string XorCbc(std::string_view key, std::string_view iv, std::string_view in) {
    std::string out(in);
    for (size_t i = 0; i < out.size(); ++i) {
      out.at(i) = static_cast<char>(out.at(i) ^ key.at(i % 16) ^ iv.at(i % 16));
    }
    return out;
  }
  bool AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 16 || iv.size() != 16 || out.size() != in.size()) return false;
    std::ranges::copy(XorCbc(key, iv, in), out.begin());
    return true;
  }
  static std::string SealMac(std::string_view tag, std::string_view key, std::string_view plain) {
    std::string padded(plain);
    const size_t pad = kBlockBytes - (padded.size() % kBlockBytes);
    padded.append(pad, static_cast<char>(pad));
    return std::string(tag) + XorCbc(key, std::string(kBlockBytes, ' '), padded);
  }
  static std::string GcmTag(std::string_view key, std::string_view nonce, std::string_view text) {
    std::string tag(16, '\0');
    for (size_t i = 0; i < 16; ++i) {
      char acc = static_cast<char>(key.at(i) ^ nonce.at(i % nonce.size()));
      for (char c : text) acc = static_cast<char>(acc * 31 + c);
      tag.at(i) = acc;
    }
    return tag;
  }
  static std::string SealWin(std::string_view tag, std::string_view key, std::string_view nonce, std::string_view plain) {
    std::string body(plain);
    for (size_t i = 0; i < body.size(); ++i) {
      body.at(i) = static_cast<char>(body.at(i) ^ key.at(i % key.size()) ^ nonce.at(i % nonce.size()));
    }
    return std::string(tag) + std::string(nonce) + body + GcmTag(key, nonce, plain);
  }
  bool AesGcmOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::span<char> out) {
    if (key.size() != 32 || nonce.size() != 12 || sealed.size() < 16 || out.size() != sealed.size() - 16) return false;
    const std::string_view body = sealed.substr(0, out.size());
    const std::string_view tag = sealed.substr(out.size());
    for (size_t i = 0; i < body.size(); ++i) {
      out[i] = static_cast<char>(body.at(i) ^ key.at(i % key.size()) ^ nonce.at(i % nonce.size()));
    }
    return GcmTag(key, nonce, std::string_view(out.data(), out.size())) == tag;
  }
  bool Sha256(std::string_view in, std::span<char, 32> out) {
    uint64_t h1 = 14695981039346656037ULL, h2 = 0x9e3779b97f4a7c15ULL;
    for (char c : in) {
      h1 = (h1 ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
      h2 = (h2 + static_cast<unsigned char>(c)) * 0xbf58476d1ce4e5b9ULL;
    }
    for (size_t i = 0; i < 32; ++i) {
      const uint64_t v = (i < 16) ? (h1 >> ((i % 8) * 8)) : (h2 >> ((i % 8) * 8));
      out[i] = static_cast<char>((v ^ (i * 13)) & 0xff);
    }
    return true;
  }
};

std::vector<std::string> AllV24Columns() {
  std::vector<std::string> cols;
  for (const auto& c : kCookieColumns) cols.emplace_back(c.name);
  return cols;
}

std::string HashPrefix(FakeCipher& c, std::string_view host) {
  std::array<char, 32> d{};
  assert(c.Sha256(host, d));
  return std::string(d.data(), d.size());
}

void TestSchemaSelection() {
  const auto full = AllV24Columns();
  // v24 with all 20 columns succeeds.
  const auto sql24 = BuildCookieSelectSql(24, full);
  assert(sql24.has_value());
  assert(sql24->find("has_cross_site_ancestor") != std::string::npos);

  // v25 (newer Chrome) with all 20 columns + extra future column succeeds by column name.
  auto v25 = full;
  v25.emplace_back("future_col_xyz");
  assert(BuildCookieSelectSql(25, v25).has_value());

  // v25 missing any required v24 column is rejected (never guesses).
  auto v25_missing = full;
  v25_missing.pop_back();
  assert(!BuildCookieSelectSql(25, v25_missing).has_value());

  // v24 missing has_cross_site_ancestor is rejected.
  assert(!BuildCookieSelectSql(24, v25_missing).has_value());

  // v21..v23 without source_type / has_cross_site_ancestor uses fallback literals.
  std::vector<std::string> v21;
  for (const auto& name : full) {
    if (name != "source_type" && name != "has_cross_site_ancestor") v21.push_back(name);
  }
  const auto sql21 = BuildCookieSelectSql(21, v21);
  assert(sql21.has_value());
  assert(sql21->find("0, 0 FROM cookies") != std::string::npos);

  // Too old (< 15) rejected.
  assert(!BuildCookieSelectSql(14, full).has_value());
}

CookieRow MakeRow(std::string host,
                  std::string name,
                  std::string enc,
                  std::string plain = "",
                  bool has_expires = false,
                  int64_t expires_utc = 0) {
  CookieRow r;
  r.host_key = std::move(host);
  r.name = std::move(name);
  r.path = "/";
  r.value = std::move(plain);
  r.encrypted_value = std::move(enc);
  r.has_expires = has_expires;
  r.expires_utc = expires_utc;
  return r;
}

void TestV23AndV24PrefixAndFailures() {
  FakeCipher c;
  Secret k10(&CheckedWipe), k11(&CheckedWipe);
  assert(MacKey("secret", c, k10));
  assert(MacKeyWithSalt("secret", kMacCustomSalt, c, k11));
  const int64_t now = 13'400'000'000'000'000LL;

  // 1. v23: no SHA256 prefix, empty encrypted value allowed.
  CookieRow r23_normal = MakeRow("example.com", "sid", FakeCipher::SealMac("v10", k10.view(), "tok23"), "", true,
                                 now + 1000);
  CookieRow r23_empty = MakeRow("example.com", "empty", FakeCipher::SealMac("v10", k10.view(), ""));
  CookieTally t23;
  std::map<std::string, std::string> got23;
  const auto o23 = OpenCookies(
      Os::kMac, 23, {r23_normal, r23_empty}, now, &CheckedWipe,
      [&](Secret& key, Secret& v11) {
        std::ranges::copy(k10.view(), key.Resize(k10.view().size()).begin());
        std::ranges::copy(k11.view(), v11.Resize(k11.view().size()).begin());
        return KeyStatus::kOk;
      },
      c,
      [&](const CookieRow& r, std::string_view v) {
        got23[r.name] = std::string(v);
        return true;
      },
      t23);
  assert(o23.key == KeyStatus::kOk && !o23.unknown_high_version_format);
  assert(t23.imported == 2 && t23.failed == 0);
  assert(got23["sid"] == "tok23" && got23["empty"].empty());

  // 2. v24: SHA256(host_key) prefix stripped; wrong hash fails; v11 (pepper) also works; bad row & expired skipped.
  CookieRow r24_v10 = MakeRow("example.com", "a",
                              FakeCipher::SealMac("v10", k10.view(), HashPrefix(c, "example.com") + "valA"), "", true,
                              now + 5000);
  CookieRow r24_v11 = MakeRow("example.com", "b",
                              FakeCipher::SealMac("v11", k11.view(), HashPrefix(c, "example.com") + "valB"));
  CookieRow r24_bad_hash = MakeRow("example.com", "badhash",
                                   FakeCipher::SealMac("v10", k10.view(), HashPrefix(c, "evil.com") + "valX"), "", true,
                                   now + 5000);
  CookieRow r24_both = MakeRow("example.com", "both", "v10abc", "plain");
  CookieRow r24_expired = MakeRow("example.com", "old",
                                  FakeCipher::SealMac("v10", k10.view(), HashPrefix(c, "example.com") + "old"), "",
                                  true, now - 1);
  CookieTally t24;
  std::map<std::string, std::string> got24;
  const auto o24 = OpenCookies(
      Os::kMac, 24, {r24_v10, r24_v11, r24_bad_hash, r24_both, r24_expired}, now, &CheckedWipe,
      [&](Secret& key, Secret& v11) {
        std::ranges::copy(k10.view(), key.Resize(k10.view().size()).begin());
        std::ranges::copy(k11.view(), v11.Resize(k11.view().size()).begin());
        return KeyStatus::kOk;
      },
      c,
      [&](const CookieRow& r, std::string_view v) {
        got24[r.name] = std::string(v);
        return true;
      },
      t24);
  assert(o24.key == KeyStatus::kOk && !o24.unknown_high_version_format);
  assert(t24.imported == 2 && t24.failed == 1 && t24.bad_rows == 1 && t24.expired == 1);
  assert(got24["a"] == "valA" && got24["b"] == "valB");
  assert(g_wipe_calls > 0);
}

void TestDedupAndWindowsV20AndUnknownHighVersion() {
  FakeCipher c;
  const int64_t now = 13'400'000'000'000'000LL;

  // Dedup keys: partition key distinguishes same (name, domain, path).
  const CookieDedupKey k_unpart{"sid", "example.com", "/", "", false};
  const CookieDedupKey k_part1{"sid", "example.com", "/", "https://top.example", true};
  const CookieDedupKey k_part2{"sid", "example.com", "/", "https://top.example", false};
  const auto addable = AddableCookies({k_unpart, k_part1, k_part2, k_part1}, {k_unpart});
  assert(addable == (std::vector<bool>{false, true, true, false}));

  // Windows: all v20 -> key_fn never called, app_bound counted, SummarizeCookies reports cookies_v20_locked.
  int key_calls = 0;
  CookieRow w_v20 = MakeRow("example.com", "s", "v20appboundblob");
  CookieTally tw;
  const auto ow = OpenCookies(
      Os::kWin, 24, {w_v20}, now, &CheckedWipe,
      [&](Secret&, Secret&) {
        ++key_calls;
        return KeyStatus::kOk;
      },
      c, [](const CookieRow&, std::string_view) { return true; }, tw);
  assert(ow.key == KeyStatus::kOk && key_calls == 0 && tw.app_bound == 1 && tw.imported == 0);
  const auto sw = SummarizeCookies(CookieDbStatus::kOk, ow.key, tw);
  assert(sw.status == "error" && sw.error == "cookies_v20_locked");

  // Windows: mixed v10 + v20 -> v10 decrypted, v20 skipped & counted.
  const std::string win_key(32, 'K');
  const std::string nonce(12, 'N');
  CookieRow w_v10 = MakeRow("example.com", "ok",
                            FakeCipher::SealWin("v10", win_key, nonce, HashPrefix(c, "example.com") + "winval"));
  CookieTally tw2;
  std::string win_out;
  const auto ow2 = OpenCookies(
      Os::kWin, 24, {w_v10, w_v20}, now, &CheckedWipe,
      [&](Secret& key, Secret&) {
        std::ranges::copy(win_key, key.Resize(win_key.size()).begin());
        return KeyStatus::kOk;
      },
      c,
      [&](const CookieRow&, std::string_view v) {
        win_out = std::string(v);
        return true;
      },
      tw2);
  assert(ow2.key == KeyStatus::kOk && tw2.imported == 1 && tw2.app_bound == 1 && win_out == "winval");
  const auto sw2 = SummarizeCookies(CookieDbStatus::kOk, ow2.key, tw2);
  assert(sw2.status == "done" && sw2.error.empty());

  // Unknown high version (v25) where encrypted format changed -> unknown_high_version_format == true.
  CookieRow r25_bad = MakeRow("example.com", "x", FakeCipher::SealWin("v10", win_key, nonce, "no-sha256-prefix-new"));
  CookieTally t25;
  const auto o25 = OpenCookies(
      Os::kWin, 25, {r25_bad}, now, &CheckedWipe,
      [&](Secret& key, Secret&) {
        std::ranges::copy(win_key, key.Resize(win_key.size()).begin());
        return KeyStatus::kOk;
      },
      c, [](const CookieRow&, std::string_view) { return true; }, t25);
  assert(o25.unknown_high_version_format);

  // Honest error code summary matrix.
  assert(SummarizeCookies(CookieDbStatus::kMissing, KeyStatus::kOk, {}).status == "done");
  assert(SummarizeCookies(CookieDbStatus::kPermissionDenied, KeyStatus::kOk, {}).error == "cookies_permission_denied");
  assert(SummarizeCookies(CookieDbStatus::kUnsupportedVersion, KeyStatus::kOk, {}).error ==
         "cookies_unsupported_version");
  assert(SummarizeCookies(CookieDbStatus::kReadFailed, KeyStatus::kOk, {}).error == "cookies_read_failed");
  assert(SummarizeCookies(CookieDbStatus::kOk, KeyStatus::kDenied, {}).status == "denied");
  assert(SummarizeCookies(CookieDbStatus::kOk, KeyStatus::kDenied, {}).error == "cookies_keychain_denied");
  assert(SummarizeCookies(CookieDbStatus::kOk, KeyStatus::kNotFound, {}).error == "cookies_key_not_found");
  assert(SummarizeCookies(CookieDbStatus::kOk, KeyStatus::kFailed, {}).error == "cookies_key_unavailable");
}

#if defined(__APPLE__)
struct AppleCrypto {
  static const uint8_t* In(std::string_view s) { return reinterpret_cast<const uint8_t*>(s.data()); }
  static uint8_t* Out(std::span<char> s) { return reinterpret_cast<uint8_t*>(s.data()); }

  bool Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out) {
    return CCKeyDerivationPBKDF(kCCPBKDF2, secret.data(), secret.size(), In(salt), salt.size(), kCCPRFHmacAlgSHA1,
                                iterations, Out(out), out.size()) == kCCSuccess;
  }
  bool AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    size_t moved = 0;
    return CCCrypt(kCCDecrypt, kCCAlgorithmAES128, /*options=*/0, key.data(), key.size(), iv.data(), in.data(),
                   in.size(), out.data(), out.size(), &moved) == kCCSuccess &&
           moved == out.size();
  }
  bool AesGcmOpen(std::string_view, std::string_view, std::string_view, std::span<char>) { return false; }
  bool Sha256(std::string_view in, std::span<char, 32> out) {
    return CC_SHA256(in.data(), static_cast<CC_LONG>(in.size()), Out(out)) != nullptr;
  }
};

std::string FixturePath(std::string_view filename) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(filename);
}

void TestRealChromeFixture(std::string_view filename, std::string_view expected_prefix) {
  const std::string path = FixturePath(filename);
  sqlite3* db = nullptr;
  assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);

  int version = 0;
  sqlite3_stmt* st = nullptr;
  assert(sqlite3_prepare_v2(db, "SELECT value FROM meta WHERE key = 'version'", -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_step(st) == SQLITE_ROW);
  version = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  assert(version == 24);

  std::vector<std::string> cols;
  assert(sqlite3_prepare_v2(db, "PRAGMA table_info(cookies)", -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) {
    cols.emplace_back(reinterpret_cast<const char*>(sqlite3_column_text(st, 1)));
  }
  sqlite3_finalize(st);
  const auto sql = BuildCookieSelectSql(version, cols);
  assert(sql.has_value());

  std::vector<CookieRow> rows;
  assert(sqlite3_prepare_v2(db, sql->c_str(), -1, &st, nullptr) == SQLITE_OK);
  auto col_str = [](sqlite3_stmt* s, int idx) -> std::string {
    const unsigned char* p = sqlite3_column_text(s, idx);
    const int n = sqlite3_column_bytes(s, idx);
    return p ? std::string(reinterpret_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
  };
  auto col_blob = [](sqlite3_stmt* s, int idx) -> std::string {
    const void* p = sqlite3_column_blob(s, idx);
    const int n = sqlite3_column_bytes(s, idx);
    return p ? std::string(static_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
  };
  while (sqlite3_step(st) == SQLITE_ROW) {
    CookieRow r;
    r.creation_utc = sqlite3_column_int64(st, 0);
    r.host_key = col_str(st, 1);
    r.top_frame_site_key = col_str(st, 2);
    r.name = col_str(st, 3);
    r.value = col_str(st, 4);
    r.path = col_str(st, 5);
    r.expires_utc = sqlite3_column_int64(st, 6);
    r.is_secure = sqlite3_column_int(st, 7) != 0;
    r.is_httponly = sqlite3_column_int(st, 8) != 0;
    r.last_access_utc = sqlite3_column_int64(st, 9);
    r.has_expires = sqlite3_column_int(st, 10) != 0;
    r.is_persistent = sqlite3_column_int(st, 11) != 0;
    r.priority = sqlite3_column_int(st, 12);
    r.encrypted_value = col_blob(st, 13);
    r.samesite = sqlite3_column_int(st, 14);
    r.source_scheme = sqlite3_column_int(st, 15);
    r.source_port = sqlite3_column_int(st, 16);
    r.last_update_utc = sqlite3_column_int64(st, 17);
    r.source_type = sqlite3_column_int(st, 18);
    r.has_cross_site_ancestor = sqlite3_column_int(st, 19) != 0;
    assert(r.encrypted_value.starts_with(expected_prefix));
    rows.push_back(std::move(r));
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  assert(rows.size() == 6);

  // Decrypt with mock_password (crypto/apple/fake_keychain_v2.mm:109) using macOS CommonCrypto.
  AppleCrypto cc;
  CookieTally tally;
  struct Decoded {
    CookieRow row;
    std::string value;
  };
  std::map<std::string, Decoded> by_name;
  const int64_t now = 13'400'000'000'000'000LL;
  const auto out = OpenCookies(
      Os::kMac, version, std::move(rows), now, &CheckedWipe,
      [&](Secret& k10, Secret& k11) {
        return MacKey("mock_password", cc, k10) && MacKeyWithSalt("mock_password", kMacCustomSalt, cc, k11)
                   ? KeyStatus::kOk
                   : KeyStatus::kFailed;
      },
      cc,
      [&](const CookieRow& r, std::string_view val) {
        by_name[r.name] = Decoded{r, std::string(val)};
        return true;
      },
      tally);
  assert(out.key == KeyStatus::kOk && !out.unknown_high_version_format);
  assert(tally.imported == 6 && tally.failed == 0 && tally.bad_rows == 0 && tally.expired == 0);

  assert(by_name["plain_cookie"].value == "hello_zan" && by_name["plain_cookie"].row.host_key == "127.0.0.1" &&
         !by_name["plain_cookie"].row.is_secure && !by_name["plain_cookie"].row.is_httponly &&
         by_name["plain_cookie"].row.has_expires && by_name["plain_cookie"].row.is_persistent);
  assert(by_name["sec_cookie"].value == "sec_val" && by_name["sec_cookie"].row.is_secure &&
         !by_name["sec_cookie"].row.is_httponly);
  assert(by_name["http_cookie"].value == "http_only_val" && !by_name["http_cookie"].row.is_secure &&
         by_name["http_cookie"].row.is_httponly);
  assert(by_name["none_cookie"].value == "samesite_none_val" && by_name["none_cookie"].row.is_secure &&
         by_name["none_cookie"].row.samesite == 0);
  assert(by_name["chips_cookie"].value == "partitioned_val" && by_name["chips_cookie"].row.is_secure &&
         by_name["chips_cookie"].row.samesite == 0 &&
         by_name["chips_cookie"].row.top_frame_site_key == "http://127.0.0.1" &&
         !by_name["chips_cookie"].row.has_cross_site_ancestor);
  assert(by_name["sess_cookie"].value == "session_val" && !by_name["sess_cookie"].row.has_expires &&
         !by_name["sess_cookie"].row.is_persistent);
}
#endif

}  // namespace

int main() {
  TestSchemaSelection();
  TestV23AndV24PrefixAndFailures();
  TestDedupAndWindowsV20AndUnknownHighVersion();
#if defined(__APPLE__)
  TestRealChromeFixture("chrome_cookies_v24_v10_test.sqlite", "v10");
  TestRealChromeFixture("chrome_cookies_v24_test.sqlite", "v11");
  std::cout << "arc_import_cookies_policy_test (real Chrome 159 v24 v10+v11 fixtures): 6/6 v10 + 6/6 v11 decrypted ok\n";
#endif
  std::cout << "arc_import_cookies_policy_test: ok\n";
  return 0;
}
