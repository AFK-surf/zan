#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_

// Pure standard C++20 policy header for Zan optional Google Drive sync
// (PDR-012). Zero Chromium headers, zero OS headers, zero raw pointer members,
// and clean under `-Wunsafe-buffer-usage -Werror` + ASan/UBSan.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

struct SyncPrefs {
  bool feature_enabled = false;
  bool enabled = false;
  bool tabs = false;
  bool history = false;
  bool spaces = false;
  bool bookmarks = false;
  bool extensions = false;
  std::string profile_id;
};

struct SyncOAuthConfig {
  std::string client_id;
  std::string client_secret;
  bool IsConfigured() const {
    return !client_id.empty() && !client_secret.empty();
  }
};

struct SyncStatusInfo {
  bool configured = false;
  bool enabled = false;
  // One of: "signed_out", "syncing", "synced", "paused_reauth", "error".
  std::string state = "signed_out";
  std::string message = "Sync is off";
  std::string account_email;
  int64_t last_sync_ms = 0;
  int64_t next_retry_ms = 0;
  int consecutive_failures = 0;
  bool last_error_offline = false;
  std::string device_id;
  bool pending_changes = false;
  std::vector<std::string> synced_scopes;
  std::string avatar_file;
  std::string avatar_sha256;
  // In-memory transport only; never persisted to `status.json`.
  std::string avatar_data_base64;
  // Populated by `move-space` helper stdout JSON (`owner_updated_at_ms`, `resumed_step3`).
  int64_t move_owner_updated_at_ms = 0;
  bool move_resumed_step3 = false;
  // Populated in-memory by staged-switch / probe helper stdout JSON; never persisted.
  bool staged_switch_active = false;
  std::string staged_switch_error;
  std::string staged_from_email;
  std::string staged_to_email;
  uint64_t staged_expected_generation = 0;
  std::string probe_state;
  int probe_device_count = 0;
  bool probe_has_matching_profile = false;
  // Populated in-memory by `reconcile` helper stdout JSON; never persisted.
  bool reconcile_committed = false;
  std::string reconcile_confirm_profile;
  std::string reconcile_account_email;
};

inline constexpr std::string_view kSyncAvatarFileName = "avatar.img";
inline constexpr size_t kMaxSyncAvatarBytes = 512 * 1024;
// Tighter inline snapshot cap (matches `kMaxDragThumbnailUrlBytes` pattern):
// typical Google avatars are 2-6 KiB; >64 KiB silently falls back to initials
// so `PushSnapshot()` payloads stay small on every tab switch.
inline constexpr size_t kMaxSyncAvatarInlineBytes = 64 * 1024;
// Single source of truth for the maximum `inbox.json` file size read by both
// `zan_sync_bridge.cc` and `zan_sync_data.cc` (16 MiB).
inline constexpr size_t kMaxSyncInboxJsonBytes = 16 * 1024 * 1024;

inline constexpr bool IsValidSyncInboxByteLength(int64_t length) {
  return length >= 0 && length <= static_cast<int64_t>(kMaxSyncInboxJsonBytes);
}

inline constexpr bool IsValidStrictSyncInboxByteLength(int64_t length) {
  return length > 0 && IsValidSyncInboxByteLength(length);
}

inline bool IsValidSyncAvatarFileName(std::string_view name) {
  return name == kSyncAvatarFileName;
}

inline bool IsValidSyncAvatarSha256(std::string_view hex) {
  if (hex.size() != 64) return false;
  for (char ch : hex) {
    const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    if (!ok) return false;
  }
  return true;
}

// Validates raw cached avatar image bytes: non-empty, <= `max_bytes`
// (default `kMaxSyncAvatarInlineBytes` = 64 KiB), and recognized PNG, JPEG,
// or WebP magic header.
inline bool IsValidSyncAvatarBytes(
    std::string_view bytes,
    size_t max_bytes = kMaxSyncAvatarInlineBytes) {
  const size_t limit =
      max_bytes > kMaxSyncAvatarBytes ? kMaxSyncAvatarBytes : max_bytes;
  if (bytes.empty() || bytes.size() > limit) return false;
  // PNG: 89 50 4E 47 0D 0A 1A 0A
  if (bytes.size() >= 8 &&
      static_cast<unsigned char>(bytes[0]) == 0x89u &&
      bytes[1] == 'P' && bytes[2] == 'N' && bytes[3] == 'G' &&
      static_cast<unsigned char>(bytes[4]) == 0x0Du &&
      static_cast<unsigned char>(bytes[5]) == 0x0Au &&
      static_cast<unsigned char>(bytes[6]) == 0x1Au &&
      static_cast<unsigned char>(bytes[7]) == 0x0Au) {
    return true;
  }
  // JPEG: FF D8 FF
  if (bytes.size() >= 3 &&
      static_cast<unsigned char>(bytes[0]) == 0xFFu &&
      static_cast<unsigned char>(bytes[1]) == 0xD8u &&
      static_cast<unsigned char>(bytes[2]) == 0xFFu) {
    return true;
  }
  // WebP: RIFF....WEBP
  if (bytes.size() >= 12 &&
      bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'F' && bytes[3] == 'F' &&
      bytes[8] == 'W' && bytes[9] == 'E' && bytes[10] == 'B' && bytes[11] == 'P') {
    return true;
  }
  return false;
}

// True iff background I/O should open and read `avatar.img` for `info`.
// Fails closed whenever reading is disallowed (feature off, logout,
// delete-remote, cancelled op) or `info` lacks valid signed-in metadata.
inline bool ShouldReadSyncAvatar(const SyncStatusInfo& info,
                                 bool allow_avatar_read) {
  return allow_avatar_read && !info.account_email.empty() &&
         info.state != "signed_out" &&
         IsValidSyncAvatarFileName(info.avatar_file) &&
         IsValidSyncAvatarSha256(info.avatar_sha256);
}

// True iff `SyncStatusToDict` should expose `avatarSha256` and
// `avatarDataBase64` to the UI.
inline bool ShouldExposeSyncAvatar(const SyncStatusInfo& info,
                                   const SyncPrefs& prefs) {
  return prefs.feature_enabled && !info.account_email.empty() &&
         info.state != "signed_out" && !info.avatar_data_base64.empty() &&
         IsValidSyncAvatarSha256(info.avatar_sha256);
}

struct OtherDeviceTabInfo {
  std::string title;
  std::string url;
  std::string space_id;
  std::string favicon_url;
  int64_t updated_at_ms = 0;
  bool pinned = false;
  int64_t last_active_ms = 0;
};

struct OtherDeviceInfo {
  std::string device_id;
  std::string device_name;
  // "macos", "windows", "ios", "android", or unknown platform preserved as-is.
  std::string platform;
  int64_t updated_at_ms = 0;
  std::vector<OtherDeviceTabInfo> tabs;
};

struct SyncInboxInfo {
  int64_t updated_at_ms = 0;
  std::vector<std::string> synced_scopes;
  std::vector<OtherDeviceInfo> other_devices;
};

namespace sync_policy_detail {

inline constexpr int kMaxJsonDepth = 64;

inline char ToLowerAscii(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

inline std::string_view TrimAsciiWhitespace(std::string_view s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return s.substr(b, e - b);
}

inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) return false;
  return true;
}

inline bool StartsWithIgnoreCaseAscii(std::string_view s, std::string_view prefix) {
  return s.size() >= prefix.size() && EqualsIgnoreCaseAscii(s.substr(0, prefix.size()), prefix);
}

inline bool IsSecretKeyName(std::string_view key) {
  return EqualsIgnoreCaseAscii(key, "access_token") ||
         EqualsIgnoreCaseAscii(key, "refresh_token") ||
         EqualsIgnoreCaseAscii(key, "client_secret") ||
         EqualsIgnoreCaseAscii(key, "id_token") ||
         EqualsIgnoreCaseAscii(key, "authorization");
}

