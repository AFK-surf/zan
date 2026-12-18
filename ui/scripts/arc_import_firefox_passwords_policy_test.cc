// Offline C++20 unit test for Firefox-family saved passwords (`logins.json` + NSS `key4.db`).
// Pure C++20 DER/Base64/PKCS#7/JSON/OID/reason-code tests run on all platforms; on macOS, CommonCrypto + sqlite3
// also exercise the exact shared production policy on real Firefox 162.0.1, Zen 1.27b, Primary-Password, and 3DES
// fixtures (plus a real-crypto vector for legacy `1.2.840.113549.1.12.5.1.3` PBE).
//
// Seeding recipe (used to generate the 4 fixtures under `ui/scripts/fixtures/*passwords*`):
//   Official Firefox 162.0.1 and Zen 1.27b macOS DMGs mounted read-only; launched with
//   `MOZ_REMOTE_ALLOW_SYSTEM_ACCESS=1 <app> --headless --marionette --no-remote --profile <tmp>`,
//   seeded via chrome-context `Services.logins.addLoginAsync(...)`, `token.changePassword("", "fake-primary-pw-123")`
//   (Primary Password), and `Services.prefs.setIntPref("security.sdr.mechanism", 0)` (3DES-CBC); cleanly quit via
//   `Services.startup.quit(Ci.nsIAppStartup.eForceQuit)`; `key4.db` vacuumed with 4KB pages (< 40 KB each).

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#if defined(__APPLE__)
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonDigest.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonKeyDerivation.h>
#include <sqlite3.h>
#endif

#include "chrome/browser/ui/zan/zan_arc_import_firefox_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_policy.h"

namespace {

using namespace zan::arc;

void TestWipe(void* ptr, size_t len) {
  std::fill_n(static_cast<volatile unsigned char*>(ptr), len, static_cast<unsigned char>(0));
}

std::string DerTlv(uint8_t tag, std::string_view val) {
  std::string out;
  out.push_back(static_cast<char>(tag));
  if (val.size() < 0x80) {
    out.push_back(static_cast<char>(val.size()));
  } else if (val.size() <= 0xff) {
    out.push_back(static_cast<char>(0x81));
    out.push_back(static_cast<char>(val.size()));
  } else {
    out.push_back(static_cast<char>(0x82));
    out.push_back(static_cast<char>((val.size() >> 8) & 0xff));
    out.push_back(static_cast<char>(val.size() & 0xff));
  }
  out.append(val);
  return out;
}

std::string EncodeBase64(std::string_view in) {
  static constexpr std::string_view kTab = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  for (size_t i = 0; i < in.size(); i += 3) {
    const uint32_t b0 = static_cast<uint8_t>(in[i]);
    const uint32_t b1 = i + 1 < in.size() ? static_cast<uint8_t>(in[i + 1]) : 0;
    const uint32_t b2 = i + 2 < in.size() ? static_cast<uint8_t>(in[i + 2]) : 0;
    const uint32_t v = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kTab.at((v >> 18) & 0x3f));
    out.push_back(kTab.at((v >> 12) & 0x3f));
    out.push_back(i + 1 < in.size() ? kTab.at((v >> 6) & 0x3f) : '=');
    out.push_back(i + 2 < in.size() ? kTab.at(v & 0x3f) : '=');
  }
  return out;
}

struct MockCipher {
  bool Sha1(std::string_view in, std::span<char, 20> out) {
    for (size_t i = 0; i < 20; ++i) out[i] = static_cast<char>((i + in.size()) & 0xff);
    return true;
  }
  bool Sha384(std::string_view in, std::span<char, 48> out) {
    for (size_t i = 0; i < 48; ++i) out[i] = static_cast<char>((i + in.size()) & 0xff);
    return true;
  }
  bool HmacSha1(std::string_view key, std::string_view data, std::span<char, 20> out) {
    for (size_t i = 0; i < 20; ++i) out[i] = static_cast<char>((i ^ key.size() ^ data.size()) & 0xff);
    return true;
  }
  bool Pbkdf2HmacSha256(std::string_view, std::string_view, uint32_t, std::span<char> out) {
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<char>(0x22);
    return true;
  }
  bool Pbkdf2HmacSha1(std::string_view, std::string_view, uint32_t, std::span<char> out) {
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<char>(0x11);
    return true;
  }
  bool Aes256CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 32 || iv.size() != 16 || out.size() != in.size()) return false;
    last_iv.assign(iv);
    for (size_t i = 0; i < in.size(); ++i) out[i] = static_cast<char>(in[i] ^ 0x5a);
    return true;
  }
  bool Des3CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 24 || iv.size() != 8 || out.size() != in.size()) return false;
    last_iv.assign(iv);
    for (size_t i = 0; i < in.size(); ++i) out[i] = static_cast<char>(in[i] ^ 0x3c);
    return true;
  }
  std::string last_iv;
};

