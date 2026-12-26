#include "chrome/browser/ui/zan/zan_arc_import_passwords.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/cstring_view.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/password_manager/factories/profile_password_store_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/password_manager/core/browser/password_form.h"
#include "components/password_manager/core/browser/password_store/password_store_interface.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"
#include "components/password_manager/core/browser/password_store/actionable_error.h"
#include "components/password_manager/core/browser/password_string.h"
#include "sql/statement.h"
#include "third_party/boringssl/src/include/openssl/aead.h"
#include "third_party/boringssl/src/include/openssl/aes.h"
#include "third_party/boringssl/src/include/openssl/cipher.h"
#include "third_party/boringssl/src/include/openssl/digest.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/hmac.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/sha.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_MAC)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>

#include "base/apple/foundation_util.h"
#include "base/apple/scoped_cftyperef.h"
#include "base/containers/span.h"
#elif BUILDFLAG(IS_WIN)
#include <windows.h>

#include <wincrypt.h>

#include "base/base64.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#endif

namespace zan {

struct ZanArcImport::SecretsBundle {
  std::unique_ptr<ZanArcImport::Logins> logins;
  std::unique_ptr<ZanArcImport::CookiesRead> cookies;
};

namespace {

#if BUILDFLAG(IS_MAC)
constexpr arc::Os kOs = arc::Os::kMac;
#elif BUILDFLAG(IS_WIN)
constexpr arc::Os kOs = arc::Os::kWin;
#else
constexpr arc::Os kOs = arc::Os::kOther;
#endif

constexpr base::cstring_view kLoginQuery = arc::kLoginSql;
constexpr base::cstring_view kLoginCountQuery = arc::kLoginCountSql;

const uint8_t* BsslIn(std::string_view s) {
  return reinterpret_cast<const uint8_t*>(s.data());
}
uint8_t* BsslOut(std::span<char> s) {
  return reinterpret_cast<uint8_t*>(s.data());
}

// Source browser's key into `key` (and `mac_v11_key` on macOS). macOS asks the person once to let Zan read
// "<Browser> Safe Storage"; Windows opens Local State's DPAPI-sealed key as this Windows user.
arc::KeyStatus SourceKey([[maybe_unused]] const base::FilePath& user_data,
                         [[maybe_unused]] std::string_view service,
                         [[maybe_unused]] std::string_view account,
                         [[maybe_unused]] BsslCipher& c,
                         [[maybe_unused]] arc::Secret& key,
                         [[maybe_unused]] arc::Secret& mac_v11_key) {
#if BUILDFLAG(IS_MAC)
  const base::apple::ScopedCFTypeRef<CFStringRef> cf_service(
      CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(service.data()),
                              static_cast<CFIndex>(service.size()), kCFStringEncodingUTF8, false));
  const base::apple::ScopedCFTypeRef<CFStringRef> cf_account(
      CFStringCreateWithBytes(kCFAllocatorDefault, reinterpret_cast<const UInt8*>(account.data()),
                              static_cast<CFIndex>(account.size()), kCFStringEncodingUTF8, false));
  if (!cf_service || !cf_account) return arc::KeyStatus::kFailed;
  std::array<const void*, 5> keys = {kSecClass, kSecAttrService, kSecAttrAccount, kSecReturnData, kSecMatchLimit};
  std::array<const void*, 5> values = {kSecClassGenericPassword, cf_service.get(), cf_account.get(),
                                       kCFBooleanTrue, kSecMatchLimitOne};
  const base::apple::ScopedCFTypeRef<CFDictionaryRef> query(
      CFDictionaryCreate(kCFAllocatorDefault, keys.data(), values.data(), static_cast<CFIndex>(keys.size()),
                         &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
  base::apple::ScopedCFTypeRef<CFTypeRef> found;
  const OSStatus status = query ? SecItemCopyMatching(query.get(), found.InitializeInto()) : errSecAllocate;
  if (status == errSecUserCanceled || status == errSecAuthFailed) return arc::KeyStatus::kDenied;
  if (status == errSecItemNotFound) return arc::KeyStatus::kNotFound;
  const CFDataRef data = status == errSecSuccess ? base::apple::CFCast<CFDataRef>(found.get()) : nullptr;
  if (!data) return arc::KeyStatus::kFailed;
  const base::span<const uint8_t> bytes = base::apple::CFDataToSpan(data);
  arc::Secret secret(&OPENSSL_cleanse);
  std::ranges::copy(bytes, secret.Resize(bytes.size()).begin());
  const bool ok = arc::MacKey(secret.view(), c, key) &&
                  arc::MacKeyWithSalt(secret.view(), arc::kMacCustomSalt, c, mac_v11_key);
  return ok ? arc::KeyStatus::kOk : arc::KeyStatus::kFailed;
#elif BUILDFLAG(IS_WIN)
  const base::FilePath local_state = user_data.Append(FILE_PATH_LITERAL("Local State"));
  if (base::IsLink(user_data) || base::IsLink(local_state)) return arc::KeyStatus::kNotFound;
  const std::optional<arc::Json> state = ReadArcJson(local_state);
  std::string decoded;
  const std::optional<std::string_view> blob =
      state && base::Base64Decode(arc::StrOr(&*state, {"os_crypt", "encrypted_key"}), &decoded)
          ? arc::DpapiBlob(decoded)
          : std::nullopt;
  if (!blob) return arc::KeyStatus::kNotFound;
  DATA_BLOB in{static_cast<DWORD>(blob->size()), reinterpret_cast<BYTE*>(const_cast<char*>(blob->data()))};
  DATA_BLOB out{};
  if (!::CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out) || !out.pbData) {
    return arc::KeyStatus::kFailed;
  }
  // SAFETY: CryptUnprotectData returned `cbData` bytes at `pbData`.
  const base::span<const uint8_t> plain = UNSAFE_BUFFERS(base::span(out.pbData, out.cbData));
  if (plain.size() == arc::kWinKeyBytes) std::ranges::copy(plain, key.Resize(plain.size()).begin());
  OPENSSL_cleanse(out.pbData, out.cbData);
  ::LocalFree(out.pbData);
  return key.view().size() == arc::kWinKeyBytes ? arc::KeyStatus::kOk : arc::KeyStatus::kFailed;
#else
  return arc::KeyStatus::kFailed;
#endif
}

// `l.url` as Chromium keeps a form's page and `l.realm` its signon realm (the origin); false unless valid http(s).
bool Canonical(arc::Login& l) {
  GURL::Replacements page;
  page.ClearUsername();
  page.ClearPassword();
  page.ClearQuery();
  page.ClearRef();
  const GURL url = GURL(arc::SafeUrl(l.url)).ReplaceComponents(page);
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) return false;
  GURL::Replacements origin = page;
  origin.ClearPath();
  l.url = url.spec();
  l.realm = url.ReplaceComponents(origin).spec();
  const GURL action = arc::SafeUrl(l.action).empty() ? GURL() : GURL(l.action).ReplaceComponents(page);
  l.action = action.is_valid() ? action.spec() : std::string();
  return true;
}

// Selected profiles' saved logins, one per (realm, username, page); false if a Login Data there could not be read.
bool ReadLogins(const base::FilePath& user_data,
                const std::vector<std::string>& profiles,
                std::vector<arc::Login>& out) {
  bool complete = true;
  std::vector<arc::Login> rows;
  for (const std::string& dir : profiles) {
    const base::FilePath file = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Login Data"));
    const OpenDbStatus st = OpenArcDatabase(file, "Passwords", /*max_bytes=*/0, [&](sql::Database& db) -> arc::QueryResult {
      sql::Statement s(db.GetUniqueStatement(kLoginQuery));
      if (!s.is_valid()) return {false, 0, 0};
      size_t n = 0;
      while (s.Step()) {
        ++n;
        arc::Login l{.url = s.ColumnString(0),
                     .realm = {},
                     .action = s.ColumnString(1),
                     .user_element = s.ColumnString(2),
                     .user = s.ColumnString(3),
                     .password_element = s.ColumnString(4),
                     .blob = s.ColumnBlobAsString(5),
                     .created = s.ColumnInt64(6),
                     .used = s.ColumnInt64(7)};
        if (arc::LoginRowOk(l.url, l.blob) && CanonicalizeLogin(l)) rows.push_back(std::move(l));
        if (rows.size() >= arc::kMaxLoginRowsRead) return {true, n, 0};
      }
      return {s.Succeeded(), n, 0};
    });
    if (st != OpenDbStatus::kOk && st != OpenDbStatus::kMissing) complete = false;
  }
  out = arc::KeepNewest(std::move(rows), base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds());
  return complete;
}

base::Time TimeOf(int64_t us) {
  return base::Time::FromDeltaSinceWindowsEpoch(base::Microseconds(us));
}

password_manager::StoredCredential Credential(const arc::Login& l, std::u16string password, int64_t now) {
  password_manager::StoredCredential c;
  c.scheme = password_manager::PasswordForm::Scheme::kHtml;
  c.url = GURL(l.url);
  c.signon_realm = l.realm;
  if (!l.action.empty()) c.action = GURL(l.action);
  c.username_element = base::UTF8ToUTF16(l.user_element);
  c.username_value = base::UTF8ToUTF16(l.user);
  c.password_element = base::UTF8ToUTF16(l.password_element);
  c.password_value = password_manager::PasswordString(std::move(password));
  const int64_t created = arc::LoginTime(l.created, now), used = arc::LoginTime(l.used, now);
  c.date_created = c.date_password_modified = TimeOf(created ? created : now);
  if (used) c.date_last_used = TimeOf(used);
  c.type = password_manager::PasswordForm::Type::kImported;
  c.in_store = password_manager::PasswordForm::Store::kProfileStore;
  return c;
}

// Blocking: reads passwords and/or cookies with one shared SourceKey so macOS Keychain prompts at most once.
std::unique_ptr<ZanArcImport::SecretsBundle> ReadSecrets(const arc::BrowserSource* source,
                                                         base::FilePath root,
                                                         std::string profile_dir,
                                                         bool want_passwords,
                                                         bool want_cookies) {
  auto bundle = std::make_unique<ZanArcImport::SecretsBundle>();
  if (arc::IsFirefoxFamily(*source)) {
    if (want_passwords) bundle->logins = ReadFirefoxLogins(root, profile_dir);
    if (want_cookies) bundle->cookies = ReadFirefoxCookies(root, profile_dir);
    return bundle;
  }
  if (arc::IsSafariFamily(*source)) {
    if (want_cookies) bundle->cookies = ReadSafariCookies(root);
    return bundle;
  }
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  SharedSourceKey shared_key(user_data, source);
  if (want_passwords) bundle->logins = ReadArcLoginsWithKey(source, root, profile_dir, shared_key);
  if (want_cookies) bundle->cookies = ReadArcCookiesWithKey(source, root, profile_dir, shared_key);
  return bundle;
}

}  // namespace