inline void AppendUtf8Codepoint(uint32_t cp, std::string* out) {
  if (cp <= 0x7Fu) {
    out->push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out->push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out->push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    out->push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out->push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

class JsonScanner {
 public:
  explicit JsonScanner(std::string_view src) : src_(src) {}

  void SkipWhitespace() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n'))
      ++pos_;
  }
  bool Consume(char expected) {
    SkipWhitespace();
    if (pos_ < src_.size() && src_[pos_] == expected) { ++pos_; return true; }
    return false;
  }
  bool Peek(char expected) { SkipWhitespace(); return pos_ < src_.size() && src_[pos_] == expected; }
  bool AtEnd() { SkipWhitespace(); return pos_ == src_.size(); }

  bool ParseHex4(uint32_t* out) {
    if (pos_ + 4 > src_.size()) return false;
    uint32_t val = 0;
    for (size_t i = 0; i < 4; ++i) {
      const char ch = src_[pos_ + i];
      uint32_t d = 0;
      if (ch >= '0' && ch <= '9') d = static_cast<uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') d = static_cast<uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') d = static_cast<uint32_t>(ch - 'A' + 10);
      else return false;
      val = (val << 4) | d;
    }
    pos_ += 4;
    *out = val;
    return true;
  }

  bool ParseString(std::string* out) {
    SkipWhitespace();
    if (pos_ >= src_.size() || src_[pos_] != '"') return false;
    ++pos_;
    if (out) out->clear();
    while (pos_ < src_.size()) {
      const char ch = src_[pos_++];
      if (ch == '"') return true;
      if (ch == '\\') {
        if (pos_ >= src_.size()) return false;
        const char esc = src_[pos_++];
        switch (esc) {
          case '"': case '\\': case '/': if (out) out->push_back(esc); break;
          case 'b': if (out) out->push_back('\b'); break;
          case 'f': if (out) out->push_back('\f'); break;
          case 'n': if (out) out->push_back('\n'); break;
          case 'r': if (out) out->push_back('\r'); break;
          case 't': if (out) out->push_back('\t'); break;
          case 'u': {
            uint32_t cp = 0;
            if (!ParseHex4(&cp)) return false;
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
              bool paired = false;
              if (pos_ + 2 <= src_.size() && src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                const size_t saved = pos_;
                pos_ += 2;
                uint32_t low = 0;
                if (ParseHex4(&low) && low >= 0xDC00u && low <= 0xDFFFu) {
                  cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                  paired = true;
                } else {
                  pos_ = saved;
                }
              }
              if (!paired) cp = 0xFFFDu;
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
              cp = 0xFFFDu;
            }
            if (out) AppendUtf8Codepoint(cp, out);
            break;
          }
          default: return false;
        }
      } else if (static_cast<unsigned char>(ch) < 0x20u) {
        return false;
      } else if (out) {
        out->push_back(ch);
      }
    }
    return false;
  }

  bool ParseBool(bool* out) {
    SkipWhitespace();
    if (pos_ + 4 <= src_.size() && src_.substr(pos_, 4) == "true") {
      pos_ += 4; if (out) *out = true; return true;
    }
    if (pos_ + 5 <= src_.size() && src_.substr(pos_, 5) == "false") {
      pos_ += 5; if (out) *out = false; return true;
    }
    return false;
  }

  bool ParseInt64(int64_t* out) {
    SkipWhitespace();
    const size_t saved = pos_;
    auto fail = [&]() { pos_ = saved; return false; };
    if (pos_ >= src_.size()) return fail();
    bool neg = false;
    if (src_[pos_] == '-') { neg = true; ++pos_; }
    if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return fail();
    uint64_t acc = 0;
    const uint64_t max_pos = static_cast<uint64_t>((std::numeric_limits<int64_t>::max)());
    const uint64_t limit = neg ? (max_pos + 1u) : max_pos;
    if (src_[pos_] == '0') {
      ++pos_;
      if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') return fail();
    } else {
      while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
        const uint64_t d = static_cast<uint64_t>(src_[pos_++] - '0');
        if (acc > (limit - d) / 10u) return fail();
        acc = acc * 10u + d;
      }
    }
    if (pos_ < src_.size() && (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) return fail();
    if (out) {
      *out = neg ? (acc == max_pos + 1u ? (std::numeric_limits<int64_t>::min)() : -static_cast<int64_t>(acc))
                 : static_cast<int64_t>(acc);
    }
    return true;
  }

  bool SkipValue(int depth) {
    if (depth > kMaxJsonDepth) return false;
    SkipWhitespace();
    if (pos_ >= src_.size()) return false;
    const char ch = src_[pos_];
    if (ch == '"') return ParseString(nullptr);
    if (ch == '{') {
      ++pos_;
      if (Consume('}')) return true;
      while (true) {
        if (!ParseString(nullptr) || !Consume(':') || !SkipValue(depth + 1)) return false;
        if (Consume('}')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (ch == '[') {
      ++pos_;
      if (Consume(']')) return true;
      while (true) {
        if (!SkipValue(depth + 1)) return false;
        if (Consume(']')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (ch == 't' && pos_ + 4 <= src_.size() && src_.substr(pos_, 4) == "true") { pos_ += 4; return true; }
    if (ch == 'f' && pos_ + 5 <= src_.size() && src_.substr(pos_, 5) == "false") { pos_ += 5; return true; }
    if (ch == 'n' && pos_ + 4 <= src_.size() && src_.substr(pos_, 4) == "null") { pos_ += 4; return true; }
    if (ch == '-' || (ch >= '0' && ch <= '9')) {
      if (src_[pos_] == '-') ++pos_;
      if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
      if (src_[pos_] == '0') {
        ++pos_;
        if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') return false;
      } else {
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
      }
      if (pos_ < src_.size() && src_[pos_] == '.') {
        ++pos_;
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
      }
      if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
        ++pos_;
        if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
        if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
      }
      return true;
    }
    return false;
  }

  bool ScanValueForSecretKeys(int depth, bool* found) {
    if (depth > kMaxJsonDepth) return false;
    SkipWhitespace();
    if (pos_ >= src_.size()) return false;
    const char ch = src_[pos_];
    if (ch == '{') {
      ++pos_;
      if (Consume('}')) return true;
      while (true) {
        std::string key;
        if (!ParseString(&key) || !Consume(':')) return false;
        if (IsSecretKeyName(key)) { *found = true; return true; }
        if (!ScanValueForSecretKeys(depth + 1, found)) return false;
        if (*found || Consume('}')) return true;
        if (!Consume(',')) return false;
      }
    }
    if (ch == '[') {
      ++pos_;
      if (Consume(']')) return true;
      while (true) {
        if (!ScanValueForSecretKeys(depth + 1, found)) return false;
        if (*found || Consume(']')) return true;
        if (!Consume(',')) return false;
      }
    }
    return SkipValue(depth);
  }

 private:
  std::string_view src_;
  size_t pos_ = 0;
};

template <typename Fn>
inline bool ForEachObjectField(JsonScanner& sc, Fn&& on_field) {
  if (!sc.Consume('{')) return false;
  if (sc.Consume('}')) return true;
  while (true) {
    std::string key;
    if (!sc.ParseString(&key) || !sc.Consume(':') || !on_field(key)) return false;
    if (sc.Consume('}')) return true;
    if (!sc.Consume(',')) return false;
  }
}

inline bool ParseStringArray(JsonScanner& sc, std::vector<std::string>* out) {
  if (!sc.Consume('[')) return false;
  out->clear();
  if (sc.Consume(']')) return true;
  while (true) {
    if (sc.Peek('"')) {
      std::string item;
      if (!sc.ParseString(&item)) return false;
      if (!item.empty()) out->push_back(std::move(item));
    } else if (!sc.SkipValue(1)) {
      return false;
    }
    if (sc.Consume(']')) return true;
    if (!sc.Consume(',')) return false;
  }
}

inline bool ParseNonNegInt64OrSkip(JsonScanner& sc, int64_t* out, int depth) {
  int64_t v = 0;
  if (sc.ParseInt64(&v)) { *out = v > 0 ? v : 0; return true; }
  return sc.SkipValue(depth);
}

inline std::string_view TrimTrailingPathSeps(std::string_view path) {
  while (path.size() > 1 && (path.back() == '/' || path.back() == '\\')) path.remove_suffix(1);
  return path;
}

inline std::string_view PathParentView(std::string_view path) {
  path = TrimTrailingPathSeps(path);
  const size_t sep = path.find_last_of("/\\");
  if (sep == std::string_view::npos) return {};
  return sep == 0 ? path.substr(0, 1) : path.substr(0, sep);
}

inline std::string_view PathBasenameView(std::string_view path) {
  path = TrimTrailingPathSeps(path);
  const size_t sep = path.find_last_of("/\\");
  return sep == std::string_view::npos ? path : path.substr(sep + 1);
}

inline std::string JoinPathStr(std::string_view dir, std::string_view child, char sep) {
  if (dir.empty()) return std::string(child);
  std::string out(TrimTrailingPathSeps(dir));
  if (out.empty() || (out.back() != '/' && out.back() != '\\')) out.push_back(sep);
  out.append(child);
  return out;
}

inline std::string DefaultMessageForSyncState(std::string_view state, bool oauth_configured) {
  if (state == "signed_out")
    return oauth_configured ? "Sync is off" : "Google sign-in is not configured in this build";
  if (state == "syncing") return "Syncing...";
  if (state == "synced") return "Synced";
  if (state == "paused_reauth") return "Paused — sign in to Google again";
  return "Sync could not finish — will try again later";
}

inline bool IsValidSyncState(std::string_view state) {
  return state == "signed_out" || state == "syncing" || state == "synced" ||
         state == "paused_reauth" || state == "error";
}

inline bool IsValidUtf8(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    const unsigned char c0 = static_cast<unsigned char>(s[i]);
    if (c0 <= 0x7Fu) {
      ++i;
      continue;
    }
    if (c0 >= 0xC2u && c0 <= 0xDFu) {
      if (i + 1 >= s.size()) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      if ((c1 & 0xC0u) != 0x80u) return false;
      i += 2;
      continue;
    }
    if (c0 >= 0xE0u && c0 <= 0xEFu) {
      if (i + 2 >= s.size()) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
      if (c0 == 0xE0u && c1 < 0xA0u) return false;  // overlong
      if (c0 == 0xEDu && c1 >= 0xA0u) return false;  // UTF-16 surrogates
      i += 3;
      continue;
    }
    if (c0 >= 0xF0u && c0 <= 0xF4u) {
      if (i + 3 >= s.size()) return false;
      const unsigned char c1 = static_cast<unsigned char>(s[i + 1]);
      const unsigned char c2 = static_cast<unsigned char>(s[i + 2]);
      const unsigned char c3 = static_cast<unsigned char>(s[i + 3]);
      if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u ||
          (c3 & 0xC0u) != 0x80u) {
        return false;
      }
      if (c0 == 0xF0u && c1 < 0x90u) return false;  // overlong
      if (c0 == 0xF4u && c1 > 0x8Fu) return false;  // > U+10FFFF
      i += 4;
      continue;
    }
    return false;
  }
  return true;
}

inline uint32_t Fnv1a32(std::string_view s) {
  uint32_t h = 2166136261u;
  for (char ch : s) {
    h ^= static_cast<unsigned char>(ch);
    h *= 16777619u;
  }
  return h;
}

inline std::string Hex8(uint32_t v) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out(8, '0');
  for (int i = 7; i >= 0; --i) {
    out[static_cast<size_t>(i)] = kHex[v & 0xFu];
    v >>= 4;
  }
  return out;
}

inline bool IsWindowsReservedSlug(std::string_view slug) {
  const size_t dot = slug.find('.');
  const std::string_view stem =
      (dot == std::string_view::npos) ? slug : slug.substr(0, dot);
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") {
    return true;
  }
  return stem.size() == 4 &&
         (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") &&
         stem[3] >= '1' && stem[3] <= '9';
}

}  // namespace sync_policy_detail

// Allows only `http://` and `https://` URLs with a non-empty authority (no
// userinfo `@`, no leading `:`, no spaces or control characters). Blocks
// internal/script/data schemes; Step 3b outbound paths still re-check via GURL.
inline bool ShouldSyncUrl(std::string_view url) {
  if (url.empty()) return false;
  for (char ch : url) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (uc <= 0x20u || uc == 0x7Fu) return false;
  }
  size_t host_pos = 0;
  if (sync_policy_detail::StartsWithIgnoreCaseAscii(url, "https://")) host_pos = 8;
  else if (sync_policy_detail::StartsWithIgnoreCaseAscii(url, "http://")) host_pos = 7;
  else return false;
  const size_t auth_end = url.find_first_of("/?#", host_pos);
  const std::string_view authority =
      (auth_end == std::string_view::npos) ? url.substr(host_pos)
                                           : url.substr(host_pos, auth_end - host_pos);
  if (authority.empty() || authority.front() == ':' ||
      authority.find('@') != std::string_view::npos) {
    return false;
  }
  return true;
}

// Regular user profiles only; never sync Incognito/OTR, Guest, or System.
inline bool ShouldSyncBrowserContext(bool is_off_the_record, bool is_guest, bool is_system) {
  return !is_off_the_record && !is_guest && !is_system;
}

// Syncs non-component extensions with safe ASCII identifier characters only.
inline bool IsExtensionSyncable(std::string_view ext_id, bool is_component) {
  if (is_component || ext_id.empty() || ext_id.size() > 128) return false;
  for (char ch : ext_id) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
    if (!ok) return false;
  }
  return true;
}

inline std::string ComputeEnabledScopesCsv(const SyncPrefs& prefs) {
  std::string out;
  auto add = [&](bool on, std::string_view name) {
    if (!on) return;
    if (!out.empty()) out.push_back(',');
    out.append(name);
  };
  add(prefs.tabs, "tabs");
  add(prefs.history, "history");
  add(prefs.spaces, "spaces");
  add(prefs.bookmarks, "bookmarks");
  add(prefs.extensions, "extensions");
  return out;
}

