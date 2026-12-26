#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"
#include "components/password_manager/core/browser/password_store/stored_credential.h"

namespace zan {

// What a worker opened of the source's saved logins, handed to the UI thread to store.
struct ZanArcImport::Logins {
  std::vector<password_manager::StoredCredential> logins;
  arc::Tally tally;
  arc::KeyStatus key = arc::KeyStatus::kOk;
  bool complete = true;
};

// BoringSSL ciphers shared by password and cookie import.
struct BsslCipher {
  bool Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out);
  bool Pbkdf2HmacSha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out) {
    return Pbkdf2Sha1(secret, salt, iterations, out);
  }
  bool Pbkdf2HmacSha256(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out);
  bool AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out);
  bool Aes256CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out) {
    return AesCbcDecrypt(key, iv, in, out);
  }
  bool Des3CbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out);
  bool AesGcmOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::span<char> out);
  bool Sha1(std::string_view in, std::span<char, 20> out);
  bool Sha256(std::string_view in, std::span<char, 32> out);
  bool Sha384(std::string_view in, std::span<char, 48> out);
  bool HmacSha1(std::string_view key, std::string_view data, std::span<char, 20> out);
};

// Lazily fetches the source browser's encryption key at most once per import run (so macOS Keychain prompts at most
// once even when both Passwords and Cookies are selected) and wipes key bytes with OPENSSL_cleanse on destruction.
class SharedSourceKey {
 public:
  SharedSourceKey(const base::FilePath& user_data, const arc::BrowserSource* source);
  SharedSourceKey(const SharedSourceKey&) = delete;
  SharedSourceKey& operator=(const SharedSourceKey&) = delete;
  ~SharedSourceKey();

  arc::KeyStatus Get(arc::Secret& key_out, arc::Secret* mac_v11_out = nullptr);
  BsslCipher& cipher() { return cipher_; }

 private:
  base::FilePath user_data_;
  raw_ptr<const arc::BrowserSource> source_;
  BsslCipher cipher_;
  bool attempted_ = false;
  arc::KeyStatus status_ = arc::KeyStatus::kFailed;
  arc::Secret key_;
  arc::Secret mac_v11_key_;
};

// Normalizes `l.url`, `l.realm`, `l.action` for http(s) HTML logins; returns false unless valid http(s).
bool CanonicalizeLogin(arc::Login& l);

// Builds a Chromium `StoredCredential` (`Scheme::kHtml`, `Type::kImported`) from a normalized `arc::Login`.
password_manager::StoredCredential BuildStoredCredential(const arc::Login& l, std::u16string password, int64_t now);

struct PasswordScanSummary {
  int count = 0;
  std::string error;
};

// Blocking, and never asks for the source key: how many saved logins the profiles' Login Data hold that an import
// would open (for the preview), preserving permission-denied and Windows lock errors.
PasswordScanSummary CountArcPasswords(const base::FilePath& user_data,
                                      const std::vector<std::string>& profiles);

// Blocking: reads and decrypts saved logins using `shared_key`.
std::unique_ptr<ZanArcImport::Logins> ReadArcLoginsWithKey(const arc::BrowserSource* source,
                                                           const base::FilePath& root,
                                                           const std::string& profile_dir,
                                                           SharedSourceKey& shared_key);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_