bool CanonicalizeLogin(arc::Login& l) {
  return Canonical(l);
}

password_manager::StoredCredential BuildStoredCredential(const arc::Login& l, std::u16string password, int64_t now) {
  return Credential(l, std::move(password), now);
}

bool BsslCipher::Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out) {
  return PKCS5_PBKDF2_HMAC_SHA1(secret.data(), secret.size(), BsslIn(salt), salt.size(), iterations, out.size(),
                                BsslOut(out)) == 1;
}

bool BsslCipher::Pbkdf2HmacSha256(std::string_view secret,
                                  std::string_view salt,
                                  uint32_t iterations,
                                  std::span<char> out) {
  return PKCS5_PBKDF2_HMAC(secret.data(), secret.size(), BsslIn(salt), salt.size(), iterations, EVP_sha256(),
                           out.size(), BsslOut(out)) == 1;
}

bool BsslCipher::AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
  AES_KEY aes;
  std::array<uint8_t, arc::kBlockBytes> chain;
  if (iv.size() != chain.size() || out.size() != in.size() ||
      AES_set_decrypt_key(BsslIn(key), static_cast<unsigned>(key.size() * 8), &aes) != 0) {
    return false;
  }
  std::ranges::copy(iv, chain.begin());
  AES_cbc_encrypt(BsslIn(in), BsslOut(out), in.size(), &aes, chain.data(), AES_DECRYPT);
  OPENSSL_cleanse(&aes, sizeof(aes));
  return true;
}

