#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_PASSWORDS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_PASSWORDS_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_firefox_sitedata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Pure C++20 policy & crypto-orchestration for Firefox-family saved passwords (`logins.json` + NSS `key4.db`).
// Shared verbatim between host (`zan_arc_import_firefox.cc`, BoringSSL) and offline tests (CommonCrypto on macOS,
// synthetic vectors on all platforms). Zero Chromium headers; zero UNSAFE_BUFFERS.
namespace zan::arc {

inline constexpr size_t kMaxFirefoxLoginsJsonBytes = 32 * 1024 * 1024;
inline constexpr size_t kMaxFirefoxKey4DbBytes = 64 * 1024 * 1024;
inline constexpr uint32_t kMaxPbkdf2Iterations = 10'000'000;
inline constexpr size_t kDes3KeyBytes = 24;
inline constexpr size_t kDes3BlockBytes = 8;
inline constexpr size_t kAes256KeyBytes = 32;
inline constexpr size_t kAesBlockBytes = 16;

// SQL queries for NSS `key4.db` (char arrays for M160 `base::cstring_view`).
inline constexpr char kFirefoxKey4MetaSql[] = "SELECT item1, item2 FROM metaData WHERE id = 'password'";
inline constexpr char kFirefoxKey4PrivateSql[] =
    "SELECT a11, a102 FROM nssPrivate WHERE a11 IS NOT NULL AND a102 IS NOT NULL";

// NSS SDR default key CKA_ID (`security/nss/lib/pk11wrap/pk11sdr.c:35-38`).
inline constexpr std::array<uint8_t, 16> kFirefoxSdrKeyId = {
    0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
inline constexpr std::string_view kFirefoxPwCheckString = "password-check";

// DER-encoded OID value bytes (without 0x06 tag/length).
inline constexpr std::string_view kOidPbes2("\x2a\x86\x48\x86\xf7\x0d\x01\x05\x0d", 9);           // 1.2.840.113549.1.5.13
inline constexpr std::string_view kOidPbkdf2("\x2a\x86\x48\x86\xf7\x0d\x01\x05\x0c", 9);          // 1.2.840.113549.1.5.12
inline constexpr std::string_view kOidHmacSha1("\x2a\x86\x48\x86\xf7\x0d\x02\x07", 8);            // 1.2.840.113549.2.7
inline constexpr std::string_view kOidHmacSha256("\x2a\x86\x48\x86\xf7\x0d\x02\x09", 8);          // 1.2.840.113549.2.9
inline constexpr std::string_view kOidAes256Cbc("\x60\x86\x48\x01\x65\x03\x04\x01\x2a", 9);       // 2.16.840.1.101.3.4.1.42
inline constexpr std::string_view kOidDesEde3Cbc("\x2a\x86\x48\x86\xf7\x0d\x03\x07", 8);          // 1.2.840.113549.3.7
inline constexpr std::string_view kOidNssPbeSha1Des3("\x2a\x86\x48\x86\xf7\x0d\x01\x0c\x05\x01\x03", 11);  // 1.2.840.113549.1.12.5.1.3

// Strict DER TLV cursor (definite lengths up to 4 bytes, zero raw pointer arithmetic).
struct DerCursor {
  std::string_view buf;
  size_t pos = 0;

  bool empty() const { return pos >= buf.size(); }

  bool ReadTlvRaw(uint8_t expected_tag, std::string_view& raw, std::string_view& val) {
    if (pos + 2 > buf.size()) return false;
    const size_t start = pos;
    const uint8_t tag = static_cast<uint8_t>(buf[pos++]);
    if (tag != expected_tag) return false;
    const uint8_t first = static_cast<uint8_t>(buf[pos++]);
    size_t len = 0;
    if ((first & 0x80) == 0) {
      len = first;
    } else {
      const size_t n = first & 0x7f;
      if (n == 0 || n > 4 || pos + n > buf.size()) return false;
      for (size_t i = 0; i < n; ++i) len = (len << 8) | static_cast<uint8_t>(buf[pos++]);
      if (len < 0x80) return false;  // non-minimal DER length
    }
    if (len > buf.size() - pos) return false;
    val = buf.substr(pos, len);
    pos += len;
    raw = buf.substr(start, pos - start);
    return true;
  }

  bool ReadTlv(uint8_t expected_tag, std::string_view& val) {
    std::string_view raw;
    return ReadTlvRaw(expected_tag, raw, val);
  }

  bool ReadUint32(uint32_t& out) {
    std::string_view v;
    if (!ReadTlv(0x02, v) || v.empty() || v.size() > 5) return false;
    if ((static_cast<uint8_t>(v[0]) & 0x80) != 0) return false;  // negative
    if (v.size() == 5 && v[0] != 0) return false;                // > 32 bits
    uint32_t n = 0;
    for (char c : v) n = (n << 8) | static_cast<uint8_t>(c);
    out = n;
    return true;
  }
};

// Strict RFC 4648 Base64 decoder (ignores ASCII whitespace; rejects invalid chars or truncated groups).
inline std::optional<std::string> DecodeBase64(std::string_view in) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
  };
  std::string out;
  out.reserve((in.size() / 4) * 3);
  uint32_t acc = 0;
  int bits = 0, pad = 0;
  for (char ch : in) {
    const unsigned char c = static_cast<unsigned char>(ch);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
    if (c == '=') {
      ++pad;
      if (pad > 2) return std::nullopt;
      continue;
    }
    if (pad > 0) return std::nullopt;
    const int d = val(c);
    if (d < 0) return std::nullopt;
    acc = (acc << 6) | static_cast<uint32_t>(d);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((acc >> bits) & 0xff));
    }
  }
  if (pad == 1 && bits != 2) return std::nullopt;
  if (pad == 2 && bits != 4) return std::nullopt;
  if (pad == 0 && bits != 0) return std::nullopt;
  if (bits > 0 && (acc & ((1u << bits) - 1u)) != 0) return std::nullopt;
  return out;
}