void TestDerAndBase64() {
  // Base64 valid & invalid cases.
  assert(DecodeBase64("") == "");
  assert(DecodeBase64("Zm9v") == "foo");
  assert(DecodeBase64("Zm9vYg==") == "foob");
  assert(DecodeBase64("Zm9vYmE=") == "fooba");
  assert(DecodeBase64("Zm9v\nYmFy") == "foobar");
  assert(!DecodeBase64("Zm9").has_value());
  assert(!DecodeBase64("Zm9!").has_value());
  assert(!DecodeBase64("Zm=v").has_value());
  assert(!DecodeBase64("Zm9v===").has_value());

  // DER strict length checks.
  const std::string good = DerTlv(0x04, "hello");
  DerCursor c{good};
  std::string_view val;
  assert(c.ReadTlv(0x04, val) && val == "hello" && c.empty());

  // Indefinite length (0x80) rejected.
  const std::string indef("\x30\x80\x00\x00", 4);
  DerCursor c_indef{indef};
  assert(!c_indef.ReadTlv(0x30, val));

  // Non-minimal length (0x81 0x05 for 5 bytes) rejected.
  const std::string nonmin("\x04\x81\x05hello", 8);
  DerCursor c_nonmin{nonmin};
  assert(!c_nonmin.ReadTlv(0x04, val));

  // Truncated DER rejected.
  const std::string trunc("\x04\x10short", 7);
  DerCursor c_trunc{trunc};
  assert(!c_trunc.ReadTlv(0x04, val));

  // Negative integer rejected.
  const std::string neg("\x02\x01\xff", 3);
  DerCursor c_neg{neg};
  uint32_t u = 0;
  assert(!c_neg.ReadUint32(u));
}

void TestPkcs7Unpadding() {
  Secret s(&TestWipe);
  auto set = [&](std::string_view v) { std::ranges::copy(v, s.Resize(v.size()).begin()); };

  // Valid 16-byte block with 2-byte pad.
  set(std::string("password-check\x02\x02", 16));
  assert(StripPkcs7Block(s, 16) && s.view() == "password-check");

  // Valid 8-byte block with 8-byte pad (empty plaintext).
  set(std::string(8, '\x08'));
  assert(StripPkcs7Block(s, 8) && s.view().empty());

  // Pad == 0 rejected.
  set(std::string("1234567\x00", 8));
  assert(!StripPkcs7Block(s, 8));

  // Pad > block_bytes rejected.
  set(std::string(8, '\x09'));
  assert(!StripPkcs7Block(s, 8));

  // Corrupted pad byte rejected.
  set(std::string("12345\x02\x03\x03", 8));
  assert(!StripPkcs7Block(s, 8));
}