bool BsslCipher::AesGcmOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::span<char> out) {
  bssl::ScopedEVP_AEAD_CTX ctx;  // (its cleanup wipes the key schedule)
  size_t len = 0;
  return EVP_AEAD_CTX_init(ctx.get(), EVP_aead_aes_256_gcm(), BsslIn(key), key.size(), EVP_AEAD_DEFAULT_TAG_LENGTH,
                           nullptr) == 1 &&
         EVP_AEAD_CTX_open(ctx.get(), BsslOut(out), &len, out.size(), BsslIn(nonce), nonce.size(), BsslIn(sealed),
                           sealed.size(), nullptr, 0) == 1 &&
         len == out.size();
}

bool BsslCipher::Des3CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
  if (key.size() != 24 || iv.size() != 8 || out.size() != in.size() || in.empty() || in.size() % 8 != 0) {
    return false;
  }
  bssl::ScopedEVP_CIPHER_CTX ctx;
  int n1 = 0, n2 = 0;
  return EVP_DecryptInit_ex(ctx.get(), EVP_des_ede3_cbc(), nullptr, BsslIn(key), BsslIn(iv)) == 1 &&
         EVP_CIPHER_CTX_set_padding(ctx.get(), 0) == 1 &&
         EVP_DecryptUpdate(ctx.get(), BsslOut(out), &n1, BsslIn(in), static_cast<int>(in.size())) == 1 &&
         EVP_DecryptFinal_ex(ctx.get(), BsslOut(out.subspan(static_cast<size_t>(n1))), &n2) == 1 &&
         static_cast<size_t>(n1 + n2) == out.size();
}

