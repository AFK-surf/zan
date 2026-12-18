// Offline tests of Arc password import policy: which rows come over, macOS v10 (PBKDF2 + AES-128-CBC) and Windows
// v10 / v11 (AES-256-GCM) opening, v20 App-Bound skipping, what the store already holds, the import's words, and
// wiping. Every key, secret and login is synthetic. Plain C++20 by default (as verify-native-ui.sh builds every
// ui/scripts/*_test.cc): a stand-in cipher that keeps BoringSSL's contracts. With real ciphers and SQLite (OpenSSL 3
// for BoringSSL, RFC 6070 / NIST GCM / `openssl enc` vectors, a synthetic Login Data):
//   clang++ -std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage -fsanitize=address,undefined -Iengine/overlay \
//     -DZAN_TEST_WITH_OPENSSL_SQLITE -I"$(brew --prefix openssl@3)/include" ui/scripts/arc_import_passwords_policy_test.cc \
//     -L"$(brew --prefix openssl@3)/lib" -lcrypto -lsqlite3 -o /tmp/arc_import_passwords_policy_test
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"

#if defined(ZAN_TEST_WITH_OPENSSL_SQLITE)
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <sqlite3.h>
#include <unistd.h>

#include <filesystem>
#endif

using namespace zan::arc;

namespace {

// --- wipes ----------------------------------------------------------------------------
struct WipeLog {
  size_t calls = 0, bytes = 0;
  const void* last = nullptr;
} g_wipes;

// A wipe (OPENSSL_cleanse's part), checked: every byte it was handed reads zero after.
void CheckedWipe(void* p, size_t n) {
  // SAFETY: the Secret hands its own buffer and that buffer's length.
#pragma clang unsafe_buffer_usage begin
  const std::span<unsigned char> bytes(static_cast<unsigned char*>(p), n);
#pragma clang unsafe_buffer_usage end
  for (unsigned char& b : bytes) *static_cast<volatile unsigned char*>(&b) = 0;
  for (unsigned char b : bytes) assert(b == 0);
  ++g_wipes.calls;
  g_wipes.bytes += n;
  g_wipes.last = p;
}

void TestSecretWipes() {
  const size_t before = g_wipes.calls;
  {
    Secret s(&CheckedWipe);
    std::ranges::fill(s.Resize(40), 'k');  // (past the small-string buffer)
    const void* heap = s.view().data();
    s.Resize(8);  // the 32 bytes let go are wiped
    assert(g_wipes.calls == before + 1 && s.view() == "kkkkkkkk");
    s.Resize(4096);  // the old buffer is wiped before it is freed
    assert(g_wipes.calls == before + 2 && g_wipes.last == heap);
    assert(s.view().substr(0, 8) == "kkkkkkkk" && s.view().find_first_not_of('\0', 8) == std::string_view::npos);
  }
  assert(g_wipes.calls == before + 3);  // and the rest on the way out
  const size_t at = g_wipes.calls;
  try {
    Secret s(&CheckedWipe);
    std::ranges::fill(s.Resize(32), 'x');
    throw std::runtime_error("early");
  } catch (const std::runtime_error&) {
  }
  assert(g_wipes.calls == at + 1);  // an early way out wipes too
  Secret empty(&CheckedWipe);
  empty.Clear();
  assert(g_wipes.calls == at + 1);  // (nothing to wipe)
}

// --- A stand-in cipher: BoringSSL's contracts, trivially invertible ---------------------------------------------
// PBKDF2 records what it is handed; "CBC" XORs with key and IV (so sealing is the same call, and a wrong key spoils the
// padding); "GCM" XORs with a key and nonce stream and appends a 16-byte checksum of key, nonce and text as its tag.
struct FakeCipher {
  std::string salt, iv, nonce;
  uint32_t iterations = 0;
  size_t key_bytes = 0;
  int calls = 0;