// Case-insensitive recursive check for forbidden OAuth/auth secret key names
// across any JSON object or array (aligned with `sync/pion/core`).
// Fails closed: malformed JSON, trailing tokens, or nesting deeper than
// `kMaxJsonDepth` (64) is treated as unsafe (`true`) so callers never accept
// uninspected payloads.
inline bool HasSecretFieldNames(std::string_view json) {
  sync_policy_detail::JsonScanner sc(json);
  bool found = false;
  const bool ok = sc.ScanValueForSecretKeys(0, &found);
  return found || !ok || !sc.AtEnd();
}

// True iff `json` is syntactically valid JSON within the nesting limit and
// contains no forbidden OAuth/auth secret field names.
inline bool IsSafeSyncJsonPayload(std::string_view json) {
  return !HasSecretFieldNames(json);
}

// Validates and normalizes a sync profile directory name (strictly aligned
// with `sync/pion/core` `schema.pion`). Empty normalizes to `"default"`;
// otherwise requires 1..64 lowercase ASCII `[a-z0-9._-]`, rejects leading/
// trailing `.`, `..`, and Windows reserved device names (`con`, `prn`, `aux`,
// `nul`, `com1`..`com9`, `lpt1`..`lpt9`, including before the first `.`).
// Returns empty string on invalid input so callers fail closed.
inline std::string ValidateSyncProfileId(std::string_view profile_id) {
  if (profile_id.empty()) return "default";
  if (profile_id.size() > 64 || profile_id.front() == '.' ||
      profile_id.back() == '.' ||
      profile_id.find("..") != std::string_view::npos) {
    return {};
  }
  for (char ch : profile_id) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                    ch == '.' || ch == '_' || ch == '-';
    if (!ok) return {};
  }
  if (sync_policy_detail::IsWindowsReservedSlug(profile_id)) {
    return {};
  }
  return std::string(profile_id);
}

// Maps a Chromium profile directory name (e.g. `"Default"` -> `"default"`,
// `"Profile 1"` -> `"profile-1"`; Chromium desktop creates `Default` and
// `Profile N`, so ASCII case-folding is deterministic for real profile dirs)
// into a valid lowercase `[a-z0-9._-]` sync slug accepted by
// `ValidateSyncProfileId`. Rejects empty strings, path separators, control
// characters, and dot-traversal (`"."`, `".."`, leading or trailing `"."`).
// Appends a deterministic 8-hex FNV-1a suffix when lossy sanitization,
// truncation, or reserved-name prefixing is needed so distinct directory names
// do not trivially collide.
inline std::string MapProfileDirToSyncSlug(std::string_view dir_name) {
  if (dir_name.empty() || dir_name == "." || dir_name == ".." ||
      dir_name.front() == '.' || dir_name.back() == '.' ||
      dir_name.find("..") != std::string_view::npos) {
    return {};
  }
  std::string slug;
  slug.reserve(dir_name.size());
  bool lossy = false;
  for (char ch : dir_name) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    if (uc < 0x20u || uc == 0x7Fu || ch == '/' || ch == '\\') {
      return {};
    }
    if (ch >= 'A' && ch <= 'Z') {
      slug.push_back(sync_policy_detail::ToLowerAscii(ch));
    } else if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
               ch == '.' || ch == '_' || ch == '-') {
      slug.push_back(ch);
    } else if (ch == ' ') {
      slug.push_back('-');
    } else {
      lossy = true;
      if (slug.empty() || slug.back() != '-') {
        slug.push_back('-');
      }
    }
  }
  while (!slug.empty() && (slug.front() == '.' || slug.front() == '-')) {
    slug.erase(slug.begin());
    lossy = true;
  }
  while (!slug.empty() && (slug.back() == '.' || slug.back() == '-')) {
    slug.pop_back();
    lossy = true;
  }
  const bool reserved = !slug.empty() && sync_policy_detail::IsWindowsReservedSlug(slug);
  if (slug.empty()) {
    slug = "p";
    lossy = true;
  } else if (reserved) {
    slug = "p-" + slug;
    lossy = true;
  }
  if (lossy || slug.size() > 64) {
    const std::string suffix = "-" + sync_policy_detail::Hex8(sync_policy_detail::Fnv1a32(dir_name));
    constexpr size_t kMaxPrefix = 64 - 9;
    if (slug.size() > kMaxPrefix) {
      slug.resize(kMaxPrefix);
      while (!slug.empty() && (slug.back() == '.' || slug.back() == '-')) {
        slug.pop_back();
      }
      if (slug.empty()) slug = "p";
    }
    slug.append(suffix);
  }
  return ValidateSyncProfileId(slug);
}

// Validates `--expected-email` for `delete-remote` (strictly aligned with
// `sync/pion/src/util.pion` `validate_expected_email`): non-empty after ASCII
// trim, <= 320 bytes, valid UTF-8 (so Windows `CommandLine::AppendArg` never
// DCHECKs on non-UTF-8 bytes), no whitespace or control characters, and
// exactly one `@` not at the start or end. Returns empty string on invalid.
inline std::string ValidateExpectedSyncEmail(std::string_view raw) {
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(raw);
  if (trimmed.empty() || trimmed.size() > 320 ||
      !sync_policy_detail::IsValidUtf8(trimmed)) {
    return {};
  }
  int at_count = 0;
  size_t at_pos = 0;
  for (size_t i = 0; i < trimmed.size(); ++i) {
    const unsigned char uc = static_cast<unsigned char>(trimmed[i]);
    if (uc <= 0x20u || uc == 0x7Fu) return {};
    if (trimmed[i] == '@') {
      ++at_count;
      at_pos = i;
    }
  }
  if (at_count != 1 || at_pos == 0 || at_pos + 1 >= trimmed.size()) {
    return {};
  }
  return std::string(trimmed);
}

inline bool SyncEmailsEqualIgnoreCase(std::string_view a, std::string_view b) {
  return sync_policy_detail::EqualsIgnoreCaseAscii(a, b);
}

// Plan B recovery banner rule: 0 persistent sync icons normally; show recovery
// banner ONLY when the sync feature flag is enabled AND auth expired
// (`paused_reauth`) or >= 2 consecutive transient failures occurred (1st
// transient failure retries silently).
inline bool ShouldShowRecoveryBanner(bool feature_enabled,
                                     std::string_view state,
                                     int consecutive_failures) {
  return feature_enabled &&
         (state == "paused_reauth" || consecutive_failures >= 2);
}

// Resolves `<user_data_dir>/sync/profiles/<validated_profile>` for an
// already-normalized sync slug (callers with raw Chromium profile dir names
// such as `"Profile 1"` should map via `MapProfileDirToSyncSlug` first).
// Returns empty string if `user_data_dir_raw` is empty or `profile_id` is
// invalid.
inline std::string ResolveProfileSyncDirPath(std::string_view user_data_dir_raw,
                                             std::string_view profile_id) {
  const std::string_view base =
      sync_policy_detail::TrimTrailingPathSeps(user_data_dir_raw);
  const std::string valid_profile = ValidateSyncProfileId(profile_id);
  if (base.empty() || valid_profile.empty()) return {};
  const char sep = (base.find('\\') != std::string_view::npos) ? '\\' : '/';
  return sync_policy_detail::JoinPathStr(
      sync_policy_detail::JoinPathStr(
          sync_policy_detail::JoinPathStr(base, "sync", sep), "profiles", sep),
      valid_profile, sep);
}

// Parses `googleOAuthClientId` and `googleOAuthClientSecret` from
// `zan-version.json` (stripping a leading UTF-8 BOM if present). Missing or
// blank values leave `IsConfigured() == false`.
inline SyncOAuthConfig ParseSyncOAuthConfigFromVersionJson(std::string_view json) {
  if (json.size() >= 3 && json[0] == '\xEF' && json[1] == '\xBB' && json[2] == '\xBF') {
    json.remove_prefix(3);
  }
  SyncOAuthConfig out;
  sync_policy_detail::JsonScanner sc(json);
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "googleOAuthClientId" && sc.Peek('"')) {
      std::string val;
      if (!sc.ParseString(&val)) return false;
      out.client_id = std::string(sync_policy_detail::TrimAsciiWhitespace(val));
      return true;
    }
    if (key == "googleOAuthClientSecret" && sc.Peek('"')) {
      std::string val;
      if (!sc.ParseString(&val)) return false;
      out.client_secret = std::string(sync_policy_detail::TrimAsciiWhitespace(val));
      return true;
    }
    return sc.SkipValue(1);
  });
  return (ok && sc.AtEnd()) ? out : SyncOAuthConfig{};
}

// Parses `<UserData>/sync/status.json`. Unknown states collapse to `"error"`
// with plain-English copy (zero jargon). Status files containing secret field
// names are rejected for safety.
inline SyncStatusInfo ParseSyncStatusJson(std::string_view json,
                                          bool oauth_configured,
                                          bool enabled) {
  SyncStatusInfo info;
  info.configured = oauth_configured;
  info.enabled = enabled;
  info.state = "signed_out";
  info.message = sync_policy_detail::DefaultMessageForSyncState("signed_out", oauth_configured);

  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(json);
  if (trimmed.empty()) return info;
  if (HasSecretFieldNames(trimmed)) {
    info.state = "error";
    info.message = "Sync status could not be loaded safely.";
    return info;
  }

  auto make_error = [&](const char* msg) {
    SyncStatusInfo err;
    err.configured = oauth_configured;
    err.enabled = enabled;
    err.state = "error";
    err.message = msg;
    return err;
  };

  sync_policy_detail::JsonScanner sc(trimmed);
  std::string raw_state;
  bool has_state = false;
  std::string raw_message;
  std::string raw_avatar_file;
  std::string raw_avatar_sha256;
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "state" && sc.Peek('"')) { has_state = true; return sc.ParseString(&raw_state); }
    if (key == "message" && sc.Peek('"')) return sc.ParseString(&raw_message);
    if (key == "account_email" && sc.Peek('"')) return sc.ParseString(&info.account_email);
    if (key == "device_id" && sc.Peek('"')) return sc.ParseString(&info.device_id);
    if (key == "avatar_file" && sc.Peek('"')) return sc.ParseString(&raw_avatar_file);
    if (key == "avatar_sha256" && sc.Peek('"')) return sc.ParseString(&raw_avatar_sha256);
    if (key == "last_sync_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &info.last_sync_ms, 1);
    if (key == "next_retry_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &info.next_retry_ms, 1);
    if (key == "consecutive_failures") {
      int64_t cf = 0;
      if (!sync_policy_detail::ParseNonNegInt64OrSkip(sc, &cf, 1)) return false;
      info.consecutive_failures = cf > 1000000 ? 1000000 : static_cast<int>(cf);
      return true;
    }
    if (key == "last_error_offline") {
      bool b = false;
      if (!sc.ParseBool(&b)) return false;
      info.last_error_offline = b;
      return true;
    }
    if (key == "pending_changes") {
      bool b = false;
      if (sc.ParseBool(&b)) { info.pending_changes = b; return true; }
      return sc.SkipValue(1);
    }
    if (key == "synced_scopes" && sc.Peek('['))
      return sync_policy_detail::ParseStringArray(sc, &info.synced_scopes);
    return sc.SkipValue(1);
  });
  if (!ok || !sc.AtEnd()) return make_error("Sync status could not be read — will try again later.");
  if (has_state && !sync_policy_detail::IsValidSyncState(raw_state))
    return make_error("Sync could not finish — will try again later.");
  info.state = has_state ? raw_state : "signed_out";
  info.message = raw_message.empty()
                     ? sync_policy_detail::DefaultMessageForSyncState(info.state, oauth_configured)
                     : raw_message;
  if (!info.account_email.empty() && info.state != "signed_out" &&
      IsValidSyncAvatarFileName(raw_avatar_file) &&
      IsValidSyncAvatarSha256(raw_avatar_sha256)) {
    info.avatar_file = std::move(raw_avatar_file);
    info.avatar_sha256 = std::move(raw_avatar_sha256);
  }
  return info;
}