bool BsslCipher::Sha1(std::string_view in, std::span<char, 20> out) {
  SHA1(BsslIn(in), in.size(), BsslOut(out));
  return true;
}

bool BsslCipher::Sha256(std::string_view in, std::span<char, 32> out) {
  SHA256(BsslIn(in), in.size(), BsslOut(out));
  return true;
}

bool BsslCipher::Sha384(std::string_view in, std::span<char, 48> out) {
  SHA384(BsslIn(in), in.size(), BsslOut(out));
  return true;
}

bool BsslCipher::HmacSha1(std::string_view key, std::string_view data, std::span<char, 20> out) {
  unsigned int len = 0;
  return HMAC(EVP_sha1(), key.data(), key.size(), BsslIn(data), data.size(), BsslOut(out), &len) != nullptr &&
         len == 20;
}

SharedSourceKey::SharedSourceKey(const base::FilePath& user_data, const arc::BrowserSource* source)
    : user_data_(user_data), source_(source), key_(&OPENSSL_cleanse), mac_v11_key_(&OPENSSL_cleanse) {}

SharedSourceKey::~SharedSourceKey() = default;

arc::KeyStatus SharedSourceKey::Get(arc::Secret& key_out, arc::Secret* mac_v11_out) {
  if (!attempted_) {
    attempted_ = true;
    status_ = SourceKey(user_data_, source_->mac_keychain_service, source_->mac_keychain_account, cipher_, key_,
                        mac_v11_key_);
  }
  if (status_ != arc::KeyStatus::kOk) return status_;
  std::ranges::copy(key_.view(), key_out.Resize(key_.view().size()).begin());
  if (mac_v11_out && !mac_v11_key_.view().empty()) {
    std::ranges::copy(mac_v11_key_.view(), mac_v11_out->Resize(mac_v11_key_.view().size()).begin());
  }
  return arc::KeyStatus::kOk;
}

std::unique_ptr<ZanArcImport::Logins> ReadArcLoginsWithKey(const arc::BrowserSource* source,
                                                           const base::FilePath& root,
                                                           const std::string& profile_dir,
                                                           SharedSourceKey& shared_key) {
  auto read = std::make_unique<ZanArcImport::Logins>();
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const std::vector<std::string> profiles =
      source->has_arc_proprietary && profile_dir.empty() ? ArcProfiles(user_data)
                                                         : std::vector<std::string>{profile_dir};
  std::vector<arc::Login> logins;
  read->complete = ReadLogins(user_data, profiles, logins);
  const int64_t now = base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
  read->key = arc::OpenAll(
      kOs, logins, &OPENSSL_cleanse,
      [&](arc::Secret& key, arc::Secret& mac_v11) { return shared_key.Get(key, &mac_v11); }, shared_key.cipher(),
      [&](const arc::Login& l, std::string_view plain) {
        if (!base::IsStringUTF8(plain)) return false;
        read->logins.push_back(Credential(l, base::UTF8ToUTF16(plain), now));
        return true;
      },
      read->tally);
  return read;
}