// Strict PKCS#7 unpadding for both 8-byte (3DES) and 16-byte (AES) CBC blocks.
inline bool StripPkcs7Block(Secret& s, size_t block_bytes) {
  const std::string_view v = s.view();
  if (v.empty() || block_bytes == 0 || v.size() % block_bytes != 0) return false;
  const size_t n = static_cast<unsigned char>(v.back());
  if (n < 1 || n > block_bytes || n > v.size()) return false;
  const std::string_view tail = v.substr(v.size() - n);
  if (!std::ranges::all_of(tail, [n](char c) { return static_cast<unsigned char>(c) == n; })) return false;
  s.Resize(v.size() - n);
  return true;
}

enum class FirefoxBlobStatus { kOk, kUnsupportedOid, kInvalid, kDecryptFailed, kKeyMissing };

// NSS `sftkdb_passwordToKey` (`security/nss/lib/softoken/sftkpwd.c:93-138`):
// SHA-384 when `global_salt.size() == 48` (FIPS / modern primary password), otherwise SHA-1.
template <class C>
bool DeriveNssPasswordKey(std::string_view global_salt, std::string_view master_pw, C& c, Secret& out) {
  out.Clear();
  std::string msg;
  msg.reserve(global_salt.size() + master_pw.size());
  msg.append(global_salt);
  msg.append(master_pw);
  bool ok = false;
  if (global_salt.size() == 48) {
    std::array<char, 48> dig{};
    ok = c.Sha384(msg, dig);
    if (ok) std::ranges::copy(dig, out.Resize(48).begin());
  } else {
    std::array<char, 20> dig{};
    ok = c.Sha1(msg, dig);
    if (ok) std::ranges::copy(dig, out.Resize(20).begin());
  }
  if (!ok) out.Clear();
  return ok;
}