void TestOidDispatchAndReasonCodes() {
  MockCipher mc;
  Secret out(&TestWipe);

  // 1. PBES2 + HMAC-SHA256 + AES-256-CBC with NSS 14-byte IV quirk -> IV becomes `04 0e || iv14`.
  std::string plain_padded("password-check\x02\x02", 16);
  std::string ct_aes(16, '\0');
  for (size_t i = 0; i < 16; ++i) ct_aes[i] = static_cast<char>(plain_padded[i] ^ 0x5a);
  const std::string iv14(14, '\x42');
  const std::string pbkdf2_params = DerTlv(0x30, DerTlv(0x04, "0123456789abcdef") +
                                                     DerTlv(0x02, std::string("\x01", 1)) +
                                                     DerTlv(0x02, std::string("\x20", 1)) +
                                                     DerTlv(0x30, DerTlv(0x06, kOidHmacSha256)));
  const std::string pbes2_14 = DerTlv(
      0x30, DerTlv(0x30, DerTlv(0x06, kOidPbes2) +
                             DerTlv(0x30, DerTlv(0x30, DerTlv(0x06, kOidPbkdf2) + pbkdf2_params) +
                                              DerTlv(0x30, DerTlv(0x06, kOidAes256Cbc) + DerTlv(0x04, iv14)))) +
                DerTlv(0x04, ct_aes));
  assert(DecryptKey4Blob(pbes2_14, std::string(20, 'k'), &TestWipe, mc, out) == FirefoxBlobStatus::kOk);
  assert(out.view() == "password-check");
  assert(mc.last_iv == std::string("\x04\x0e", 2) + iv14);

  // 2. Standard 16-byte IV also accepted verbatim.
  const std::string iv16(16, '\x77');
  const std::string pbes2_16 = DerTlv(
      0x30, DerTlv(0x30, DerTlv(0x06, kOidPbes2) +
                             DerTlv(0x30, DerTlv(0x30, DerTlv(0x06, kOidPbkdf2) + pbkdf2_params) +
                                              DerTlv(0x30, DerTlv(0x06, kOidAes256Cbc) + DerTlv(0x04, iv16)))) +
                DerTlv(0x04, ct_aes));
  assert(DecryptKey4Blob(pbes2_16, std::string(20, 'k'), &TestWipe, mc, out) == FirefoxBlobStatus::kOk);
  assert(mc.last_iv == iv16);

  // 3. Unknown PBE OID -> kUnsupportedOid.
  const std::string bad_oid("\x2a\x86\x48\x86\xf7\x0d\x01\x05\x7f", 9);
  const std::string unknown_pbe = DerTlv(0x30, DerTlv(0x30, DerTlv(0x06, bad_oid)) + DerTlv(0x04, ct_aes));
  assert(DecryptKey4Blob(unknown_pbe, std::string(20, 'k'), &TestWipe, mc, out) == FirefoxBlobStatus::kUnsupportedOid);

  // 4. SDR per-entry OID dispatch: AES-256-CBC, 3DES-CBC, missing key (`kKeyMissing`), and unknown OID.
  const std::string key_id(reinterpret_cast<const char*>(kFirefoxSdrKeyId.data()), kFirefoxSdrKeyId.size());
  FirefoxSdrKeys both_keys(&TestWipe);
  std::ranges::fill(both_keys.aes_key.Resize(kAes256KeyBytes), 'A');
  std::ranges::fill(both_keys.des3_key.Resize(kDes3KeyBytes), 'D');
  FirefoxSdrKeys aes_only(&TestWipe);
  std::ranges::fill(aes_only.aes_key.Resize(kAes256KeyBytes), 'A');
  FirefoxSdrKeys des3_only(&TestWipe);
  std::ranges::fill(des3_only.des3_key.Resize(kDes3KeyBytes), 'D');

  const std::string sdr_aes =
      DerTlv(0x30, DerTlv(0x04, key_id) + DerTlv(0x30, DerTlv(0x06, kOidAes256Cbc) + DerTlv(0x04, iv16)) +
                       DerTlv(0x04, ct_aes));
  assert(DecryptFirefoxSdr(EncodeBase64(sdr_aes), both_keys, mc, out) == FirefoxBlobStatus::kOk);
  assert(out.view() == "password-check");
  assert(DecryptFirefoxSdr(EncodeBase64(sdr_aes), des3_only, mc, out) == FirefoxBlobStatus::kKeyMissing);

  std::string ct_3des(8, '\0');
  const std::string p3("hi\x06\x06\x06\x06\x06\x06", 8);
  for (size_t i = 0; i < 8; ++i) ct_3des[i] = static_cast<char>(p3[i] ^ 0x3c);
  const std::string sdr_3des =
      DerTlv(0x30, DerTlv(0x04, key_id) + DerTlv(0x30, DerTlv(0x06, kOidDesEde3Cbc) + DerTlv(0x04, std::string(8, 'i'))) +
                       DerTlv(0x04, ct_3des));
  assert(DecryptFirefoxSdr(EncodeBase64(sdr_3des), both_keys, mc, out) == FirefoxBlobStatus::kOk);
  assert(out.view() == "hi");
  assert(DecryptFirefoxSdr(EncodeBase64(sdr_3des), aes_only, mc, out) == FirefoxBlobStatus::kKeyMissing);

  const std::string sdr_unknown =
      DerTlv(0x30, DerTlv(0x04, key_id) + DerTlv(0x30, DerTlv(0x06, bad_oid) + DerTlv(0x04, iv16)) +
                       DerTlv(0x04, ct_aes));
  assert(DecryptFirefoxSdr(EncodeBase64(sdr_unknown), both_keys, mc, out) == FirefoxBlobStatus::kUnsupportedOid);

  // 4b. Corrupted `item2` DER returns `KeyStatus::kFailed` (NOT `kPrimaryPassword`); wrong plaintext returns `kPrimaryPassword`.
  {
    FirefoxSdrKeys tmp_keys(&TestWipe);
    assert(UnlockFirefoxKey4(std::string(20, 's'), std::string("\x30\x10\x04", 3), {}, &TestWipe, mc, tmp_keys) ==
           KeyStatus::kFailed);
    // Valid DER whose decrypted plaintext is "wrong-check" (not "password-check") -> kPrimaryPassword.
    std::string wrong_padded("wrong-check\x05\x05\x05\x05\x05", 16);
    std::string ct_wrong(16, '\0');
    for (size_t i = 0; i < 16; ++i) ct_wrong[i] = static_cast<char>(wrong_padded[i] ^ 0x5a);
    const std::string pbes2_wrong = DerTlv(
        0x30, DerTlv(0x30, DerTlv(0x06, kOidPbes2) +
                               DerTlv(0x30, DerTlv(0x30, DerTlv(0x06, kOidPbkdf2) + pbkdf2_params) +
                                                DerTlv(0x30, DerTlv(0x06, kOidAes256Cbc) + DerTlv(0x04, iv14)))) +
                  DerTlv(0x04, ct_wrong));
    assert(UnlockFirefoxKey4(std::string(20, 's'), pbes2_wrong, {}, &TestWipe, mc, tmp_keys) ==
           KeyStatus::kPrimaryPassword);
  }

  // 5. Truncated / garbage DER fuzzing under ASan/UBSan.
  for (size_t cut = 0; cut < pbes2_14.size(); ++cut) {
    assert(DecryptKey4Blob(pbes2_14.substr(0, cut), std::string(20, 'k'), &TestWipe, mc, out) != FirefoxBlobStatus::kOk);
  }
  for (size_t cut = 0; cut < sdr_aes.size(); ++cut) {
    assert(DecryptFirefoxSdr(EncodeBase64(sdr_aes.substr(0, cut)), both_keys, mc, out) != FirefoxBlobStatus::kOk);
  }

  // 6. Reason code summarization.
  Tally empty_t;
  const PasswordsResult r_pp = Summarize(true, KeyStatus::kPrimaryPassword, empty_t);
  assert(r_pp.status == "denied" && r_pp.error == "passwords_primary_password" &&
         r_pp.hint == "passwords_primary_password_csv_hint");
  const PasswordsResult r_leg = Summarize(true, KeyStatus::kLegacyFormat, empty_t);
  assert(r_leg.status == "denied" && r_leg.error.empty() && r_leg.hint == "passwords_legacy_format");
  const PasswordsResult r_ver = Summarize(true, KeyStatus::kUnsupportedVersion, empty_t);
  assert(r_ver.status == "error" && r_ver.error == "passwords_unsupported_version");
  const PasswordsResult r_perm = Summarize(true, KeyStatus::kPermissionDenied, empty_t);
  assert(r_perm.status == "error" && r_perm.error == "passwords_permission_denied");
}