PasswordScanSummary CountArcPasswords(const base::FilePath& user_data,
                                      const std::vector<std::string>& profiles) {
  int64_t total = 0;
  OpenDbStatus failed = OpenDbStatus::kOk;
  for (const std::string& dir : profiles) {
    const base::FilePath file = SourceProfilePath(user_data, dir).Append(FILE_PATH_LITERAL("Login Data"));
    int64_t count = 0;
    const OpenDbStatus st =
        OpenArcDatabase(file, "Passwords", /*max_bytes=*/0, [&](sql::Database& db) -> arc::QueryResult {
          sql::Statement s(db.GetUniqueStatement(kLoginCountQuery));
          if (!s.is_valid()) return {false, 0, 0};
          count = s.Step() ? std::max<int64_t>(s.ColumnInt64(0), 0) : 0;
          return {s.Succeeded(), 0, 0};
        });
    if (st == OpenDbStatus::kOk) total += count;
    else if (st != OpenDbStatus::kMissing && failed != OpenDbStatus::kPermissionDenied) failed = st;
  }
  if (total > 0 || failed == OpenDbStatus::kOk) return {static_cast<int>(std::min<int64_t>(total, arc::kMaxPasswords)), ""};
  return {0, failed == OpenDbStatus::kPermissionDenied ? "passwords_permission_denied" : "passwords_read_failed"};
}

void ZanArcImport::Secrets() {
  if (!passwords_ && !cookies_) return LocalStorage();
  if (!core_error_.empty()) {
    if (passwords_) SetProgress("passwords", "error", 0, core_error_);
    if (cookies_) SetProgress("cookies", "error", 0, core_error_);
    return LocalStorage();
  }
  // Never an Incognito window's: its stores are its regular Profile's.
  if (!run_profile_ || run_profile_->ShutdownStarted() || run_profile_->IsOffTheRecord()) {
    if (passwords_) SetProgress("passwords", "error", 0, "profile_not_ready");
    if (cookies_) SetProgress("cookies", "error", 0, "profile_not_ready");
    return LocalStorage();
  }
  if (passwords_) SetProgress("passwords", "running");
  if (cookies_) SetProgress("cookies", "running");
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          base::BindOnce(&ReadSecrets, run_source_.get(), run_root_, run_profile_dir_, passwords_, cookies_),
          base::BindOnce(&ZanArcImport::SecretsRead, weak_factory_.GetWeakPtr()))) {
    if (passwords_) SetProgress("passwords", "error", 0, "passwords_unavailable");
    if (cookies_) SetProgress("cookies", "error", 0, "cookies_unavailable");
    LocalStorage();
  }
}

void ZanArcImport::SecretsRead(std::unique_ptr<SecretsBundle> bundle) {
  pending_cookies_ = bundle ? std::move(bundle->cookies) : nullptr;
  if (passwords_) {
    PasswordsRead(bundle && bundle->logins ? std::move(bundle->logins) : std::make_unique<Logins>());
  } else {
    Cookies();
  }
}