  bool Pbkdf2Sha1(std::string_view secret, std::string_view s, uint32_t it, std::span<char> out) {
    salt = s;
    iterations = it;
    key_bytes = out.size();
    ++calls;
    for (size_t i = 0; i < out.size(); ++i) out[i] = static_cast<char>(secret.at(i % secret.size()) ^ static_cast<char>(7 * i + 1));
    return true;
  }
  static std::string Cbc(std::string_view key, std::string_view iv, std::string_view in) {
    std::string out(in);
    for (size_t i = 0; i < out.size(); ++i) out.at(i) = static_cast<char>(out.at(i) ^ key.at(i % 16) ^ iv.at(i % 16));
    return out;
  }
  bool AesCbcDecrypt(std::string_view key, std::string_view v, std::string_view in, std::span<char> out) {
    if (key.size() != 16 || v.size() != 16 || out.size() != in.size()) return false;
    iv = v;
    ++calls;
    std::ranges::copy(Cbc(key, v, in), out.begin());
    return true;
  }
  static std::string Tag(std::string_view key, std::string_view nonce, std::string_view text) {
    std::string tag;
    for (uint64_t seed : {14695981039346656037ULL, 1099511628211ULL}) {
      uint64_t h = seed;
      for (std::string_view part : {key, nonce, text}) {
        for (char c : part) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
      }
      for (int i = 0; i < 8; ++i) tag.push_back(static_cast<char>(h >> (8 * i)));
    }
    return tag;
  }
  static std::string Stream(std::string_view key, std::string_view nonce, std::string_view in) {
    std::string out(in);
    for (size_t i = 0; i < out.size(); ++i) {
      out.at(i) = static_cast<char>(out.at(i) ^ key.at(i % key.size()) ^ nonce.at(i % nonce.size()) ^ static_cast<char>(i));
    }
    return out;
  }
  static std::string GcmSeal(std::string_view key, std::string_view nonce, std::string_view plain) {
    const std::string text = Stream(key, nonce, plain);
    return text + Tag(key, nonce, text);
  }
  bool AesGcmOpen(std::string_view key, std::string_view n, std::string_view sealed, std::span<char> out) {
    if (key.size() != 32 || n.size() != 12 || sealed.size() != out.size() + kTagBytes) return false;
    nonce = n;
    ++calls;
    const std::string_view text = sealed.substr(0, out.size());
    if (Tag(key, n, text) != sealed.substr(out.size())) return false;
    std::ranges::copy(Stream(key, n, text), out.begin());
    return true;
  }
};

std::string Pkcs7(std::string_view text) {
  const size_t pad = kBlockBytes - text.size() % kBlockBytes;
  return std::string(text) + std::string(pad, static_cast<char>(pad));
}

// --- macOS contract: PBKDF2(saltysalt, 1003) to 16 bytes, CBC with 16 spaces, PKCS#7 -------------------------
void TestMac() {
  FakeCipher c;
  Secret key(&CheckedWipe), none(&CheckedWipe), out(&CheckedWipe);
  assert(MacKey("c3ludGhldGljLWFyYy1rZXktbGlu", c, key));
  assert(c.salt == "saltysalt" && c.iterations == 1003 && c.key_bytes == 16 && key.view().size() == 16);
  assert(!MacKey("", c, none) && none.view().empty() && c.calls == 1);  // (an empty secret derives nothing)
  const std::string iv(16, ' ');
  auto seal = [&](std::string_view padded) { return "v10" + FakeCipher::Cbc(key.view(), iv, padded); };
  auto open = [&](const std::string& blob, std::string_view k) { return Open(Os::kMac, blob, k, c, out); };
  assert(open(seal(Pkcs7("correct horse battery staple")), key.view()) == Opened::kOk);
  assert(out.view() == "correct horse battery staple" && c.iv == iv);
  assert(open(seal(Pkcs7("4821")), key.view()) == Opened::kOk && out.view() == "4821");
  assert(open(seal(Pkcs7("exactly-16-bytes")), key.view()) == Opened::kOk && out.view() == "exactly-16-bytes");
  // Damaged padding (0x11, mixed, 0x00, 17 bytes of 0x11), a cut message, no password: nothing comes back, wiped.
  const std::string staple = seal(Pkcs7("correct horse battery staple"));
  for (const std::string& bad :
       {seal(std::string("abcdefghijklmno\x11", 16)), seal(std::string("abcdefghijklm\x03\x02\x03", 16)),
        seal(std::string("abcdefghijklmno\0", 16)), seal("abcdefghijklmno" + std::string(17, '\x11')),
        staple.substr(0, 3 + 16), seal(Pkcs7(""))}) {
    const size_t wiped = g_wipes.calls;
    assert(open(bad, key.view()) == Opened::kFailed && out.view().empty() && g_wipes.calls > wiped);
  }
  std::string wrong(key.view());
  for (char& ch : wrong) ch = static_cast<char>(ch ^ 0x40);  // (the last byte then reads past 16: bad padding)
  assert(open(staple, wrong) == Opened::kFailed && out.view().empty());
  assert(open(staple.substr(0, 34), key.view()) == Opened::kFailed);  // not whole blocks
  assert(open("v10", key.view()) == Opened::kFailed && open("", key.view()) == Opened::kFailed);
  assert(open(staple.substr(3), key.view()) == Opened::kFailed);               // no version
  assert(open("v11" + staple.substr(3), key.view()) == Opened::kFailed);       // Linux's, not the Mac's
  assert(open("v20" + staple.substr(3), key.view()) == Opened::kFailed);       // App-Bound is Windows' alone
  assert(open(staple, std::string(key.view()) + std::string(key.view())) == Opened::kFailed);  // a Windows-sized key
  assert(Open(Os::kOther, staple, key.view(), c, out) == Opened::kFailed);
}

// --- Windows contract: v10 / v11 = "v1x" + 12-byte nonce + text + 16-byte tag; v20 App-Bound -------------------
void TestWindows() {
  FakeCipher c;
  const std::string key(32, 'K'), nonce = "0123456789ab";
  Secret out(&CheckedWipe);
  const std::string sealed = FakeCipher::GcmSeal(key, nonce, "lin-example-passphrase");
  assert(Open(Os::kWin, "v10" + nonce + sealed, key, c, out) == Opened::kOk && out.view() == "lin-example-passphrase");
  assert(c.nonce == nonce);
  assert(Open(Os::kWin, "v11" + nonce + sealed, key, c, out) == Opened::kOk && out.view() == "lin-example-passphrase");
  std::string tag_flipped = "v10" + nonce + sealed, text_flipped = tag_flipped;
  tag_flipped.back() = static_cast<char>(tag_flipped.back() ^ 1);
  text_flipped.at(3 + kNonceBytes) = static_cast<char>(text_flipped.at(3 + kNonceBytes) ^ 0x80);
  for (const std::string& bad : {tag_flipped, text_flipped}) {
    assert(Open(Os::kWin, bad, key, c, out) == Opened::kFailed && out.view().empty());
  }
  assert(Open(Os::kWin, "v10" + nonce + sealed, std::string(32, 'k'), c, out) == Opened::kFailed);  // a wrong key
  assert(Open(Os::kWin, "v10" + nonce + sealed, key.substr(0, 16), c, out) == Opened::kFailed);    // the Mac's size
  assert(Open(Os::kWin, "v10" + nonce + FakeCipher::GcmSeal(key, nonce, ""), key, c, out) == Opened::kFailed);  // no text
  assert(Open(Os::kWin, "v10" + nonce.substr(0, 8), key, c, out) == Opened::kFailed);
  assert(Open(Os::kMac, "v10" + nonce + sealed, key, c, out) == Opened::kFailed);  // the Mac's v10 is another cipher
  const int calls = c.calls;
  const std::string v20 = "v20" + nonce + sealed;
  assert(Open(Os::kWin, v20, "", c, out) == Opened::kAppBound && out.view().empty() && c.calls == calls);  // never opened
  Tally t;
  for (const std::string& blob : {v20, v20, v20, "v10" + nonce + sealed, tag_flipped}) t.Record(Open(Os::kWin, blob, key, c, out));
  assert(t.imported == 1 && t.app_bound == 3 && t.failed == 1 && t.Skipped() == 4);
  // Local State's `os_crypt.encrypted_key`, decoded: the DPAPI blob after its tag.
  assert(DpapiBlob(std::string("DPAPI\x01\x02", 7)) == std::string_view("\x01\x02", 2));
  assert(!DpapiBlob("DPAPI") && !DpapiBlob("APPB\x01") && !DpapiBlob(""));
}

void TestSummarize() {
  const Tally none, ok{3, 0, 0}, some_bound{3, 2, 1}, all_bound{0, 4, 0}, broken{0, 0, 2};
  auto is = [](const PasswordsResult& r, std::string_view status, std::string_view error, std::string_view hint) {
    return r.status == status && r.error == error && r.hint == hint;
  };
  assert(is(Summarize(true, KeyStatus::kDenied, none), "denied", "passwords_keychain_denied", ""));
  assert(is(Summarize(true, KeyStatus::kNotFound, none), "error", "passwords_key_not_found", ""));
  assert(is(Summarize(true, KeyStatus::kFailed, none), "error", "passwords_key_unavailable", ""));
  assert(is(Summarize(true, KeyStatus::kOk, none), "done", "", ""));  // Arc saved none
  assert(is(Summarize(true, KeyStatus::kOk, ok), "done", "", ""));
  assert(is(Summarize(true, KeyStatus::kOk, some_bound), "done", "", "passwords_v20_csv_hint"));
  assert(is(Summarize(true, KeyStatus::kOk, all_bound), "error", "passwords_v20_csv_hint", "passwords_v20_csv_hint"));
  assert(is(Summarize(true, KeyStatus::kOk, broken), "error", "passwords_decrypt_failed", ""));
  assert(is(Summarize(false, KeyStatus::kOk, ok), "error", "passwords_read_failed", ""));
  assert(is(Summarize(false, KeyStatus::kOk, none), "error", "passwords_read_failed", ""));
  // A refused or missing key keeps the App-Bound hint (those were counted before any key was asked for).
  assert(is(Summarize(true, KeyStatus::kFailed, all_bound), "error", "passwords_key_unavailable", "passwords_v20_csv_hint"));
  assert(is(Summarize(true, KeyStatus::kNotFound, some_bound), "error", "passwords_key_not_found", "passwords_v20_csv_hint"));
  assert(is(Summarize(true, KeyStatus::kDenied, all_bound), "denied", "passwords_keychain_denied", "passwords_v20_csv_hint"));
}

// --- OpenAll: v20 counted before the key, the key asked for only when needed ---------------------------------------
void TestOpenAll() {
  FakeCipher c;
  const std::string key(32, 'K'), nonce = "0123456789ab";
  auto login = [&](std::string blob) { Login l; l.blob = std::move(blob); return l; };
  const Login v20 = login("v20" + nonce + FakeCipher::GcmSeal(key, nonce, "bound"));
  const Login v10 = login("v10" + nonce + FakeCipher::GcmSeal(key, nonce, "lin-example-passphrase"));
  int asked = 0;
  std::vector<std::string> taken;
  auto take = [&](const Login&, std::string_view plain) { taken.emplace_back(plain); return true; };
  auto dpapi = [&](KeyStatus status) {
    return [&, status](Secret& k) {
      ++asked;
      if (status == KeyStatus::kOk) std::ranges::copy(key, k.Resize(key.size()).begin());
      return status;
    };
  };
  {  // Only App-Bound logins (and no Local State key at all): DPAPI is never touched, all counted, the CSV hint.
    Tally t;
    assert(OpenAll(Os::kWin, {v20, v20, v20}, &CheckedWipe, dpapi(KeyStatus::kNotFound), c, take, t) == KeyStatus::kOk);
    assert(asked == 0 && t.app_bound == 3 && t.Skipped() == 3 && taken.empty());
    const PasswordsResult r = Summarize(true, KeyStatus::kOk, t);
    assert(r.status == "error" && r.error == "passwords_v20_csv_hint" && r.hint == "passwords_v20_csv_hint");
  }
  {  // v10 + v20 and DPAPI fails: the App-Bound count and hint stay.
    Tally t;
    const KeyStatus status = OpenAll(Os::kWin, {v20, v10, v20}, &CheckedWipe, dpapi(KeyStatus::kFailed), c, take, t);
    assert(status == KeyStatus::kFailed && asked == 1 && t.app_bound == 2 && t.imported == 0 && taken.empty());
    const PasswordsResult r = Summarize(true, status, t);
    assert(r.status == "error" && r.error == "passwords_key_unavailable" && r.hint == "passwords_v20_csv_hint");
  }
  {  // v10 + v20 with the key: one opened, the rest counted; a refused plain text (not UTF-8) counts failed.
    Tally t;
    const size_t wiped = g_wipes.calls;
    assert(OpenAll(Os::kWin, {v20, v10}, &CheckedWipe, dpapi(KeyStatus::kOk), c, take, t) == KeyStatus::kOk);
    assert(asked == 2 && t.imported == 1 && t.app_bound == 1 && taken.at(0) == "lin-example-passphrase");
    assert(g_wipes.calls >= wiped + 2);  // the plain text, then the key
    Tally refused;
    OpenAll(Os::kWin, {v10}, &CheckedWipe, dpapi(KeyStatus::kOk), c, [](const Login&, std::string_view) { return false; },
            refused);
    assert(refused.failed == 1 && refused.imported == 0);
  }
  {  // The Mac has no App-Bound logins: a "v20" there is sealed like any other, so the Keychain is asked for.
    Tally t;
    asked = 0;
    assert(OpenAll(Os::kMac, {v20}, &CheckedWipe, dpapi(KeyStatus::kDenied), c, take, t) == KeyStatus::kDenied);
    assert(asked == 1 && t.app_bound == 0);
  }
  {  // Nothing at all: no key.
    Tally t;
    asked = 0;
    assert(OpenAll(Os::kMac, {}, &CheckedWipe, dpapi(KeyStatus::kDenied), c, take, t) == KeyStatus::kOk && asked == 0);
  }
}

// --- Addable: nothing the store holds is replaced -----------------------------------------------------------------
void TestAddable() {
  const FormKey mine{"https://login.example.com/", "https://login.example.com/signin", "email", "lin@example.com",
                     "password", false};
  FormKey other_page = mine, other_user = mine, never = mine, never_row = mine;
  other_page.url = "https://login.example.com/other";
  other_user.user = "kai@example.com";
  never.user = "";
  never.blocked = true;  // a never-save entry for the realm (other row)
  never_row.blocked = true;
  // A saved login with the same realm and username (another page, another password) is kept as it is.
  assert(Addable({mine}, {other_page}) == std::vector<bool>{false});
  // Another username on that realm does not block it; a never-save entry on another row does not either.
  assert(Addable({mine}, {other_user, never}) == std::vector<bool>{true});
  // A never-save entry on the very row would be replaced: left alone.
  assert(Addable({mine}, {never_row}) == std::vector<bool>{false});
  // An empty username is a login like any other.
  FormKey pin = mine;
  pin.user = "";
  assert(Addable({pin, mine}, {other_user}) == (std::vector<bool>{true, true}));
  assert(Addable({pin, mine}, {never}) == (std::vector<bool>{false, true}));  // `never` is pin's very row
  FormKey never_elsewhere = never;  // a never-save entry for the realm on another page: not a saved login
  never_elsewhere.url = "https://login.example.com/other";
  assert(Addable({pin}, {never_elsewhere}) == std::vector<bool>{true});
  assert(Addable({}, {mine}).empty() && Addable({mine}, {}) == std::vector<bool>{true});
}

void TestRetry() {
  auto retry = [](int code) { return QueryResult{false, 0, code}.Retry(); };
  assert(retry(5) && retry(6) && retry(5 | (1 << 8)) && retry(6 | (1 << 8)));  // BUSY, LOCKED (and extended)
  assert(retry(264) && retry(520) && retry(776) && retry(1288));  // READONLY_RECOVERY / CANTLOCK / ROLLBACK / CANTINIT
  assert(!retry(8) && !retry(11) && !retry(26) && !retry(0));     // READONLY, CORRUPT, NOTADB
  assert((!QueryResult{false, 1, 5}.Retry() && !QueryResult{true, 0, 5}.Retry()));  // rows already read; finished
}

void TestRows() {
  assert(LoginRowOk("https://a.example.com/", "v10x") && LoginRowOk("HTTP://a.example.com/", "v10x"));
  assert(!LoginRowOk("https://a.example.com/", "") && !LoginRowOk("android://h@com.example/", "v10x"));
  assert(!LoginRowOk("file:///etc/passwd", "v10x") && !LoginRowOk("", "v10x") && !LoginRowOk("chrome://settings", "x"));
  constexpr int64_t kNow = 13'400'000'000'000'000, kDay = 86'400'000'000;
  assert(LoginTime(kNow - kDay, kNow) == kNow - kDay && LoginTime(kNow + kDay, kNow) == kNow + kDay);
  assert(LoginTime(kNow + 2 * kDay, kNow) == 0 && LoginTime(0, kNow) == 0 && LoginTime(-1, kNow) == 0);
  // Duplicates keep the most recently used, else created; different usernames or pages stay apart.
  std::vector<Login> in;
  for (int64_t i = 0; i < 3; ++i) {
    in.push_back({"https://a.example/", "https://a.example/", "", "", "u", "", "v10", kNow - (3 - i) * kDay, 0});
  }
  in.push_back({"https://a.example/", "https://a.example/", "", "", "", "", "v10", 0, 0});
  in.push_back({"https://a.example/x", "https://a.example/", "", "", "u", "", "v10", 0, 0});
  const std::vector<Login> kept = KeepNewest(in, kNow);
  assert(kept.size() == 3 && kept.at(0).created == kNow - kDay && kept.at(1).user.empty() && kept.at(2).url.ends_with("/x"));
  // A damaged time (far future, negative) counts as none: it does not win over a real one.
  std::vector<Login> damaged;
  damaged.push_back({"https://a.example/", "https://a.example/", "", "", "u", "", "v10", kNow - kDay, kNow - kDay});
  damaged.push_back({"https://a.example/", "https://a.example/", "", "", "u", "", "v10", kNow * 2, kNow * 2});
  damaged.push_back({"https://a.example/", "https://a.example/", "", "", "u", "", "v10", -5, -5});
  const std::vector<Login> sane = KeepNewest(damaged, kNow);
  assert(sane.size() == 1 && sane.at(0).used == kNow - kDay);
  std::vector<Login> many(kMaxPasswords + 10);
  for (size_t i = 0; i < many.size(); ++i) many.at(i).url = std::to_string(i);
  assert(KeepNewest(std::move(many), kNow).size() == kMaxPasswords);
}

#if defined(ZAN_TEST_WITH_OPENSSL_SQLITE)
// ===== Real ciphers and SQLite ======================================================================================
std::string Hex(std::string_view hex) {
  std::string out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  return out;
}

const unsigned char* U(std::string_view s) { return reinterpret_cast<const unsigned char*>(s.data()); }
unsigned char* U(std::span<char> s) { return reinterpret_cast<unsigned char*>(s.data()); }
int I(size_t n) { return static_cast<int>(n); }

// OpenSSL 3 in BoringSSL's place (zan_arc_import_passwords.cc's Bssl).
struct OpenSsl {
  bool Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out) {
    return PKCS5_PBKDF2_HMAC_SHA1(secret.data(), I(secret.size()), U(salt), I(salt.size()), static_cast<int>(iterations),
                                  I(out.size()), U(out)) == 1;
  }
  bool AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    if (key.size() != 16 || iv.size() != 16 || out.size() != in.size()) return false;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0, last = 0;
    const bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_128_cbc(), nullptr, U(key), U(iv)) == 1 &&
                    EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
                    EVP_DecryptUpdate(ctx, U(out), &n, U(in), I(in.size())) == 1 &&
                    EVP_DecryptFinal_ex(ctx, U(out.subspan(static_cast<size_t>(n))), &last) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
  }
  bool AesGcmOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::span<char> out) {
    if (key.size() != 32 || sealed.size() != out.size() + kTagBytes) return false;
    std::string tag(sealed.substr(out.size()));
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0, last = 0;
    const bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, I(nonce.size()), nullptr) == 1 &&
                    EVP_DecryptInit_ex(ctx, nullptr, nullptr, U(key), U(nonce)) == 1 &&
                    EVP_DecryptUpdate(ctx, U(out), &n, U(sealed.substr(0, out.size())), I(out.size())) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, I(tag.size()), tag.data()) == 1 &&
                    EVP_DecryptFinal_ex(ctx, U(out.subspan(static_cast<size_t>(n))), &last) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
  }
  // (the test's own sealing, for Windows logins)
  static std::string GcmSeal(std::string_view key, std::string_view nonce, std::string_view plain) {
    std::string out(plain.size() + kTagBytes, '\0');
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0, last = 0;
    const bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, U(key), U(nonce)) == 1 &&
                    EVP_EncryptUpdate(ctx, U(std::span<char>(out)), &n, U(plain), I(plain.size())) == 1 &&
                    EVP_EncryptFinal_ex(ctx, U(std::span<char>(out).subspan(static_cast<size_t>(n))), &last) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, I(kTagBytes), U(std::span<char>(out).subspan(plain.size()))) == 1;
    EVP_CIPHER_CTX_free(ctx);
    assert(ok);
    return out;
  }
};

