#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Arc's saved passwords (its profiles' "Login Data"): which rows come over, how each is opened, and what the import
// says of them. The ciphers, the key and the wipe are the caller's: BoringSSL, the Keychain or DPAPI and
// OPENSSL_cleanse in zan_arc_import_passwords.cc, OpenSSL in the offline test.
namespace zan::arc {

inline constexpr size_t kMaxPasswords = 5000;
inline constexpr size_t kMaxLoginRowsRead = 50'000;
inline constexpr std::string_view kMacService = "Arc Safe Storage";
inline constexpr std::string_view kMacAccount = "Arc";
inline constexpr std::string_view kMacSalt = "saltysalt";
inline constexpr std::string_view kMacCustomSalt = "pepper";  // macOS v11 (KeychainKeyProviderUserDataDirProtection)
inline constexpr uint32_t kMacIterations = 1003;
inline constexpr size_t kMacKeyBytes = 16;  // AES-128-CBC
inline constexpr size_t kWinKeyBytes = 32;  // AES-256-GCM
inline constexpr size_t kBlockBytes = 16;
inline constexpr size_t kNonceBytes = 12;
inline constexpr size_t kTagBytes = 16;
inline constexpr std::string_view kDpapiPrefix = "DPAPI";

// The logins Chromium fills: never-save entries and other schemes (HTTP auth, federated) are left out.
inline constexpr char kLoginSql[] =
    "SELECT origin_url, action_url, username_element, username_value, password_element, password_value, "
    "date_created, date_last_used FROM logins WHERE blacklisted_by_user = 0 AND scheme = 0";
// The preview's count, read without Arc's key: the rows an import would open.
inline constexpr char kLoginCountSql[] =
    "SELECT COUNT(*) FROM logins WHERE blacklisted_by_user = 0 AND scheme = 0 AND length(password_value) > 0 AND "
    "(origin_url LIKE 'http://%' OR origin_url LIKE 'https://%')";

using WipeFn = void (*)(void* ptr, size_t len);

// Bytes that must not outlive their use (Arc's key, a password's plain text): wiped when cleared, when shrunk, before
// a bigger buffer replaces theirs, and on every way out of scope (early returns, exceptions).
class Secret {
 public:
  explicit Secret(WipeFn wipe) : wipe_(wipe) {}
  Secret(const Secret&) = delete;
  Secret& operator=(const Secret&) = delete;
  ~Secret() { Clear(); }

  // `n` bytes (new ones zero), to be written through the span.
  std::span<char> Resize(size_t n) {
    if (n > bytes_.capacity()) {
      std::string bigger;
      bigger.reserve(n);
      bigger.append(bytes_);
      Clear();
      bytes_.swap(bigger);
    } else if (n < bytes_.size()) {
      const std::span<char> tail = std::span<char>(bytes_).subspan(n);
      wipe_(tail.data(), tail.size());
    }
    bytes_.resize(n);
    return std::span<char>(bytes_);
  }
  void Clear() {
    if (!bytes_.empty()) wipe_(bytes_.data(), bytes_.size());
    bytes_.clear();
  }
  std::string_view view() const { return bytes_; }