// Decrypts one NSS `key4.db` `metaData.item2` or `nssPrivate.a11` DER blob using `pw_key` (from `DeriveNssPasswordKey`).
// Supports PBES2 (PBKDF2-HMAC-SHA256/SHA1 + AES-256-CBC, incl. NSS's `04 0e` 14-byte IV quirk, `lowpbe.c:876-896,1205-1208`)
// and legacy `pbeWithSha1AndTripleDES-CBC` (`1.2.840.113549.1.12.5.1.3`, `lowpbe.c:201-317,802-816`).
template <class C>
FirefoxBlobStatus DecryptKey4Blob(std::string_view der,
                                  std::string_view pw_key,
                                  WipeFn wipe,
                                  C& c,
                                  Secret& plain_out) {
  plain_out.Clear();
  DerCursor top{der};
  std::string_view seq_v, alg_v, ct_v;
  if (!top.ReadTlv(0x30, seq_v) || !top.empty()) return FirefoxBlobStatus::kInvalid;
  DerCursor seq{seq_v};
  if (!seq.ReadTlv(0x30, alg_v) || !seq.ReadTlv(0x04, ct_v) || !seq.empty() || ct_v.empty()) {
    return FirefoxBlobStatus::kInvalid;
  }
  DerCursor alg{alg_v};
  std::string_view oid;
  if (!alg.ReadTlv(0x06, oid)) return FirefoxBlobStatus::kInvalid;

  if (oid == kOidPbes2) {
    std::string_view pbes2_v, kdf_v, enc_v;
    if (!alg.ReadTlv(0x30, pbes2_v) || !alg.empty()) return FirefoxBlobStatus::kInvalid;
    DerCursor pbes2{pbes2_v};
    if (!pbes2.ReadTlv(0x30, kdf_v) || !pbes2.ReadTlv(0x30, enc_v) || !pbes2.empty()) {
      return FirefoxBlobStatus::kInvalid;
    }
    // KDF: PBKDF2
    DerCursor kdf{kdf_v};
    std::string_view kdf_oid, kdf_p_v, salt;
    uint32_t iterations = 0, key_len = kAes256KeyBytes;
    if (!kdf.ReadTlv(0x06, kdf_oid)) return FirefoxBlobStatus::kInvalid;
    if (kdf_oid != kOidPbkdf2) return FirefoxBlobStatus::kUnsupportedOid;
    if (!kdf.ReadTlv(0x30, kdf_p_v) || !kdf.empty()) return FirefoxBlobStatus::kInvalid;
    DerCursor kp{kdf_p_v};
    if (!kp.ReadTlv(0x04, salt) || !kp.ReadUint32(iterations) || iterations == 0 || iterations > kMaxPbkdf2Iterations) {
      return FirefoxBlobStatus::kInvalid;
    }
    bool use_sha256 = false;
    if (!kp.empty() && static_cast<uint8_t>(kp.buf[kp.pos]) == 0x02) {
      if (!kp.ReadUint32(key_len)) return FirefoxBlobStatus::kInvalid;
    }
    if (!kp.empty()) {
      std::string_view prf_v, prf_oid;
      if (!kp.ReadTlv(0x30, prf_v) || !kp.empty()) return FirefoxBlobStatus::kInvalid;
      DerCursor prf{prf_v};
      if (!prf.ReadTlv(0x06, prf_oid)) return FirefoxBlobStatus::kInvalid;
      if (prf_oid == kOidHmacSha256) use_sha256 = true;
      else if (prf_oid == kOidHmacSha1) use_sha256 = false;
      else return FirefoxBlobStatus::kUnsupportedOid;
    }
    // Encryption scheme: AES-256-CBC
    DerCursor enc{enc_v};
    std::string_view enc_oid, iv_raw, iv_val;
    if (!enc.ReadTlv(0x06, enc_oid)) return FirefoxBlobStatus::kInvalid;
    if (enc_oid != kOidAes256Cbc) return FirefoxBlobStatus::kUnsupportedOid;
    if (key_len != kAes256KeyBytes || ct_v.size() % kAesBlockBytes != 0) return FirefoxBlobStatus::kInvalid;
    if (!enc.ReadTlvRaw(0x04, iv_raw, iv_val) || !enc.empty()) return FirefoxBlobStatus::kInvalid;
    // NSS quirk (`lowpbe.c:876-896,1205-1208`): 14-byte OCTET STRING -> full 16-byte DER (`04 0e || iv14`) is the IV.
    std::string_view iv;
    if (iv_val.size() == kAesBlockBytes) iv = iv_val;
    else if (iv_val.size() == kAesBlockBytes - 2 && iv_raw.size() == kAesBlockBytes) iv = iv_raw;
    else return FirefoxBlobStatus::kInvalid;

    Secret key(wipe);
    const bool kdf_ok = use_sha256 ? c.Pbkdf2HmacSha256(pw_key, salt, iterations, key.Resize(kAes256KeyBytes))
                                   : c.Pbkdf2HmacSha1(pw_key, salt, iterations, key.Resize(kAes256KeyBytes));
    if (!kdf_ok) return FirefoxBlobStatus::kDecryptFailed;
    if (!c.Aes256CbcDecrypt(key.view(), iv, ct_v, plain_out.Resize(ct_v.size())) ||
        !StripPkcs7Block(plain_out, kAesBlockBytes)) {
      plain_out.Clear();
      return FirefoxBlobStatus::kDecryptFailed;
    }
    return FirefoxBlobStatus::kOk;
  }

  if (oid == kOidNssPbeSha1Des3) {
    if (ct_v.size() % kDes3BlockBytes != 0) return FirefoxBlobStatus::kInvalid;
    std::string_view p_v, entry_salt;
    uint32_t iter = 1;
    if (!alg.ReadTlv(0x30, p_v) || !alg.empty()) return FirefoxBlobStatus::kInvalid;
    DerCursor p{p_v};
    if (!p.ReadTlv(0x04, entry_salt)) return FirefoxBlobStatus::kInvalid;
    if (!p.empty() && !p.ReadUint32(iter)) return FirefoxBlobStatus::kInvalid;
    if (!p.empty() || iter == 0 || iter > kMaxPbkdf2Iterations) return FirefoxBlobStatus::kInvalid;

    // `nsspkcs5_PBKDF1` + `nsspkcs5_PFXPBE` (`lowpbe.c:201-317,802-816`).
    std::string pre;
    pre.reserve(pw_key.size() + entry_salt.size());
    pre.append(pw_key);
    pre.append(entry_salt);
    std::array<char, 20> chp{};
    if (!c.Sha1(pre, chp)) return FirefoxBlobStatus::kDecryptFailed;
    for (uint32_t i = 1; i < iter; ++i) {
      if (!c.Sha1(std::string_view(chp.data(), chp.size()), chp)) return FirefoxBlobStatus::kDecryptFailed;
    }
    const size_t state_len = std::max<size_t>(20, entry_salt.size());
    std::string state(state_len, '\0');
    std::ranges::copy(entry_salt, state.begin());
    std::string msg;
    msg.reserve(state_len + entry_salt.size());
    Secret derived(wipe);
    auto out_span = derived.Resize(40);
    for (size_t blk = 0; blk < 2; ++blk) {
      msg.assign(state);
      msg.append(entry_salt);
      std::array<char, 20> dig{};
      if (!c.HmacSha1(std::string_view(chp.data(), chp.size()), msg, dig)) return FirefoxBlobStatus::kDecryptFailed;
      std::ranges::copy(dig, out_span.subspan(blk * 20, 20).begin());
      if (blk == 0) {
        std::array<char, 20> next_state{};
        if (!c.HmacSha1(std::string_view(chp.data(), chp.size()), state, next_state)) {
          return FirefoxBlobStatus::kDecryptFailed;
        }
        state.assign(next_state.data(), next_state.size());
      }
    }
    const std::string_view key = derived.view().substr(0, kDes3KeyBytes);
    const std::string_view iv = derived.view().substr(40 - kDes3BlockBytes, kDes3BlockBytes);
    if (!c.Des3CbcDecrypt(key, iv, ct_v, plain_out.Resize(ct_v.size())) ||
        !StripPkcs7Block(plain_out, kDes3BlockBytes)) {
      plain_out.Clear();
      return FirefoxBlobStatus::kDecryptFailed;
    }
    return FirefoxBlobStatus::kOk;
  }

  return FirefoxBlobStatus::kUnsupportedOid;
}