// Parses `<UserData>/sync/inbox.json` for `other_devices[]` and
// `synced_scopes[]`. Filters out illegal tab URLs and preserves all four
// platforms (`macos`/`windows`/`ios`/`android`) plus unknown platform strings.
inline SyncInboxInfo ParseOtherDevicesFromInboxJson(std::string_view json) {
  SyncInboxInfo out;
  const std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(json);
  if (trimmed.empty() || HasSecretFieldNames(trimmed)) return out;

  sync_policy_detail::JsonScanner sc(trimmed);
  auto parse_tab = [&](OtherDeviceTabInfo* tab) -> bool {
    return sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
      if (key == "title" && sc.Peek('"')) return sc.ParseString(&tab->title);
      if (key == "url" && sc.Peek('"')) return sc.ParseString(&tab->url);
      if (key == "space_id" && sc.Peek('"')) return sc.ParseString(&tab->space_id);
      if (key == "favicon_url" && sc.Peek('"')) return sc.ParseString(&tab->favicon_url);
      if (key == "updated_at_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &tab->updated_at_ms, 3);
      if (key == "last_active_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &tab->last_active_ms, 3);
      if (key == "pinned") {
        bool b = false;
        if (sc.ParseBool(&b)) { tab->pinned = b; return true; }
        return sc.SkipValue(3);
      }
      return sc.SkipValue(3);
    });
  };
  auto parse_device = [&](OtherDeviceInfo* dev) -> bool {
    return sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
      if (key == "device_id" && sc.Peek('"')) return sc.ParseString(&dev->device_id);
      if (key == "device_name" && sc.Peek('"')) return sc.ParseString(&dev->device_name);
      if (key == "platform" && sc.Peek('"')) return sc.ParseString(&dev->platform);
      if (key == "updated_at_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &dev->updated_at_ms, 2);
      if (key == "tabs" && sc.Peek('[')) {
        if (!sc.Consume('[')) return false;
        if (sc.Consume(']')) return true;
        while (true) {
          OtherDeviceTabInfo tab;
          if (!parse_tab(&tab)) return false;
          if (ShouldSyncUrl(tab.url) && sync_policy_detail::IsValidUtf8(tab.url)) {
            if (!tab.favicon_url.empty() &&
                (!ShouldSyncUrl(tab.favicon_url) ||
                 !sync_policy_detail::IsValidUtf8(tab.favicon_url))) {
              tab.favicon_url.clear();
            }
            dev->tabs.push_back(std::move(tab));
          }
          if (sc.Consume(']')) return true;
          if (!sc.Consume(',')) return false;
        }
      }
      return sc.SkipValue(2);
    });
  };

  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "updated_at_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &out.updated_at_ms, 1);
    if (key == "synced_scopes" && sc.Peek('['))
      return sync_policy_detail::ParseStringArray(sc, &out.synced_scopes);
    if (key == "other_devices" && sc.Peek('[')) {
      if (!sc.Consume('[')) return false;
      if (sc.Consume(']')) return true;
      while (true) {
        OtherDeviceInfo dev;
        if (!parse_device(&dev)) return false;
        out.other_devices.push_back(std::move(dev));
        if (sc.Consume(']')) return true;
        if (!sc.Consume(',')) return false;
      }
    }
    return sc.SkipValue(1);
  });
  return (ok && sc.AtEnd()) ? out : SyncInboxInfo{};
}

// Production bounded entry point used by `ReadSyncInboxBlocking`: rejects
// payloads exceeding `kMaxSyncInboxJsonBytes` before parsing `other_devices`.
inline SyncInboxInfo ParseBoundedOtherDevicesFromInboxJson(
    std::string_view json) {
  if (json.size() > kMaxSyncInboxJsonBytes ||
      !IsValidSyncInboxByteLength(static_cast<int64_t>(json.size()))) {
    return SyncInboxInfo{};
  }
  return ParseOtherDevicesFromInboxJson(json);
}

inline std::string ResolveSyncBinaryPath(std::string_view exe_dir_raw, bool is_macos) {
  const std::string_view exe_dir = sync_policy_detail::TrimTrailingPathSeps(exe_dir_raw);
  if (exe_dir.empty()) return {};
  if (is_macos) return sync_policy_detail::JoinPathStr(exe_dir, "zan-sync", '/');
  const char sep = (exe_dir.find('\\') != std::string_view::npos) ? '\\' : '/';
  return sync_policy_detail::JoinPathStr(exe_dir, "zan-sync.exe", sep);
}

inline std::string ResolveSyncVersionFilePath(std::string_view exe_dir_raw, bool is_macos) {
  const std::string_view exe_dir = sync_policy_detail::TrimTrailingPathSeps(exe_dir_raw);
  if (exe_dir.empty()) return {};
  if (is_macos) {
    const std::string_view contents_dir = sync_policy_detail::PathParentView(exe_dir);
    if (!contents_dir.empty() && sync_policy_detail::PathBasenameView(contents_dir) == "Contents") {
      return sync_policy_detail::JoinPathStr(
          sync_policy_detail::JoinPathStr(contents_dir, "Resources", '/'), "zan-version.json", '/');
    }
    return sync_policy_detail::JoinPathStr(exe_dir, "zan-version.json", '/');
  }
  const char sep = (exe_dir.find('\\') != std::string_view::npos) ? '\\' : '/';
  return sync_policy_detail::JoinPathStr(exe_dir, "zan-version.json", sep);
}

inline bool IsAllowedSyncSubcommand(std::string_view subcommand) {
  return subcommand == "login" || subcommand == "sync" || subcommand == "logout" ||
         subcommand == "delete-remote" || subcommand == "status" ||
         subcommand == "unlink-profile" || subcommand == "move-space" ||
         subcommand == "probe-account" || subcommand == "cancel-account-switch" ||
         subcommand == "confirm-account-switch" || subcommand == "probe-profile" ||
         subcommand == "confirm-profile-combine" || subcommand == "reconcile";
}

// Dedicated exit code emitted by `zan-sync unlink-profile` on `bucket_mismatch`.
inline constexpr int kUnlinkProfileBucketMismatchExitCode = 3;

// Pure process-result mapper for `unlink-profile`: judges success strictly by
// process exit code (`exit_code == 0`), never reading or writing `status.json`.
inline SyncStatusInfo ResolveUnlinkProfileCommandResult(
    int exit_code, bool timed_out, bool cancelled, std::string_view err_msg = {}) {
  SyncStatusInfo st;
  if (timed_out) { st.state = "error"; st.message = "unlink_profile_timeout"; }
  else if (cancelled) { st.state = "error"; st.message = "unlink_profile_cancelled"; }
  else if (exit_code == 0) { st.state = "ok"; st.message.clear(); }
  else if (exit_code == kUnlinkProfileBucketMismatchExitCode) { st.state = "error"; st.message = "bucket_mismatch"; }
  else { st.state = "error"; st.message = err_msg.empty() ? "unlink_profile_failed" : std::string(err_msg); }
  return st;
}

// Pure exit-code + strict stdout JSON mapper for `move-space` (never reads/writes `status.json`).
inline SyncStatusInfo ResolveMoveSpaceCommandResult(
    int exit_code, bool timed_out, bool cancelled, std::string_view err_msg = {},
    std::string_view stdout_json = {}, bool stdout_truncated = false) {
  SyncStatusInfo st;
  if (timed_out) { st.state = "error"; st.message = "move_space_timeout"; }
  else if (cancelled) { st.state = "error"; st.message = "move_space_cancelled"; }
  else if (exit_code == 0) {
    bool moved = false;
    int64_t owner_ts = 0;
    bool resumed_step3 = false;
    bool ok = !stdout_truncated && !stdout_json.empty();
    if (ok) {
      sync_policy_detail::JsonScanner sc(stdout_json);
      ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) {
        if (key == "moved") return sc.ParseBool(&moved);
        if (key == "owner_updated_at_ms") {
          int64_t v = 0;
          if (!sc.ParseInt64(&v) || v < 0) return false;
          owner_ts = v;
          return true;
        }
        if (key == "resumed_step3") return sc.ParseBool(&resumed_step3);
        return sc.SkipValue(1);
      }) && sc.AtEnd() && moved;
    }
    if (!ok) {
      st.state = "error";
      st.message = "move_space_invalid_output";
    } else {
      st.state = "ok";
      st.message.clear();
      st.move_owner_updated_at_ms = owner_ts;
      st.move_resumed_step3 = resumed_step3;
    }
  } else if (exit_code == kUnlinkProfileBucketMismatchExitCode) {
    st.state = "error";
    st.message = "bucket_mismatch";
  } else { st.state = "error"; st.message = err_msg.empty() ? "move_space_failed" : std::string(err_msg); }
  return st;
}

// Ownership-aware cross-profile Space acceptance: blocks if live elsewhere; when only tombstoned
// elsewhere, accepts live incoming iff `space_owners` confirms this profile & ts >= max(owner_ts, tomb_ts).
inline bool ShouldAcceptIncomingSpaceAcrossProfiles(
    bool in_other_prof_live, std::optional<int64_t> other_prof_tomb_ts,
    bool already_live_in_this_profile, bool incoming_is_tombstone,
    int64_t incoming_updated_at_ms, std::optional<int64_t> authoritative_owner_ts) {
  if (in_other_prof_live) return false;
  if (!other_prof_tomb_ts.has_value() || already_live_in_this_profile) return true;
  if (incoming_is_tombstone || !authoritative_owner_ts.has_value() || *authoritative_owner_ts <= 0) return false;
  return incoming_updated_at_ms >= *authoritative_owner_ts && incoming_updated_at_ms >= *other_prof_tomb_ts;
}

// Skips spawning `zan-sync sync` when all 5 category toggles are off so an
// omitted `--enabled-scopes` never falls back to uploading all scopes.
inline bool ShouldSkipSyncCommand(std::string_view subcommand,
                                  std::string_view scopes_csv) {
  return subcommand == "sync" &&
         sync_policy_detail::TrimAsciiWhitespace(scopes_csv).empty();
}