// Minimal test-only JSON -> `arc::Json` parser for exercising `ParseFirefoxLoginsJson` on real `logins.json` files.
struct TestJsonParser {
  std::string_view s;
  size_t i = 0;

  void SkipWs() {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
  }
  std::optional<std::string> ParseStr() {
    SkipWs();
    if (i >= s.size() || s[i] != '"') return std::nullopt;
    ++i;
    std::string out;
    while (i < s.size() && s[i] != '"') {
      if (s[i] == '\\') {
        if (++i >= s.size()) return std::nullopt;
        char c = s[i++];
        if (c == '"' || c == '\\' || c == '/') out.push_back(c);
        else if (c == 'n') out.push_back('\n');
        else if (c == 'r') out.push_back('\r');
        else if (c == 't') out.push_back('\t');
        else if (c == 'u' && i + 4 <= s.size()) {
          unsigned cp = 0;
          for (int k = 0; k < 4; ++k) {
            char h = s[i++];
            cp = (cp << 4) | static_cast<unsigned>(h >= '0' && h <= '9' ? h - '0' : (h >= 'a' && h <= 'f' ? h - 'a' + 10 : h - 'A' + 10));
          }
          if (cp < 0x80) out.push_back(static_cast<char>(cp));
          else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
          } else {
            out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
          }
        } else return std::nullopt;
      } else {
        out.push_back(s[i++]);
      }
    }
    if (i >= s.size() || s[i] != '"') return std::nullopt;
    ++i;
    return out;
  }
  std::optional<Json> ParseVal() {
    SkipWs();
    if (i >= s.size()) return std::nullopt;
    char c = s[i];
    if (c == '"') {
      auto str = ParseStr();
      if (!str) return std::nullopt;
      Json j;
      j.type = Json::Type::kString;
      j.string = std::move(*str);
      return j;
    }
    if (c == '{') {
      ++i;
      Json j;
      j.type = Json::Type::kDict;
      SkipWs();
      if (i < s.size() && s[i] == '}') { ++i; return j; }
      while (true) {
        auto k = ParseStr();
        if (!k) return std::nullopt;
        SkipWs();
        if (i >= s.size() || s[i] != ':') return std::nullopt;
        ++i;
        auto v = ParseVal();
        if (!v) return std::nullopt;
        j.keys.push_back(std::move(*k));
        j.items.push_back(std::move(*v));
        SkipWs();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == '}') { ++i; return j; }
        return std::nullopt;
      }
    }
    if (c == '[') {
      ++i;
      Json j;
      j.type = Json::Type::kList;
      SkipWs();
      if (i < s.size() && s[i] == ']') { ++i; return j; }
      while (true) {
        auto v = ParseVal();
        if (!v) return std::nullopt;
        j.items.push_back(std::move(*v));
        SkipWs();
        if (i < s.size() && s[i] == ',') { ++i; continue; }
        if (i < s.size() && s[i] == ']') { ++i; return j; }
        return std::nullopt;
      }
    }
    if (s.substr(i).starts_with("true")) { i += 4; Json j; j.type = Json::Type::kBool; j.boolean = true; return j; }
    if (s.substr(i).starts_with("false")) { i += 5; Json j; j.type = Json::Type::kBool; j.boolean = false; return j; }
    if (s.substr(i).starts_with("null")) { i += 4; return Json{}; }
    size_t start = i;
    if (s[i] == '-') ++i;
    while (i < s.size() && ((s[i] >= '0' && s[i] <= '9') || s[i] == '.' || s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-')) ++i;
    if (i == start) return std::nullopt;
    Json j;
    j.type = Json::Type::kNumber;
    j.number = std::stod(std::string(s.substr(start, i - start)));
    return j;
  }
};