// --- macOS: PBKDF2-HMAC-SHA1 + AES-128-CBC ---------------------------------------------------------------------
// From `openssl kdf -keylen 16 -kdfopt digest:SHA1 -kdfopt pass:<secret> -kdfopt salt:saltysalt -kdfopt iter:1003
// PBKDF2` and `openssl enc -aes-128-cbc -K <key> -iv 2020...20` (the second set with -nopad).
constexpr std::string_view kMacSecret = "c3ludGhldGljLWFyYy1rZXktbGlu";
constexpr std::string_view kMacKeyHex = "fc98f7259d4f18298f46730e6b10828a";
constexpr std::string_view kStapleHex = "11308b5bcc52ff8f624b518fd15e9c7cb89fb8a566aa14816e652d0a51b03e5f";
constexpr std::string_view kPinHex = "4ac7c0d3878d2cfb7be35abd085eb478";
constexpr std::string_view kBlockHex = "e44be525a74e78d8446a2bfbc4742a7ae8fed9520645d8dd9afd04e9b19dd01d";
constexpr std::string_view kBadPad11Hex = "ec883b2edbcb2be85f965d213d0f494e";      // a block ending 0x11
constexpr std::string_view kBadPadMixedHex = "6c0c882fef1c32ccb8e3c48ac88b784b";  // ending 03 02 03
constexpr std::string_view kBadPad00Hex = "092c85eb56038572394e19d19210ddc9";     // a block ending 0x00
constexpr std::string_view kBadPad17Hex =
    "ec883b2edbcb2be85f965d213d0f494ed31aa6866a6a1d27366b8d04d7420080";  // 17 bytes of 0x11
