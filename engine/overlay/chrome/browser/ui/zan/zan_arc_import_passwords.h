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

namespace zan {

// BoringSSL ciphers shared by password and cookie import.
struct BsslCipher {
  bool Pbkdf2Sha1(std::string_view secret, std::string_view salt, uint32_t iterations, std::span<char> out);
  bool AesCbcDecrypt(std::string_view key, std::string_view iv, std::string_view in, std::span<char> out);
  bool AesGcmOpen(std::string_view key, std::string_view nonce, std::string_view sealed, std::span<char> out);
  bool Sha256(std::string_view in, std::span<char, 32> out);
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

// Blocking, and never asks for the source key: how many saved logins the profiles' Login Data hold that an import
// would open (for the preview).
int CountArcPasswords(const base::FilePath& user_data, const std::vector<std::string>& profiles);

// Blocking: reads and decrypts saved logins using `shared_key`.
std::unique_ptr<ZanArcImport::Logins> ReadArcLoginsWithKey(const arc::BrowserSource* source,
                                                           const base::FilePath& root,
                                                           const std::string& profile_dir,
                                                           SharedSourceKey& shared_key);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PASSWORDS_H_