inline int TimeoutSecondsForSyncCommand(std::string_view subcommand) {
  if (subcommand == "login") return 180;
  if (subcommand == "sync") return 120;
  if (subcommand == "move-space") return 60;
  return 30;
}

// Shared effective order: keep explicit values iff all present & strictly increasing; else 0..n-1.
inline std::vector<int64_t> ComputeSyncEffectiveOrderIndices(
    const std::vector<std::optional<int64_t>>& explicit_orders) {
  bool inc = true;
  int64_t prev = 0;
  for (size_t i = 0; i < explicit_orders.size(); ++i) {
    if (!explicit_orders[i] || (i > 0 && *explicit_orders[i] <= prev)) { inc = false; break; }
    prev = *explicit_orders[i];
  }
  std::vector<int64_t> out;
  out.reserve(explicit_orders.size());
  for (size_t i = 0; i < explicit_orders.size(); ++i)
    out.push_back(inc ? *explicit_orders[i] : static_cast<int64_t>(i));
  return out;
}

inline constexpr int64_t kSyncMaxSafeJsonInt = 9007199254740991LL;  // 2^53 - 1
inline constexpr int64_t kSyncTombstoneRetentionMs = 30LL * 24 * 60 * 60 * 1000;
inline constexpr int64_t kSyncFutureClockGraceMs = 10LL * 60 * 1000;  // 10 min
inline constexpr size_t kSyncMaxTombstonesPerCollection = 500;

// Clamps timestamps to `[0, kSyncMaxSafeJsonInt]` and advances monotonically
// without signed int64 overflow or exceeding IEEE-754 exact integer precision.
inline int64_t SyncSafeNextMonotonicMs(int64_t now_ms, int64_t prior_ms) {
  const int64_t safe_now =
      now_ms <= 0 ? 1 : (now_ms > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : now_ms);
  const int64_t safe_prior =
      prior_ms <= 0 ? 0 : (prior_ms > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : prior_ms);
  if (safe_prior >= kSyncMaxSafeJsonInt) return kSyncMaxSafeJsonInt;
  const int64_t min_next = safe_prior + 1;
  return safe_now >= min_next ? safe_now : min_next;
}

inline int64_t SyncLwwEffectiveTs(int64_t updated_at_ms, int64_t deleted_at_ms) {
  const int64_t u = updated_at_ms > 0 ? updated_at_ms : 0;
  const int64_t d = deleted_at_ms > 0 ? deleted_at_ms : 0;
  return d > u ? d : u;
}

enum class SyncLwwWinner { kLocal, kRemote };

// Aligns with `sync/pion/core/src/schema.pion:849-858`: higher `max(upd, del)`
// wins; on an `eff_ts` tie, `kRemote` wins by default (`inbox.json` already
// resolved by `(eff_ts, device_id, is_tombstone)` in Pion; within a device,
// callers pass tombstone as `kRemote` so tombstone beats live). When
// `prefer_local_on_tie` is true (local store mutated after the outbox snapshot),
// `kLocal` is preserved on ties and the caller schedules a re-sync.
inline SyncLwwWinner CompareSyncLww(int64_t local_upd,
                                    int64_t local_del,
                                    int64_t remote_upd,
                                    int64_t remote_del,
                                    bool prefer_local_on_tie = false) {
  const int64_t le = SyncLwwEffectiveTs(local_upd, local_del);
  const int64_t re = SyncLwwEffectiveTs(remote_upd, remote_del);
  if (re != le) return re > le ? SyncLwwWinner::kRemote : SyncLwwWinner::kLocal;
  return prefer_local_on_tie ? SyncLwwWinner::kLocal : SyncLwwWinner::kRemote;
}

// Clock-skew-safe 30-day retention check: future-clock tombstones
// (`deleted_at_ms >= now_ms`) never underflow `now_ms - deleted_at_ms` and are
// treated as unexpired.
inline bool IsSyncTombstoneExpired(int64_t deleted_at_ms,
                                   int64_t now_ms,
                                   int64_t retention_ms = kSyncTombstoneRetentionMs) {
  if (deleted_at_ms <= 0) return true;
  if (deleted_at_ms >= now_ms) return false;
  return (now_ms - deleted_at_ms) > retention_ms;
}

// Computes indices `[0, existing_del_ms.size() + new_del_ms.size())` retained
// under 30d expiry + 500-entry write-order FIFO (newly created unexpired
// tombstones always append at the tail so future-clock older tombstones never
// evict new deletes, while already-expired >30d incoming tombstones are dropped).
inline std::vector<size_t> ComputeRetainedTombstoneIndices(
    const std::vector<int64_t>& existing_del_ms,
    const std::vector<int64_t>& new_del_ms,
    int64_t now_ms,
    int64_t retention_ms = kSyncTombstoneRetentionMs,
    size_t max_count = kSyncMaxTombstonesPerCollection) {
  std::vector<size_t> kept;
  kept.reserve(existing_del_ms.size() + new_del_ms.size());
  for (size_t i = 0; i < existing_del_ms.size(); ++i) {
    if (!IsSyncTombstoneExpired(existing_del_ms[i], now_ms, retention_ms)) {
      kept.push_back(i);
    }
  }
  const size_t base = existing_del_ms.size();
  for (size_t j = 0; j < new_del_ms.size(); ++j) {
    if (!IsSyncTombstoneExpired(new_del_ms[j], now_ms, retention_ms)) {
      kept.push_back(base + j);
    }
  }
  if (kept.size() > max_count) {
    const size_t drop = kept.size() - max_count;
    kept.erase(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(drop));
  }
  return kept;
}

// Order-independent merge tombstone retention (30d TTL + 500-entry cap):
// keeps top `max_count` unexpired tombstones by `(in_range, eff_ts, id)` desc
// where `in_range = (eff_ts <= now_ms + kSyncFutureClockGraceMs)`, then emits
// them sorted ascending so future-clock / oldest tombstones sit at `[0]` (head)
// and newest in-range tombstones sit at tail (compatible with local FIFO head-eviction).
// Note: when total unexpired candidate tombstones exceed `max_count` (500),
// any evicted tombstone (whether oldest in-range or out-of-range future-clock)
// can no longer suppress a replayed stale live entry (stateless GC horizon).
inline std::vector<size_t> ComputeRetainedTombstoneIndicesForMerge(
    const std::vector<int64_t>& eff_ts,
    const std::vector<std::string>& ids,
    const std::vector<int64_t>& deleted_at_ms,
    int64_t now_ms,
    int64_t retention_ms = kSyncTombstoneRetentionMs,
    size_t max_count = kSyncMaxTombstonesPerCollection) {
  std::vector<size_t> idx;
  idx.reserve(deleted_at_ms.size());
  for (size_t i = 0; i < deleted_at_ms.size(); ++i) {
    if (!IsSyncTombstoneExpired(deleted_at_ms[i], now_ms, retention_ms)) idx.push_back(i);
  }
  const int64_t future_cut = now_ms <= kSyncMaxSafeJsonInt - kSyncFutureClockGraceMs
                                 ? now_ms + kSyncFutureClockGraceMs
                                 : kSyncMaxSafeJsonInt;
  auto key_lt = [&](size_t a, size_t b) {
    const bool ia = eff_ts[a] <= future_cut, ib = eff_ts[b] <= future_cut;
    if (ia != ib) return ia < ib;
    if (eff_ts[a] != eff_ts[b]) return eff_ts[a] < eff_ts[b];
    return ids[a] < ids[b];
  };
  std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return key_lt(b, a); });
  if (idx.size() > max_count) idx.resize(max_count);
  std::reverse(idx.begin(), idx.end());
  return idx;
}

struct SyncOrderEntry {
  std::string id;
  std::optional<int64_t> explicit_order;
  size_t tie_rank = 0;
};

// Deterministic `i64` order sort for merged live collections: items with valid
// explicit `order` sort ascending before unordered items; explicit ties break
// by `id` (independent of local `tie_rank`), unordered ties by `tie_rank`/`id`.
inline std::vector<size_t> ComputeMergedOrderIndices(
    const std::vector<SyncOrderEntry>& items) {
  std::vector<size_t> idx(items.size());
  for (size_t i = 0; i < items.size(); ++i) idx[i] = i;
  std::stable_sort(idx.begin(), idx.end(), [&](size_t a, size_t b) {
    const auto& ea = items[a];
    const auto& eb = items[b];
    const bool ha = ea.explicit_order.has_value();
    const bool hb = eb.explicit_order.has_value();
    if (ha != hb) return ha;
    if (ha) {
      if (*ea.explicit_order != *eb.explicit_order)
        return *ea.explicit_order < *eb.explicit_order;
      return ea.id < eb.id;
    }
    if (ea.tie_rank != eb.tie_rank) return ea.tie_rank < eb.tie_rank;
    return ea.id < eb.id;
  });
  return idx;
}

inline constexpr size_t kMaxAuthUrlLineBytes = 4096;
inline constexpr int kSyncTerminateCleanupMs = 2000;
inline constexpr int kSyncPipePollSliceMs = 25;

// Parses a single stdout line emitted by `zan-sync login --no-browser`
// (`AUTH_URL=<url>`), tolerating trailing `\r` and enforcing a strict size cap.
inline std::optional<std::string> ExtractAuthUrlLine(std::string_view line) {
  if (!line.empty() && line.back() == '\n') line.remove_suffix(1);
  if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
  if (line.size() > kMaxAuthUrlLineBytes) return std::nullopt;
  constexpr std::string_view kPrefix = "AUTH_URL=";
  if (line.size() <= kPrefix.size() ||
      line.substr(0, kPrefix.size()) != kPrefix) {
    return std::nullopt;
  }
  return std::string(line.substr(kPrefix.size()));
}

inline std::string NormalizeLoopbackBaseUrl(std::string_view raw);

// Strict origin validator for OAuth URLs launched inside a Zan foreground tab.
// Allows `https://accounts.google.com/...` unconditionally, and when
// `allowed_loopback_base` is non-empty (supplied only by non-official dev
// builds with an isolated `--user-data-dir` and `--zan-sync-loopback-base`),
// also allows URLs matching `NormalizeLoopbackBaseUrl(allowed_loopback_base)` +
// `/` + non-empty path. Always rejects whitespace, control chars, `#`, `\`,
// non-loopback bases, cross-port, userinfo, and lookalike origins.
inline bool ValidateOAuthLaunchUrl(std::string_view raw,
                                   std::string_view allowed_loopback_base = {}) {
  if (raw.empty() || raw.size() > kMaxAuthUrlLineBytes) return false;
  for (unsigned char c : raw) {
    if (c <= 0x20u || c >= 0x7Fu || c == '#' || c == '\\') return false;
  }
  constexpr std::string_view kProdPrefix = "https://accounts.google.com/";
  if (raw.size() > kProdPrefix.size() &&
      raw.substr(0, kProdPrefix.size()) == kProdPrefix) {
    return true;
  }
  if (!allowed_loopback_base.empty()) {
    const std::string normalized_base =
        NormalizeLoopbackBaseUrl(allowed_loopback_base);
    if (!normalized_base.empty() &&
        raw.size() > normalized_base.size() + 1 &&
        raw.substr(0, normalized_base.size()) == normalized_base &&
        raw[normalized_base.size()] == '/') {
      return true;
    }
  }
  return false;
}