constexpr std::string_view kEmptyHex = "a61ef6c15c0d5985b7fdda08cd4483ec";        // "" (one block of padding)

std::string V10(std::string_view hex) { return "v10" + Hex(hex); }

void TestMacKat() {
  OpenSsl c;
  Secret rfc(&CheckedWipe);  // RFC 6070, c = 2: the adapter gives the published answer
  assert(c.Pbkdf2Sha1("password", "salt", 2, rfc.Resize(20)) && rfc.view() == Hex("ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957"));
  Secret key(&CheckedWipe), none(&CheckedWipe), out(&CheckedWipe);
  assert(MacKey(kMacSecret, c, key) && key.view() == Hex(kMacKeyHex));
  assert(!MacKey("", c, none) && none.view().empty());
  auto open = [&](const std::string& blob, std::string_view k) { return Open(Os::kMac, blob, k, c, out); };
  assert(open(V10(kStapleHex), key.view()) == Opened::kOk && out.view() == "correct horse battery staple");
  assert(open(V10(kPinHex), key.view()) == Opened::kOk && out.view() == "4821");
  assert(open(V10(kBlockHex), key.view()) == Opened::kOk && out.view() == "exactly-16-bytes");  // a whole pad block
  // Damaged padding, a wrong key, a cut ciphertext: nothing comes back, and what was decrypted is wiped.
  for (const std::string& bad :
       {V10(kBadPad11Hex), V10(kBadPadMixedHex), V10(kBadPad00Hex), V10(kBadPad17Hex), V10(kStapleHex.substr(0, 32)),
        V10(kEmptyHex)}) {  // (the last: no password)
    const size_t wiped = g_wipes.calls;
    assert(open(bad, key.view()) == Opened::kFailed && out.view().empty() && g_wipes.calls > wiped);
  }
  assert(open(V10(kStapleHex), Hex("00112233445566778899aabbccddeeff")) == Opened::kFailed && out.view().empty());
  assert(open(V10(kStapleHex).substr(0, 34), key.view()) == Opened::kFailed);  // not whole blocks
  assert(open("v10", key.view()) == Opened::kFailed && open("", key.view()) == Opened::kFailed);
  assert(open(Hex(kStapleHex), key.view()) == Opened::kFailed);         // no version
  assert(open("v11" + Hex(kStapleHex), key.view()) == Opened::kFailed);  // Linux's, not the Mac's
  assert(open("v20" + Hex(kStapleHex), key.view()) == Opened::kFailed);  // App-Bound is Windows' alone
  assert(open(V10(kStapleHex), Hex(kMacKeyHex) + Hex(kMacKeyHex)) == Opened::kFailed);  // a Windows-sized key
  assert(Open(Os::kOther, V10(kStapleHex), key.view(), c, out) == Opened::kFailed);
}