 private:
  WipeFn wipe_;
  std::string bytes_;
};

// One row of `logins`, `url` and `realm` the page and origin as Chromium keys a form (the caller makes them).
struct Login {
  std::string url, realm, action, user_element, user, password_element, blob;  // `blob`: still sealed
  int64_t created = 0, used = 0;                                               // µs since 1601-01-01
};

// A row worth opening: an http(s) page and something sealed. An empty username is a real login (a password-only
// site, a PIN, a token) and comes over.
inline bool LoginRowOk(std::string_view origin_url, std::string_view blob) {
  return !SafeUrl(std::string(origin_url)).empty() && !blob.empty();
}

// A login's time (µs since 1601), or 0 (unknown) unless after 1970 and not after tomorrow.
inline int64_t LoginTime(int64_t us, int64_t now_us) {
  constexpr int64_t kUnixEpoch = 11'644'473'600'000'000, kDay = 86'400'000'000;
  return us > kUnixEpoch && us <= now_us + kDay ? us : 0;
}

// One login per (signon realm, username, page) however many of Arc's profiles hold it: the most recently used, else
// created (a damaged time counts as none); first-seen order, at most kMaxPasswords.
inline std::vector<Login> KeepNewest(std::vector<Login> in, int64_t now_us) {
  std::map<std::tuple<std::string, std::string, std::string>, size_t> at;
  std::vector<Login> out;
  auto age = [now_us](const Login& l) { return std::pair(LoginTime(l.used, now_us), LoginTime(l.created, now_us)); };
  for (Login& l : in) {
    const auto [it, fresh] = at.try_emplace({l.realm, l.user, l.url}, out.size());
    if (fresh) {
      out.push_back(std::move(l));
    } else if (age(l) > age(out.at(it->second))) {
      out.at(it->second) = std::move(l);
    }
  }
  if (out.size() > kMaxPasswords) out.resize(kMaxPasswords);
  return out;
}

// Local State's `os_crypt.encrypted_key`, base64-decoded: the DPAPI blob after its "DPAPI" tag.
inline std::optional<std::string_view> DpapiBlob(std::string_view decoded) {
  if (!decoded.starts_with(kDpapiPrefix) || decoded.size() == kDpapiPrefix.size()) return std::nullopt;
  return decoded.substr(kDpapiPrefix.size());
}

// Takes off PKCS#7 padding (1..16 bytes of its own length); false if it is not there.
inline bool StripPkcs7(Secret& s) {
  const std::string_view v = s.view();
  const size_t size = v.size(), n = v.empty() ? 0 : static_cast<unsigned char>(v.back());
  if (n < 1 || n > kBlockBytes || n > size || size % kBlockBytes != 0 ||
      !std::ranges::all_of(v.substr(size - n), [n](char c) { return static_cast<unsigned char>(c) == n; })) {
    return false;
  }
  s.Resize(size - n);
  return true;
}

enum class Os { kMac, kWin, kOther };
enum class Opened { kOk, kAppBound, kFailed };
enum class KeyStatus {
  kOk,
  kDenied,
  kNotFound,
  kFailed,
  kPrimaryPassword,
  kUnsupportedVersion,
  kPermissionDenied,
  kLegacyFormat,
};

// `C`, each false on failure:
//   bool Pbkdf2Sha1(string_view secret, string_view salt, uint32_t iterations, span<char> out);
//   bool AesCbcDecrypt(string_view key, string_view iv, string_view in, span<char> out);  (no unpadding)
//   bool AesGcmOpen(string_view key, string_view nonce, string_view sealed, span<char> out);  (`sealed`: text + tag)

// macOS: the key from the Keychain item's secret, as Chromium derives its own.
template <class C>
bool MacKeyWithSalt(std::string_view secret, std::string_view salt, C& c, Secret& key) {
  if (!secret.empty() && c.Pbkdf2Sha1(secret, salt, kMacIterations, key.Resize(kMacKeyBytes))) return true;
  key.Clear();
  return false;
}

template <class C>
bool MacKey(std::string_view secret, C& c, Secret& key) {
  return MacKeyWithSalt(secret, kMacSalt, c, key);
}

// One sealed value into `out` (left empty unless kOk). macOS `v10` (saltysalt) / `v11` (pepper): AES-128-CBC, an IV of
// 16 spaces. Windows `v10` / `v11`: AES-256-GCM, a 12-byte nonce, the 16-byte tag last. Windows `v20` is App-Bound:
// only the source browser's own elevated service can open it.
template <class C>
Opened OpenWithAltKey(Os os,
                      std::string_view blob,
                      std::string_view key,
                      std::string_view mac_v11_key,
                      C& c,
                      Secret& out,
                      bool allow_empty = false) {
  out.Clear();
  const std::string_view version = blob.substr(0, 3), body = blob.substr(std::min<size_t>(3, blob.size()));
  if (os == Os::kWin && version == "v20") return Opened::kAppBound;
  bool ok = false;
  if (os == Os::kMac && (version == "v10" || version == "v11")) {
    const std::string_view active_key = version == "v11" ? mac_v11_key : key;
    const std::string iv(kBlockBytes, ' ');
    ok = active_key.size() == kMacKeyBytes && !body.empty() && body.size() % kBlockBytes == 0 &&
         c.AesCbcDecrypt(active_key, iv, body, out.Resize(body.size())) && StripPkcs7(out);
  } else if (os == Os::kWin && (version == "v10" || version == "v11") && key.size() == kWinKeyBytes &&
             body.size() > kNonceBytes + kTagBytes) {
    ok = c.AesGcmOpen(key, body.substr(0, kNonceBytes), body.substr(kNonceBytes),
                      out.Resize(body.size() - kNonceBytes - kTagBytes));
  }
  ok = ok && (allow_empty || !out.view().empty());
  if (!ok) out.Clear();
  return ok ? Opened::kOk : Opened::kFailed;
}

template <class C>
Opened Open(Os os, std::string_view blob, std::string_view key, C& c, Secret& out) {
  return OpenWithAltKey(os, blob, key, {}, c, out, false);
}

struct Tally {
  int imported = 0, app_bound = 0, failed = 0;
  void Record(Opened o) { ++(o == Opened::kOk ? imported : o == Opened::kAppBound ? app_bound : failed); }
  int Skipped() const { return app_bound + failed; }
};

// Opens every login into `take(const Login&, string_view plain) -> bool` (false: not taken, counted failed). Windows'
// App-Bound logins are counted first, and `key(Secret&) -> KeyStatus` (the Keychain, DPAPI) runs only when some other
// login is there to open: a refused or missing key still leaves them counted.
template <class KeyFn, class C, class Take>
KeyStatus OpenAll(Os os, const std::vector<Login>& logins, WipeFn wipe, KeyFn key_fn, C& c, Take take, Tally& t) {
  std::vector<const Login*> sealed;
  for (const Login& l : logins) {
    if (os == Os::kWin && l.blob.starts_with("v20")) {
      t.Record(Opened::kAppBound);
    } else {
      sealed.push_back(&l);
    }
  }
  if (sealed.empty()) return KeyStatus::kOk;
  Secret key(wipe), mac_v11(wipe), plain(wipe);
  const KeyStatus status = [&] {
    if constexpr (std::is_invocable_r_v<KeyStatus, KeyFn, Secret&, Secret&>) return key_fn(key, mac_v11);
    else return key_fn(key);
  }();
  if (status != KeyStatus::kOk) return status;
  for (const Login* l : sealed) {
    Opened o = OpenWithAltKey(os, l->blob, key.view(), mac_v11.view(), c, plain, false);
    if (o == Opened::kOk && !take(*l, plain.view())) o = Opened::kFailed;
    t.Record(o);
    plain.Clear();
  }
  return status;
}

// What the password store keys a login by (its login database's unique row), and whether it is a never-save entry.
struct FormKey {
  std::string realm, url, user_element, user, password_element;
  bool blocked = false;
  auto Row() const { return std::tie(realm, url, user_element, user, password_element); }
};

// Which of `in` may be added without touching what the store holds: none whose realm and username a saved login there
// already has (Chromium's own import conflict, password_importer.cc), none on a row the store keys the same, never-save
// entries included (adding one would REPLACE it).
inline std::vector<bool> Addable(const std::vector<FormKey>& in, const std::vector<FormKey>& existing) {
  std::set<std::pair<std::string, std::string>> saved;
  std::set<std::tuple<std::string, std::string, std::string, std::string, std::string>> rows;
  for (const FormKey& e : existing) {
    if (!e.blocked) saved.emplace(e.realm, e.user);
    rows.insert(e.Row());
  }
  std::vector<bool> out;
  for (const FormKey& k : in) out.push_back(!saved.contains({k.realm, k.user}) && !rows.contains(k.Row()));
  return out;
}

// The passwords step's progress word and error, and a hint for what it left behind. "denied": the person said no to
// the Keychain (the rest of the import goes on). App-Bound logins are skipped with `passwords_v20_csv_hint`: Arc's
// own CSV export carries them.
struct PasswordsResult {
  std::string status, error, hint;
};
inline PasswordsResult Summarize(bool complete, KeyStatus key, const Tally& t) {
  const std::string hint = t.app_bound > 0 ? "passwords_v20_csv_hint" : "";
  if (key == KeyStatus::kDenied) return {"denied", "passwords_keychain_denied", hint};
  if (key == KeyStatus::kPrimaryPassword) {
    return {"denied", "passwords_primary_password", "passwords_primary_password_csv_hint"};
  }
  if (key == KeyStatus::kPermissionDenied) return {"error", "passwords_permission_denied", hint};
  if (key == KeyStatus::kUnsupportedVersion) return {"error", "passwords_unsupported_version", hint};
  if (key == KeyStatus::kLegacyFormat) return {"denied", "", "passwords_legacy_format"};
  if (key == KeyStatus::kNotFound) return {"error", "passwords_key_not_found", hint};
  if (key == KeyStatus::kFailed) return {"error", "passwords_key_unavailable", hint};
  if (t.imported == 0 && t.app_bound > 0) return {"error", hint, hint};
  if (t.imported == 0 && t.failed > 0) return {"error", "passwords_decrypt_failed", hint};
  if (!complete) return {"error", "passwords_read_failed", hint};
  return {"done", "", hint};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_POLICY_H_