// Projects the user-visible `SyncStatusInfo` view for `StatusToDict()`:
// - Preserves real build OAuth `configured` state even when `!feature_active`.
// - Suppresses `consecutive_failures` while `offline` so UI does not flash an
//   error badge during expected offline periods.
// - Reflects in-flight active sync/login/logout as `state = "syncing"`.
inline SyncStatusInfo ProjectSyncStatusView(
    const SyncStatusInfo& status,
    const SyncPrefs& eff,
    bool feature_active,
    bool in_flight,
    bool active_op_is_logout,
    bool offline,
    std::optional<bool> oauth_configured) {
  SyncStatusInfo view = status;
  if (oauth_configured.has_value() && !feature_active) {
    view.configured = *oauth_configured;
  }
  if (!feature_active) {
    view.avatar_file.clear();
    view.avatar_sha256.clear();
    view.avatar_data_base64.clear();
  }
  view.enabled = eff.enabled;
  if (offline) {
    view.consecutive_failures = 0;
  }
  if (in_flight && (feature_active || active_op_is_logout)) {
    view.state = "syncing";
    view.message = "Syncing...";
  }
  return view;
}

// Maps UI sync RPC method names to `ZanSyncCoordinator::RunRpc` subcommands.
inline std::optional<std::string> ResolveSyncRpcSubcommand(
    std::string_view method) {
  if (method == "syncSignIn") return std::string("login");
  if (method == "syncNow") return std::string("sync");
  if (method == "syncDisconnect") return std::string("logout");
  if (method == "syncDeleteCloudData") return std::string("delete-remote");
  if (method == "syncCancelSignIn") return std::string("cancel-login");
  return std::nullopt;
}

inline bool IsStagedSwitchSyncRpcMethod(std::string_view method) {
  return method == "syncCancelAccountSwitch" ||
         method == "syncConfirmAccountSwitch" ||
         method == "syncRetryAccountProbe" ||
         method == "syncProbeProfileCombine" ||
         method == "syncCancelProfileCombine" ||
         method == "syncConfirmProfileCombine";
}

// Preserves `"paused_reauth"` (and non-empty account/device identity) when a
// re-authentication login attempt fails, times out, or aborts so the recovery
// banner does not vanish.
inline SyncStatusInfo ResolvePostLoginFailureStatus(const SyncStatusInfo& prev,
                                                    SyncStatusInfo next) {
  if (prev.state == "paused_reauth" &&
      (next.state == "error" || next.state == "signed_out" ||
       next.state == "paused_reauth")) {
    next.state = "paused_reauth";
    if (next.message.empty() || next.message == "Sync is off") {
      next.message = !prev.message.empty() ? prev.message
                                           : "Sign in again to resume sync.";
    }
    if (next.account_email.empty()) next.account_email = prev.account_email;
    if (next.device_id.empty()) next.device_id = prev.device_id;
    if (SyncEmailsEqualIgnoreCase(next.account_email, prev.account_email)) {
      if (next.avatar_file.empty() && !prev.avatar_file.empty()) {
        next.avatar_file = prev.avatar_file;
        next.avatar_sha256 = prev.avatar_sha256;
        next.avatar_data_base64 = prev.avatar_data_base64;
      }
    } else if (!prev.account_email.empty()) {
      const bool carries_prev_avatar =
          (!prev.avatar_sha256.empty() &&
           next.avatar_sha256 == prev.avatar_sha256) ||
          (!prev.avatar_data_base64.empty() &&
           next.avatar_data_base64 == prev.avatar_data_base64);
      const bool has_valid_own_avatar =
          IsValidSyncAvatarFileName(next.avatar_file) &&
          IsValidSyncAvatarSha256(next.avatar_sha256);
      if (carries_prev_avatar || !has_valid_own_avatar) {
        next.avatar_file.clear();
        next.avatar_sha256.clear();
        next.avatar_data_base64.clear();
      }
    }
  }
  return next;
}

// Normalizes a non-zero helper exit: only `sync` may preserve `"signed_out"`;
// all other subcommands (e.g. `logout`, `delete-remote`, `login`) force
// `"error"` unless already `"error"` or `"paused_reauth"`.
inline SyncStatusInfo NormalizeNonZeroExitStatus(std::string_view subcommand,
                                                 SyncStatusInfo updated) {
  const bool keep_signed_out =
      (subcommand == "sync") && (updated.state == "signed_out");
  if (updated.state != "error" && updated.state != "paused_reauth" &&
      !keep_signed_out) {
    updated.state = "error";
    if (updated.message.empty() || updated.message == "Sync is off") {
      updated.message = "Sync could not finish — will try again later.";
    }
  }
  return updated;
}

// Strict loopback-only endpoint validator for test/mock sync overrides.
// Allows ONLY exact numeric loopback literals `http://127.0.0.1:<port>[/path]`
// or `http://[::1]:<port>[/path]` with port in 1..65535 (no leading zero),
// no `userinfo@`, no `?`/`#`/`\`, and no whitespace or control characters.
inline bool ValidateLoopbackEndpointUrl(std::string_view raw) {
  constexpr std::string_view kHttp = "http://";
  constexpr std::string_view kIpv4 = "127.0.0.1:";
  constexpr std::string_view kIpv6 = "[::1]:";
  if (raw.size() <= kHttp.size() || raw.substr(0, kHttp.size()) != kHttp) {
    return false;
  }
  for (unsigned char c : raw) {
    if (c <= 0x20u || c >= 0x7Fu || c == '@' || c == '?' || c == '#' ||
        c == '\\') {
      return false;
    }
  }
  std::string_view rest = raw.substr(kHttp.size());
  if (rest.size() > kIpv4.size() && rest.substr(0, kIpv4.size()) == kIpv4) {
    rest.remove_prefix(kIpv4.size());
  } else if (rest.size() > kIpv6.size() &&
             rest.substr(0, kIpv6.size()) == kIpv6) {
    rest.remove_prefix(kIpv6.size());
  } else {
    return false;
  }
  const size_t slash = rest.find('/');
  const std::string_view port_sv =
      slash == std::string_view::npos ? rest : rest.substr(0, slash);
  if (port_sv.empty() || port_sv.size() > 5 || port_sv[0] == '0') {
    return false;
  }
  uint32_t port = 0;
  for (char ch : port_sv) {
    if (ch < '0' || ch > '9') return false;
    port = port * 10u + static_cast<uint32_t>(ch - '0');
  }
  return port >= 1u && port <= 65535u;
}

inline std::string NormalizeLoopbackBaseUrl(std::string_view raw) {
  if (!ValidateLoopbackEndpointUrl(raw)) return {};
  while (!raw.empty() && raw.back() == '/') raw.remove_suffix(1);
  return ValidateLoopbackEndpointUrl(raw) ? std::string(raw) : std::string();
}

// Pure identity-based isolation gate for loopback sync override.
// Requires switch and effective dirs to resolve (`kFound`) to the exact same
// OS file identity, and the platform default dir to either be `kNotFound` or
// resolve (`kFound`) to a distinct identity. Any `kError` fails closed.
inline bool IsIsolatedLoopbackDirIdentity(bool sw_found,
                                          bool eff_found,
                                          bool sw_same_as_eff,
                                          bool def_found,
                                          bool def_not_found,
                                          bool def_same_as_eff) {
  if (!sw_found || !eff_found || !sw_same_as_eff) return false;
  return def_not_found || (def_found && !def_same_as_eff);
}

inline std::string ResolveLoopbackBaseUrlForBuild(
    std::string_view raw,
    bool is_official_build,
    bool is_isolated_user_data_dir) {
  if (is_official_build || !is_isolated_user_data_dir) return {};
  return NormalizeLoopbackBaseUrl(raw);
}

struct SyncScopeMask {
  bool tabs = false;
  bool history = false;
  bool spaces = false;
  bool bookmarks = false;
  bool extensions = false;
  bool operator==(const SyncScopeMask&) const = default;
};

inline SyncScopeMask SyncScopeMaskFromPrefs(const SyncPrefs& p) {
  return {p.tabs, p.history, p.spaces, p.bookmarks, p.extensions};
}

inline std::vector<std::string> SyncedScopesFromMask(const SyncScopeMask& m) {
  std::vector<std::string> out;
  if (m.tabs) out.emplace_back("tabs");
  if (m.history) out.emplace_back("history");
  if (m.spaces) out.emplace_back("spaces");
  if (m.bookmarks) out.emplace_back("bookmarks");
  if (m.extensions) out.emplace_back("extensions");
  return out;
}

inline std::string NormalizeSyncAccountEmail(std::string_view email) {
  std::string_view trimmed = sync_policy_detail::TrimAsciiWhitespace(email);
  std::string out;
  out.reserve(trimmed.size());
  for (char c : trimmed) out.push_back(sync_policy_detail::ToLowerAscii(c));
  return out;
}

inline bool ShouldApplyPostSyncForAccount(std::string_view in_flight_email,
                                          std::string_view result_email) {
  return !in_flight_email.empty() && !result_email.empty() &&
         SyncEmailsEqualIgnoreCase(in_flight_email, result_email);
}

inline constexpr size_t kMaxSyncStateJsonBytes = 4 * 1024 * 1024;

enum class SyncStateEmailReadStatus { kNotFound, kOk, kError };

struct SyncStateEmailReadResult {
  SyncStateEmailReadStatus status = SyncStateEmailReadStatus::kNotFound;
  std::string account_email;
};

inline SyncStateEmailReadResult ParseStateAccountEmailJson(
    std::string_view raw) {
  if (raw.empty() || raw.size() > kMaxSyncStateJsonBytes ||
      !sync_policy_detail::IsValidUtf8(raw)) {
    return {SyncStateEmailReadStatus::kError, {}};
  }
  sync_policy_detail::JsonScanner sc(raw);
  std::string email;
  const bool parsed =
      sync_policy_detail::ForEachObjectField(sc, [&](std::string_view key) {
    if (key != "account_email") return sc.SkipValue(1);
    if (sc.Peek('"')) {
      if (!sc.ParseString(&email)) return false;
      email = NormalizeSyncAccountEmail(email);
      return true;
    }
    return sc.Peek('n') ? sc.SkipValue(1) : false;
  });
  if (!parsed || !sc.AtEnd()) return {SyncStateEmailReadStatus::kError, {}};
  return {SyncStateEmailReadStatus::kOk, std::move(email)};
}