void ZanArcImport::PasswordsRead(std::unique_ptr<Logins> read) {
  const arc::PasswordsResult result = arc::Summarize(read->complete, read->key, read->tally);
  passwords_result_.Set("passwordsDenied", read->key == arc::KeyStatus::kDenied);
  passwords_result_.Set("passwordsPrimaryPassword", read->key == arc::KeyStatus::kPrimaryPassword);
  passwords_result_.Set("passwordsLegacy", read->key == arc::KeyStatus::kLegacyFormat);
  passwords_result_.Set("passwordsSkipped", read->tally.Skipped());
  passwords_result_.Set("passwordsSkippedAppBound", read->tally.app_bound);
  if (!result.error.empty()) passwords_result_.Set("passwordsError", result.error);
  if (!result.hint.empty()) passwords_result_.Set("passwordsHint", result.hint);
  // The run's own Profile, resolved now: never the window's current one.
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted()) return PasswordsDone("error", 0, "profile_not_ready");
  if (read->logins.empty()) return PasswordsDone(result.status, 0, result.error);
  pending_store_ = ProfilePasswordStoreFactory::GetForProfile(profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!pending_store_) return PasswordsDone("error", 0, "passwords_unavailable");
  pending_logins_ = std::move(read->logins);
  pending_status_ = result.status;
  pending_error_ = result.error;
  // The store drops this question unanswered once it shuts down, with the Profile: OnProfileWillBeDestroyed.
  pending_profile_obs_.Observe(profile);
  pending_store_->GetAllLogins(weak_factory_.GetWeakPtr());
}

void ZanArcImport::OnProfileWillBeDestroyed(Profile*) {
  pending_profile_obs_.Reset();
  pending_store_.reset();  // (a late answer is then not this run's)
  pending_logins_.clear();
  pending_cookies_.reset();
  pending_local_storage_.reset();
  PasswordsDone("error", 0, "profile_not_ready");
}

void ZanArcImport::OnGetPasswordStoreResultsOrErrorFrom(
    password_manager::PasswordStoreInterface* store,
    base::expected<std::vector<password_manager::StoredCredential>, password_manager::PasswordStoreBackendError>
        existing) {
  if (!pending_store_ || store != pending_store_.get()) return;  // (not this run's question)
  pending_profile_obs_.Reset();
  scoped_refptr<password_manager::PasswordStoreInterface> target = std::move(pending_store_);
  std::vector<password_manager::StoredCredential> logins = std::move(pending_logins_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted()) return PasswordsDone("error", 0, "profile_not_ready");
  if (!existing.has_value()) return PasswordsDone("error", 0, "passwords_unavailable");
  auto key = [](const password_manager::StoredCredential& c) {
    return arc::FormKey{c.signon_realm,
                        c.url.spec(),
                        base::UTF16ToUTF8(c.username_element),
                        base::UTF16ToUTF8(c.username_value),
                        base::UTF16ToUTF8(c.password_element),
                        c.blocked_by_user};
  };
  std::vector<arc::FormKey> in, there;
  for (const auto& c : logins) in.push_back(key(c));
  for (const auto& c : *existing) there.push_back(key(c));
  const std::vector<bool> addable = arc::Addable(in, there);
  std::vector<password_manager::StoredCredential> fresh;
  for (size_t i = 0; i < logins.size(); ++i) {
    if (addable.at(i)) fresh.push_back(std::move(logins.at(i)));
  }
  passwords_result_.Set("passwordsExisting", static_cast<int>(logins.size() - fresh.size()));
  if (fresh.empty()) return PasswordsDone(pending_status_, 0, pending_error_);
  // Only what the store did not hold, so no row is replaced. The store runs the completion after a failed write too
  // (its error then says so), or drops it unrun as its backend shuts down: each answers once.
  const int count = static_cast<int>(fresh.size());
  auto failed = [this] {
    return base::BindOnce(&ZanArcImport::PasswordsDone, weak_factory_.GetWeakPtr(), std::string("error"), 0,
                          std::string("passwords_unavailable"));
  };
  base::ScopedClosureRunner dropped(base::BindPostTaskToCurrentDefault(failed()));
  target->AddLogins(
      std::move(fresh),
      base::BindOnce(
          [](base::ScopedClosureRunner dropped, scoped_refptr<password_manager::PasswordStoreInterface> store,
             base::OnceClosure done, base::OnceClosure failed) {
            dropped.ReplaceClosure({});
            std::move(store->GetError() == password_manager::ActionableError::kNoError ? done : failed).Run();
          },
          std::move(dropped), target,
          base::BindOnce(&ZanArcImport::PasswordsDone, weak_factory_.GetWeakPtr(), pending_status_, count,
                         pending_error_),
          failed()));
}

void ZanArcImport::PasswordsDone(std::string status, int count, std::string error) {
  SetProgress("passwords", status.c_str(), count, error);
  Cookies();
}

}  // namespace zan
