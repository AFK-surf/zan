#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CRASH_CONFIG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CRASH_CONFIG_H_

// Pure C++20 crash reporting configuration shared across chrome_elf.dll,
// chrome.dll, macOS Crashpad client, browser overlay, and offline unit tests.
// Intentionally free of //base, PrefService, OpenSSL, and std::min/std::max.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <string_view>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
// Forward-declare instead of including <mach-o/dyld.h>, which pulls in
// <mach-o/loader.h> and pollutes global macros such as PLATFORM_IOS.
extern "C" int _NSGetExecutablePath(char* buf, uint32_t* bufsize);
#endif
#endif

namespace zan {

inline constexpr char kCrashReportingEnabledPref[] =
    "zan.crash_reporting_enabled";
inline constexpr char kCrashOptOutSentinelName[] = "zan_crash_opt_out";
#if defined(_WIN32)
inline constexpr wchar_t kCrashOptOutSentinelNameW[] = L"zan_crash_opt_out";
#endif

struct CrashVersionMeta {
  std::string version;
  std::string engine_version;
  std::string crash_upload_url;
  std::string crash_environment;
};

namespace crash_config_detail {

inline std::string_view TrimAsciiWhitespace(std::string_view input) {
  size_t b = 0, e = input.size();
  while (b < e && (input[b] == ' ' || input[b] == '\t' || input[b] == '\r' || input[b] == '\n')) ++b;
  while (e > b && (input[e - 1] == ' ' || input[e - 1] == '\t' || input[e - 1] == '\r' || input[e - 1] == '\n')) --e;
  return input.substr(b, e - b);
}

inline char ToLowerAscii(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

inline bool EqualsIgnoreCaseAscii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) return false;
  return true;
}

inline bool ContainsIgnoreCaseAscii(std::string_view hay, std::string_view needle) {
  if (needle.empty()) return true;
  if (hay.size() < needle.size()) return false;
  for (size_t i = 0; i + needle.size() <= hay.size(); ++i)
    if (EqualsIgnoreCaseAscii(hay.substr(i, needle.size()), needle)) return true;
  return false;
}

inline bool ContainsWinDrivePath(std::string_view value) {
  for (size_t i = 0; i + 2 < value.size(); ++i) {
    const char c = value[i];
    if (((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) &&
        value[i + 1] == ':' && (value[i + 2] == '\\' || value[i + 2] == '/'))
      return true;
  }
  return false;
}

inline void AppendUtf8Codepoint(uint32_t cp, std::string* out) {
  if (cp <= 0x7Fu) { out->push_back(static_cast<char>(cp)); }
  else if (cp <= 0x7FFu) {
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
    while (pos_ < src_.size() && (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) ++pos_;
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
    uint32_t value = 0;
    for (size_t i = 0; i < 4; ++i) {
      const char ch = src_[pos_ + i];
      uint32_t d = 0;
      if (ch >= '0' && ch <= '9') d = static_cast<uint32_t>(ch - '0');
      else if (ch >= 'a' && ch <= 'f') d = static_cast<uint32_t>(ch - 'a' + 10);
      else if (ch >= 'A' && ch <= 'F') d = static_cast<uint32_t>(ch - 'A' + 10);
      else return false;
      value = (value << 4) | d;
    }
    pos_ += 4;
    *out = value;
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
            if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 2 <= src_.size() &&
                src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
              const size_t saved = pos_;
              pos_ += 2;
              uint32_t low = 0;
              if (ParseHex4(&low) && low >= 0xDC00u && low <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
              } else {
                pos_ = saved;
              }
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
  bool SkipValue(int depth) {
    if (depth > 64) return false;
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
  if (ch == 't' && src_.substr(pos_, 4) == "true") { pos_ += 4; return true; }
  if (ch == 'f' && src_.substr(pos_, 5) == "false") { pos_ += 5; return true; }
  if (ch == 'n' && src_.substr(pos_, 4) == "null") { pos_ += 4; return true; }
  if (ch == '-' || (ch >= '0' && ch <= '9')) {
    if (src_[pos_] == '-') ++pos_;
    if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
    if (src_[pos_] == '0') {
      ++pos_;
      if (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') return false;
    } else { while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_; }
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

 private:
  std::string_view src_;
  size_t pos_ = 0;
};

#if defined(_WIN32)
inline std::string WideToUtf8(std::wstring_view wide) {
  if (wide.empty()) return {};
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  const int w = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), n, nullptr, nullptr);
  if (w <= 0) return {};
  out.resize(static_cast<size_t>(w));
  return out;
}

inline std::wstring Utf8ToWide(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  const int w = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), n);
  if (w <= 0) return {};
  out.resize(static_cast<size_t>(w));
  return out;
}

inline std::string GetEnvVarUtf8(const wchar_t* name) {
  const DWORD len = ::GetEnvironmentVariableW(name, nullptr, 0);
  if (len == 0) return {};
  std::wstring buf(static_cast<size_t>(len), L'\0');
  const DWORD copied = ::GetEnvironmentVariableW(name, buf.data(), len);
  if (copied == 0 || copied >= len) return {};
  buf.resize(static_cast<size_t>(copied));
  return WideToUtf8(buf);
}
#else
inline std::string GetEnvVarUtf8(const char* name) {
  const char* val = std::getenv(name);
  return val ? std::string(val) : std::string();
}
#endif

}  // namespace crash_config_detail

// Parses top-level string fields from `zan-version.json` (nested keys skipped).
inline CrashVersionMeta ParseZanVersionJson(std::string_view json) {
  CrashVersionMeta meta;
  if (json.size() >= 3 && static_cast<unsigned char>(json[0]) == 0xEF &&
      static_cast<unsigned char>(json[1]) == 0xBB && static_cast<unsigned char>(json[2]) == 0xBF) {
    json.remove_prefix(3);
  }
  crash_config_detail::JsonScanner scanner(json);
  if (!scanner.Consume('{')) return meta;
  if (scanner.Consume('}')) return scanner.AtEnd() ? meta : CrashVersionMeta{};
  while (true) {
    std::string key;
    if (!scanner.ParseString(&key) || !scanner.Consume(':')) return CrashVersionMeta{};
    if (scanner.Peek('"')) {
      std::string val;
      if (!scanner.ParseString(&val)) return CrashVersionMeta{};
      if (key == "version") meta.version = std::move(val);
      else if (key == "engineVersion") meta.engine_version = std::move(val);
      else if (key == "crashUploadUrl") meta.crash_upload_url = std::move(val);
      else if (key == "crashEnvironment") meta.crash_environment = std::move(val);
    } else if (!scanner.SkipValue(1)) {
      return CrashVersionMeta{};
    }
    if (scanner.Consume('}')) return scanner.AtEnd() ? meta : CrashVersionMeta{};
    if (!scanner.Consume(',')) return CrashVersionMeta{};
  }
}

// Locates outermost `<App>.app/Contents/Resources/zan-version.json` for main & Helper processes.
inline std::string ResolveMacVersionJsonPathFromExe(std::string_view exe_path) {
  constexpr std::string_view kMarker = ".app/Contents/";
  const size_t pos = exe_path.find(kMarker);
  if (pos == std::string_view::npos) return {};
  return std::string(exe_path.substr(0, pos + kMarker.size())) +
         "Resources/zan-version.json";
}

inline std::string ResolveWinVersionJsonPathFromExeUtf8(std::string_view exe_path) {
  if (exe_path.empty()) return {};
  const size_t sep = exe_path.find_last_of("\\/");
  return (sep == std::string_view::npos ? std::string() : std::string(exe_path.substr(0, sep + 1))) +
         "zan-version.json";
}

#if defined(_WIN32)
inline std::wstring ResolveWinVersionJsonPathFromExeW(std::wstring_view exe_path) {
  if (exe_path.empty()) return {};
  const size_t sep = exe_path.find_last_of(L"\\/");
  return (sep == std::wstring_view::npos ? std::wstring() : std::wstring(exe_path.substr(0, sep + 1))) +
         L"zan-version.json";
}
#endif

// Priority: CHROME_CRASHPAD_SERVER_URL env > zan-version.json crashUploadUrl > "".
inline std::string ResolveCrashUploadUrl(std::string_view env_override,
                                         std::string_view meta_url) {
  const auto env_t = crash_config_detail::TrimAsciiWhitespace(env_override);
  if (!env_t.empty()) return std::string(env_t);
  const auto meta_t = crash_config_detail::TrimAsciiWhitespace(meta_url);
  return meta_t.empty() ? std::string() : std::string(meta_t);
}

inline bool IsTruthyCrashEnv(std::string_view value) {
  const auto t = crash_config_detail::TrimAsciiWhitespace(value);
  return !t.empty() && t != "0";
}

inline bool IsDisableCrashReporterSwitchValue(std::string_view value) {
  const auto t = crash_config_detail::TrimAsciiWhitespace(value);
  return t.empty() || t == "1" || crash_config_detail::EqualsIgnoreCaseAscii(t, "true");
}

inline bool IsDisableCrashReporterArg(std::string_view arg) {
  constexpr std::string_view kFlag = "--disable-crash-reporter";
  if (crash_config_detail::EqualsIgnoreCaseAscii(arg, kFlag)) return true;
  if (arg.size() > kFlag.size() &&
      crash_config_detail::EqualsIgnoreCaseAscii(arg.substr(0, kFlag.size()), kFlag) &&
      arg[kFlag.size()] == '=') {
    return IsDisableCrashReporterSwitchValue(arg.substr(kFlag.size() + 1));
  }
  return false;
}

inline bool IsHeadlessArg(std::string_view arg) {
  if (arg.starts_with("--")) arg.remove_prefix(2);
  else if (arg.starts_with("-")) arg.remove_prefix(1);
  else return false;
  constexpr std::string_view kName = "headless";
  return crash_config_detail::EqualsIgnoreCaseAscii(arg, kName) ||
         (arg.size() > kName.size() && arg[kName.size()] == '=' &&
          crash_config_detail::EqualsIgnoreCaseAscii(arg.substr(0, kName.size()), kName));
}

inline bool CommandLineHasDisableCrashReporter(std::string_view cmdline) {
  size_t i = 0;
  while (i < cmdline.size()) {
    while (i < cmdline.size() && (cmdline[i] == ' ' || cmdline[i] == '\t' || cmdline[i] == '\r' || cmdline[i] == '\n')) ++i;
    if (i >= cmdline.size()) break;
    std::string token;
    bool in_quotes = false;
    while (i < cmdline.size()) {
      const char ch = cmdline[i];
      if (ch == '"') { in_quotes = !in_quotes; ++i; continue; }
      if (!in_quotes && (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n')) break;
      token.push_back(ch);
      ++i;
    }
    if (IsDisableCrashReporterArg(token) || IsHeadlessArg(token)) return true;
  }
  return false;
}

inline bool IsCrashUploadDisabled(std::string_view zan_disable_env,
                                  std::string_view chrome_headless_env,
                                  bool has_disable_switch) {
  return IsTruthyCrashEnv(zan_disable_env) ||
         IsTruthyCrashEnv(chrome_headless_env) || has_disable_switch;
}

inline std::map<std::string, std::string> BuildExtraCrashAnnotations(
    const CrashVersionMeta& meta, std::string_view product_version) {
  std::map<std::string, std::string> annotations;
  annotations["sentry[release]"] = !meta.version.empty()
      ? ("zan@" + meta.version) : ("zan@dev-" + std::string(product_version));
  annotations["sentry[environment]"] =
      meta.crash_environment.empty() ? "dev" : meta.crash_environment;
  if (!product_version.empty()) annotations["sentry[tags][chromium]"] = std::string(product_version);
  if (!meta.engine_version.empty()) annotations["sentry[tags][engine_version]"] = meta.engine_version;
  return annotations;
}

inline bool IsPositionalCrashArg(std::string_view arg) {
  return arg.size() < 2 || arg[0] != '-' || arg[1] != '-';
}

inline bool IsSensitiveCrashSwitch(std::string_view key, std::string_view value) {
  if (key.size() >= 2 && key[0] == '-' && key[1] == '-') key.remove_prefix(2);
  static constexpr std::string_view kSensitiveKeys[] = {
      "user-data-dir", "profile-directory", "disk-cache-dir", "app",
      "proxy-server", "proxy-pac-url", "load-extension", "log-file",
      "breakpad-dump-location", "crash-dumps-dir",
  };
  for (std::string_view sensitive : kSensitiveKeys) {
    if (crash_config_detail::EqualsIgnoreCaseAscii(key, sensitive)) return true;
  }
  return value.find("://") != std::string_view::npos ||
         value.find("\\\\") != std::string_view::npos ||
         crash_config_detail::ContainsIgnoreCaseAscii(value, "/users/") ||
         crash_config_detail::ContainsIgnoreCaseAscii(value, "/home/") ||
         crash_config_detail::ContainsIgnoreCaseAscii(value, "\\users\\") ||
         crash_config_detail::ContainsIgnoreCaseAscii(value, "mailto:") ||
         crash_config_detail::ContainsWinDrivePath(value);
}

// Strips ":param/value" suffixes from comma-separated feature specs.
inline std::string StripFeatureParams(std::string_view features_csv) {
  std::string out;
  out.reserve(features_csv.size());
  bool in_params = false;
  for (char ch : features_csv) {
    if (ch == ',') { in_params = false; out.push_back(ch); }
    else if (ch == ':') { in_params = true; }
    else if (!in_params) { out.push_back(ch); }
  }
  return out;
}

inline bool IsSensitiveCrashFlag(std::string_view flag) {
  if (IsPositionalCrashArg(flag)) return true;
  const std::string_view body = flag.substr(2);
  const size_t eq = body.find('=');
  return eq == std::string_view::npos
      ? IsSensitiveCrashSwitch(body, {})
      : IsSensitiveCrashSwitch(body.substr(0, eq), body.substr(eq + 1));
}

inline std::string CrashOptOutSentinelPath(std::string_view crashpad_dir) {
  if (crashpad_dir.empty()) return {};
  std::string path(crashpad_dir);
  if (path.back() != '/' && path.back() != '\\') path.push_back('/');
  path += kCrashOptOutSentinelName;
  return path;
}

#if defined(_WIN32)
inline std::wstring CrashOptOutSentinelPathW(std::wstring_view crashpad_dir) {
  if (crashpad_dir.empty()) return {};
  std::wstring path(crashpad_dir);
  if (path.back() != L'\\' && path.back() != L'/') path.push_back(L'\\');
  path += kCrashOptOutSentinelNameW;
  return path;
}

inline std::string ReadSmallFileUtf8W(const std::wstring& path) {
  if (path.empty()) return {};
  HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return {};
  constexpr size_t kMaxBytes = 65536;
  std::string out;
  char chunk[4096];
  DWORD bytes_read = 0;
  while (out.size() < kMaxBytes &&
         ::ReadFile(h, chunk, static_cast<DWORD>(sizeof(chunk)), &bytes_read, nullptr) &&
         bytes_read > 0) {
    const size_t rem = kMaxBytes - out.size();
    out.append(chunk, static_cast<size_t>(bytes_read) < rem ? static_cast<size_t>(bytes_read) : rem);
  }
  ::CloseHandle(h);
  return out;
}

inline CrashVersionMeta ReadZanVersionMeta() {
  std::wstring exe_path(1024, L'\0');
  DWORD len = ::GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size()));
  if (len == 0 || len >= exe_path.size()) return {};
  exe_path.resize(static_cast<size_t>(len));
  return ParseZanVersionJson(ReadSmallFileUtf8W(ResolveWinVersionJsonPathFromExeW(exe_path)));
}

inline bool HasCrashOptOutSentinelW(std::wstring_view crashpad_dir) {
  const std::wstring sentinel = CrashOptOutSentinelPathW(crashpad_dir);
  if (sentinel.empty()) return false;
  const DWORD attrs = ::GetFileAttributesW(sentinel.c_str());
  return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

inline bool HasCrashOptOutSentinel(std::string_view crashpad_dir) {
  return HasCrashOptOutSentinelW(crash_config_detail::Utf8ToWide(crashpad_dir));
}

inline bool SyncCrashOptOutSentinelW(std::wstring_view crashpad_dir, bool enabled) {
  const std::wstring sentinel = CrashOptOutSentinelPathW(crashpad_dir);
  if (sentinel.empty()) return false;
  if (enabled) {
    if (::DeleteFileW(sentinel.c_str())) return true;
    const DWORD err = ::GetLastError();
    return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
  }
  ::CreateDirectoryW(std::wstring(crashpad_dir).c_str(), nullptr);
  const std::wstring tmp = sentinel + L".tmp." + std::to_wstring(::GetCurrentProcessId());
  HANDLE h = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  const char marker[] = "opt-out\n";
  constexpr DWORD kMarkerLen = static_cast<DWORD>(sizeof(marker) - 1);
  DWORD written = 0;
  const BOOL wrote = ::WriteFile(h, marker, kMarkerLen, &written, nullptr);
  ::CloseHandle(h);
  if (!wrote || written != kMarkerLen ||
      !::MoveFileExW(tmp.c_str(), sentinel.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    ::DeleteFileW(tmp.c_str());
    return false;
  }
  return true;
}

inline bool SyncCrashOptOutSentinel(std::string_view crashpad_dir, bool enabled) {
  return SyncCrashOptOutSentinelW(crash_config_detail::Utf8ToWide(crashpad_dir), enabled);
}

inline std::string ResolveCrashUploadUrl() {
  const std::string env_url = crash_config_detail::GetEnvVarUtf8(L"CHROME_CRASHPAD_SERVER_URL");
  if (!crash_config_detail::TrimAsciiWhitespace(env_url).empty()) return ResolveCrashUploadUrl(env_url, {});
  return ResolveCrashUploadUrl({}, ReadZanVersionMeta().crash_upload_url);
}

inline bool IsCrashUploadDisabledForCurrentProcess(bool has_disable_switch) {
  return IsCrashUploadDisabled(
      crash_config_detail::GetEnvVarUtf8(L"ZAN_DISABLE_CRASH_UPLOAD"),
      crash_config_detail::GetEnvVarUtf8(L"CHROME_HEADLESS"), has_disable_switch);
}

inline bool IsCrashUploadDisabledForCurrentProcess() {
  const wchar_t* raw_cmd = ::GetCommandLineW();
  const bool has_switch = raw_cmd != nullptr &&
      CommandLineHasDisableCrashReporter(crash_config_detail::WideToUtf8(raw_cmd));
  return IsCrashUploadDisabledForCurrentProcess(has_switch);
}
#else
inline std::string ReadSmallFilePosix(const std::string& path) {
  if (path.empty()) return {};
  const int fd = ::open(path.c_str(), O_RDONLY);
  if (fd < 0) return {};
  constexpr size_t kMaxBytes = 65536;
  std::string out;
  char chunk[4096];
  while (out.size() < kMaxBytes) {
    const ssize_t n = ::read(fd, chunk, sizeof(chunk));
    if (n <= 0) break;
    const size_t rem = kMaxBytes - out.size();
    out.append(chunk, static_cast<size_t>(n) < rem ? static_cast<size_t>(n) : rem);
  }
  ::close(fd);
  return out;
}

inline CrashVersionMeta ReadZanVersionMeta() {
#if defined(__APPLE__)
  uint32_t size = 0;
  ::_NSGetExecutablePath(nullptr, &size);
  if (size == 0 || size > 65536) return {};
  std::string exe_path(size, '\0');
  if (::_NSGetExecutablePath(exe_path.data(), &size) != 0) return {};
  const size_t nul = exe_path.find('\0');
  if (nul != std::string::npos) exe_path.resize(nul);
  return ParseZanVersionJson(ReadSmallFilePosix(ResolveMacVersionJsonPathFromExe(exe_path)));
#else
  return {};
#endif
}

inline bool HasCrashOptOutSentinel(std::string_view crashpad_dir) {
  const std::string sentinel = CrashOptOutSentinelPath(crashpad_dir);
  if (sentinel.empty()) return false;
  struct stat st;
  return ::stat(sentinel.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

inline bool SyncCrashOptOutSentinel(std::string_view crashpad_dir, bool enabled) {
  const std::string sentinel = CrashOptOutSentinelPath(crashpad_dir);
  if (sentinel.empty()) return false;
  if (enabled) return ::unlink(sentinel.c_str()) == 0 || errno == ENOENT;
  ::mkdir(std::string(crashpad_dir).c_str(), 0700);
  static std::atomic<uint64_t> seq{0};
  const std::string tmp = sentinel + ".tmp." + std::to_string(static_cast<long long>(::getpid())) +
                          "." + std::to_string(seq.fetch_add(1, std::memory_order_relaxed));
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
  if (fd < 0) return false;
  constexpr char kMarker[] = "opt-out\n";
  constexpr ssize_t kMarkerLen = static_cast<ssize_t>(sizeof(kMarker) - 1);
  const ssize_t written = ::write(fd, kMarker, static_cast<size_t>(kMarkerLen));
  ::close(fd);
  if (written != kMarkerLen || ::rename(tmp.c_str(), sentinel.c_str()) != 0) {
    ::unlink(tmp.c_str());
    return false;
  }
  return true;
}

inline std::string ResolveCrashUploadUrl() {
  const std::string env_url = crash_config_detail::GetEnvVarUtf8("CHROME_CRASHPAD_SERVER_URL");
  if (!crash_config_detail::TrimAsciiWhitespace(env_url).empty()) return ResolveCrashUploadUrl(env_url, {});
  return ResolveCrashUploadUrl({}, ReadZanVersionMeta().crash_upload_url);
}

inline bool IsCrashUploadDisabledForCurrentProcess(bool has_disable_switch) {
  return IsCrashUploadDisabled(
      crash_config_detail::GetEnvVarUtf8("ZAN_DISABLE_CRASH_UPLOAD"),
      crash_config_detail::GetEnvVarUtf8("CHROME_HEADLESS"), has_disable_switch);
}
#endif

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CRASH_CONFIG_H_