inline bool IsStateAccountConflicting(std::string_view expected_email,
                                      std::string_view state_email) {
  return !state_email.empty() &&
         (expected_email.empty() ||
          !SyncEmailsEqualIgnoreCase(expected_email, state_email));
}

struct SyncAdapterDesiredSet {
  bool history = false;
  bool bookmarks = false;
  bool extensions = false;
  bool operator==(const SyncAdapterDesiredSet&) const = default;
};

inline SyncAdapterDesiredSet ComputeDesiredSyncAdapters(
    bool shutting_down, bool permanently_deleted, const SyncPrefs& eff) {
  if (shutting_down || permanently_deleted || !eff.feature_enabled ||
      !eff.enabled) {
    return SyncAdapterDesiredSet{};
  }
  return {eff.history, eff.bookmarks, eff.extensions};
}

enum class LoginSessionPhase { kSignedOut, kVerifyingOwner, kReady, kCleanupFailed };
enum class LoginSessionOpKind { kLogin, kLoginCommitting, kLogout, kSync, kDeleteRemote };

struct LoginSessionOperation {
  uint64_t op_id = 0;
  LoginSessionOpKind kind = LoginSessionOpKind::kSync;
  uint64_t generation = 0;
  std::string normalized_email;
  bool operator==(const LoginSessionOperation&) const = default;
};

struct LoginSession {
  LoginSessionPhase phase = LoginSessionPhase::kSignedOut;
  uint64_t generation = 0;
  uint64_t next_op_id = 0;
  std::string account_email;
  std::optional<LoginSessionOperation> active_op;

  bool is_busy() const { return active_op.has_value(); }
  bool is_login_cancellable() const { return active_op && active_op->kind == LoginSessionOpKind::kLogin; }
  bool is_logout_op() const {
    return active_op && (active_op->kind == LoginSessionOpKind::kLogout ||
                         active_op->kind == LoginSessionOpKind::kDeleteRemote);
  }
  bool is_sync_op() const { return active_op && active_op->kind == LoginSessionOpKind::kSync; }
  bool is_ready() const { return phase == LoginSessionPhase::kReady && !account_email.empty(); }
  bool is_cleanup_failed() const { return phase == LoginSessionPhase::kCleanupFailed; }
  bool can_construct_adapters() const { return is_ready(); }
  bool can_show_devices() const { return is_ready(); }
  bool can_export() const { return is_ready(); }
  bool can_flush_on_shutdown() const { return is_ready() && !is_busy(); }

  bool MatchesOp(const LoginSessionOperation& op) const { return active_op && *active_op == op; }
  bool MatchesOpForPostSync(const LoginSessionOperation& op, std::string_view result_email) const {
    return op.kind == LoginSessionOpKind::kSync && MatchesOp(op) && op.generation == generation &&
           is_ready() && ShouldApplyPostSyncForAccount(op.normalized_email, result_email);
  }
  uint64_t BeginVerifyOwner(std::string_view raw_email) {
    ++generation;
    account_email = NormalizeSyncAccountEmail(raw_email);
    phase = account_email.empty() ? LoginSessionPhase::kSignedOut : LoginSessionPhase::kVerifyingOwner;
    return generation;
  }
  bool CompleteVerifyOwner(uint64_t verify_gen, std::string_view raw_email, bool ok) {
    const std::string norm = NormalizeSyncAccountEmail(raw_email);
    if (phase != LoginSessionPhase::kVerifyingOwner || verify_gen != generation ||
        norm.empty() || norm != account_email) {
      return false;
    }
    phase = ok ? LoginSessionPhase::kReady : LoginSessionPhase::kCleanupFailed;
    return true;
  }
  bool MarkCleanupFailed(uint64_t expected_gen) {
    if (expected_gen != generation) return false;
    phase = LoginSessionPhase::kCleanupFailed;
    return true;
  }
  uint64_t SignOut() {
    ++generation;
    phase = LoginSessionPhase::kSignedOut;
    account_email.clear();
    return generation;
  }
  uint64_t DisableFeature() { return SignOut(); }
  uint64_t HaltForDeletion() { return SignOut(); }
  bool CancelLogin() {
    if (!is_login_cancellable()) return false;
    SignOut();
    return true;
  }
  std::optional<LoginSessionOperation> StartOp(LoginSessionOpKind kind) {
    if (active_op || phase == LoginSessionPhase::kVerifyingOwner ||
        (kind == LoginSessionOpKind::kSync && !can_export())) {
      return std::nullopt;
    }
    active_op = LoginSessionOperation{++next_op_id, kind, generation,
                                      is_ready() ? account_email : std::string()};
    return active_op;
  }
  std::optional<LoginSessionOperation> CommitLogin(const LoginSessionOperation& op) {
    if (!MatchesOp(op) || op.kind != LoginSessionOpKind::kLogin || op.generation != generation) {
      return std::nullopt;
    }
    active_op->kind = LoginSessionOpKind::kLoginCommitting;
    return active_op;
  }
  bool FinishOp(const LoginSessionOperation& op) {
    if (!MatchesOp(op)) return false;
    active_op.reset();
    return true;
  }
  void ClearActiveOp() { active_op.reset(); }
};

enum class SyncCleanupLevel {
  kNone,
  kTombstonesOnly,
  kFullWipe,
};

enum class SyncFileProbeStatus {
  kExists,
  kNotFound,
  kError,
};

inline constexpr std::string_view kSyncCleanupMarkerTombstonesOnly =
    "tombstones";
inline constexpr std::string_view kSyncCleanupMarkerFullWipe = "full";

// Combines two pending cleanup levels; `kFullWipe` never downgrades to
// `kTombstonesOnly` or `kNone`.
inline SyncCleanupLevel MergeSyncCleanupLevel(SyncCleanupLevel existing,
                                              SyncCleanupLevel requested) {
  if (existing == SyncCleanupLevel::kFullWipe ||
      requested == SyncCleanupLevel::kFullWipe) {
    return SyncCleanupLevel::kFullWipe;
  }
  if (existing == SyncCleanupLevel::kTombstonesOnly ||
      requested == SyncCleanupLevel::kTombstonesOnly) {
    return SyncCleanupLevel::kTombstonesOnly;
  }
  return SyncCleanupLevel::kNone;
}

// Parses on-disk pending cleanup markers. Any stat/probe I/O error returns
// `std::nullopt` (fail-closed so callers never downgrade markers or skip
// cleanup). Helper pending marker or any legacy / unrecognized / unreadable
// existing local marker fails closed to `kFullWipe`.
inline std::optional<SyncCleanupLevel> ParseLocalCleanupPendingMarker(
    SyncFileProbeStatus local_marker,
    bool local_marker_read_ok,
    std::string_view local_marker_content,
    SyncFileProbeStatus helper_marker) {
  if (local_marker == SyncFileProbeStatus::kError ||
      helper_marker == SyncFileProbeStatus::kError) {
    return std::nullopt;
  }
  if (helper_marker == SyncFileProbeStatus::kExists) {
    return SyncCleanupLevel::kFullWipe;
  }
  if (local_marker == SyncFileProbeStatus::kNotFound) {
    return SyncCleanupLevel::kNone;
  }
  if (local_marker_read_ok &&
      sync_policy_detail::TrimAsciiWhitespace(local_marker_content) ==
          kSyncCleanupMarkerTombstonesOnly) {
    return SyncCleanupLevel::kTombstonesOnly;
  }
  return SyncCleanupLevel::kFullWipe;
}

inline std::string_view SerializeLocalCleanupPendingMarker(
    SyncCleanupLevel level) {
  return level == SyncCleanupLevel::kTombstonesOnly
             ? kSyncCleanupMarkerTombstonesOnly
             : kSyncCleanupMarkerFullWipe;
}

// Evaluates required cleanup on owner verification purely by account ownership
// and pending cleanup level (no `any_state_file_exists` short-circuit so
// cross-account `syncTombstones` in `ZanSharedStore` are always cleared even
// when all 3 adapter state files are absent).
inline SyncCleanupLevel ComputeCleanupLevelForOwner(
    bool owner_file_valid,
    std::string_view persisted_owner_email,
    std::string_view current_account_email,
    SyncCleanupLevel pending_level = SyncCleanupLevel::kNone) {
  if (!owner_file_valid || persisted_owner_email.empty() ||
      current_account_email.empty() ||
      !SyncEmailsEqualIgnoreCase(persisted_owner_email,
                                 current_account_email)) {
    return SyncCleanupLevel::kFullWipe;
  }
  return pending_level;
}

// Helper pending marker (`kSyncDirCleanupPendingFile`) may ONLY be deleted by
// owner-verification finalization when this verification round actually
// observed the helper marker present AND executed `kFullWipe` to consume it.
// Otherwise leave it untouched so a concurrent/late helper marker is never lost.
inline bool ShouldDeleteHelperCleanupMarker(
    SyncFileProbeStatus observed_helper_marker,
    SyncCleanupLevel executed_level) {
  return observed_helper_marker == SyncFileProbeStatus::kExists &&
         executed_level == SyncCleanupLevel::kFullWipe;
}

enum class DeleteRemoteOutcome {
  kCommittedFullWipe,
  kSignedOutTombstonesOnly,
  kNotCommitted,
  kProbeErrorFailClosed,
};

// Three-state resolution for `delete-remote` helper completion:
// - Only `kExists` triggers destructive `kCommittedFullWipe`.
// - `kError` fails closed (`kProbeErrorFailClosed`) without deleting local
//   adapter state, blocking export until verified on retry/restart.
// - `kNotFound` with `status_state == "signed_out"` clears tombstones only;
//   otherwise returns `kNotCommitted`.
inline DeleteRemoteOutcome ResolveDeleteRemoteOutcome(
    SyncFileProbeStatus marker_probe,
    std::string_view status_state) {
  if (marker_probe == SyncFileProbeStatus::kExists) {
    return DeleteRemoteOutcome::kCommittedFullWipe;
  }
  if (marker_probe == SyncFileProbeStatus::kError) {
    return DeleteRemoteOutcome::kProbeErrorFailClosed;
  }
  if (status_state == "signed_out") {
    return DeleteRemoteOutcome::kSignedOutTombstonesOnly;
  }
  return DeleteRemoteOutcome::kNotCommitted;
}

inline constexpr int kSyncAdapterWarmupMaxRetries = 3;

inline std::optional<int64_t> ComputeAdapterWarmupDelayMs(int retry_index) {
  if (retry_index < 0 || retry_index >= kSyncAdapterWarmupMaxRetries) {
    return std::nullopt;
  }
  return static_cast<int64_t>(1000) << retry_index;
}

inline bool ShouldApplySyncedScope(bool requested_at_start,
                                   bool inbox_has_scope,
                                   bool current_enabled,
                                   bool cancelled,
                                   uint64_t start_adapter_gen,
                                   uint64_t current_adapter_gen) {
  return requested_at_start && inbox_has_scope && current_enabled &&
         !cancelled && start_adapter_gen > 0 &&
         start_adapter_gen == current_adapter_gen;
}