std::optional<Json> ParseTestJson(std::string_view text) {
  TestJsonParser p{text};
  auto v = p.ParseVal();
  p.SkipWs();
  return (v && p.i == text.size()) ? v : std::nullopt;
}

void TestLoginsJsonParsing() {
  const std::string sample = R"({
    "nextId": 5,
    "logins": [
      {"hostname":"https://a.example.com","formSubmitURL":"https://a.example.com/login","httpRealm":null,
       "usernameField":"u","passwordField":"p","encryptedUsername":"AAA=","encryptedPassword":"BBB=",
       "timeCreated":1700000000000,"timeLastUsed":1700000500000},
      {"hostname":"https://auth.example.net","formSubmitURL":null,"httpRealm":"Admin",
       "usernameField":"","passwordField":"","encryptedUsername":"CCC=","encryptedPassword":"DDD="},
      {"hostname":"chrome://settings","formSubmitURL":null,"httpRealm":null,
       "encryptedUsername":"EEE=","encryptedPassword":"FFF="},
      {"hostname":"https://empty.example.com","formSubmitURL":"https://empty.example.com","httpRealm":null,
       "encryptedUsername":"GGG=","encryptedPassword":""}
    ]
  })";
  const auto j = ParseTestJson(sample);
  assert(j.has_value());
  const FirefoxLoginsParsed p = ParseFirefoxLoginsJson(*j);
  assert(p.ok);
  assert(p.http_auth_skipped == 1);
  assert(p.entries.size() == 1);
  assert(p.entries[0].hostname == "https://a.example.com");
  assert(p.entries[0].form_submit_url == "https://a.example.com/login");
  assert(p.entries[0].created_us == FirefoxTimeToChromiumUs(1'700'000'000'000'000LL));
  assert(p.entries[0].used_us == FirefoxTimeToChromiumUs(1'700'000'500'000'000LL));

  assert(!ParseTestJson("{broken").has_value());
  const auto empty_obj = ParseTestJson("{}");
  assert(empty_obj.has_value() && !ParseFirefoxLoginsJson(*empty_obj).ok);
}

std::string FixturePath(std::string_view rel) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(rel);
}

std::string ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in.is_open());
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

#if defined(__APPLE__)
struct CcFirefoxCipher {
  bool Sha1(std::string_view in, std::span<char, 20> out) {
    CC_SHA1(in.data(), static_cast<CC_LONG>(in.size()), reinterpret_cast<unsigned char*>(out.data()));
    return true;
  }
  bool Sha384(std::string_view in, std::span<char, 48> out) {
    CC_SHA384(in.data(), static_cast<CC_LONG>(in.size()), reinterpret_cast<unsigned char*>(out.data()));
    return true;
  }
  bool HmacSha1(std::string_view key, std::string_view data, std::span<char, 20> out) {
    CCHmac(kCCHmacAlgSHA1, key.data(), key.size(), data.data(), data.size(), out.data());
    return true;
  }
  bool Pbkdf2HmacSha256(std::string_view pw, std::string_view salt, uint32_t iter, std::span<char> out) {
    return CCKeyDerivationPBKDF(kCCPBKDF2, pw.data(), pw.size(), reinterpret_cast<const uint8_t*>(salt.data()),
                                salt.size(), kCCPRFHmacAlgSHA256, iter, reinterpret_cast<uint8_t*>(out.data()),
                                out.size()) == kCCSuccess;
  }
  bool Pbkdf2HmacSha1(std::string_view pw, std::string_view salt, uint32_t iter, std::span<char> out) {
    return CCKeyDerivationPBKDF(kCCPBKDF2, pw.data(), pw.size(), reinterpret_cast<const uint8_t*>(salt.data()),
                                salt.size(), kCCPRFHmacAlgSHA1, iter, reinterpret_cast<uint8_t*>(out.data()),
                                out.size()) == kCCSuccess;
  }
  bool Aes256CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 32 || iv.size() != 16 || out.size() != in.size()) return false;
    size_t moved = 0;
    return CCCrypt(kCCDecrypt, kCCAlgorithmAES, 0, key.data(), key.size(), iv.data(), in.data(), in.size(), out.data(),
                   out.size(), &moved) == kCCSuccess &&
           moved == out.size();
  }
  bool Des3CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 24 || iv.size() != 8 || out.size() != in.size()) return false;
    size_t moved = 0;
    return CCCrypt(kCCDecrypt, kCCAlgorithm3DES, 0, key.data(), key.size(), iv.data(), in.data(), in.size(), out.data(),
                   out.size(), &moved) == kCCSuccess &&
           moved == out.size();
  }
};

