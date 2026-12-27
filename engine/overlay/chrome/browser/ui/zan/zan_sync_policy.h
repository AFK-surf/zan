#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_

// Pure standard C++20 policy header for Zan optional Google Drive sync
// (PDR-012). Zero Chromium headers, zero OS headers, zero raw pointer members,
// and clean under `-Wunsafe-buffer-usage -Werror` + ASan/UBSan.

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

struct SyncPrefs {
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
  std::string device_id;
  bool pending_changes = false;
  std::vector<std::string> synced_scopes;
};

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
  const size_t dot = profile_id.find('.');
  const std::string_view stem =
      (dot == std::string_view::npos) ? profile_id : profile_id.substr(0, dot);
  if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") {
    return {};
  }
  if (stem.size() == 4 &&
      (stem.substr(0, 3) == "com" || stem.substr(0, 3) == "lpt") &&
      stem[3] >= '1' && stem[3] <= '9') {
    return {};
  }
  return std::string(profile_id);
}

// Resolves `<user_data_dir>/sync/profiles/<validated_profile>`. Returns empty
// string if `user_data_dir_raw` is empty or `profile_id` is invalid.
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
  const bool ok = sync_policy_detail::ForEachObjectField(sc, [&](const std::string& key) -> bool {
    if (key == "state" && sc.Peek('"')) { has_state = true; return sc.ParseString(&raw_state); }
    if (key == "message" && sc.Peek('"')) return sc.ParseString(&raw_message);
    if (key == "account_email" && sc.Peek('"')) return sc.ParseString(&info.account_email);
    if (key == "device_id" && sc.Peek('"')) return sc.ParseString(&info.device_id);
    if (key == "last_sync_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &info.last_sync_ms, 1);
    if (key == "next_retry_ms") return sync_policy_detail::ParseNonNegInt64OrSkip(sc, &info.next_retry_ms, 1);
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
          if (ShouldSyncUrl(tab.url)) {
            if (!tab.favicon_url.empty() && !ShouldSyncUrl(tab.favicon_url)) tab.favicon_url.clear();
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
         subcommand == "delete-remote" || subcommand == "status";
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
  return 30;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_POLICY_H_