inline bool ShouldAckHistoryExport(uint64_t in_flight_seq, bool sync_ok,
                                   uint64_t op_gen, uint64_t current_session_gen,
                                   bool shutting_down,
                                   bool permanently_deleted) {
  return in_flight_seq > 0 && sync_ok && op_gen == current_session_gen &&
         !shutting_down && !permanently_deleted;
}

inline SyncStatusInfo ApplyAdapterErrorToStatusView(
    SyncStatusInfo view,
    bool sync_enabled,
    bool has_adapter_error,
    bool cleanup_failed = false) {
  if (cleanup_failed && view.state != "syncing") {
    view.state = "error";
    view.message = "Could not clear local sync state — restart or retry.";
    return view;
  }
  if (sync_enabled && has_adapter_error && view.state != "syncing" &&
      view.state != "paused_reauth" && view.state != "signed_out") {
    view.state = "error";
    view.message = "Local sync state error — sign out and sign in again.";
  }
  return view;
}

inline bool ShouldSkipShutdownFlushForStaleOutbox(uint64_t outbox_built_dirty_seq,
                                                  uint64_t dirty_seq,
                                                  const SyncPrefs& eff,
                                                  bool history_has_pending) {
  const bool has_outbox_scopes =
      eff.tabs || eff.spaces || eff.history || eff.bookmarks || eff.extensions;
  if (outbox_built_dirty_seq != dirty_seq && has_outbox_scopes) return true;
  return eff.history && history_has_pending;
}

namespace sync_policy_detail {

// Matches Chromium `base::TrimWhitespaceASCII` (`kWhitespaceASCII`), including
// `\v` (0x0B) and `\f` (0x0C), so export never emits a wire `space_id` that
// `HasTrimmedNonEmptyString` rejects on import.
inline bool IsAsciiWhitespaceOnly(std::string_view s) {
  for (char ch : s) {
    if (ch != ' ' && ch != '\t' && ch != '\n' && ch != '\v' && ch != '\f' &&
        ch != '\r') {
      return false;
    }
  }
  return true;
}

}  // namespace sync_policy_detail

// Canonical non-empty wire `space_id` representing a Profile's implicit
// Default space (persisted locally as `spaceId: ""` when the Profile has no
// named Spaces). Prefix-escaping real IDs starting with the sentinel makes
// local `spaceId` <-> wire `space_id` a collision-free bijection while
// satisfying `schema.pion`'s non-empty `space_id` invariant.
inline constexpr std::string_view kSyncImplicitDefaultSpaceId =
    "__zan_implicit_default_space__";
inline constexpr std::string_view kSyncEscapedSpaceIdPrefix =
    "__zan_implicit_default_space__:";

inline std::optional<std::string> EncodeSyncPinnedTabSpaceId(
    std::string_view local_space_id) {
  if (!sync_policy_detail::IsValidUtf8(local_space_id)) {
    return std::nullopt;
  }
  if (local_space_id.empty()) {
    return std::string(kSyncImplicitDefaultSpaceId);
  }
  if (sync_policy_detail::IsAsciiWhitespaceOnly(local_space_id)) {
    return std::nullopt;
  }
  if (local_space_id.starts_with(kSyncImplicitDefaultSpaceId)) {
    std::string escaped;
    escaped.reserve(kSyncEscapedSpaceIdPrefix.size() + local_space_id.size());
    escaped.append(kSyncEscapedSpaceIdPrefix);
    escaped.append(local_space_id);
    return escaped;
  }
  return std::string(local_space_id);
}

inline std::optional<std::string> DecodeSyncPinnedTabSpaceId(
    std::string_view wire_space_id) {
  if (!sync_policy_detail::IsValidUtf8(wire_space_id) ||
      sync_policy_detail::IsAsciiWhitespaceOnly(wire_space_id)) {
    return std::nullopt;
  }
  if (wire_space_id == kSyncImplicitDefaultSpaceId) {
    return std::string();
  }
  if (wire_space_id.starts_with(kSyncEscapedSpaceIdPrefix)) {
    const std::string_view rest =
        wire_space_id.substr(kSyncEscapedSpaceIdPrefix.size());
    if (!rest.starts_with(kSyncImplicitDefaultSpaceId)) {
      return std::nullopt;
    }
    return std::string(rest);
  }
  return std::string(wire_space_id);
}

namespace sync_policy_detail {

inline void AppendJsonEscapedString(std::string_view s, std::string* out) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  out->push_back('"');
  for (char ch : s) {
    const unsigned char uc = static_cast<unsigned char>(ch);
    switch (ch) {
      case '"': out->append("\\\""); break;
      case '\\': out->append("\\\\"); break;
      case '\b': out->append("\\b"); break;
      case '\f': out->append("\\f"); break;
      case '\n': out->append("\\n"); break;
      case '\r': out->append("\\r"); break;
      case '\t': out->append("\\t"); break;
      default:
        if (uc < 0x20u) {
          out->append("\\u00");
          out->push_back(kHex[(uc >> 4) & 0xFu]);
          out->push_back(kHex[uc & 0xFu]);
        } else {
          out->push_back(ch);
        }
        break;
    }
  }
  out->push_back('"');
}

}  // namespace sync_policy_detail

// Plain-English, non-PII timeout message for host watchdog kills.
inline std::string FormatSyncTimeoutMessage(int timeout_seconds) {
  if (timeout_seconds > 0) {
    return "Sync timed out after " + std::to_string(timeout_seconds) + "s";
  }
  return "Sync timed out — will try again later.";
}

// Updates a parsed on-disk `SyncStatusInfo` after a host watchdog timeout,
// preserving existing non-secret account/device/timestamp/scope fields and
// keeping `paused_reauth` intact on timed-out re-auth login attempts.
inline SyncStatusInfo BuildSyncTimeoutStatus(const SyncStatusInfo& disk,
                                             std::string_view subcommand,
                                             int timeout_seconds) {
  SyncStatusInfo next = disk;
  next.state = "error";
  next.message = FormatSyncTimeoutMessage(timeout_seconds);
  next.last_error_offline = false;
  return subcommand == "login"
             ? ResolvePostLoginFailureStatus(disk, std::move(next))
             : next;
}

// Serializes `SyncStatusInfo` to canonical `status.json` schema compatible
// with both `sync/pion/core` `parse_status` and `ParseSyncStatusJson`.
// Emits only known non-secret fields; never copies OAuth/auth secret keys.
inline std::string SerializeSyncStatusJson(const SyncStatusInfo& info) {
  const std::string_view state =
      sync_policy_detail::IsValidSyncState(info.state) ? std::string_view(info.state)
                                                       : std::string_view("error");
  const int64_t last_sync_ms = info.last_sync_ms > 0 ? info.last_sync_ms : 0;
  const int64_t next_retry_ms = info.next_retry_ms > 0 ? info.next_retry_ms : 0;
  const int failures = info.consecutive_failures > 0 ? info.consecutive_failures : 0;
  std::string out;
  out.reserve(256);
  out.append("{\"state\":");
  sync_policy_detail::AppendJsonEscapedString(state, &out);
  out.append(",\"message\":");
  sync_policy_detail::AppendJsonEscapedString(info.message, &out);
  out.append(",\"last_sync_ms\":");
  out.append(std::to_string(last_sync_ms));
  out.append(",\"next_retry_ms\":");
  out.append(std::to_string(next_retry_ms));
  out.append(",\"device_id\":");
  sync_policy_detail::AppendJsonEscapedString(info.device_id, &out);
  out.append(",\"pending_changes\":");
  out.append(info.pending_changes ? "true" : "false");
  out.append(",\"consecutive_failures\":");
  out.append(std::to_string(failures));
  out.append(",\"last_error_offline\":");
  out.append(info.last_error_offline ? "true" : "false");
  if (!info.account_email.empty()) {
    out.append(",\"account_email\":");
    sync_policy_detail::AppendJsonEscapedString(info.account_email, &out);
    if (state != "signed_out" && IsValidSyncAvatarFileName(info.avatar_file) &&
        IsValidSyncAvatarSha256(info.avatar_sha256)) {
      out.append(",\"avatar_file\":");
      sync_policy_detail::AppendJsonEscapedString(info.avatar_file, &out);
      out.append(",\"avatar_sha256\":");
      sync_policy_detail::AppendJsonEscapedString(info.avatar_sha256, &out);
    }
  }
  if (!info.synced_scopes.empty()) {
    out.append(",\"synced_scopes\":[");
    for (size_t i = 0; i < info.synced_scopes.size(); ++i) {
      if (i > 0) out.push_back(',');
      sync_policy_detail::AppendJsonEscapedString(info.synced_scopes[i], &out);
    }
    out.push_back(']');
  }
  out.append("}\n");
  return out;
}

// Reads existing `status.json` text, preserves non-secret fields, transitions
// to timeout error state, and returns canonical JSON for atomic persistence.
inline std::string MergeTimeoutIntoStatusJson(std::string_view existing_json,
                                              std::string_view subcommand,
                                              int timeout_seconds,
                                              bool oauth_configured,
                                              bool enabled) {
  const SyncStatusInfo disk =
      ParseSyncStatusJson(existing_json, oauth_configured, enabled);
  return SerializeSyncStatusJson(
      BuildSyncTimeoutStatus(disk, subcommand, timeout_seconds));
}

// Sanitizes a diagnostic token to `[a-z0-9_-]{1,32}` (aligned with
// `sync/pion/src/diag_log.pion` `sanitize_diag_token`).
inline std::string SanitizeSyncDiagToken(std::string_view raw) {
  if (raw.empty()) return "unknown";
  std::string out;
  const size_t limit = raw.size() > 32 ? 32 : raw.size();
  out.reserve(limit);
  for (size_t i = 0; i < limit; ++i) {
    const unsigned char b = static_cast<unsigned char>(raw[i]);
    const bool ok = (b >= 'a' && b <= 'z') || (b >= '0' && b <= '9') ||
                    b == '_' || b == '-';
    out.push_back(ok ? static_cast<char>(b) : '_');
  }
  return out.empty() ? std::string("unknown") : out;
}

// Formats a redacted, zero-PII structured timeout line for `sync.log`
// (exact parity with `sync/pion/src/diag_log.pion` `format_diag_log_line`).
inline std::string FormatSyncTimeoutLogLine(int64_t ts_ms,
                                            std::string_view subcommand,
                                            int64_t dur_ms,
                                            int consecutive_failures) {
  const int64_t safe_ts = ts_ms < 0 ? 0 : ts_ms;
  const int64_t safe_dur = dur_ms < 0 ? 0 : dur_ms;
  const int safe_fail = consecutive_failures < 0 ? 0 : consecutive_failures;
  return std::to_string(safe_ts) +
         " cmd=" + SanitizeSyncDiagToken(subcommand) +
         " stage=timeout outcome=error http=0 count=0 dur_ms=" +
         std::to_string(safe_dur) +
         " failures=" + std::to_string(safe_fail) + "\n";
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_