struct Key4PrivateRow {
  std::string a11;
  std::string a102;
};

// Upgraded Firefox profiles hold TWO `nssPrivate` rows under the same CKA_ID `f8 00...01`:
// a 24-byte 3DES key and a 32-byte AES-256 key (`pk11sdr.c`: `PK11_FindFixedKey(slot, type, keyid)`).
struct FirefoxSdrKeys {
  explicit FirefoxSdrKeys(WipeFn wipe) : des3_key(wipe), aes_key(wipe) {}
  Secret des3_key;
  Secret aes_key;
  bool any() const { return !des3_key.view().empty() || !aes_key.view().empty(); }
};

// Unlocks `key4.db` with an empty Primary Password and extracts both 3DES (24B) and AES-256 (32B) SDR keys for
// CKA_ID `f8 00...01`. Returns `KeyStatus::kFailed` on malformed `item2` DER, `KeyStatus::kPrimaryPassword` only
// when decryption fails or plaintext != `"password-check"`.
template <class C>
KeyStatus UnlockFirefoxKey4(std::string_view global_salt,
                            std::string_view item2,
                            const std::vector<Key4PrivateRow>& private_rows,
                            WipeFn wipe,
                            C& c,
                            FirefoxSdrKeys& keys_out) {
  keys_out.des3_key.Clear();
  keys_out.aes_key.Clear();
  if (global_salt.empty() || item2.empty()) return KeyStatus::kNotFound;
  Secret pw_key(wipe), check(wipe);
  if (!DeriveNssPasswordKey(global_salt, "", c, pw_key)) return KeyStatus::kFailed;
  const FirefoxBlobStatus check_st = DecryptKey4Blob(item2, pw_key.view(), wipe, c, check);
  if (check_st == FirefoxBlobStatus::kUnsupportedOid) return KeyStatus::kUnsupportedVersion;
  if (check_st == FirefoxBlobStatus::kInvalid) return KeyStatus::kFailed;
  if (check_st != FirefoxBlobStatus::kOk || check.view() != kFirefoxPwCheckString) {
    return KeyStatus::kPrimaryPassword;
  }
  const std::string_view want_id(reinterpret_cast<const char*>(kFirefoxSdrKeyId.data()), kFirefoxSdrKeyId.size());
  bool saw_unsupported = false;
  for (const Key4PrivateRow& row : private_rows) {
    if (row.a102 != want_id) continue;
    Secret candidate(wipe);
    const FirefoxBlobStatus st = DecryptKey4Blob(row.a11, pw_key.view(), wipe, c, candidate);
    if (st == FirefoxBlobStatus::kOk) {
      if (candidate.view().size() == kDes3KeyBytes && keys_out.des3_key.view().empty()) {
        std::ranges::copy(candidate.view(), keys_out.des3_key.Resize(kDes3KeyBytes).begin());
      } else if (candidate.view().size() == kAes256KeyBytes && keys_out.aes_key.view().empty()) {
        std::ranges::copy(candidate.view(), keys_out.aes_key.Resize(kAes256KeyBytes).begin());
      }
    } else if (st == FirefoxBlobStatus::kUnsupportedOid) {
      saw_unsupported = true;
    }
  }
  if (keys_out.any()) return KeyStatus::kOk;
  return saw_unsupported ? KeyStatus::kUnsupportedVersion : KeyStatus::kNotFound;
}