struct Key4Read {
  std::string global_salt;
  std::string item2;
  std::vector<Key4PrivateRow> priv;
};

Key4Read ReadKey4Db(const std::string& path) {
  Key4Read out;
  sqlite3* db = nullptr;
  assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
  sqlite3_stmt* st = nullptr;
  assert(sqlite3_prepare_v2(db, kFirefoxKey4MetaSql, -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_step(st) == SQLITE_ROW);
  auto blob = [](sqlite3_stmt* s, int col) -> std::string {
    const void* p = sqlite3_column_blob(s, col);
    const int n = sqlite3_column_bytes(s, col);
    return (p && n > 0) ? std::string(static_cast<const char*>(p), static_cast<size_t>(n)) : std::string();
  };
  out.global_salt = blob(st, 0);
  out.item2 = blob(st, 1);
  sqlite3_finalize(st);

  assert(sqlite3_prepare_v2(db, kFirefoxKey4PrivateSql, -1, &st, nullptr) == SQLITE_OK);
  while (sqlite3_step(st) == SQLITE_ROW) {
    out.priv.push_back({blob(st, 0), blob(st, 1)});
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  return out;
}

// Real-crypto synthetic vector for legacy `1.2.840.113549.1.12.5.1.3` (`nsspkcs5_PBKDF1` + `nsspkcs5_PFXPBE` + 3DES-CBC).
void TestLegacyPbeSha1Des3RealCrypto() {
  CcFirefoxCipher cc;
  const std::string global_salt = "0123456789abcdefghij";
  const std::string entry_salt = "legacy-entry-salt-20";
  Secret pw_key(&TestWipe);
  assert(DeriveNssPasswordKey(global_salt, "", cc, pw_key));

  // Derive key & IV independently using CommonCrypto to encrypt "password-check\x02\x02" (16 bytes).
  std::string pre = std::string(pw_key.view()) + entry_salt;
  std::array<char, 20> chp{};
  assert(cc.Sha1(pre, chp));
  std::array<char, 20> k1{}, state{}, k2{};
  assert(cc.HmacSha1(std::string_view(chp.data(), 20), entry_salt + entry_salt, k1));
  assert(cc.HmacSha1(std::string_view(chp.data(), 20), entry_salt, state));
  assert(cc.HmacSha1(std::string_view(chp.data(), 20), std::string(state.data(), 20) + entry_salt, k2));
  std::string derived;
  derived.append(k1.data(), 20);
  derived.append(k2.data(), 20);
  const std::string key = derived.substr(0, 24);
  const std::string iv = derived.substr(32, 8);
  const std::string plain("password-check\x02\x02", 16);
  std::string ct(16, '\0');
  size_t moved = 0;
  assert(CCCrypt(kCCEncrypt, kCCAlgorithm3DES, 0, key.data(), 24, iv.data(), plain.data(), plain.size(),
                 ct.data(), ct.size(), &moved) == kCCSuccess &&
         moved == 16);

  const std::string der =
      DerTlv(0x30, DerTlv(0x30, DerTlv(0x06, kOidNssPbeSha1Des3) +
                                    DerTlv(0x30, DerTlv(0x04, entry_salt) + DerTlv(0x02, std::string("\x01", 1)))) +
                       DerTlv(0x04, ct));
  Secret out(&TestWipe);
  assert(DecryptKey4Blob(der, pw_key.view(), &TestWipe, cc, out) == FirefoxBlobStatus::kOk);
  assert(out.view() == "password-check");
}
#endif

void TestRealFixtures() {
  // Cross-platform structural verification of all 5 real fixtures.
  for (const auto& [dir, expected_prof, want_html, want_http_auth] :
       std::vector<std::tuple<std::string_view, std::string_view, size_t, int>>{
           {"firefox_passwords_test", "Profiles/test.firefox", 3, 1},
           {"zen_passwords_test", "Profiles/test.zen", 3, 1},
           {"firefox_passwords_primary_test", "Profiles/test.primary", 1, 0},
           {"firefox_passwords_3des_test", "Profiles/test.3des", 2, 0},
           {"firefox_passwords_mixed_test", "Profiles/test.mixed", 4, 0},
       }) {
    const std::string ini = ReadText(FixturePath(std::string(dir) + "/profiles.ini"));
    const auto profiles = ParseFirefoxProfilesIni(ini);
    assert(profiles.size() == 1 && profiles[0].path == expected_prof);
    const std::string lj = ReadText(FixturePath(std::string(dir) + "/" + profiles[0].path + "/logins.json"));
    const auto lj_json = ParseTestJson(lj);
    assert(lj_json.has_value());
    const FirefoxLoginsParsed parsed = ParseFirefoxLoginsJson(*lj_json);
    assert(parsed.ok && parsed.entries.size() == want_html && parsed.http_auth_skipped == want_http_auth);
  }

#if defined(__APPLE__)
  CcFirefoxCipher cc;
  TestLegacyPbeSha1Des3RealCrypto();

  // 1. Real Firefox 162.0.1 and Zen 1.27b AES-256-CBC fixtures (3 HTML logins incl. non-ASCII & same-site pair + 1 HTTP auth skipped).
  for (const auto& [dir, prof] : std::vector<std::pair<std::string_view, std::string_view>>{
           {"firefox_passwords_test", "Profiles/test.firefox"},
           {"zen_passwords_test", "Profiles/test.zen"},
       }) {
    const Key4Read k4 = ReadKey4Db(FixturePath(std::string(dir) + "/" + std::string(prof) + "/key4.db"));
    FirefoxSdrKeys sdr_keys(&TestWipe);
    assert(UnlockFirefoxKey4(k4.global_salt, k4.item2, k4.priv, &TestWipe, cc, sdr_keys) == KeyStatus::kOk);
    assert(sdr_keys.aes_key.view().size() == kAes256KeyBytes && sdr_keys.des3_key.view().empty());

    const auto lj_json =
        ParseTestJson(ReadText(FixturePath(std::string(dir) + "/" + std::string(prof) + "/logins.json")));
    assert(lj_json.has_value());
    const FirefoxLoginsParsed parsed = ParseFirefoxLoginsJson(*lj_json);
    assert(parsed.ok && parsed.entries.size() == 3 && parsed.http_auth_skipped == 1);
    std::map<std::pair<std::string, std::string>, std::string> decrypted;
    for (const FirefoxLoginEntry& e : parsed.entries) {
      Secret u(&TestWipe), p(&TestWipe);
      assert(DecryptFirefoxSdr(e.enc_username, sdr_keys, cc, u) == FirefoxBlobStatus::kOk);
      assert(DecryptFirefoxSdr(e.enc_password, sdr_keys, cc, p) == FirefoxBlobStatus::kOk);
      decrypted[{e.hostname, std::string(u.view())}] = std::string(p.view());
    }
    assert(decrypted.size() == 3);
    assert((decrypted[{"https://accounts.example.com", "lin@example.com"}] == "correct-horse-1"));
    assert((decrypted[{"https://accounts.example.com", "\xe9\x99\x88\xe6\x9e\x97@example.com"}] == "battery-staple-2"));
    assert((decrypted[{"https://shop.example.org", "alex@example.org"}] == "tr0ub4dor-3"));
  }

  // 2. Real Primary Password fixture (48-byte SHA-384 globalSalt -> detected as kPrimaryPassword and skipped).
  {
    const Key4Read k4 = ReadKey4Db(FixturePath("firefox_passwords_primary_test/Profiles/test.primary/key4.db"));
    assert(k4.global_salt.size() == 48);
    FirefoxSdrKeys sdr_keys(&TestWipe);
    assert(UnlockFirefoxKey4(k4.global_salt, k4.item2, k4.priv, &TestWipe, cc, sdr_keys) ==
           KeyStatus::kPrimaryPassword);
    assert(!sdr_keys.any());
  }

  // 3. Real 3DES-CBC fixture (`security.sdr.mechanism = 0`, 24-byte 3DES SDR key, OID `1.2.840.113549.3.7`).
  {
    const Key4Read k4 = ReadKey4Db(FixturePath("firefox_passwords_3des_test/Profiles/test.3des/key4.db"));
    FirefoxSdrKeys sdr_keys(&TestWipe);
    assert(UnlockFirefoxKey4(k4.global_salt, k4.item2, k4.priv, &TestWipe, cc, sdr_keys) == KeyStatus::kOk);
    assert(sdr_keys.des3_key.view().size() == kDes3KeyBytes && sdr_keys.aes_key.view().empty());

    const auto lj_json =
        ParseTestJson(ReadText(FixturePath("firefox_passwords_3des_test/Profiles/test.3des/logins.json")));
    assert(lj_json.has_value());
    const FirefoxLoginsParsed parsed = ParseFirefoxLoginsJson(*lj_json);
    assert(parsed.ok && parsed.entries.size() == 2);
    std::map<std::string, std::string> decrypted;
    for (const FirefoxLoginEntry& e : parsed.entries) {
      Secret u(&TestWipe), p(&TestWipe);
      assert(DecryptFirefoxSdr(e.enc_username, sdr_keys, cc, u) == FirefoxBlobStatus::kOk);
      assert(DecryptFirefoxSdr(e.enc_password, sdr_keys, cc, p) == FirefoxBlobStatus::kOk);
      decrypted[std::string(u.view())] = std::string(p.view());
    }
    assert(decrypted["lin3des@example.com"] == "legacy-3des-pass-1");
    assert(decrypted["\xe9\x99\x88" "3des@example.com"] == "legacy-3des-pass-2");
  }

  // 4. Real mixed upgraded-profile fixture: TWO `nssPrivate` rows sharing CKA_ID `f8 00...01` (24B 3DES + 32B AES-256)
  //    and 4 logins (2 3DES-CBC + 2 AES-256-CBC) all decrypted cleanly.
  {
    const Key4Read k4 = ReadKey4Db(FixturePath("firefox_passwords_mixed_test/Profiles/test.mixed/key4.db"));
    const std::string_view want_id(reinterpret_cast<const char*>(kFirefoxSdrKeyId.data()), kFirefoxSdrKeyId.size());
    int same_id_rows = 0;
    for (const Key4PrivateRow& r : k4.priv) {
      if (r.a102 == want_id) ++same_id_rows;
    }
    assert(same_id_rows == 2);
    FirefoxSdrKeys sdr_keys(&TestWipe);
    assert(UnlockFirefoxKey4(k4.global_salt, k4.item2, k4.priv, &TestWipe, cc, sdr_keys) == KeyStatus::kOk);
    assert(sdr_keys.des3_key.view().size() == kDes3KeyBytes && sdr_keys.aes_key.view().size() == kAes256KeyBytes);

    const auto lj_json =
        ParseTestJson(ReadText(FixturePath("firefox_passwords_mixed_test/Profiles/test.mixed/logins.json")));
    assert(lj_json.has_value());
    const FirefoxLoginsParsed parsed = ParseFirefoxLoginsJson(*lj_json);
    assert(parsed.ok && parsed.entries.size() == 4);
    std::map<std::pair<std::string, std::string>, std::string> decrypted;
    for (const FirefoxLoginEntry& e : parsed.entries) {
      Secret u(&TestWipe), p(&TestWipe);
      assert(DecryptFirefoxSdr(e.enc_username, sdr_keys, cc, u) == FirefoxBlobStatus::kOk);
      assert(DecryptFirefoxSdr(e.enc_password, sdr_keys, cc, p) == FirefoxBlobStatus::kOk);
      decrypted[{e.hostname, std::string(u.view())}] = std::string(p.view());
    }
    assert(decrypted.size() == 4);
    assert((decrypted[{"https://legacy.example.com", "lin3des@example.com"}] == "mixed-3des-pass-1"));
    assert((decrypted[{"https://legacy.example.com", "\xe9\x99\x88" "3des@example.com"}] == "mixed-3des-pass-2"));
    assert((decrypted[{"https://modern.example.com", "linaes@example.com"}] == "mixed-aes-pass-3"));
    assert((decrypted[{"https://modern.example.com", "\xe9\x99\x88" "aes@example.com"}] == "mixed-aes-pass-4"));
  }
#endif
}

}  // namespace

int main() {
  TestDerAndBase64();
  TestPkcs7Unpadding();
  TestOidDispatchAndReasonCodes();
  TestLoginsJsonParsing();
  TestRealFixtures();
  std::cout << "arc_import_firefox_passwords_policy_test: ok\n";
  return 0;
}