// --- Windows: AES-256-GCM, v20 App-Bound -----------------------------------------------------------------------
// NIST SP 800-38D / GCM spec test case 15 (AES-256, 96-bit IV, no AAD).
constexpr std::string_view kNistKey = "feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308";
constexpr std::string_view kNistIv = "cafebabefacedbaddecaf888";
constexpr std::string_view kNistPt =
    "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a721c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba"
    "637b391aafd255";
constexpr std::string_view kNistCt =
    "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abc"
    "c9f662898015ad";
constexpr std::string_view kNistTag = "b094dac5d93471bdec1a502270e3cc6c";

void TestWindowsKat() {
  OpenSsl c;
  const std::string key = Hex(kNistKey), nonce = Hex(kNistIv), sealed = Hex(kNistCt) + Hex(kNistTag);
  Secret out(&CheckedWipe);
  assert(Open(Os::kWin, "v10" + nonce + sealed, key, c, out) == Opened::kOk && out.view() == Hex(kNistPt));
  assert(Open(Os::kWin, "v11" + nonce + sealed, key, c, out) == Opened::kOk && out.view() == Hex(kNistPt));
  std::string tag_flipped = "v10" + nonce + sealed, text_flipped = tag_flipped;
  tag_flipped.back() = static_cast<char>(tag_flipped.back() ^ 1);
  text_flipped.at(3 + kNonceBytes) = static_cast<char>(text_flipped.at(3 + kNonceBytes) ^ 0x80);
  for (const std::string& bad : {tag_flipped, text_flipped}) {
    const size_t wiped = g_wipes.calls;
    assert(Open(Os::kWin, bad, key, c, out) == Opened::kFailed && out.view().empty() && g_wipes.calls > wiped);
  }
  const std::string other = Hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
  assert(Open(Os::kWin, "v10" + nonce + sealed, other, c, out) == Opened::kFailed);           // a wrong key
  assert(Open(Os::kWin, "v10" + nonce + sealed, key.substr(0, 16), c, out) == Opened::kFailed);  // the Mac's size
  assert(Open(Os::kWin, "v10" + nonce + Hex(kNistTag), key, c, out) == Opened::kFailed);      // a tag, no text
  assert(Open(Os::kWin, "v10" + nonce.substr(0, 8), key, c, out) == Opened::kFailed);
  // A synthetic login sealed as Chromium seals one: "v10", a 12-byte nonce, the text, the 16-byte tag.
  const std::string nonce2 = Hex("0f0e0d0c0b0a090807060504");
  const std::string login = "v10" + nonce2 + OpenSsl::GcmSeal(key, nonce2, "lin-example-passphrase");
  assert(Open(Os::kWin, login, key, c, out) == Opened::kOk && out.view() == "lin-example-passphrase");
  assert(Open(Os::kMac, login, key, c, out) == Opened::kFailed);  // the Mac's v10 is another cipher
  // v20 (App-Bound): counted, never opened, whatever the key.
  const std::string v20 = "v20" + nonce2 + OpenSsl::GcmSeal(key, nonce2, "bound");
  assert(Open(Os::kWin, v20, "", c, out) == Opened::kAppBound && out.view().empty());
  Tally t;
  for (const std::string& blob : {v20, v20, v20, login, tag_flipped}) t.Record(Open(Os::kWin, blob, key, c, out));
  assert(t.imported == 1 && t.app_bound == 3 && t.failed == 1 && t.Skipped() == 4);
  // Local State's `os_crypt.encrypted_key`, decoded: the DPAPI blob after its tag.
  assert(DpapiBlob(std::string("DPAPI\x01\x02", 7)) == std::string_view("\x01\x02", 2));
  assert(!DpapiBlob("DPAPI") && !DpapiBlob("APPB\x01") && !DpapiBlob(""));
}