// Decrypts one Base64-encoded SDR field (`encryptedUsername` / `encryptedPassword`) from `logins.json`.
// Dispatches per-entry on OID and selects the matching key (32B AES-256 or 24B 3DES); returns `kKeyMissing` if
// the key for that mechanism was not present in `key4.db`.
template <class C>
FirefoxBlobStatus DecryptFirefoxSdr(std::string_view b64_der,
                                    const FirefoxSdrKeys& keys,
                                    C& c,
                                    Secret& plain_out) {
  plain_out.Clear();
  const std::optional<std::string> der = DecodeBase64(b64_der);
  if (!der) return FirefoxBlobStatus::kInvalid;
  DerCursor top{*der};
  std::string_view seq_v, key_id, alg_v, ct_v;
  if (!top.ReadTlv(0x30, seq_v) || !top.empty()) return FirefoxBlobStatus::kInvalid;
  DerCursor seq{seq_v};
  if (!seq.ReadTlv(0x04, key_id) || !seq.ReadTlv(0x30, alg_v) || !seq.ReadTlv(0x04, ct_v) || !seq.empty() ||
      ct_v.empty()) {
    return FirefoxBlobStatus::kInvalid;
  }
  DerCursor alg{alg_v};
  std::string_view oid, iv;
  if (!alg.ReadTlv(0x06, oid) || !alg.ReadTlv(0x04, iv) || !alg.empty()) return FirefoxBlobStatus::kInvalid;

  if (oid == kOidAes256Cbc) {
    if (iv.size() != kAesBlockBytes || ct_v.size() % kAesBlockBytes != 0) return FirefoxBlobStatus::kInvalid;
    if (keys.aes_key.view().size() != kAes256KeyBytes) return FirefoxBlobStatus::kKeyMissing;
    if (!c.Aes256CbcDecrypt(keys.aes_key.view(), iv, ct_v, plain_out.Resize(ct_v.size())) ||
        !StripPkcs7Block(plain_out, kAesBlockBytes)) {
      plain_out.Clear();
      return FirefoxBlobStatus::kDecryptFailed;
    }
    return FirefoxBlobStatus::kOk;
  }

  if (oid == kOidDesEde3Cbc) {
    if (iv.size() != kDes3BlockBytes || ct_v.size() % kDes3BlockBytes != 0) return FirefoxBlobStatus::kInvalid;
    if (keys.des3_key.view().size() != kDes3KeyBytes) return FirefoxBlobStatus::kKeyMissing;
    if (!c.Des3CbcDecrypt(keys.des3_key.view(), iv, ct_v, plain_out.Resize(ct_v.size())) ||
        !StripPkcs7Block(plain_out, kDes3BlockBytes)) {
      plain_out.Clear();
      return FirefoxBlobStatus::kDecryptFailed;
    }
    return FirefoxBlobStatus::kOk;
  }

  return FirefoxBlobStatus::kUnsupportedOid;
}

// One parsed entry from `logins.json` before decryption.
struct FirefoxLoginEntry {
  std::string hostname;
  std::string form_submit_url;
  std::string username_field;
  std::string password_field;
  std::string enc_username;
  std::string enc_password;
  int64_t created_us = 0;  // Chromium µs since 1601
  int64_t used_us = 0;
};

struct FirefoxLoginsParsed {
  std::vector<FirefoxLoginEntry> entries;
  int http_auth_skipped = 0;
  bool ok = false;
};

inline int64_t FirefoxMsToChromiumUs(double ms) {
  if (!(ms > 0.0) || ms > 1e15) return 0;
  return FirefoxTimeToChromiumUs(static_cast<int64_t>(ms) * 1000LL);
}

// Parses `<profile>/logins.json` from an already-parsed `arc::Json` (host uses `ReadArcJson`).
// Skips non-HTTP(S) origins, empty `encryptedPassword`, and HTTP auth entries (`httpRealm` non-empty, matching
// Chromium's `scheme = 0` HTML-only password import).
inline FirefoxLoginsParsed ParseFirefoxLoginsJson(const Json& root) {
  FirefoxLoginsParsed out;
  if (root.type != Json::Type::kDict) return out;
  const Json* list = root.Get("logins");
  if (!list || list->type != Json::Type::kList) return out;
  out.ok = true;
  for (const Json& item : list->items) {
    if (item.type != Json::Type::kDict) continue;
    if (!StrOr(&item, {"httpRealm"}).empty()) {
      ++out.http_auth_skipped;
      continue;
    }
    const std::string host = SafeUrl(StrOr(&item, {"hostname"}));
    const std::string enc_pw = StrOr(&item, {"encryptedPassword"});
    if (host.empty() || enc_pw.empty()) continue;
    auto num = [&](std::string_view k) -> double {
      const Json* v = item.Get(k);
      return v && v->type == Json::Type::kNumber ? v->number : 0.0;
    };
    FirefoxLoginEntry e;
    e.hostname = host;
    e.form_submit_url = SafeUrl(StrOr(&item, {"formSubmitURL"}));
    e.username_field = StrOr(&item, {"usernameField"});
    e.password_field = StrOr(&item, {"passwordField"});
    e.enc_username = StrOr(&item, {"encryptedUsername"});
    e.enc_password = enc_pw;
    e.created_us = FirefoxMsToChromiumUs(num("timeCreated"));
    e.used_us = FirefoxMsToChromiumUs(num("timeLastUsed"));
    out.entries.push_back(std::move(e));
    if (out.entries.size() >= kMaxLoginRowsRead) break;
  }
  return out;
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_PASSWORDS_POLICY_H_