// --- Login Data (synthetic SQLite) -----------------------------------------------------------------------------
// The columns of Chromium's `logins` the import reads or filters on (Arc's has more).
constexpr char kSchema[] =
    "CREATE TABLE logins (origin_url VARCHAR NOT NULL, action_url VARCHAR, username_element VARCHAR, "
    "username_value VARCHAR, password_element VARCHAR, password_value BLOB, submit_element VARCHAR, "
    "signon_realm VARCHAR NOT NULL, date_created INTEGER NOT NULL, blacklisted_by_user INTEGER NOT NULL, "
    "scheme INTEGER NOT NULL, times_used INTEGER, date_last_used INTEGER NOT NULL DEFAULT 0, UNIQUE (origin_url, "
    "username_element, username_value, password_element, signon_realm))";

struct Row {
  std::string url, user, blob;
  int blocked = 0, scheme = 0;
  int64_t created = 0, used = 0;
};

void Exec(sqlite3* db, const char* sql) {
  const int rc = sqlite3_exec(db, sql, nullptr, nullptr, nullptr);
  assert(rc == SQLITE_OK);
  (void)rc;
}

void Write(const std::string& path, const std::vector<Row>& rows) {
  sqlite3* db = nullptr;
  assert(sqlite3_open(path.c_str(), &db) == SQLITE_OK);
  Exec(db, kSchema);
  sqlite3_stmt* s = nullptr;
  assert(sqlite3_prepare_v2(db,
                            "INSERT INTO logins (origin_url, action_url, username_element, username_value, "
                            "password_element, password_value, signon_realm, date_created, blacklisted_by_user, scheme, "
                            "date_last_used) VALUES (?, ?, 'email', ?, 'password', ?, ?, ?, ?, ?, ?)",
                            -1, &s, nullptr) == SQLITE_OK);
  for (const Row& r : rows) {
    sqlite3_bind_text(s, 1, r.url.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 2, r.url.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 3, r.user.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_blob(s, 4, r.blob.data(), I(r.blob.size()), SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 5, r.url.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(s, 6, r.created);
    sqlite3_bind_int(s, 7, r.blocked);
    sqlite3_bind_int(s, 8, r.scheme);
    sqlite3_bind_int64(s, 9, r.used);
    assert(sqlite3_step(s) == SQLITE_DONE);
    sqlite3_reset(s);
  }
  sqlite3_finalize(s);
  sqlite3_close(db);
}

std::string Text(sqlite3_stmt* s, int i) {
  const unsigned char* t = sqlite3_column_text(s, i);
  return t ? std::string(reinterpret_cast<const char*>(t)) : std::string();
}

// GURL's part in the browser: the page without query or fragment, the realm its origin.
void Canonical(Login& l) {
  l.url = l.url.substr(0, l.url.find_first_of("?#"));
  l.realm = l.url.substr(0, l.url.find('/', l.url.find("://") + 3)) + "/";
}

// One Login Data as zan_arc_import_passwords.cc reads it (arc::kLoginSql, then LoginRowOk). The SQLite answer
// code when a step fails (sqlite3's extended codes, as Chromium opens with SQLITE_OPEN_EXRESCODE).
QueryResult Read(const std::string& path, std::vector<Login>& out) {
  sqlite3* db = nullptr;
  int rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_EXRESCODE, nullptr);
  sqlite3_stmt* s = nullptr;
  if (rc == SQLITE_OK) rc = sqlite3_prepare_v2(db, kLoginSql, -1, &s, nullptr);
  size_t rows = 0;
  while (rc == SQLITE_OK && (rc = sqlite3_step(s)) == SQLITE_ROW) {
    ++rows;
    Login l{.url = Text(s, 0), .realm = {}, .action = Text(s, 1), .user_element = Text(s, 2), .user = Text(s, 3),
            .password_element = Text(s, 4),
            .blob = std::string(static_cast<const char*>(sqlite3_column_blob(s, 5)),
                                static_cast<size_t>(sqlite3_column_bytes(s, 5))),
            .created = sqlite3_column_int64(s, 6), .used = sqlite3_column_int64(s, 7)};
    if (LoginRowOk(l.url, l.blob)) {
      Canonical(l);
      out.push_back(std::move(l));
    }
    rc = SQLITE_OK;
  }
  sqlite3_finalize(s);
  sqlite3_close(db);
  return {rc == SQLITE_DONE, rows, rc == SQLITE_DONE ? 0 : rc};
}

int64_t Count(const std::string& path) {
  sqlite3* db = nullptr;
  sqlite3_stmt* s = nullptr;
  assert(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);
  assert(sqlite3_prepare_v2(db, kLoginCountSql, -1, &s, nullptr) == SQLITE_OK && sqlite3_step(s) == SQLITE_ROW);
  const int64_t n = sqlite3_column_int64(s, 0);
  sqlite3_finalize(s);
  sqlite3_close(db);
  return n;
}

void TestLoginData() {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("zan-arc-passwords-test-" + std::to_string(::getpid()));
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir);
  const std::string first = (dir / "Default.db").string(), second = (dir / "Profile 1.db").string();
  constexpr int64_t kT = 13'380'000'000'000'000;  // 2025 in µs since 1601
  Write(first, {
                   {"https://login.example.com/signin?next=%2F#top", "lin@example.com", V10(kStapleHex), 0, 0, kT, kT},
                   {"https://pin.example.org/unlock", "", V10(kPinHex), 0, 0, kT, 0},  // no username: still a login
                   {"android://hash@com.example.app/", "lin@example.com", V10(kPinHex), 0, 0, kT, 0},
                   {"https://empty.example.net/", "lin@example.com", "", 0, 0, kT, 0},
                   {"https://never.example.com/", "", "", 1, 0, kT, 0},                  // never save here
                   {"https://basic.example.com/", "lin", V10(kPinHex), 0, 1, kT, 0},     // HTTP auth
                   {"https://broken.example.com/", "lin@example.com", V10(kBadPad11Hex), 0, 0, kT, 0},
                   {"javascript:alert(1)", "lin@example.com", V10(kPinHex), 0, 0, kT, 0},
               });
  Write(second, {{"https://login.example.com/signin?other=1", "lin@example.com", V10(kBlockHex), 0, 0, kT, kT + 5}});
  assert(Count(first) == 3 && Count(second) == 1);  // the preview's count, no key read

  std::vector<Login> rows;
  assert(Read(first, rows).complete && Read(second, rows).complete);
  assert(rows.size() == 4);
  const std::vector<Login> logins = KeepNewest(std::move(rows), kT + 86'400'000'000);
  assert(logins.size() == 3);
  assert(logins.at(0).realm == "https://login.example.com/" && logins.at(0).url == "https://login.example.com/signin");
  assert(logins.at(0).used == kT + 5);  // the one used last, from the second profile
  assert(logins.at(1).url == "https://pin.example.org/unlock" && logins.at(1).user.empty());

  OpenSsl c;
  Secret key(&CheckedWipe), out(&CheckedWipe);
  assert(MacKey(kMacSecret, c, key));
  Tally t;
  std::vector<std::string> opened;
  for (const Login& l : logins) {
    const Opened o = Open(Os::kMac, l.blob, key.view(), c, out);
    t.Record(o);
    if (o == Opened::kOk) opened.emplace_back(out.view());
    out.Clear();
  }
  assert(t.imported == 2 && t.failed == 1 && t.app_bound == 0);
  assert(opened.at(0) == "exactly-16-bytes" && opened.at(1) == "4821");
  const PasswordsResult r = Summarize(true, KeyStatus::kOk, t);
  assert(r.status == "done" && r.error.empty() && r.hint.empty());

  // Arc running holds its Login Data in exclusive locking mode: a read-only open is told SQLITE_BUSY, which the
  // importer answers by reading a private copy.
  sqlite3* arc = nullptr;
  assert(sqlite3_open(first.c_str(), &arc) == SQLITE_OK);
  Exec(arc, "PRAGMA locking_mode = EXCLUSIVE; BEGIN EXCLUSIVE; UPDATE logins SET times_used = 1; COMMIT;");
  std::vector<Login> locked;
  const QueryResult busy = Read(first, locked);
  assert(!busy.complete && busy.rows == 0 && (busy.code & 0xff) == SQLITE_BUSY && busy.Retry() && locked.empty());
  const std::string copy = (dir / "copy.db").string();
  const bool read = ReadWithFallback([&](bool retry) { return Read(retry ? copy : first, locked); },
                                     [&] { return std::filesystem::copy_file(first, copy); });
  assert(read && locked.size() == 3);
  sqlite3_close(arc);
  std::filesystem::remove_all(dir);
}
#endif  // ZAN_TEST_WITH_OPENSSL_SQLITE

void TestMacV11Password() {
  FakeCipher c;
  Secret k10(&CheckedWipe), k11(&CheckedWipe);
  assert(MacKey("mock_password", c, k10));
  assert(MacKeyWithSalt("mock_password", kMacCustomSalt, c, k11));
  auto seal = [&](std::string_view tag, std::string_view key, std::string_view text) {
    std::string padded(text);
    const size_t pad = kBlockBytes - (padded.size() % kBlockBytes);
    padded.append(pad, static_cast<char>(pad));
    return std::string(tag) + FakeCipher::Cbc(key, std::string(kBlockBytes, ' '), padded);
  };
  Login l10;
  l10.url = "https://a.example/login";
  l10.realm = "https://a.example/";
  l10.user = "alice";
  l10.blob = seal("v10", k10.view(), "pw-v10");
  Login l11;
  l11.url = "https://b.example/login";
  l11.realm = "https://b.example/";
  l11.user = "bob";
  l11.blob = seal("v11", k11.view(), "pw-v11");

  // OpenAll with dual-key callback opens both macOS v10 (saltysalt) and v11 (pepper) passwords.
  std::vector<std::string> got;
  Tally t;
  const KeyStatus ks = OpenAll(
      Os::kMac, {l10, l11}, &CheckedWipe,
      [&](Secret& key, Secret& mac_v11) {
        std::ranges::copy(k10.view(), key.Resize(k10.view().size()).begin());
        std::ranges::copy(k11.view(), mac_v11.Resize(k11.view().size()).begin());
        return KeyStatus::kOk;
      },
      c,
      [&](const Login&, std::string_view plain) {
        got.emplace_back(plain);
        return true;
      },
      t);
  assert(ks == KeyStatus::kOk && t.imported == 2 && t.failed == 0 && t.app_bound == 0);
  assert(got == (std::vector<std::string>{"pw-v10", "pw-v11"}));

  // Without mac_v11 key, v11 fails cleanly while v10 still succeeds.
  Tally t_single;
  std::vector<std::string> got_single;
  const KeyStatus ks2 = OpenAll(
      Os::kMac, {l10, l11}, &CheckedWipe,
      [&](Secret& key) {
        std::ranges::copy(k10.view(), key.Resize(k10.view().size()).begin());
        return KeyStatus::kOk;
      },
      c,
      [&](const Login&, std::string_view plain) {
        got_single.emplace_back(plain);
        return true;
      },
      t_single);
  assert(ks2 == KeyStatus::kOk && t_single.imported == 1 && t_single.failed == 1);
  assert(got_single == (std::vector<std::string>{"pw-v10"}));
}

}  // namespace

int main() {
  TestSecretWipes();
  TestMac();
  TestWindows();
  TestSummarize();
  TestOpenAll();
  TestAddable();
  TestRows();
  TestRetry();
  TestMacV11Password();
#if defined(ZAN_TEST_WITH_OPENSSL_SQLITE)
  TestMacKat();
  TestWindowsKat();
  TestLoginData();
  std::printf("arc_import_passwords_policy_test: OK with OpenSSL + SQLite (%zu wipes, %zu bytes)\n", g_wipes.calls, g_wipes.bytes);
#else
  std::printf("arc_import_passwords_policy_test: OK (%zu wipes, %zu bytes)\n", g_wipes.calls, g_wipes.bytes);
#endif
  return 0;
}
