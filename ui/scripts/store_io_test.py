#!/usr/bin/env python3
"""Production C++20 file-IO regression tests for ZanSharedStore.

Compiles and runs the REAL production file-IO functions extracted verbatim from
`zan_shared_store.cc` (`GetFileIdentityOnIo`, `EnsureGlobalLoadedOnIo`,
`EnsureProfileLoadedOnIo`, `WriteGlobalOnIo`, `WriteProfileOnIo`,
`DeleteProfileOnIo`, `ReconcileOrphanedProfilesOnIo`, and helpers) under
`-Wall -Wextra -Werror` (and ASan/UBSan on macOS/Linux) against real OS
filesystem syscalls (POSIX `open`/`stat`/`unlink`/`opendir` on macOS/Linux;
Win32 `CreateFileW`/`GetFileInformationByHandle`/`DeleteFileW`/`FindFirstFileExW`
on Windows).
"""

import re
import sys

import chromium_test_stubs as stubs
from cpp_host_harness import REPO_ROOT as ROOT, ZAN_DIR, compile_and_run, extract_slice as take

STORE_SRC = (ZAN_DIR / "zan_shared_store.cc").read_text(encoding="utf-8")
SYNCDATA_SRC = (ZAN_DIR / "zan_sync_data.cc").read_text(encoding="utf-8")
BOOST_SRC = (ZAN_DIR / "zan_boost_manager.cc").read_text(encoding="utf-8")
BOOST_HEADER = (ZAN_DIR / "zan_boost_manager.h").read_text(encoding="utf-8")
SIDEBAR_SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
SIDEBAR_CHANGE_CB_BODY = (
    SIDEBAR_SRC.split(
        "shared_store_subscription_ = store->RegisterChangeCallback(", 1
    )[1]
    .split("const base::DictValue& payload) {", 1)[1]
    .split("\n              },", 1)[0]
)


def space_reply(name):
    return take(
        STORE_SRC[STORE_SRC.index(f"void ZanSharedStore::{name}(") :],
        "          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,",
        "          base::Unretained(this), origin_id, std::move(callback)));",
    ).rstrip().rstrip(",")


HARNESS_CODE = (
    stubs.STD_INCLUDES
    + r"""#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_live_folder_sync_policy.h"
#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include <atomic>
#include <cctype>
#include <climits>
#include <filesystem>
#include <fstream>
#include <sstream>
#if defined(_WIN32)
#define ZAN_BUILDFLAG_IS_WIN 1
#define ZAN_BUILDFLAG_IS_MAC 0
#include <windows.h>
#else
#define ZAN_BUILDFLAG_IS_WIN 0
#define ZAN_BUILDFLAG_IS_MAC 1
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define BUILDFLAG(flag) ZAN_BUILDFLAG_##flag

#if defined(_WIN32)
#define FILE_PATH_LITERAL(x) L##x
#else
#define FILE_PATH_LITERAL(x) x
#endif

using std::string;

""" + stubs.EXPECT + r"""
namespace {
string ReadFileText(const std::filesystem::path& p) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return string();
  return string((std::istreambuf_iterator<char>(f)),
                std::istreambuf_iterator<char>());
}
}  // namespace

namespace base {
template <class K, class V>
using flat_map = std::map<K, V>;

struct DictValue;
struct ListValue;

struct Value {
  enum class Kind { kNone, kBool, kNumber, kString, kDict, kList };
  Kind kind = Kind::kNone;
  bool bool_val = false;
  double num_val = 0.0;
  string str_val;
  std::shared_ptr<DictValue> dict_val;
  std::shared_ptr<ListValue> list_val;

  Value() = default;
  Value(bool b) : kind(Kind::kBool), bool_val(b) {}
  Value(double n) : kind(Kind::kNumber), num_val(n) {}
  Value(int n) : kind(Kind::kNumber), num_val(static_cast<double>(n)) {}
  Value(string s) : kind(Kind::kString), str_val(std::move(s)) {}
  Value(const char* s) : Value(string(s)) {}
  Value(const DictValue& d);
  Value(DictValue&& d);
  Value(const ListValue& l);
  Value(ListValue&& l);

  bool is_none() const { return kind == Kind::kNone; }
  bool is_bool() const { return kind == Kind::kBool; }
  bool is_double() const { return kind == Kind::kNumber; }
  bool is_int() const { return false; }
  bool is_dict() const { return kind == Kind::kDict; }
  bool is_list() const { return kind == Kind::kList; }
  double GetDouble() const { return num_val; }
  std::optional<bool> GetIfBool() const { return kind == Kind::kBool ? std::optional<bool>(bool_val) : std::nullopt; }
  std::optional<double> GetIfDouble() const {
    return kind == Kind::kNumber ? std::optional<double>(num_val) : std::nullopt;
  }
  const string* GetIfString() const { return kind == Kind::kString ? &str_val : nullptr; }
  DictValue& GetDict() { return *GetIfDict(); }
  const DictValue& GetDict() const { return *GetIfDict(); }
  DictValue* GetIfDict() { return kind == Kind::kDict ? dict_val.get() : nullptr; }
  const DictValue* GetIfDict() const { return kind == Kind::kDict ? dict_val.get() : nullptr; }
  ListValue* GetIfList() { return kind == Kind::kList ? list_val.get() : nullptr; }
  const ListValue* GetIfList() const { return kind == Kind::kList ? list_val.get() : nullptr; }
  Value Clone() const;
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  Value* Find(std::string_view k) {
    auto it = find(string(k));
    return it == std::map<string, Value>::end() ? nullptr : &it->second;
  }
  const Value* Find(std::string_view k) const {
    auto it = find(string(k));
    return it == std::map<string, Value>::end() ? nullptr : &it->second;
  }
  std::optional<bool> FindBool(std::string_view k) const {
    const Value* v = Find(k); return v ? v->GetIfBool() : std::nullopt;
  }
  std::optional<int> FindInt(std::string_view k) const {
    auto n = FindDouble(k);
    if (n && *n >= INT_MIN && *n <= INT_MAX && *n == static_cast<int>(*n))
      return static_cast<int>(*n);
    return std::nullopt;
  }
  std::optional<double> FindDouble(std::string_view k) const {
    const Value* v = Find(k); return v ? v->GetIfDouble() : std::nullopt;
  }
  struct Iter {
    std::map<string, Value>::iterator it;
    bool operator!=(const Iter& o) const { return it != o.it; }
    Iter& operator++() { ++it; return *this; }
    std::pair<const string&, Value&> operator*() const { return {it->first, it->second}; }
  };
  Iter begin() { return Iter{std::map<string, Value>::begin()}; }
  Iter end() { return Iter{std::map<string, Value>::end()}; }
  struct ConstIter {
    std::map<string, Value>::const_iterator it;
    bool operator!=(const ConstIter& o) const { return it != o.it; }
    ConstIter& operator++() { ++it; return *this; }
    std::pair<const string&, const Value&> operator*() const { return {it->first, it->second}; }
  };
  ConstIter begin() const { return ConstIter{std::map<string, Value>::begin()}; }
  ConstIter end() const { return ConstIter{std::map<string, Value>::end()}; }
  const string* FindString(std::string_view k) const {
    const Value* v = Find(k); return v ? v->GetIfString() : nullptr;
  }
  ListValue* FindList(std::string_view k) { Value* v = Find(k); return v ? v->GetIfList() : nullptr; }
  const ListValue* FindList(std::string_view k) const { const Value* v = Find(k); return v ? v->GetIfList() : nullptr; }
  DictValue* FindDict(std::string_view k) { Value* v = Find(k); return v ? v->GetIfDict() : nullptr; }
  const DictValue* FindDict(std::string_view k) const { const Value* v = Find(k); return v ? v->GetIfDict() : nullptr; }
  void Set(std::string_view k, Value v) { insert_or_assign(string(k), std::move(v)); }
  void Remove(std::string_view k) { erase(string(k)); }
  std::optional<Value> Extract(const string& k);
  DictValue Clone() const {
    DictValue out;
    for (const auto& [k, v] : *this) out.Set(k, v.Clone());
    return out;
  }
};

struct ListValue : std::vector<Value> {
  using std::vector<Value>::vector;
  void Append(Value v) { push_back(std::move(v)); }
  void Insert(const_iterator pos, Value v) { insert(pos, std::move(v)); }
  ListValue Clone() const {
    ListValue out;
    for (const auto& v : *this) out.Append(v.Clone());
    return out;
  }
};

std::optional<Value> DictValue::Extract(const string& k) {
  auto it = find(k);
  if (it == std::map<string, Value>::end()) return std::nullopt;
  Value out = std::move(it->second);
  erase(it);
  return out;
}

Value::Value(const DictValue& d)
    : kind(Kind::kDict), dict_val(std::make_shared<DictValue>(d.Clone())) {}
Value::Value(DictValue&& d)
    : kind(Kind::kDict), dict_val(std::make_shared<DictValue>(std::move(d))) {}
Value::Value(const ListValue& l)
    : kind(Kind::kList), list_val(std::make_shared<ListValue>(l.Clone())) {}
Value::Value(ListValue&& l)
    : kind(Kind::kList), list_val(std::make_shared<ListValue>(std::move(l))) {}

Value Value::Clone() const {
  switch (kind) {
    case Kind::kNone: return Value();
    case Kind::kBool: return Value(bool_val);
    case Kind::kNumber: return Value(num_val);
    case Kind::kString: return Value(str_val);
    case Kind::kDict: return Value(dict_val->Clone());
    case Kind::kList: return Value(list_val->Clone());
  }
  return Value();
}

string EscapeJson(const string& s) {
  string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default: out.push_back(static_cast<char>(c)); break;
    }
  }
  out.push_back('"');
  return out;
}

void SerializeValue(const Value& v, string& out) {
  switch (v.kind) {
    case Value::Kind::kNone: out += "null"; break;
    case Value::Kind::kBool: out += v.bool_val ? "true" : "false"; break;
    case Value::Kind::kNumber: {
      if (v.num_val >= -9007199254740991.0 && v.num_val <= 9007199254740991.0 &&
          static_cast<double>(static_cast<int64_t>(v.num_val)) == v.num_val) {
        out += std::to_string(static_cast<int64_t>(v.num_val));
      } else {
        std::ostringstream oss;
        oss << v.num_val;
        out += oss.str();
      }
      break;
    }
    case Value::Kind::kString: out += EscapeJson(v.str_val); break;
    case Value::Kind::kList:
      out.push_back('[');
      for (size_t i = 0; i < v.list_val->size(); ++i) {
        if (i > 0) out.push_back(',');
        SerializeValue((*v.list_val)[i], out);
      }
      out.push_back(']');
      break;
    case Value::Kind::kDict:
      out.push_back('{');
      bool first = true;
      for (const auto& [k, val] : *v.dict_val) {
        if (!first) out.push_back(',');
        first = false;
        out += EscapeJson(k);
        out.push_back(':');
        SerializeValue(val, out);
      }
      out.push_back('}');
      break;
  }
}

std::string NumberToString(uint64_t n) { return std::to_string(n); }
std::optional<string> WriteJson(const DictValue& d) {
  string out; SerializeValue(Value(d), out); return out;
}

class MiniJsonParser {
 public:
  explicit MiniJsonParser(const string& src) : s_(src) {}
  std::optional<Value> ParseRoot() {
    SkipWs(); auto v = ParseValue();
    if (!v) return std::nullopt;
    SkipWs(); return pos_ == s_.size() ? v : std::nullopt;
  }

 private:
  void SkipWs() {
    while (pos_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[pos_]))) ++pos_;
  }

  std::optional<string> ParseString() {
    if (pos_ >= s_.size() || s_[pos_] != '"') return std::nullopt;
    ++pos_;
    string out;
    while (pos_ < s_.size()) {
      char c = s_[pos_++];
      if (c == '"') return out;
      if (c == '\\') {
        if (pos_ >= s_.size()) return std::nullopt;
        char e = s_[pos_++];
        switch (e) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          default: out.push_back(e); break;
        }
      } else {
        out.push_back(c);
      }
    }
    return std::nullopt;
  }

  std::optional<Value> ParseValue() {
    SkipWs();
    if (pos_ >= s_.size()) return std::nullopt;
    char c = s_[pos_];
    if (c == '"') {
      auto str = ParseString();
      return str ? std::optional<Value>(Value(std::move(*str))) : std::nullopt;
    }
    if (c == '{') {
      ++pos_; DictValue d; SkipWs();
      if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return Value(std::move(d)); }
      while (pos_ < s_.size()) {
        SkipWs(); auto key = ParseString();
        if (!key) return std::nullopt;
        SkipWs();
        if (pos_ >= s_.size() || s_[pos_] != ':') return std::nullopt;
        ++pos_; auto val = ParseValue();
        if (!val) return std::nullopt;
        d.Set(std::move(*key), std::move(*val)); SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return Value(std::move(d)); }
        return std::nullopt;
      }
      return std::nullopt;
    }
    if (c == '[') {
      ++pos_;
      ListValue l;
      SkipWs();
      if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return Value(std::move(l)); }
      while (pos_ < s_.size()) {
        auto val = ParseValue();
        if (!val) return std::nullopt;
        l.Append(std::move(*val));
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ',') { ++pos_; continue; }
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return Value(std::move(l)); }
        return std::nullopt;
      }
      return std::nullopt;
    }
    if (s_.compare(pos_, 4, "true") == 0) { pos_ += 4; return Value(true); }
    if (s_.compare(pos_, 5, "false") == 0) { pos_ += 5; return Value(false); }
    if (s_.compare(pos_, 4, "null") == 0) { pos_ += 4; return Value(); }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      size_t start = pos_;
      if (s_[pos_] == '-') ++pos_;
      while (pos_ < s_.size() &&
             (std::isdigit(static_cast<unsigned char>(s_[pos_])) || s_[pos_] == '.')) {
        ++pos_;
      }
      return Value(std::stod(s_.substr(start, pos_ - start)));
    }
    return std::nullopt;
  }

  const string& s_;
  size_t pos_ = 0;
};

constexpr int JSON_PARSE_RFC = 0;
struct JSONReader {
  static std::optional<DictValue> ReadDict(const string& raw, int) {
    MiniJsonParser p(raw);
    auto v = p.ParseRoot();
    if (!v || !v->GetIfDict()) return std::nullopt;
    return v->GetIfDict()->Clone();
  }
};

struct FilePath {
#if defined(_WIN32)
  using StringType = std::wstring;
#else
  using StringType = std::string;
#endif
  std::filesystem::path p;
  FilePath() = default;
  explicit FilePath(std::filesystem::path x) : p(std::move(x)) {}
  bool empty() const { return p.empty(); }
  bool operator!=(const FilePath& o) const { return p != o.p; }
  FilePath AppendASCII(const string& s) const { return FilePath(p / s); }
  FilePath DirName() const { return FilePath(p.parent_path()); }
  FilePath BaseName() const { return FilePath(p.filename()); }
  FilePath RemoveExtension() const { auto c = p; c.replace_extension(); return FilePath(std::move(c)); }
  string AsUTF8Unsafe() const { return p.string(); }
  StringType value() const { return p.native(); }
  StringType FinalExtension() const { return p.extension().native(); }
};

class File {
 public:
  enum Flags : uint32_t { FLAG_OPEN = 1 << 0, FLAG_READ = 1 << 1 };
  enum Error {
    FILE_OK = 0, FILE_ERROR_FAILED = -1, FILE_ERROR_NOT_FOUND = -4,
    FILE_ERROR_ACCESS_DENIED = -5, FILE_ERROR_NOT_A_DIRECTORY = -11,
  };
  File(const FilePath& path, uint32_t) {
#if defined(_WIN32)
    handle_ = ::CreateFileW(
        path.value().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      DWORD e = ::GetLastError();
      error_ = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? FILE_ERROR_NOT_FOUND
               : (e == ERROR_ACCESS_DENIED ? FILE_ERROR_ACCESS_DENIED : FILE_ERROR_FAILED);
    }
#else
    fd_ = ::open(path.value().c_str(), O_RDONLY);
    if (fd_ < 0) {
      error_ = (errno == ENOENT) ? FILE_ERROR_NOT_FOUND
               : (errno == EACCES || errno == EPERM) ? FILE_ERROR_ACCESS_DENIED
               : (errno == ENOTDIR) ? FILE_ERROR_NOT_A_DIRECTORY : FILE_ERROR_FAILED;
    }
#endif
  }
  ~File() { Close(); }
  bool IsValid() const {
#if defined(_WIN32)
    return handle_ != INVALID_HANDLE_VALUE;
#else
    return fd_ >= 0;
#endif
  }
  Error error_details() const { return error_; }
#if defined(_WIN32)
  HANDLE GetPlatformFile() const { return handle_; }
#endif
  void Close() {
#if defined(_WIN32)
    if (handle_ != INVALID_HANDLE_VALUE) { ::CloseHandle(handle_); handle_ = INVALID_HANDLE_VALUE; }
#else
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
#endif
  }
 private:
#if defined(_WIN32)
  HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
  int fd_ = -1;
#endif
  Error error_ = FILE_OK;
};

bool CreateDirectory(const FilePath& p) { std::error_code e; std::filesystem::create_directories(p.p, e); return !e; }
enum TrimPositions { TRIM_ALL = 3 };
bool IsStringUTF8(std::string_view) { return true; }
std::string_view TrimWhitespaceASCII(std::string_view s, int) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

inline int g_write_call_count = 0;
inline int g_fail_write_on_call = 0;
inline int g_fail_writes_from_call = 0;
inline std::atomic<bool>* g_cancel_on_first_write = nullptr;
struct NullLogStream { template <class T> NullLogStream& operator<<(const T&) { return *this; } };
#define LOG(level) ::base::NullLogStream()

struct ImportantFileWriter {
  static bool WriteFileAtomically(const FilePath& p, string content) {
    ++g_write_call_count;
    if ((g_fail_write_on_call > 0 && g_write_call_count == g_fail_write_on_call) ||
        (g_fail_writes_from_call > 0 && g_write_call_count >= g_fail_writes_from_call)) return false;
    std::ofstream f(p.p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (f.good() && g_cancel_on_first_write && g_write_call_count == 1)
      g_cancel_on_first_write->store(true, std::memory_order_release);
    return f.good();
  }
};

bool ReadFileToStringWithMaxSize(const FilePath& path, string* raw, size_t max_size) {
#if !defined(_WIN32)
  struct stat st {};
  if (::stat(path.value().c_str(), &st) != 0 || S_ISDIR(st.st_mode)) return false;
#endif
  std::ifstream f(path.p, std::ios::binary);
  if (!f) return false;
  string data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (f.bad() || data.size() > max_size) return false;
  *raw = std::move(data);
  return true;
}

bool DeleteFile(const FilePath& path) {
#if defined(_WIN32)
  if (::DeleteFileW(path.value().c_str())) return true;
  DWORD err = ::GetLastError();
  return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
#else
  if (::unlink(path.value().c_str()) == 0) return true;
  return errno == ENOENT;
#endif
}

struct FileEnumerator {
  enum FileType { FILES = 1 << 0 };
  enum class FolderSearchPolicy { MATCH_ONLY };
  enum class ErrorPolicy { STOP_ENUMERATION };
  std::vector<FilePath> entries;
  size_t idx = 0;
  File::Error err = File::FILE_OK;
  FileEnumerator(const FilePath& dir, bool, int, const FilePath::StringType& pattern,
                 FolderSearchPolicy, ErrorPolicy) {
#if defined(_WIN32)
    std::wstring search = dir.value();
    if (!search.empty() && search.back() != L'\\' && search.back() != L'/') search.push_back(L'\\');
    search += pattern.empty() ? L"*" : pattern;
    WIN32_FIND_DATAW fd{};
    HANDLE h = ::FindFirstFileExW(search.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
    if (h == INVALID_HANDLE_VALUE) {
      DWORD e = ::GetLastError();
      err = (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? File::FILE_ERROR_NOT_FOUND
            : (e == ERROR_ACCESS_DENIED ? File::FILE_ERROR_ACCESS_DENIED : File::FILE_ERROR_FAILED);
      return;
    }
    do {
      std::wstring name = fd.cFileName;
      if (name == L"." || name == L".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
      entries.emplace_back(dir.p / name);
    } while (::FindNextFileW(h, &fd));
    DWORD e = ::GetLastError();
    ::FindClose(h);
    if (e != ERROR_NO_MORE_FILES)
      err = (e == ERROR_ACCESS_DENIED) ? File::FILE_ERROR_ACCESS_DENIED : File::FILE_ERROR_FAILED;
#else
    (void)pattern;
    DIR* d = ::opendir(dir.value().c_str());
    if (!d) {
      err = (errno == ENOENT) ? File::FILE_ERROR_NOT_FOUND
            : (errno == EACCES || errno == EPERM) ? File::FILE_ERROR_ACCESS_DENIED
            : (errno == ENOTDIR) ? File::FILE_ERROR_NOT_A_DIRECTORY : File::FILE_ERROR_FAILED;
      return;
    }
    while (struct dirent* ent = ::readdir(d)) {
      string name = ent->d_name;
      if (name == "." || name == "..") continue;
      auto full = dir.p / name;
      struct stat st {};
      if (::stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) entries.emplace_back(std::move(full));
    }
    ::closedir(d);
#endif
  }
  FilePath Next() { return idx < entries.size() ? entries[idx++] : FilePath(); }
  File::Error GetError() const { return err; }
};
}  // namespace base

"""
    + take(STORE_SRC, "#if BUILDFLAG(IS_WIN)\n", "namespace zan {")
    + r"""
namespace zan {
constexpr size_t kMaxStateFileBytes = 8 * 1024 * 1024;
constexpr size_t kMaxFavoritesPerProfile = 12;
constexpr size_t kMaxArchivedTabsPerProfile = 200;
"""
    + take(STORE_SRC, "bool WriteJsonAtomicallyOnIo(", "}  // namespace\n")
    + r"""
struct ZanSharedStore {
  enum class FileStatus { kOk, kNotFound, kError };
  struct IoWriteResult {
    bool ok = false;
    bool wrote_profile = false;
    string error;
    base::DictValue effective_patch;
    bool global_updated = false;
    bool resync_needed = false;
    bool left_changed = false;
    base::DictValue updated_global_patch;
    base::DictValue deleted_snapshot;
    base::DictValue restored_profile_patch;
    string restored_profile_id;
  };
  struct ChangeCollector {
    std::vector<std::pair<uintptr_t, base::DictValue>> events;
    void Notify(uintptr_t origin, const base::DictValue& ev) {
      events.emplace_back(origin, ev.Clone());
    }
  };
  struct CallbackRecord {
    bool called = false;
    bool ok = false;
    uint64_t version = 0;
    string error;
    base::DictValue applied;
  };
  struct WriteCallback {
    std::shared_ptr<CallbackRecord> rec = std::make_shared<CallbackRecord>();
    void Run(bool o, uint64_t v, string e, base::DictValue a) {
      rec->called = true;
      rec->ok = o;
      rec->version = v;
      rec->error = std::move(e);
      rec->applied = std::move(a);
    }
  };

  uint64_t version_ = 0; ChangeCollector change_callbacks_; bool io_global_loaded_ = false; uint64_t io_sync_rev_ = 0, io_invalidated_rev_ = 0; std::map<std::pair<string, string>, uint64_t> io_col_sync_rev_; std::map<string, uint64_t> io_profile_deleted_rev_; FileStatus io_global_status_ = FileStatus::kNotFound;
  base::DictValue io_global_;
  base::flat_map<string, FileStatus> io_profile_status_;
  base::flat_map<string, base::DictValue> io_profiles_;

  void TellIfLeftChanged(uintptr_t origin_id, const IoWriteResult& res);
  static bool IsSafeProfileId(const string& profile_id);
  void EnsureGlobalLoadedOnIo(const base::FilePath& root);
  void EnsureProfileLoadedOnIo(const base::FilePath& root, const string& profile_id);
  IoWriteResult WriteGlobalOnIo(base::FilePath root, base::DictValue patch);
  IoWriteResult WriteProfileOnIo(base::FilePath root, string profile_id, base::DictValue patch);
  IoWriteResult DeleteSpaceOnIo(base::FilePath root, string space_id);
  IoWriteResult RestoreSpaceOnIo(base::FilePath root, base::DictValue snapshot);
  IoWriteResult SetSpaceProfileOnIo(base::FilePath root, string space_id, string profile_id);
  IoWriteResult MoveSpaceIntoFolderOnIo(base::FilePath root, string space_id, string to_space_id, string folder_id);
  IoWriteResult DeleteFolderOnIo(base::FilePath root, string profile_id, string folder_id, bool only_if_empty);
  IoWriteResult RestoreFolderOnIo(base::FilePath root, string profile_id, base::DictValue snapshot);
  IoWriteResult MergeSyncedSpacesOnIo(base::FilePath root, string profile_id, base::DictValue incoming, std::shared_ptr<std::atomic<bool>> cancel_flag, std::optional<uint64_t> export_sync_rev = std::nullopt, std::map<string, int64_t> owned_space_min_ts = {});
  IoWriteResult ClearSyncTombstonesOnIo(base::FilePath root, string profile_id);
  bool CommitProfileOnIo(const base::FilePath& root, const string& profile_id, base::DictValue candidate, string* error); void BumpSyncRevOnIo(std::string_view scope, std::string_view col); void RollbackProfileOnIo(const base::FilePath& root, const string& profile_id, FileStatus prev_status, const base::DictValue* prev_prof, const char* op_name, IoWriteResult* out);
  void OnFolderWriteDone(string profile_id, uintptr_t origin_id, WriteCallback callback, IoWriteResult result);
  IoWriteResult DeleteProfileOnIo(base::FilePath root, string profile_id, string fallback_profile_id);
  IoWriteResult ReconcileOrphanedProfilesOnIo(base::FilePath root, std::set<string> live_profile_ids, string fallback_profile_id);

  std::shared_ptr<CallbackRecord> DispatchWriteReply(string pid, IoWriteResult res) {
    auto global = """
    + take(
        STORE_SRC[STORE_SRC.index("void ZanSharedStore::WriteGlobal(") :],
        "          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,",
        "          base::Unretained(this), origin_id, std::move(callback)));",
    ).rstrip().rstrip(",")
    + r""";
    auto profile = """
    + take(
        STORE_SRC[STORE_SRC.index("void ZanSharedStore::WriteProfile(") :],
        "          [](ZanSharedStore* self, std::string pid, uintptr_t origin,",
        "          base::Unretained(this), profile_id, origin_id, std::move(callback)));",
    ).rstrip().rstrip(",")
    + r""";
    WriteCallback cb;
    auto rec = cb.rec;
    if (pid.empty()) global(this, 1, std::move(cb), std::move(res));
    else profile(this, std::move(pid), 1, std::move(cb), std::move(res));
    return rec;
  }

  std::shared_ptr<CallbackRecord> DispatchDeleteReply(string pid,
                                                      uintptr_t origin,
                                                      bool permanent,
                                                      IoWriteResult res) {
    auto fn = """
    + take(
        STORE_SRC,
        "          [](ZanSharedStore* self, std::string pid, uintptr_t origin,\n             bool permanent,",
        "          base::Unretained(this), profile_id, origin_id,",
    ).rstrip().rstrip(",")
    + r""";
    WriteCallback cb;
    auto rec = cb.rec;
    fn(this, std::move(pid), origin, permanent, std::move(cb), std::move(res));
    return rec;
  }

  // (the reply of the Space write named, to a store's own events)
  std::shared_ptr<CallbackRecord> DispatchSpaceReply(const string& name, IoWriteResult res) {
    auto restore = """
    + space_reply("RestoreSpace") + r""";
    auto profile = """
    + space_reply("SetSpaceProfile") + r""";
    auto folder = """
    + space_reply("MoveSpaceIntoFolder") + r""";
    WriteCallback cb;
    auto rec = cb.rec;
    if (name == "RestoreSpace") restore(this, 1, std::move(cb), std::move(res));
    else if (name == "SetSpaceProfile") profile(this, 1, std::move(cb), std::move(res));
    else folder(this, 1, std::move(cb), std::move(res));
    return rec;
  }

  std::shared_ptr<CallbackRecord> DispatchReconcileReply(uintptr_t origin,
                                                         IoWriteResult res) {
    auto fn = """
    + take(
        STORE_SRC[STORE_SRC.index("void ZanSharedStore::ReconcileOrphanedProfiles(") :],
        "          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,",
        "          base::Unretained(this), origin_id, std::move(callback)));",
    ).rstrip().rstrip(",")
    + r""";
    WriteCallback cb;
    auto rec = cb.rec;
    fn(this, origin, std::move(cb), std::move(res));
    return rec;
  }
};
"""
    + take(STORE_SRC, "void ZanSharedStore::TellIfLeftChanged(", "void ZanSharedStore::RestoreSpace(")
    + take(STORE_SRC, "bool ZanSharedStore::IsSafeProfileId(", "const char* ZanSharedStore::StatusToString")
    + take(STORE_SRC, "void ZanSharedStore::EnsureGlobalLoadedOnIo(", "ZanSharedStore::IoReadResult ZanSharedStore::ReadOnIo(")
    + take(STORE_SRC, "ZanSharedStore::IoWriteResult ZanSharedStore::WriteGlobalOnIo(", "void ZanSharedStore::ReadState(")
    + r"""
}  // namespace zan
namespace zan::sync_data_test {
"""
    + take(SYNCDATA_SRC, "constexpr double kMaxExactJsonInt =", "}  // namespace\n\nSyncStoreSnapshotInput")
    + take(SYNCDATA_SRC, "void ApplyCanonicalString(", "}  // namespace\n\nstd::optional<base::DictValue> PrepareSync")
    + take(SYNCDATA_SRC, "std::optional<base::DictValue> PrepareSyncInboxSpacesPatch(", "}  // namespace zan")
    + r"""
}  // namespace zan::sync_data_test

using D = base::DictValue;
using L = base::ListValue;
using Store = zan::ZanSharedStore;

namespace base {
template <class T>
using WeakPtr = T*;
}

struct ProfileAttributesEntry {
  bool IsOmitted() const { return false; }
  base::FilePath GetPath() const { return base::FilePath(); }
};
struct ProfileManager {};
struct BrowserProcessStub {
  ProfileManager* profile_manager() { return nullptr; }
};
static BrowserProcessStub* g_browser_process = nullptr;
static ProfileAttributesEntry* FindProfileEntryById(ProfileManager*, const std::string&) { return nullptr; }
static bool IsProfileDirectoryMarkedForDeletion(const base::FilePath&) { return false; }
struct MigrationGateStub {
  void MarkDeleting(const std::string&) {}
  void ResetProfile(const std::string&) {}
};
static MigrationGateStub& GlobalProfileMigrationGate() {
  static MigrationGateStub g;
  return g;
}

struct DualHostStandIn {
  struct Placement { std::string space_id; };
  // (`closes`: a tab closed by it takes the window, and this with it)
  bool closes = false;
  DualHostStandIn* live = this;
  void MayClose() { if (closes) live = nullptr; }
  void OnSpaceLeftProfile(const base::DictValue&, bool, uint64_t = 0) {} void OnProfileDeletedPinCleanup(const std::string&, bool) {}
  void OnSpaceIntoFolder(const base::DictValue&) { MayClose(); }
  void OnSpaceOutOfFolder(const base::DictValue&, bool) { MayClose(); }
  struct ShellView { void DismissActionToast() {} };
  ShellView* shell_view_ = nullptr;
  int events = 0;
  int rejects = 0;
  int resolves = 0;
  std::string active_profile_id_ = "Default";
  std::string active_space_id_;
  base::ListValue cached_spaces_;
  base::ListValue cached_favorites_;
  base::ListValue cached_folders_;
  base::ListValue cached_archived_tabs_;
  base::ListValue cached_pins_;
  base::DictValue cached_tab_meta_by_url_;
  std::string cached_favorites_profile_id_;
  bool folders_loaded_for_profile_ = false;
  std::map<std::string, std::map<int, Placement>> tab_placements_by_profile_;
  struct {
    void ClearProfile(const std::string&) {}
  } tab_undo_stack_;

  std::string GetActiveProfileId() const { return active_profile_id_; }
  void CloseTabsForDeletedSpace(const std::string& deleted_space_id,
                                const std::string& /*fallback_space_id*/,
                                const std::string& owner_profile_id,
                                const std::string& /*prev_active_space_id*/) {
    MayClose();
    for (auto& [pid_key, pmap] : tab_placements_by_profile_) {
      if (!owner_profile_id.empty() && pid_key != owner_profile_id) continue;
      for (auto it = pmap.begin(); it != pmap.end();) {
        if (it->second.space_id == deleted_space_id) {
          it = pmap.erase(it);
        } else {
          ++it;
        }
      }
    }
  }
  void RefreshSharedStoreState() {
    Expect(live, "nothing is asked of a window that is gone");
    ++events;
  }
  void Reject(int, const std::string&) { ++rejects; }
  void Resolve(int, base::Value) { ++resolves; }
  void EmitSharedStateChange(uintptr_t origin_id, const base::DictValue& payload) {
    DualHostStandIn*& self = live;
"""
    + SIDEBAR_CHANGE_CB_BODY
    + r"""
  }
};

[[maybe_unused]] auto g_host_write_reply =
    [](DualHostStandIn* self,
       int call_id,
       bool ok,
       uint64_t version,
       const std::string& error,
       base::DictValue applied) {
      if (!self) return;
      if (!ok) {
        self->Reject(call_id, error.empty() ? "write_failed" : error);
        return;
      }
      base::DictValue res;
      res.Set("version", static_cast<int>(version));
      res.Set("applied", std::move(applied));
      self->Resolve(call_id, base::Value(std::move(res)));
    };

namespace zan {
struct ZanBoostManager {
"""
    + take(BOOST_HEADER, "  struct BoostEntry {", "\n  void EnsureStoreSubscription()")
    + r"""
  std::map<std::string, BoostEntry> boosts_by_host_;
  std::vector<std::string> boost_order_;
  uint64_t next_css_revision_ = 0;
  base::ListValue BuildBoostsSnapshotList(bool omit_custom_css) const;
  base::DictValue GetBoostCss(const std::string& host) const;
  void UpsertLocal(BoostConfig config, const BoostEntry* previous = nullptr);
};

"""
    + take(BOOST_SRC, "std::optional<int> ReadInt(", "base::DictValue MakeBoostPatch(")
    + take(BOOST_SRC, "base::ListValue ZanBoostManager::BuildBoostsSnapshotList(", "base::ListValue ZanBoostManager::SearchBoostCss(")
    + take(BOOST_SRC, "void ZanBoostManager::UpsertLocal(", "std::string ZanBoostManager::ResolveTargetHost(")
    + r"""
}  // namespace zan

int main() {
  {
    zan::ZanBoostManager manager;
    for (int i = 0; i < 128; ++i) {
      auto host = "site-" + std::to_string(i) + ".example";
      auto config = zan::BoostConfigFromDict(D{{"host", host}});
      config.custom_css = "/*" + string(zan::kMaxBoostCustomCssBytes - 4, 'x') + "*/";
      manager.UpsertLocal(std::move(config));
    }

    const auto before = manager.BuildBoostsSnapshotList(false);
    const auto after = manager.BuildBoostsSnapshotList(true);
    Expect(before.size() == 128 && after.size() == before.size(),
           "all Boosts remain in both snapshot formats");
    for (size_t i = 0; i < after.size(); ++i) {
      const auto& full = *before.at(i).GetIfDict();
      const auto& summary = *after.at(i).GetIfDict();
      const auto css = manager.GetBoostCss(*summary.FindString("host"));
      Expect(full.FindString("customCss")->size() == 32768 &&
                 !summary.contains("customCss") &&
                 summary.FindBool("customCssOmitted").value_or(false) &&
                 summary.FindInt("customCssLines") == 1 &&
                 *summary.FindString("customCssRevision") ==
                     *css.FindString("customCssRevision") &&
                 *full.FindString("customCss") == *css.FindString("customCss"),
             "summary omits CSS and the RPC returns the complete text");
    }
    const auto before_bytes = base::WriteJson(D{{"boosts", before}})->size();
    const auto after_bytes = base::WriteJson(D{{"boosts", after}})->size();
    Expect(after_bytes * 100 < before_bytes, "Boost payload shrinks by more than 99%");
    std::cout << "BOOST_SNAPSHOT_BYTES before=" << before_bytes
              << " after=" << after_bytes << " reduction_pct="
              << 100.0 * (before_bytes - after_bytes) / before_bytes << "\n";

    const auto old = manager.boosts_by_host_.at("site-0.example");
    auto style = zan::BoostConfigFromDict(D{{"colorHex", "#123456"}}, &old.config);
    Expect(style.custom_css == old.config.custom_css, "style-only parser preserves existing CSS");
    manager.UpsertLocal(style);
    Expect(manager.boosts_by_host_.at(style.host).css_revision == old.css_revision,
           "style-only saves retain the CSS revision");
    style.custom_css = "a {}";
    manager.UpsertLocal(style);
    Expect(manager.boosts_by_host_.at(style.host).css_revision != old.css_revision,
           "same line count still changes the CSS revision");
    style = zan::BoostConfigFromDict(D{{"customCss", ""}}, &style);
    Expect(style.custom_css.empty(), "explicit empty CSS clears existing text");
  }
  const auto base_tmp = std::filesystem::temp_directory_path() / "zan_store_io_test";
  std::error_code ec; std::filesystem::remove_all(base_tmp, ec); std::filesystem::create_directories(base_tmp);
  // An omitted CSS field must survive a style write dispatched by another window.
  {
    auto dir = base_tmp / "boost_css"; base::FilePath root(dir); Store store;
    auto write = [&](D boost) { return store.DispatchWriteReply("Default", store.WriteProfileOnIo(root, "Default", D{{"__ops", D{{"boosts", D{{"upsert", L{std::move(boost)}}}}}}})); };
    Expect(write(D{{"host", "example.test"}, {"customCss", "p {}"}})->ok, "seed saved CSS");
    Expect(write(D{{"host", "example.test"}, {"customCss", "b {}"}})->ok, "second window changes the CSS");
    const auto style = write(D{{"host", "example.test"}, {"colorHex", "#123456"}});
    const auto* saved = style->applied.FindList("boosts")->front().GetIfDict();
    Expect(style->ok && *saved->FindString("colorHex") == "#123456" && *saved->FindString("customCss") == "b {}", "omission preserves the newest CSS in the write receipt");
    Expect(ReadFileText(dir / "profiles" / "Default.json").find("b {}") != string::npos, "omission preserves the newest CSS on disk");
    const auto cleared = write(D{{"host", "example.test"}, {"customCss", ""}});
    Expect(cleared->ok && cleared->applied.FindList("boosts")->front().GetIfDict()->FindString("customCss")->empty(), "an explicit empty string clears CSS");
  }

  // Insert-only imports & pinnedTabs concurrency guards on the FIFO writer.
  {
    auto dir = base_tmp / "arc_assets"; base::FilePath root(dir); Store store;
    auto profile = [&](D op) { return store.DispatchWriteReply("Default", store.WriteProfileOnIo(root, "Default", D{{"__ops", D{{"boosts", std::move(op)}}}})); };
    auto pins_op = [&](D op) { return store.DispatchWriteReply("Default", store.WriteProfileOnIo(root, "Default", D{{"__ops", D{{"pinnedTabs", std::move(op)}}}})); };
    auto global = [&](D ops) { return store.DispatchWriteReply("", store.WriteGlobalOnIo(root, D{{"__ops", std::move(ops)}})); };
    const D invalid{{"id", "gone"}, {"targetSpaceId", "missing"}}; auto ignored = global(D{{"atcRules", D{{"insert", L{invalid}}}}}); auto empty = profile(D{{"insert", L{}}});
    Expect(ignored->called && ignored->ok && ignored->applied.FindList("__inserted_atcRules")->empty(), "orphan ATC skipped with a zero receipt");
    Expect(empty->called && empty->ok && empty->applied.FindList("__inserted_boosts")->empty(), "empty Boost insert acknowledged");
    Expect(!std::filesystem::exists(dir / "global.json") && !std::filesystem::exists(dir / "profiles" / "Default.json"), "no empty files");
    Expect(store.version_ == 0 && store.change_callbacks_.events.empty(), "no empty notifications");
    const D mine{{"host", "keep.example"}, {"customCss", "mine"}}, clash{{"host", "keep.example"}, {"customCss", "arc"}}, fresh{{"host", "new.example"}, {"customCss", "new"}};
    Expect(profile(D{{"upsert", L{mine}}})->ok, "seed user Boost");
    auto mixed = profile(D{{"insert", L{fresh}}, {"remove", L{"keep.example"}}});
    Expect(!mixed->ok && mixed->error == "invalid_insert", "reject ambiguous operation atomically");
    const D batch{{"insert", L{clash, fresh}}};
    auto wrote = profile(batch);
    Expect(wrote->ok && *wrote->applied.FindList("__inserted_boosts")->at(0).GetIfString() == "new.example" && *wrote->applied.FindList("__skipped_boosts")->at(0).GetIfString() == "keep.example", "report inserted and skipped hosts separately");
    const auto* boosts = store.io_profiles_["Default"].FindList("boosts");
    Expect(boosts && boosts->size() == 2 && *boosts->front().GetIfDict()->FindString("customCss") == "mine", "never overwrite existing Boost");
    auto again = profile(batch);
    Expect(again->ok && again->applied.FindList("__inserted_boosts")->empty() && again->applied.FindList("__skipped_boosts")->size() == 2 && store.version_ == 2 && store.change_callbacks_.events.size() == 2, "retry adds no version or event");
    Expect(ReadFileText(dir / "profiles" / "Default.json").find("__skipped") == string::npos, "receipts stay off disk");
    L spaces{D{{"id", "arc-a"}, {"profileId", "Profile 1"}}, D{{"id", "arc-b"}, {"profileId", "Profile 1"}}};
    const D a{{"id", "arc-atc-first"}, {"targetSpaceId", "arc-a"}, {"targetProfileId", "Wrong"}}, b{{"id", "arc-atc-keep"}, {"targetSpaceId", "arc-b"}};
    D routes{{"insert", L{a, invalid, b}}};
    auto added = global(D{{"atcRules", routes}, {"spaces", D{{"upsert", spaces}}}});
    Expect(added->ok && added->applied.FindList("__inserted_atcRules")->size() == 2, "resolve against same-write Spaces, skipping missing targets");
    const auto* rules = store.io_global_.FindList("atcRules");
    Expect(rules && rules->size() == 2 && *rules->front().GetIfDict()->FindString("targetProfileId") == "Profile 1", "take actual owner");
    auto replay = global(D{{"atcRules", routes}});
    Expect(replay->ok && replay->applied.FindList("__inserted_atcRules")->empty() && store.version_ == 3 && store.change_callbacks_.events.size() == 3, "no duplicate rules or event");
    auto removed = store.DeleteSpaceOnIo(root, "arc-a");
    const auto* kept = removed.updated_global_patch.FindList("atcRules");
    Expect(removed.ok && kept && kept->size() == 1 && *kept->front().GetIfDict()->FindString("id") == "arc-atc-keep", "cascade only deleted Space routes");
    const string disk = ReadFileText(dir / "global.json");
    Expect(disk.find("arc-atc-first") == string::npos && disk.find("arc-atc-keep") != string::npos && disk.find("__inserted") == string::npos, "persist exact remaining routes");

    // pinnedTabs: insert-if-absent, disk-failure retry, and expectedTitleUrl guard.
    const D p1_a{{"id", "p1"}, {"url", "https://a.test/"}, {"title", "A1"}, {"spaceId", "work"}};
    const D p2_c{{"id", "p2"}, {"url", "https://c.test/"}, {"spaceId", "work"}};
    base::g_write_call_count = 0; base::g_fail_write_on_call = 1;
    auto p_fail = pins_op(D{{"insert", L{p1_a}}});
    base::g_fail_write_on_call = 0;
    Expect(!p_fail->ok && p_fail->error == "disk_write_failed" && !store.io_profiles_["Default"].FindList("pinnedTabs"), "failed pin insert leaves no phantom");
    auto p_ok = pins_op(D{{"insert", L{p1_a}}});
    Expect(p_ok->ok && p_ok->applied.FindList("__inserted_pinnedTabs")->size() == 1, "retry pin insert succeeds");
    Expect(pins_op(D{{"patch", L{D{{"id", "p1"}, {"url", "https://b.test/"}, {"title", "B1"}, {"name", "Docs"}}}}})->ok, "explicit Replace updates url, title and name");
    const uint64_t ver_before = store.version_; const size_t ev_before = store.change_callbacks_.events.size();
    auto p_clash = pins_op(D{{"insert", L{p1_a}}});
    const auto* ex = p_clash->applied.FindList("__existing_pinnedTabs");
    Expect(p_clash->ok && p_clash->applied.FindList("__inserted_pinnedTabs")->empty() && p_clash->applied.FindList("__skipped_pinnedTabs")->size() == 1 && ex && ex->size() == 1 && *ex->front().GetIfDict()->FindString("url") == "https://b.test/" && *ex->front().GetIfDict()->FindString("name") == "Docs" && store.version_ == ver_before && store.change_callbacks_.events.size() == ev_before, "stale pin insert skips without clobbering or bumping version");
    auto p_mix = pins_op(D{{"insert", L{p1_a, p2_c}}});
    Expect(p_mix->ok && *p_mix->applied.FindList("__inserted_pinnedTabs")->at(0).GetIfString() == "p2" && *p_mix->applied.FindList("__skipped_pinnedTabs")->at(0).GetIfString() == "p1", "mixed pin insert preserves existing and adds fresh");
    Expect(pins_op(D{{"patch", L{D{{"id", "p1"}, {"title", "A2"}, {"spaceId", "lab"}}}}, {"expectedTitleUrl", "https://a.test/"}})->ok, "stale expectedTitleUrl patch succeeds with title dropped");
    const auto& p1_after_stale = store.io_profiles_["Default"].FindList("pinnedTabs")->front().GetDict();
    Expect(*p1_after_stale.FindString("url") == "https://b.test/" && *p1_after_stale.FindString("title") == "B1" && *p1_after_stale.FindString("spaceId") == "lab", "stale auto-title dropped while sibling spaceId applied");
    Expect(pins_op(D{{"patch", L{D{{"id", "p1"}, {"title", "B2"}}}}, {"expectedTitleUrl", "https://b.test/"}})->ok, "matching expectedTitleUrl updates title");
    Expect(*store.io_profiles_["Default"].FindList("pinnedTabs")->front().GetDict().FindString("title") == "B2" && ReadFileText(dir / "profiles" / "Default.json").find("__existing_pinnedTabs") == string::npos, "matching title persisted and pin receipts stay off disk");
  }

  // DeleteSpaceOnIo removes folders (including nested subfolders), tabMetaByUrl,
  // and archivedTabs of the deleted Space from disk, without moving them into
  // the fallback Space, while keeping other Spaces' data and global favorites.
  {
    auto dir = base_tmp / "delete_space_cleanup";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D init_global{{"spaces", L{D{{"id", "sp-old"}, {"name", "Old"}, {"profileId", "Default"}},
                               D{{"id", "sp-new"}, {"name", "New"}, {"profileId", "Default"}}}}};
    base::ImportantFileWriter::WriteFileAtomically(
        base::FilePath(dir / "global.json"), *base::WriteJson(init_global));
    D init_prof{
        {"favorites", L{D{{"id", "fav-1"}, {"url", "https://fav.test/"}}}},
        {"folders", L{D{{"id", "f-old"}, {"spaceId", "sp-old"}},
                      D{{"id", "f-old-sub"}, {"parentId", "f-old"}},
                      D{{"id", "f-new"}, {"spaceId", "sp-new"}}}},
        {"tabMetaByUrl", D{{"https://old.test/", D{{"spaceId", "sp-old"}}},
                           {"https://sub.test/", D{{"folderId", "f-old-sub"}}},
                           {"https://new.test/", D{{"spaceId", "sp-new"}}}}},
        {"archivedTabs", L{D{{"id", "arch-old"}, {"spaceId", "sp-old"}},
                           D{{"id", "arch-new"}, {"spaceId", "sp-new"}}}},
        {"pinnedTabs", L{D{{"id", "pin-old"}, {"url", "https://old.test/"}, {"spaceId", "sp-old"}},
                         D{{"id", "pin-new"}, {"spaceId", "sp-new"}}}},
    };
    base::ImportantFileWriter::WriteFileAtomically(
        base::FilePath(dir / "profiles" / "Default.json"),
        *base::WriteJson(init_prof));
    Store store;
    auto removed = store.DeleteSpaceOnIo(root, "sp-old");
    Expect(removed.ok, "DeleteSpaceOnIo succeeds");
    auto prof_d = *base::JSONReader::ReadDict(ReadFileText(dir / "profiles" / "Default.json"), 0); prof_d.Remove("syncTombstones"); const string prof_disk = *base::WriteJson(prof_d);
    Expect(prof_disk.find("f-old") == string::npos &&
               prof_disk.find("f-old-sub") == string::npos &&
               prof_disk.find("f-new") != string::npos,
           "DeleteSpaceOnIo removes deleted Space folders and nested subfolders on disk");
    Expect(prof_disk.find("https://old.test/") == string::npos &&
               prof_disk.find("https://sub.test/") == string::npos &&
               prof_disk.find("https://new.test/") != string::npos,
           "DeleteSpaceOnIo removes deleted Space tabMetaByUrl entries on disk");
    Expect(prof_disk.find("arch-old") == string::npos &&
               prof_disk.find("arch-new") != string::npos,
           "DeleteSpaceOnIo removes deleted Space archivedTabs on disk");
    Expect(prof_disk.find("pin-old") == string::npos &&
               prof_disk.find("pin-new") != string::npos,
           "DeleteSpaceOnIo removes deleted Space pinnedTabs on disk");
    Expect(prof_disk.find("fav-1") != string::npos,
           "DeleteSpaceOnIo preserves global favorites on disk");

    // RestoreSpaceOnIo puts back exactly what that delete took, each where it
    // was: the Space first again, its folders before the kept one, its
    // tabMetaByUrl entries and archivedTabs, on disk.
    Expect(removed.deleted_snapshot.FindInt("index").value_or(-1) == 0 &&
               removed.deleted_snapshot.FindList("folders") &&
               removed.deleted_snapshot.FindList("folders")->size() == 2,
           "DeleteSpaceOnIo returns what it removed");
    auto gone_again = store.RestoreSpaceOnIo(root, D{{"space", D{{"id", "sp-new"}}}, {"ownerProfileId", "Default"}});
    Expect(!gone_again.ok && gone_again.error == "space_exists",
           "RestoreSpaceOnIo refuses a Space that is there");
    auto restored = store.RestoreSpaceOnIo(root, removed.deleted_snapshot.Clone());
    Expect(restored.ok && restored.restored_profile_id == "Default", "RestoreSpaceOnIo succeeds");
    const base::ListValue* back = store.io_global_.FindList("spaces");
    Expect(back && back->size() == 2 && *(*back)[0].GetIfDict()->FindString("id") == "sp-old" &&
               *(*back)[0].GetIfDict()->FindString("name") == "Old" &&
               *(*back)[1].GetIfDict()->FindString("id") == "sp-new",
           "RestoreSpaceOnIo puts the Space back at its place with its record");
    const base::ListValue* folders_back = store.io_profiles_["Default"].FindList("folders");
    Expect(folders_back && folders_back->size() == 3 &&
               *(*folders_back)[0].GetIfDict()->FindString("id") == "f-old" &&
               *(*folders_back)[1].GetIfDict()->FindString("id") == "f-old-sub" &&
               *(*folders_back)[2].GetIfDict()->FindString("id") == "f-new",
           "RestoreSpaceOnIo puts the folders back in their order");
    const string prof_back = ReadFileText(dir / "profiles" / "Default.json");
    Expect(prof_back.find("https://old.test/") != string::npos &&
               prof_back.find("https://sub.test/") != string::npos &&
               prof_back.find("arch-old") != string::npos && prof_back.find("arch-new") != string::npos &&
               prof_back.find("fav-1") != string::npos,
           "RestoreSpaceOnIo puts tabMetaByUrl and archivedTabs back on disk");
    Expect(prof_back.find("pin-old") != string::npos && prof_back.find("pin-new") != string::npos,
           "RestoreSpaceOnIo puts pinnedTabs back on disk");
    Expect(ReadFileText(dir / "global.json").find("sp-old") != string::npos,
           "RestoreSpaceOnIo writes global.json");
    auto twice = store.RestoreSpaceOnIo(root, removed.deleted_snapshot.Clone());
    Expect(!twice.ok && twice.error == "space_exists", "RestoreSpaceOnIo is not run twice");
    // (deleted again, it goes as whole as the first time: a redo)
    auto removed2 = store.DeleteSpaceOnIo(root, "sp-old");
    Expect(removed2.ok && store.io_profiles_["Default"].FindList("folders")->size() == 1,
           "the restored Space is deleted again whole");
  }

  // A Profile that never saved anything (no profiles/<id>.json): its Space is
  // deleted and restored through global.json alone, and no Profile file is made.
  {
    auto dir = base_tmp / "delete_space_no_profile_file";
    std::filesystem::create_directories(dir);
    base::FilePath root(dir);
    D init_global{{"spaces", L{D{{"id", "sp-a"}, {"name", "A"}, {"profileId", "Default"}},
                               D{{"id", "sp-b"}, {"name", "B"}, {"profileId", "Default"}}}}};
    base::ImportantFileWriter::WriteFileAtomically(
        base::FilePath(dir / "global.json"), *base::WriteJson(init_global));
    Store store;
    auto removed = store.DeleteSpaceOnIo(root, "sp-b");
    Expect(removed.ok, "DeleteSpaceOnIo succeeds with no Profile file");
    auto restored = store.RestoreSpaceOnIo(root, removed.deleted_snapshot.Clone());
    Expect(restored.ok && restored.restored_profile_patch.empty(),
           "RestoreSpaceOnIo succeeds with no Profile file");
    const base::ListValue* back = store.io_global_.FindList("spaces");
    Expect(back && back->size() == 2 && *(*back)[1].GetIfDict()->FindString("id") == "sp-b",
           "the Space is back at its place");
    Expect(!std::filesystem::exists(dir / "profiles" / "Default.json"),
           "no Profile file is made for a Profile that had nothing taken");
  }

  // SetSpaceProfileOnIo gives a Space to another Profile with all that is in it, and leaves both Profiles' other
  // Spaces and Favorites as they were; back again, all of it is where it was.
  {
    auto dir = base_tmp / "set_space_profile";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    auto put = [&](const std::filesystem::path& p, const D& d) {
      base::ImportantFileWriter::WriteFileAtomically(base::FilePath(p), *base::WriteJson(d));
    };
    put(dir / "global.json",
        D{{"spaces", L{D{{"id", "sp-home"}, {"name", "Home"}}, D{{"id", "sp-lab"}, {"name", "Lab"}, {"icon", "star"}},
                       D{{"id", "sp-work"}, {"profileId", "Profile 1"}}}},
          {"atcRules", L{D{{"id", "r-lab"}, {"targetSpaceId", "sp-lab"}, {"targetProfileId", "Default"}},
                         D{{"id", "r-home"}, {"targetSpaceId", "sp-home"}, {"targetProfileId", "Default"}}}}});
    const D from{
        {"favorites", L{D{{"id", "fav-home"}}}},
        {"folders", L{D{{"id", "f-lab"}, {"spaceId", "sp-lab"}}, D{{"id", "f-home"}, {"spaceId", "sp-home"}},
                      D{{"id", "f-lab-sub"}, {"parentId", "f-lab"}}}},
        {"tabMetaByUrl", D{{"https://both.test/", D{{"spaceId", "sp-lab"}}}, {"https://sub.test/", D{{"folderId", "f-lab-sub"}}}}},
        {"archivedTabs", L{D{{"id", "arch-lab"}, {"spaceId", "sp-lab"}, {"archivedAt", 1500.0}},
                           D{{"id", "arch-gone"}, {"spaceId", "sp-lab"}, {"archivedAt", 1.0}}}},
        {"pinnedTabs", L{D{{"id", "pin-lab"}, {"spaceId", "sp-lab"}}, D{{"id", "pin-home"}, {"spaceId", "sp-home"}}}}};
    L full;
    for (int i = 0; i < 199; ++i) full.Append(base::Value(D{{"id", "arch-" + std::to_string(i)}, {"spaceId", "sp-work"}, {"archivedAt", 2000.0 - i * 10}}));
    const D to{{"archivedTabs", std::move(full)},
               {"favorites", L{D{{"id", "fav-work"}}}},
               {"folders", L{D{{"id", "f-work"}, {"spaceId", "sp-work"}}}},
               {"tabMetaByUrl", D{{"https://both.test/", D{{"spaceId", "sp-work"}}}}}};
    put(dir / "profiles" / "Default.json", from);
    put(dir / "profiles" / "Profile 1.json", to);
    auto text = [&](const char* name) { return ReadFileText(dir / "profiles" / name); };
    auto has = [](const string& t, const char* part) { auto d = base::JSONReader::ReadDict(t, 0); if (d) { d->Remove("syncTombstones"); return base::WriteJson(*d)->find(part) != string::npos; } return t.find(part) != string::npos; };
    Store store;
    auto moved = store.SetSpaceProfileOnIo(root, "sp-lab", "Profile 1");
    Expect(moved.ok && *moved.updated_global_patch.FindString("fromProfileId") == "Default" &&
               *moved.updated_global_patch.FindString("fallbackSpaceId") == "sp-home" &&
               moved.updated_global_patch.FindList("movedPins")->size() == 1,
           "the move tells where from, what the old Profile falls back to and the pins that went");
    const string old_disk = text("Default.json"), new_disk = text("Profile 1.json");
    for (const char* part : {"f-lab", "f-lab-sub", "arch-lab", "pin-lab", "https://sub.test/"}) {
      Expect(!has(old_disk, part) && has(new_disk, part), "all that is in the Space goes with it, on disk");
    }
    const base::ListValue& archived = *store.io_profiles_["Profile 1"].FindList("archivedTabs");
    Expect(archived.size() == 200 && *archived[0].GetIfDict()->FindString("id") == "arch-0" &&
               *archived[51].GetIfDict()->FindString("id") == "arch-lab" && !has(new_disk, "arch-gone"),
           "its archived tabs go among the Profile's by when they were archived, the oldest past 200 left out");
    Expect(has(old_disk, "fav-home") && has(old_disk, "f-home") && has(old_disk, "pin-home") &&
               has(new_disk, "fav-work") && has(new_disk, "f-work") && !has(new_disk, "fav-home"),
           "Favorites and the other Spaces stay where they are");
    Expect(*store.io_profiles_["Profile 1"].FindDict("tabMetaByUrl")->FindDict("https://both.test/")->FindString("spaceId") == "sp-work",
           "an address the Profile has filed already stays as it is");
    const base::ListValue* spaces = store.io_global_.FindList("spaces");
    Expect(spaces->size() == 3 && *(*spaces)[1].GetIfDict()->FindString("id") == "sp-lab" &&
               *(*spaces)[1].GetIfDict()->FindString("profileId") == "Profile 1" &&
               *(*spaces)[1].GetIfDict()->FindString("icon") == "star",
           "the Space keeps its place and its looks");
    const base::ListValue* rules = store.io_global_.FindList("atcRules");
    Expect(*(*rules)[0].GetIfDict()->FindString("targetProfileId") == "Profile 1" &&
               *(*rules)[1].GetIfDict()->FindString("targetProfileId") == "Default",
           "its Air Traffic Control rules follow it");
    Expect(store.SetSpaceProfileOnIo(root, "sp-lab", "Profile 1").error == "same_profile" &&
               store.SetSpaceProfileOnIo(root, "sp-none", "Profile 1").error == "space_not_found" &&
               store.SetSpaceProfileOnIo(root, "sp-home", "Profile 1").error == "cannot_move_last_space",
           "it is refused for the Profile it is in, for no Space and for a Profile's last one");
    Expect(store.SetSpaceProfileOnIo(root, "sp-lab", "Default").ok && has(text("Default.json"), "f-lab-sub") &&
               !has(text("Profile 1.json"), "f-lab"),
           "it goes back the same way");
    // (a write that fails changes nothing: the old Profile's file cannot be replaced)
    const string whole_global = ReadFileText(dir / "global.json"), whole_to = text("Profile 1.json");
    std::filesystem::remove(dir / "profiles" / "Default.json");
    std::filesystem::create_directories(dir / "profiles" / "Default.json" / "in-the-way");
    auto failed = store.SetSpaceProfileOnIo(root, "sp-lab", "Profile 1");
    Expect(!failed.ok && ReadFileText(dir / "global.json") == whole_global && text("Profile 1.json") == whole_to &&
               *(*store.io_global_.FindList("spaces"))[1].GetIfDict()->FindString("profileId") == "Default",
           "a write that fails is rolled back");
    std::filesystem::remove_all(dir / "profiles" / "Default.json");
    // (a Profile that never saved anything gets a file for what it is given)
    Expect(store.SetSpaceProfileOnIo(root, "sp-lab", "Profile 2").ok && has(text("Profile 2.json"), "pin-lab") &&
               !has(text("Default.json"), "pin-lab"),
           "a Profile with no file yet takes the Space");
  }

  // MoveSpaceIntoFolderOnIo turns a Space into a folder of another; RestoreSpaceOnIo puts all of it back as it was, and
  // leaves what was put in the folder since in the Space that held it.
  {
    auto dir = base_tmp / "space_into_folder";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    auto put = [&](const std::filesystem::path& p, const D& d) {
      base::ImportantFileWriter::WriteFileAtomically(base::FilePath(p), *base::WriteJson(d));
    };
    put(dir / "global.json",
        D{{"spaces", L{D{{"id", "sp-lab"}, {"name", "Lab"}, {"icon", "star"}}, D{{"id", "sp-home"}, {"name", "Home"}},
                       D{{"id", "sp-work"}, {"profileId", "Profile 1"}}}},
          {"atcRules", L{D{{"id", "r-lab"}, {"targetSpaceId", "sp-lab"}}, D{{"id", "r-home"}, {"targetSpaceId", "sp-home"}}}}});
    put(dir / "profiles" / "Default.json",
        D{{"favorites", L{D{{"id", "fav"}}}},
          {"folders", L{D{{"id", "f-lab"}, {"spaceId", "sp-lab"}, {"parentId", "f-gone"}}, D{{"id", "f-home"}, {"spaceId", "sp-home"}},
                        D{{"id", "f-sub"}, {"spaceId", "sp-lab"}, {"parentId", "f-lab"}}}},
          {"tabMetaByUrl", D{{"https://loose.test/", D{{"spaceId", "sp-lab"}}},
                             {"https://sub.test/", D{{"spaceId", "sp-lab"}, {"folderId", "f-sub"}}}}},
          {"archivedTabs", L{D{{"id", "arch"}, {"spaceId", "sp-lab"}}}},
          {"pinnedTabs", L{D{{"id", "pin-top"}, {"spaceId", "sp-lab"}, {"folderId", ""}},
                           D{{"id", "pin-sub"}, {"spaceId", "sp-lab"}, {"folderId", "f-sub"}},
                           D{{"id", "pin-home"}, {"spaceId", "sp-home"}}}}});
    const string first_profile = ReadFileText(dir / "profiles" / "Default.json"), first_global = ReadFileText(dir / "global.json");
    Store store;
    Expect(store.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-none", "made").error == "space_not_found" &&
               store.MoveSpaceIntoFolderOnIo(root, "sp-none", "sp-home", "made").error == "space_not_found" &&
               store.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-lab", "made").error == "space_not_found" &&
               store.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-work", "made").error == "space_of_another_profile" &&
               ReadFileText(dir / "global.json") == first_global,
           "only a Space of the same Profile, another one, takes it");
    auto moved = store.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
    Expect(moved.ok && store.io_global_.FindList("spaces")->size() == 2, "the Space is gone");
    const D& prof = store.io_profiles_["Default"];
    auto of = [](const D& in, const char* field, const char* id) {
      for (const auto& item : *in.FindList(field)) {
        if (*item.GetIfDict()->FindString("id") == id) return item.GetIfDict()->Clone();
      }
      return D{};
    };
    auto at = [](const D& d, const char* key) { const string* v = d.FindString(key); return v ? *v : string("-"); };
    const D made = of(prof, "folders", "made");
    Expect(at(made, "name") == "Lab" && at(made, "spaceId") == "sp-home" && at(made, "parentId") == "-" &&
               *(*prof.FindList("folders")).back().GetIfDict()->FindString("id") == "made",
           "the folder has its name, last in the Space picked");
    Expect(at(of(prof, "folders", "f-lab"), "parentId") == "made" && at(of(prof, "folders", "f-sub"), "parentId") == "f-lab" &&
               at(of(prof, "folders", "f-sub"), "spaceId") == "sp-home",
           "its folders are the folder's, nested as they were");
    Expect(at(of(prof, "pinnedTabs", "pin-top"), "folderId") == "made" && at(of(prof, "pinnedTabs", "pin-sub"), "folderId") == "f-sub" &&
               at(of(prof, "pinnedTabs", "pin-sub"), "spaceId") == "sp-home" && at(of(prof, "archivedTabs", "arch"), "spaceId") == "sp-home" &&
               at(*prof.FindDict("tabMetaByUrl")->FindDict("https://loose.test/"), "folderId") == "made" &&
               at(*prof.FindDict("tabMetaByUrl")->FindDict("https://sub.test/"), "folderId") == "f-sub",
           "its pins and tab records are in it, those of a subfolder still there, its archive in the Space");
    Expect(at(*(*store.io_global_.FindList("atcRules"))[0].GetIfDict(), "targetSpaceId") == "sp-home",
           "its Air Traffic Control rules lead to the Space that holds it");
    // (put in it since: a pin, a folder and a link's record)
    store.WriteProfileOnIo(root, "Default",
        D{{"__ops", D{{"pinnedTabs", D{{"upsert", L{D{{"id", "pin-new"}, {"spaceId", "sp-home"}, {"folderId", "made"}},
                                                               D{{"id", "pin-sub-new"}, {"spaceId", "sp-home"}, {"folderId", "f-sub-new"}}}}}},
                      {"folders", D{{"upsert", L{D{{"id", "f-new"}, {"spaceId", "sp-home"}, {"parentId", "made"}},
                                                 D{{"id", "f-sub-new"}, {"spaceId", "sp-home"}, {"parentId", "f-sub"}}}}}}}}});
    auto back = store.RestoreSpaceOnIo(root, moved.deleted_snapshot.Clone());
    const D& after = store.io_profiles_["Default"];
    auto strip_ts = [](string s) { auto d = base::JSONReader::ReadDict(s, 0); if (d) { d->Remove("syncTombstones"); if (auto* l = d->FindList("spaces")) for (auto& v : *l) if (auto* m = v.GetIfDict()) m->Remove("updated_at_ms"); return *base::WriteJson(*d); } return s; }; Expect(back.ok && strip_ts(ReadFileText(dir / "global.json")) == strip_ts(first_global), "undone, the Spaces and rules are as they were");
    Expect(at(of(after, "folders", "made"), "id") == "-" && at(of(after, "folders", "f-lab"), "spaceId") == "sp-lab" &&
               at(of(after, "folders", "f-lab"), "parentId") == "f-gone" && at(of(after, "pinnedTabs", "pin-top"), "spaceId") == "sp-lab" &&
               at(of(after, "pinnedTabs", "pin-top"), "folderId").empty() && at(of(after, "pinnedTabs", "pin-sub"), "folderId") == "f-sub" &&
               at(of(after, "archivedTabs", "arch"), "spaceId") == "sp-lab" && after.FindList("pinnedTabs")->size() == 5 &&
               at(*after.FindDict("tabMetaByUrl")->FindDict("https://loose.test/"), "folderId") == "-",
           "all that was in the Space is as it was, the folder gone");
    Expect(at(of(after, "pinnedTabs", "pin-new"), "spaceId") == "sp-home" && at(of(after, "pinnedTabs", "pin-new"), "folderId") == "-" &&
               at(of(after, "folders", "f-new"), "parentId") == "-" && after.FindList("folders")->size() == 5,
           "what was put in the folder since stays in the Space that held it");
    Expect(at(of(after, "pinnedTabs", "pin-sub-new"), "spaceId") == "sp-lab" && at(of(after, "folders", "f-sub-new"), "spaceId") == "sp-lab" &&
               at(of(after, "folders", "f-sub-new"), "parentId") == "f-sub",
           "and what was put in a folder of its own goes back with that");
    Expect(at(back.updated_global_patch, "spaceId") == "sp-lab" && at(back.updated_global_patch, "folderId") == "made" &&
               at(back.updated_global_patch, "ownerProfileId") == "Default",
           "every window is told which folder it was");
    Expect(back.restored_profile_patch.FindList("folders")->size() == 5, "and the reply says all that was written");
    // (nothing else since: the file is the first one's, item for item)
    put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(first_profile, 0));
    Store again;
    auto once = again.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
    Expect(once.ok && again.RestoreSpaceOnIo(root, once.deleted_snapshot.Clone()).ok &&
               again.io_profiles_["Default"].FindList("folders")->size() == 3 &&
               again.io_profiles_["Default"].FindList("pinnedTabs")->size() == 3,
           "done and undone, nothing is left over");
    const string undone_profile = ReadFileText(dir / "profiles" / "Default.json");
    // (what was done in it since is kept: one renamed, one closed, one moved out, a folder moved out with its pin)
    {
      put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(first_profile, 0));
      Store since;
      auto went = since.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
      auto op = [&](const char* field, D ops) {
        Expect(since.WriteProfileOnIo(root, "Default", D{{"__ops", D{{field, std::move(ops)}}}}).ok, "written since");
      };
      op("pinnedTabs", D{{"upsert", L{D{{"id", "pin-top"}, {"name", "Renamed"}, {"spaceId", "sp-home"}, {"folderId", "made"}}}},
                         {"remove", L{"pin-home"}}});
      op("folders", D{{"upsert", L{D{{"id", "f-sub"}, {"spaceId", "sp-home"}, {"parentId", "f-home"}}}}});
      op("archivedTabs", D{{"remove", L{"arch"}}});
      Expect(since.RestoreSpaceOnIo(root, went.deleted_snapshot.Clone()).ok, "undone");
      const D& now = since.io_profiles_["Default"];
      Expect(at(of(now, "pinnedTabs", "pin-top"), "name") == "Renamed" && at(of(now, "pinnedTabs", "pin-top"), "spaceId") == "sp-lab" &&
                 at(of(now, "pinnedTabs", "pin-top"), "folderId").empty(),
             "one renamed since goes back by its new name");
      Expect(at(of(now, "archivedTabs", "arch"), "id") == "-" && at(of(now, "pinnedTabs", "pin-home"), "id") == "-",
             "one removed since does not come back");
      Expect(at(of(now, "folders", "f-sub"), "parentId") == "f-home" && at(of(now, "folders", "f-sub"), "spaceId") == "sp-home" &&
                 at(of(now, "pinnedTabs", "pin-sub"), "folderId") == "f-sub" && at(of(now, "pinnedTabs", "pin-sub"), "spaceId") == "sp-home" &&
                 now.FindList("folders")->size() == 3 && now.FindList("pinnedTabs")->size() == 2,
             "one moved out of it since stays where it was put, once");
    }
    // (taken out of a folder to the top of the one made, that folder then moved out: back in the Space, in none)
    {
      put(dir / "global.json", *base::JSONReader::ReadDict(first_global, 0));
      put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(first_profile, 0));
      Store since;
      auto went = since.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
      since.WriteProfileOnIo(root, "Default",
          D{{"__ops", D{{"folders", D{{"upsert", L{D{{"id", "f-sub"}, {"spaceId", "sp-home"}, {"parentId", "made"}},
                                                   D{{"id", "f-lab"}, {"spaceId", "sp-home"}, {"parentId", "f-home"}}}}}}}}});
      Expect(since.RestoreSpaceOnIo(root, went.deleted_snapshot.Clone()).ok, "undone");
      const D& now = since.io_profiles_["Default"];
      Expect(at(of(now, "folders", "f-sub"), "spaceId") == "sp-lab" && at(of(now, "folders", "f-sub"), "parentId") == "-" &&
                 at(of(now, "folders", "f-lab"), "spaceId") == "sp-home" && at(of(now, "pinnedTabs", "pin-sub"), "spaceId") == "sp-lab",
             "it is not left under a folder that is in another Space");
    }
    // (a write that fails, and then the ones that would undo it: what is left is read anew by every window, once)
    {
      const auto left = [&](const char* name, int from_call, bool told, auto write) {
        put(dir / "global.json", *base::JSONReader::ReadDict(first_global, 0));
        put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(first_profile, 0));
        put(dir / "profiles" / "Profile 1.json", D{{"favorites", L{}}});
        Store s;
        base::g_write_call_count = 0;
        auto res = write(s, from_call);
        base::g_fail_writes_from_call = base::g_fail_write_on_call = 0;
        Expect(!res.ok && res.left_changed == told, name);
        s.version_ = 0;
        auto reply = s.DispatchSpaceReply(name, std::move(res));
        Expect(reply->called && !reply->ok && !reply->error.empty(), "the one that asked is told it failed");
        Expect(s.change_callbacks_.events.size() == (told ? 1u : 0u) &&
                   (!told || at(s.change_callbacks_.events[0].second, "scope") == "global"),
               "the windows are told only of what is left");
      };
      for (const bool all : {true, false}) {
        const auto fail_at = [all](int n) { (all ? base::g_fail_writes_from_call : base::g_fail_write_on_call) = n; };
        left("SetSpaceProfile", 2, all, [&](Store& s, int n) { fail_at(n); return s.SetSpaceProfileOnIo(root, "sp-lab", "Profile 1"); });
        left("SetSpaceProfile", 3, all, [&](Store& s, int n) { fail_at(n); return s.SetSpaceProfileOnIo(root, "sp-lab", "Profile 1"); });
        left("MoveSpaceIntoFolder", 2, all, [&](Store& s, int n) { fail_at(n); return s.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made"); });
        left("RestoreSpace", 2, all, [&](Store& s, int n) {
          auto went = s.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
          base::g_write_call_count = 0;
          fail_at(n);
          return s.RestoreSpaceOnIo(root, went.deleted_snapshot.Clone());
        });
      }
    }
    // (a window that a Space change closes is asked nothing more)
    for (const char* scope : {"spaceIntoFolder", "spaceOutOfFolder", "deleteSpace"}) {
      DualHostStandIn window;
      window.closes = true;
      window.EmitSharedStateChange(0, D{{"scope", scope}, {"data", D{{"spaces", L{}}, {"deletedSpaceId", "a"}, {"fallbackSpaceId", "b"}}}});
      Expect(!window.live && window.events == 0, scope);
    }
    // (the folder gone with its Space to another Profile: nothing is had twice)
    {
      put(dir / "global.json", *base::JSONReader::ReadDict(first_global, 0));
      put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(first_profile, 0));
      Store away;
      Expect(away.WriteGlobalOnIo(root, D{{"spaces", L{D{{"id", "sp-lab"}, {"name", "Lab"}}, D{{"id", "sp-home"}}, D{{"id", "sp-last"}}}}}).ok, "a third Space");
      auto went = away.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
      Expect(went.ok && away.SetSpaceProfileOnIo(root, "sp-home", "Profile 1").ok, "its Space given away");
      const string there = ReadFileText(dir / "profiles" / "Default.json"), spaces = ReadFileText(dir / "global.json");
      auto undone = away.RestoreSpaceOnIo(root, went.deleted_snapshot.Clone());
      Expect(!undone.ok && undone.error == "folder_not_found" && ReadFileText(dir / "profiles" / "Default.json") == there &&
                 ReadFileText(dir / "global.json") == spaces,
             "not undone, nothing written");
      put(dir / "global.json", *base::JSONReader::ReadDict(first_global, 0));
      put(dir / "profiles" / "Default.json", *base::JSONReader::ReadDict(undone_profile, 0));
    }
    // (a write that fails changes nothing: global.json cannot be replaced)
    const string whole = ReadFileText(dir / "profiles" / "Default.json");
    std::filesystem::remove(dir / "global.json");
    std::filesystem::create_directories(dir / "global.json" / "in-the-way");
    auto failed = again.MoveSpaceIntoFolderOnIo(root, "sp-lab", "sp-home", "made");
    Expect(!failed.ok && ReadFileText(dir / "profiles" / "Default.json") == whole && again.io_global_.FindList("spaces")->size() == 3,
           "a write that fails is rolled back");
  }

  // DeleteFolderOnIo removes a folder with its nested subfolders as they are
  // on disk and leaves the tab records filed in them in no folder;
  // RestoreFolderOnIo puts back exactly what that delete took, each where it
  // was. The replies version the change, tell every window and hand the
  // snapshot to the caller alone.
  {
    auto dir = base_tmp / "delete_folder_restore";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D init_global{{"spaces", L{D{{"id", "sp-a"}, {"profileId", "Default"}},
                               D{{"id", "sp-b"}, {"profileId", "Other"}}}}};
    base::ImportantFileWriter::WriteFileAtomically(
        base::FilePath(dir / "global.json"), *base::WriteJson(init_global));
    D init_prof{
        {"favorites", L{D{{"id", "fav-1"}, {"url", "https://fav.test/"}}}},
        {"folders",
         L{D{{"id", "f-first"}, {"spaceId", "sp-a"}},
           D{{"id", "f-top"}, {"name", "Reading"}, {"spaceId", "sp-a"}, {"collapsed", true},
             {"items", L{D{{"id", "l1"}, {"title", "One"}, {"url", "https://one.test/"}}}}},
           D{{"id", "f-mid"}, {"spaceId", "sp-a"}},
           D{{"id", "f-sub"}, {"spaceId", "sp-a"}, {"parentId", "f-top"}},
           D{{"id", "f-subsub"}, {"spaceId", "sp-a"}, {"parentId", "f-sub"},
             {"items", L{D{{"id", "l2"}, {"url", "https://two.test/"}}}}},
           D{{"id", "f-last"}, {"spaceId", "sp-a"}, {"parentId", "f-first"}}}},
        {"tabMetaByUrl", D{{"https://in-top.test/", D{{"folderId", "f-top"}, {"spaceId", "sp-a"}}},
                           {"https://in-sub.test/", D{{"folderId", "f-subsub"}}},
                           {"https://in-mid.test/", D{{"folderId", "f-mid"}}},
                           {"https://loose.test/", D{{"spaceId", "sp-a"}}}}},
        {"pinnedTabs", L{D{{"id", "pin-1"}, {"url", "https://pin.test/"}, {"folderId", "f-top"}}}},
    };
    base::ImportantFileWriter::WriteFileAtomically(
        base::FilePath(dir / "profiles" / "Default.json"), *base::WriteJson(init_prof));
    auto folder_ids = [](const D& prof) {
      string out;
      if (const L* folders = prof.FindList("folders")) {
        for (const auto& item : *folders) {
          out += (out.empty() ? "" : ",") + *item.GetIfDict()->FindString("id");
        }
      }
      return out;
    };
    // (the Profile as a store that has read nothing yet finds it on disk)
    auto on_disk = [&] {
      Store fresh;
      fresh.EnsureProfileLoadedOnIo(root, "Default");
      return fresh.io_profiles_["Default"].Clone();
    };
    auto filed_in = [](const D& prof, const string& url) {
      const D* meta = prof.FindDict("tabMetaByUrl");
      const D* record = meta ? meta->FindDict(url) : nullptr;
      const string* folder = record ? record->FindString("folderId") : nullptr;
      return folder ? *folder : string("(none)");
    };

    Store store;
    auto missing = store.DeleteFolderOnIo(root, "Default", "f-nope", false);
    Expect(!missing.ok && missing.error == "folder_not_found" &&
               store.DeleteFolderOnIo(root, "Default", "", false).error == "missing_id",
           "DeleteFolderOnIo refuses a folder that is not saved");
    // Asked to delete it only while it holds nothing saved (a caller that saw
    // it empty and deletes unasked): one holding a saved link, or only a
    // subfolder, stays, and nothing is written.
    auto holds_link = store.DeleteFolderOnIo(root, "Default", "f-subsub", true);
    auto holds_sub = store.DeleteFolderOnIo(root, "Default", "f-first", true);
    Expect(!holds_link.ok && holds_link.error == "folder_not_empty" && !holds_sub.ok &&
               holds_sub.error == "folder_not_empty" && holds_sub.deleted_snapshot.empty() &&
               folder_ids(store.io_profiles_["Default"]) == "f-first,f-top,f-mid,f-sub,f-subsub,f-last" &&
               folder_ids(on_disk()) == "f-first,f-top,f-mid,f-sub,f-subsub,f-last",
           "DeleteFolderOnIo asked for an empty folder only leaves one that holds a saved link or a subfolder");
    auto removed = store.DeleteFolderOnIo(root, "Default", "f-top", false);
    Expect(removed.ok && folder_ids(on_disk()) == "f-first,f-mid,f-last",
           "DeleteFolderOnIo removes the folder and its nested subfolders on disk");
    const D after = on_disk();
    Expect(filed_in(after, "https://in-top.test/").empty() &&
               filed_in(after, "https://in-sub.test/").empty() &&
               filed_in(after, "https://in-mid.test/") == "f-mid" &&
               filed_in(after, "https://loose.test/") == "(none)" &&
               *after.FindDict("tabMetaByUrl")->FindDict("https://in-top.test/")->FindString("spaceId") == "sp-a",
           "DeleteFolderOnIo leaves the tab records filed in them in no folder, and no other");
    Expect(after.FindList("favorites")->size() == 1 &&
               *after.FindList("pinnedTabs")->front().GetIfDict()->FindString("folderId") == "f-top",
           "DeleteFolderOnIo leaves favorites and pins as they are");
    Expect(folder_ids(removed.effective_patch) == "f-first,f-mid,f-last" &&
               removed.effective_patch.FindDict("tabMetaByUrl")->size() == 4,
           "DeleteFolderOnIo tells the folders and tab records it left");
    const L* gone = removed.deleted_snapshot.FindList("folders");
    const D* was_filed = removed.deleted_snapshot.FindDict("tabMetaFolders");
    Expect(*removed.deleted_snapshot.FindString("folderId") == "f-top" && gone && gone->size() == 3 &&
               (*gone)[0].GetIfDict()->FindInt("index") == 1 &&
               (*gone)[1].GetIfDict()->FindInt("index") == 3 &&
               (*gone)[2].GetIfDict()->FindInt("index") == 4 &&
               *(*gone)[2].GetIfDict()->FindDict("folder")->FindString("id") == "f-subsub" &&
               was_filed && was_filed->size() == 2 &&
               *was_filed->FindString("https://in-sub.test/") == "f-subsub",
           "DeleteFolderOnIo returns what it removed, each with its place");

    // The reply: one more version, every window told what is left, and the
    // caller alone handed the snapshot its undo needs.
    Store::WriteCallback deleted_cb;
    auto deleted_reply = deleted_cb.rec;
    D snapshot = removed.deleted_snapshot.Clone();
    store.OnFolderWriteDone("Default", 7, std::move(deleted_cb), std::move(removed));
    Expect(deleted_reply->called && deleted_reply->ok && deleted_reply->version == 1 &&
               store.version_ == 1 && deleted_reply->applied.FindDict("deletedSnapshot") &&
               folder_ids(deleted_reply->applied) == "f-first,f-mid,f-last",
           "the folder write's reply hands the caller what was left and the snapshot");
    Expect(store.change_callbacks_.events.size() == 1 &&
               store.change_callbacks_.events[0].first == 7 &&
               *store.change_callbacks_.events[0].second.FindString("scope") == "profile" &&
               *store.change_callbacks_.events[0].second.FindString("profileId") == "Default" &&
               folder_ids(*store.change_callbacks_.events[0].second.FindDict("data")) == "f-first,f-mid,f-last" &&
               !store.change_callbacks_.events[0].second.FindDict("data")->contains("deletedSnapshot"),
           "the folder write's change event tells the windows, without the snapshot");
    Store::WriteCallback failed_cb;
    auto failed_reply = failed_cb.rec;
    store.OnFolderWriteDone("Default", 7, std::move(failed_cb), std::move(missing));
    Expect(failed_reply->called && !failed_reply->ok && failed_reply->error == "folder_not_found" &&
               store.version_ == 1 && store.change_callbacks_.events.size() == 1,
           "a refused folder write versions and tells nothing");

    // What changed since the delete stays as it is: a tab record filed in
    // another folder is not taken back.
    Expect(store.WriteProfileOnIo(root, "Default",
                                  D{{"__ops", D{{"tabMetaByUrl", D{{"upsert",
                                      D{{"https://in-sub.test/", D{{"folderId", "f-mid"}}}}}}}}}}).ok,
           "a tab record is filed elsewhere meanwhile");
    Expect(store.RestoreFolderOnIo(root, "Default", D{}).error == "invalid_snapshot" &&
               store.RestoreFolderOnIo(root, "Default", D{{"folderId", "f-top"}, {"folders", L{}}}).error ==
                   "invalid_snapshot",
           "RestoreFolderOnIo refuses a snapshot without its folder");
    auto restored = store.RestoreFolderOnIo(root, "Default", snapshot.Clone());
    const D back = on_disk();
    Expect(restored.ok && folder_ids(back) == "f-first,f-top,f-mid,f-sub,f-subsub,f-last" &&
               folder_ids(restored.effective_patch) == folder_ids(back),
           "RestoreFolderOnIo puts the folder and its subfolders back at their places");
    const D& top = *(*back.FindList("folders"))[1].GetIfDict();
    Expect(*top.FindString("name") == "Reading" && top.FindBool("collapsed").value_or(false) &&
               top.FindList("items")->size() == 1 &&
               *top.FindList("items")->front().GetIfDict()->FindString("url") == "https://one.test/" &&
               *(*back.FindList("folders"))[4].GetIfDict()->FindString("parentId") == "f-sub",
           "RestoreFolderOnIo puts the folder back with its saved links, as it was");
    Expect(filed_in(back, "https://in-top.test/") == "f-top" &&
               filed_in(back, "https://in-sub.test/") == "f-mid" &&
               restored.effective_patch.FindDict("tabMetaByUrl") && restored.deleted_snapshot.empty(),
           "RestoreFolderOnIo files the tab records again that no folder holds since");
    auto twice = store.RestoreFolderOnIo(root, "Default", snapshot.Clone());
    Expect(!twice.ok && twice.error == "folder_exists" &&
               folder_ids(on_disk()) == "f-first,f-top,f-mid,f-sub,f-subsub,f-last",
           "RestoreFolderOnIo is not run twice");
    // (deleted again, it goes as whole as the first time: a redo)
    auto removed2 = store.DeleteFolderOnIo(root, "Default", "f-top", false);
    Expect(removed2.ok && removed2.deleted_snapshot.FindList("folders")->size() == 3 &&
               folder_ids(on_disk()) == "f-first,f-mid,f-last",
           "the restored folder is deleted again whole");

    // A write that fails changes nothing, on disk or in what the store holds.
    base::g_write_call_count = 0;
    base::g_fail_write_on_call = 1;
    auto unwritten = store.RestoreFolderOnIo(root, "Default", snapshot.Clone());
    base::g_fail_write_on_call = 0;
    Expect(!unwritten.ok && unwritten.error == "disk_write_failed" &&
               folder_ids(store.io_profiles_["Default"]) == "f-first,f-mid,f-last" &&
               folder_ids(on_disk()) == "f-first,f-mid,f-last",
           "a folder write that cannot reach the disk changes nothing");

    // A subfolder deleted alone, then its parent: restored first, it comes back
    // at the top of its Space (its parent is not there), its own subfolder
    // under it still; places past the end of the list land at the end.
    Expect(store.RestoreFolderOnIo(root, "Default", snapshot.Clone()).ok, "the folder is back");
    auto sub_removed = store.DeleteFolderOnIo(root, "Default", "f-sub", false);
    auto top_removed = store.DeleteFolderOnIo(root, "Default", "f-top", false);
    // (the last one asked for only while empty, which it is: a tab record
    // filed in a folder is not something saved in it)
    Expect(sub_removed.ok && top_removed.ok && top_removed.deleted_snapshot.FindList("folders")->size() == 1 &&
               store.DeleteFolderOnIo(root, "Default", "f-last", true).ok && folder_ids(on_disk()) == "f-first,f-mid",
           "a subfolder, its parent and another folder are deleted one by one");
    auto empty_filed = store.DeleteFolderOnIo(root, "Default", "f-mid", true);
    Expect(empty_filed.ok && folder_ids(on_disk()) == "f-first" &&
               *empty_filed.deleted_snapshot.FindDict("tabMetaFolders")->FindString("https://in-mid.test/") == "f-mid" &&
               store.RestoreFolderOnIo(root, "Default", empty_filed.deleted_snapshot.Clone()).ok &&
               folder_ids(on_disk()) == "f-first,f-mid",
           "an empty folder goes when asked for an empty one only, the tab records filed in it noted as ever");
    auto sub_back = store.RestoreFolderOnIo(root, "Default", sub_removed.deleted_snapshot.Clone());
    const D orphaned = on_disk();
    Expect(sub_back.ok && folder_ids(orphaned) == "f-first,f-mid,f-sub,f-subsub" &&
               !(*orphaned.FindList("folders"))[2].GetIfDict()->contains("parentId") &&
               *(*orphaned.FindList("folders"))[3].GetIfDict()->FindString("parentId") == "f-sub",
           "a folder whose parent is gone comes back at the top of its Space");

    // Whatever became of its Space since, the folder comes back as it was
    // saved: the sidebar shows a folder whose Space is not one of the Profile's
    // in every Space of it, so none is put back out of sight.
    auto space_of = [&](const string& id) {
      const D prof = on_disk();
      for (const auto& item : *prof.FindList("folders")) {
        if (*item.GetIfDict()->FindString("id") == id) {
          const string* space = item.GetIfDict()->FindString("spaceId");
          return space ? *space : string("(none)");
        }
      }
      return string("(not saved)");
    };
    Expect(store.WriteGlobalOnIo(root, D{{"spaces", L{D{{"id", "sp-c"}, {"profileId", "Default"}},
                                                      D{{"id", "sp-a"}, {"profileId", "Other"}}}}}).ok,
           "the folder's Space is handed to another Profile");
    auto other_space = store.RestoreFolderOnIo(root, "Default", top_removed.deleted_snapshot.Clone());
    Expect(other_space.ok && folder_ids(on_disk()) == "f-first,f-top,f-mid,f-sub,f-subsub" &&
               space_of("f-top") == "sp-a",
           "RestoreFolderOnIo puts back a folder whose Space is another Profile's by now, as it was saved");
    auto top_again = store.DeleteFolderOnIo(root, "Default", "f-top", false);
    Expect(top_again.ok &&
               store.WriteGlobalOnIo(root, D{{"spaces", L{D{{"id", "sp-c"}, {"profileId", "Default"}}}}}).ok,
           "deleted again, and its Space is gone");
    auto no_space = store.RestoreFolderOnIo(root, "Default", top_again.deleted_snapshot.Clone());
    Expect(no_space.ok && folder_ids(on_disk()) == "f-first,f-top,f-mid,f-sub,f-subsub" &&
               space_of("f-top") == "sp-a",
           "RestoreFolderOnIo puts back a folder whose Space is gone, as it was saved");
    // A Profile with no Space of its own makes its folders under the first
    // Space there is, another Profile's (`createFolder` saves the Space the UI
    // names, zan_effective_space_id): unpacked, such a folder is brought back as
    // any other.
    Expect(store.WriteGlobalOnIo(root, D{{"spaces", L{D{{"id", "sp-office"}, {"profileId", "Other"}}}}}).ok &&
               store.WriteProfileOnIo(root, "Default",
                                      D{{"__ops", D{{"folders", D{{"upsert",
                                          L{D{{"id", "f-new"}, {"name", "New"}, {"spaceId", "sp-office"}}}}}}}}}).ok &&
               space_of("f-new") == "sp-office",
           "a Profile with no Space of its own makes a folder under another Profile's Space");
    auto unpacked = store.DeleteFolderOnIo(root, "Default", "f-new", true);
    Expect(unpacked.ok && space_of("f-new") == "(not saved)", "it is unpacked");
    Expect(store.RestoreFolderOnIo(root, "Default", unpacked.deleted_snapshot.Clone()).ok &&
               space_of("f-new") == "sp-office" &&
               folder_ids(on_disk()) == "f-first,f-top,f-mid,f-sub,f-subsub,f-new",
           "RestoreFolderOnIo brings back a folder made in a Profile with no Space of its own");
    // (a folder of no Space, as older ones are, comes back whatever the Spaces)
    D legacy{{"folderId", "f-legacy"},
             {"folders", L{D{{"index", 0}, {"folder", D{{"id", "f-legacy"}, {"name", "Old"}}}}}},
             {"tabMetaFolders", D{}}};
    Expect(store.RestoreFolderOnIo(root, "Default", legacy.Clone()).ok &&
               folder_ids(on_disk()) == "f-legacy,f-first,f-top,f-mid,f-sub,f-subsub,f-new",
           "RestoreFolderOnIo puts a folder of no Space back");
  }

  // A Profile that never saved anything (no profiles/<id>.json) has no folder
  // to delete, and none is put into it: no Profile file is made.
  {
    auto dir = base_tmp / "delete_folder_no_profile_file";
    std::filesystem::create_directories(dir);
    base::FilePath root(dir);
    Store store;
    auto removed = store.DeleteFolderOnIo(root, "Default", "f-1", false);
    D snapshot{{"folderId", "f-1"},
               {"folders", L{D{{"index", 0}, {"folder", D{{"id", "f-1"}}}}}},
               {"tabMetaFolders", D{}}};
    auto restored = store.RestoreFolderOnIo(root, "Default", std::move(snapshot));
    Expect(!removed.ok && removed.error == "folder_not_found" && !restored.ok &&
               restored.error == "profile_not_found",
           "a Profile with no saved state has no folder deleted or restored");
    Expect(!std::filesystem::exists(dir / "profiles" / "Default.json"),
           "no Profile file is made by a folder write that is refused");
  }

  // 1. Real POSIX permission-recovery chain (Astra R2 P1 #1):
  //    Cold Zan/ chmod 000 MUST cache FileStatus::kError (NOT kNotFound!),
  //    refuse writes while unreadable, recover full global.json on retry after
  //    unlock, delete Ghost + Ghost space, and preserve existing theme & home
  //    space on subsequent WriteGlobalOnIo!
#if !defined(_WIN32)
  auto with_locked = [](const std::filesystem::path& p, auto fn) {
    std::filesystem::permissions(p, std::filesystem::perms::none);
    auto r = fn();
    std::filesystem::permissions(p, std::filesystem::perms::owner_all);
    return r;
  };
  {
    auto dir = base_tmp / "cold_root_perm";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D initial_global{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}, D{{"id", "zz"}, {"profileId", "Ghost"}}}}, {"theme", "dark"}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(initial_global)), "seed global.json");
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("profiles").AppendASCII("Ghost.json"), "{}"), "seed Ghost.json");
    Store cold;
    std::filesystem::permissions(dir, std::filesystem::perms::none);
    auto r_fail = cold.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    auto w_fail = cold.WriteGlobalOnIo(root, D{{"newSetting", "on"}});
    std::filesystem::permissions(dir, std::filesystem::perms::owner_all);
    Expect(!r_fail.ok && r_fail.error == "existing_global_unreadable", "cold chmod 000 Zan/ MUST fail closed with existing_global_unreadable");
    Expect(cold.io_global_status_ == Store::FileStatus::kError, "cold chmod 000 Zan/ MUST cache kError, NEVER kNotFound");
    Expect(!w_fail.ok && w_fail.error == "existing_global_unreadable", "WriteGlobalOnIo while Zan/ unreadable MUST fail closed");
    auto r_ok = cold.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    Expect(r_ok.ok && r_ok.global_updated, "retry after permission restore cleans Ghost file and space");
    Expect(!std::filesystem::exists(dir / "profiles" / "Ghost.json"), "Ghost.json removed on retry");
    auto w_ok = cold.WriteGlobalOnIo(root, D{{"newSetting", "on"}});
    Expect(w_ok.ok, "WriteGlobalOnIo after recovery succeeds");
    string disk = ReadFileText(dir / "global.json");
    Expect(disk.find("\"home\"") != string::npos, "home space preserved after permission recovery + write");
    Expect(disk.find("\"dark\"") != string::npos, "theme preserved after permission recovery + write");
    Expect(disk.find("\"newSetting\":\"on\"") != string::npos, "newSetting written cleanly");
    Expect(disk.find("\"Ghost\"") == string::npos, "Ghost space stripped on retry");
  }

  // 2. EnsureProfileLoadedOnIo under chmod 000 profiles/: MUST cache kError
  //    (NOT kNotFound!), refuse clobbering, and preserve favorites after unlock.
  {
    auto dir = base_tmp / "cold_profile_perm";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D initial_prof{{"favorites", L{D{{"id", "fav1"}, {"url", "https://keep.example"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("profiles").AppendASCII("Default.json"), *base::WriteJson(initial_prof)), "seed Default.json");
    Store cold;
    auto w_fail = with_locked(dir / "profiles", [&] { return cold.WriteProfileOnIo(root, "Default", D{{"extra", "yes"}}); });
    Expect(!w_fail.ok && w_fail.error == "existing_profile_unreadable", "WriteProfileOnIo under chmod 000 profiles/ fails closed");
    Expect(cold.io_profile_status_["Default"] == Store::FileStatus::kError, "EnsureProfileLoadedOnIo caches kError, not kNotFound");
    auto w_ok = cold.WriteProfileOnIo(root, "Default", D{{"extra", "yes"}});
    Expect(w_ok.ok, "WriteProfileOnIo succeeds after unlock");
    string disk = ReadFileText(dir / "profiles" / "Default.json");
    Expect(disk.find("keep.example") != string::npos, "existing favorites preserved after profiles/ unlock");
    Expect(disk.find("\"extra\":\"yes\"") != string::npos, "new profile key merged cleanly");
  }

  // 3. Direct DeleteProfileOnIo under chmod 000 profiles/ (Astra R2 P1 #1b):
  //    base::DeleteFile MUST be called directly (NO PathExists guard), fail
  //    with disk_delete_failed, roll global.json back, and leave Ghost intact.
  {
    auto dir = base_tmp / "direct_delete_perm";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D g{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}, D{{"id", "ghost"}, {"profileId", "Ghost"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed direct_delete global.json");
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("profiles").AppendASCII("Ghost.json"), "{}"), "seed direct_delete Ghost.json");
    Store s;
    auto res = with_locked(dir / "profiles", [&] { return s.DeleteProfileOnIo(root, "Ghost", "Default"); });
    Expect(!res.ok && res.error == "disk_delete_failed", "direct DeleteProfileOnIo under chmod 000 profiles/ fails closed");
    Expect(std::filesystem::exists(dir / "profiles" / "Ghost.json"),
           "Ghost.json still exists on disk");
    Expect(ReadFileText(dir / "global.json").find("Ghost") != string::npos,
           "global.json rolled back when DeleteFile returned EACCES");

    auto res2 = s.DeleteProfileOnIo(root, "Ghost", "Default");
    Expect(res2.ok, "direct DeleteProfileOnIo succeeds after unlock");
    Expect(!std::filesystem::exists(dir / "profiles" / "Ghost.json"),
           "Ghost.json deleted after unlock");
    Expect(ReadFileText(dir / "global.json").find("Ghost") == string::npos,
           "Ghost space removed after unlock");
  }

  // 4. Unsearchable profiles/ during ReconcileOrphanedProfilesOnIo when
  //    global.json is legitimately absent (kNotFound) MUST fail closed.
  {
    auto dir = base_tmp / "missing_global_denied_profiles";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    Expect(zan::WriteJsonAtomicallyOnIo(
               root.AppendASCII("profiles").AppendASCII("Ghost.json"), "{}"),
           "seed Ghost.json without global.json");

    Store s;
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::none);
    auto res = s.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    std::filesystem::permissions(dir / "profiles",
                                 std::filesystem::perms::owner_all);
    Expect(!res.ok && res.error == "profiles_dir_scan_failed",
           "chmod 000 profiles/ with missing global.json fails closed");
    Expect(std::filesystem::exists(dir / "profiles" / "Ghost.json"),
           "Ghost.json untouched while profiles/ unreadable");
  }
#endif

  {
    // 5. Case-insensitive volume protection (macOS APFS & Windows NTFS).
    auto dir = base_tmp / "case_variant";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    auto lower = root.AppendASCII("profiles").AppendASCII("profile 1.json");
    auto canonical = root.AppendASCII("profiles").AppendASCII("Profile 1.json");
    auto ghost = root.AppendASCII("profiles").AppendASCII("Ghost.json");
    auto wj = [](const base::FilePath& p, const string& s) {
      return zan::WriteJsonAtomicallyOnIo(p, s);
    };
    Expect(wj(lower, "{\"favorites\":[\"keep\"]}"), "seed lowercase profile 1.json");
    Expect(wj(ghost, "{}"), "seed Ghost.json alongside case variant");
    const auto id_lower = zan::GetFileIdentityOnIo(lower);
    const auto id_canon = zan::GetFileIdentityOnIo(canonical);
    const auto id_ghost = zan::GetFileIdentityOnIo(ghost);
    Expect(id_lower.status == zan::FileIdentityStatus::kFound, "lowercase file identity found");
    Expect(id_ghost.status == zan::FileIdentityStatus::kFound, "ghost file identity found");
    Expect(!id_lower.SameAs(id_ghost), "distinct files never share OS file identity");
    auto fs_probe_lower = dir / "fs_case_probe_a";
    auto fs_probe_upper = dir / "FS_CASE_PROBE_A";
    Expect(wj(base::FilePath(fs_probe_lower), "x"), "seed independent case-sensitivity probe");
    std::error_code eq_ec;
    const bool volume_case_insensitive =
        std::filesystem::equivalent(fs_probe_lower, fs_probe_upper, eq_ec) && !eq_ec;
    Expect(id_lower.SameAs(id_canon) == volume_case_insensitive,
           "GetFileIdentityOnIo matches independent std::filesystem::equivalent");
    D g{{"spaces", L{D{{"id", "s_def"}, {"profileId", "Default"}},
                     D{{"id", "s_lc"}, {"profileId", "profile 1"}},
                     D{{"id", "s_ghost"}, {"profileId", "Ghost"}}}},
        {"atcRules", L{D{{"id", "r_lc"}, {"targetProfileId", "profile 1"}},
                       D{{"id", "r_ghost"}, {"targetProfileId", "Ghost"}}}}};
    Expect(wj(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed case-variant global.json");
    Store s;
    auto res = s.ReconcileOrphanedProfilesOnIo(root, {"Default", "Profile 1"}, "Default");
    Expect(res.ok, "case-variant reconcile succeeds");
    Expect(!std::filesystem::exists(ghost.p), "genuine orphan Ghost.json deleted");
    string disk = ReadFileText(dir / "global.json");
    Expect(disk.find("s_ghost") == string::npos && disk.find("r_ghost") == string::npos,
           "genuine orphan space and ATC rule stripped");
    if (volume_case_insensitive) {
      Expect(zan::GetFileIdentityOnIo(canonical).status == zan::FileIdentityStatus::kFound,
             "case-insensitive volume preserves live Profile 1.json");
      Expect(ReadFileText(canonical.p).find("keep") != string::npos,
             "live Profile 1.json contents intact");
      Expect(disk.find("s_lc") != string::npos && disk.find("r_lc") != string::npos,
             "case-variant global.json refs aliasing live file preserved");
    }
    // 5b. Directory-only case variant + canonical file with lowercase global.json ref.
    auto dir2 = base_tmp / "case_variant_canon_file";
    std::filesystem::create_directories(dir2 / "profiles");
    base::FilePath root2(dir2);
    auto canon2 = root2.AppendASCII("profiles").AppendASCII("Profile 1.json");
    Expect(wj(canon2, "{\"favorites\":[\"stay\"]}"), "seed canonical Profile 1.json");
    D g2{{"spaces", L{D{{"id", "s_def"}, {"profileId", "Default"}},
                      D{{"id", "s_lc2"}, {"profileId", "profile 1"}}}}};
    Expect(wj(root2.AppendASCII("global.json"), *base::WriteJson(g2)),
           "seed global.json with lowercase profile 1 ref");
    Store s2;
    auto res2 = s2.ReconcileOrphanedProfilesOnIo(root2, {"Default", "Profile 1"}, "Default");
    Expect(res2.ok, "reconcile with canonical file + lowercase ref succeeds");
    if (volume_case_insensitive) {
      Expect(zan::GetFileIdentityOnIo(canon2).status == zan::FileIdentityStatus::kFound,
             "canonical Profile 1.json NOT deleted by lowercase global.json ref");
      Expect(ReadFileText(canon2.p).find("stay") != string::npos,
             "canonical Profile 1.json contents preserved");
    }
    // 5c. Active Profile 1 dir without JSON + lowercase global.json ref alongside Ghost.
    auto user_data = base_tmp / "case_variant_profile_dir_only";
    auto zan_root = user_data / "Zan";
    std::filesystem::create_directories(user_data / "Default");
    std::filesystem::create_directories(user_data / "Profile 1");
    std::filesystem::create_directories(zan_root);
    base::FilePath root3(zan_root);
    D g3{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}},
                      D{{"id", "s_p1_lc"}, {"profileId", "profile 1"}},
                      D{{"id", "s_ghost"}, {"profileId", "Ghost"}}}},
         {"atcRules", L{D{{"id", "r_p1_lc"}, {"targetProfileId", "profile 1"}},
                        D{{"id", "r_ghost"}, {"targetProfileId", "Ghost"}}}}};
    Expect(wj(root3.AppendASCII("global.json"), *base::WriteJson(g3)),
           "seed dir-only profile-dir case probe global.json");
    Store s3;
    auto res3 = s3.ReconcileOrphanedProfilesOnIo(root3, {"Default", "Profile 1"}, "Default");
    Expect(res3.ok && res3.global_updated, "dir-only case probe reconcile succeeds and cleans Ghost");
    string disk3 = ReadFileText(zan_root / "global.json");
    Expect(disk3.find("s_ghost") == string::npos && disk3.find("r_ghost") == string::npos,
           "dir-only case probe strips genuine orphan Ghost");
    if (volume_case_insensitive) {
      Expect(disk3.find("s_p1_lc") != string::npos,
             "dir-only case probe preserves active Profile 1 Space without JSON");
      Expect(disk3.find("r_p1_lc") != string::npos,
             "dir-only case probe preserves active Profile 1 ATC rule without JSON");
    } else {
      Expect(disk3.find("s_p1_lc") == string::npos && disk3.find("r_p1_lc") == string::npos,
             "case-sensitive volume cleans distinct profile 1 with no dir");
    }

    // 5d. Astra PR #57 P2 #3 probe: uppercase `.JSON` extension MUST NOT be
    //     falsely claimed deleted by FinalExtension() == ".json", while genuine
    //     lowercase `RealOrphan.json` IS deleted.
    auto dir4 = base_tmp / "uppercase_ext_probe"; std::filesystem::create_directories(dir4 / "profiles"); base::FilePath root4(dir4);
    auto upper_ext = root4.AppendASCII("profiles").AppendASCII("Upper.JSON"), lower_ext = root4.AppendASCII("profiles").AppendASCII("RealOrphan.json");
    Expect(zan::WriteJsonAtomicallyOnIo(upper_ext, "{}"), "seed Upper.JSON");
    Expect(zan::WriteJsonAtomicallyOnIo(lower_ext, "{}"), "seed RealOrphan.json");
    Store s4; auto res4 = s4.ReconcileOrphanedProfilesOnIo(root4, {"Default"}, "Default");
    Expect(res4.ok, "uppercase ext reconcile succeeds");
    Expect(!std::filesystem::exists(lower_ext.p), "lowercase RealOrphan.json deleted");
    Expect(std::filesystem::exists(upper_ext.p), "non-canonical Upper.JSON left untouched (never falsely claimed deleted)");
  }
  {
    auto dir = base_tmp / "empty_profiles_dir"; std::filesystem::create_directories(dir / "profiles"); base::FilePath root(dir);
    D g{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}, D{{"id", "dead"}, {"profileId", "Ghost"}}}}, {"atcRules", L{D{{"id", "r1"}, {"targetProfileId", "Ghost"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed empty-profiles global.json");
    Store s; auto res = s.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    Expect(res.ok && res.global_updated, "empty profiles/ dir still cleans global.json orphans on Win & POSIX");
    string disk = ReadFileText(dir / "global.json");
    Expect(disk.find("Ghost") == string::npos && disk.find("home") != string::npos, "Ghost stripped while home kept on empty profiles/ dir");
  }
  {
    auto dir = base_tmp / "missing_profiles_dir"; std::filesystem::create_directories(dir); base::FilePath root(dir);
    D g{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}, D{{"id", "dead"}, {"profileId", "Ghost"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed missing-profiles global.json");
    Store s; auto res = s.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default");
    Expect(res.ok && res.global_updated, "missing profiles/ dir still cleans global.json orphans");
    Expect(ReadFileText(dir / "global.json").find("Ghost") == string::npos, "Ghost stripped when profiles/ dir absent");
  }
  {
    auto dir = base_tmp / "delete_default"; std::filesystem::create_directories(dir / "profiles"); base::FilePath root(dir);
    D g{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}}}, {"atcRules", L{D{{"id", "r_def"}, {"targetProfileId", "Default"}}, D{{"id", "r_p1"}, {"targetProfileId", "Profile 1"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed delete_default global.json");
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("profiles").AppendASCII("Default.json"), "{}"), "seed Default.json");
    Store s; auto refused = s.DeleteProfileOnIo(root, "Default", "");
    Expect(!refused.ok && refused.error == "cannot_delete_sole_default_profile", "deleting sole Default without fallback refused");
    auto allowed = s.DeleteProfileOnIo(root, "Default", "Profile 1");
    Expect(allowed.ok && allowed.global_updated, "deleting Default with surviving fallback Profile 1 succeeds");
    Expect(!std::filesystem::exists(dir / "profiles" / "Default.json"), "Default.json removed");
    string disk = ReadFileText(dir / "global.json");
    Expect(disk.find("\"Profile 1\"") != string::npos, "fallback space rebound to Profile 1");
    Expect(disk.find("r_def") == string::npos && disk.find("r_p1") != string::npos, "Default ATC rule stripped while Profile 1 ATC rule kept");
  }
  {
    auto dir = base_tmp / "global_is_dir"; std::filesystem::create_directories(dir / "global.json"); base::FilePath root(dir); Store s; s.EnsureGlobalLoadedOnIo(root);
    Expect(s.io_global_status_ == Store::FileStatus::kError, "directory masquerading as global.json MUST be kError, not kNotFound");
  }
#if !defined(_WIN32)
  {
    auto dir = base_tmp / "rollback_notify_probe";
    std::filesystem::create_directories(dir / "profiles");
    base::FilePath root(dir);
    D g{{"spaces", L{D{{"id", "home"}, {"profileId", "Default"}}, D{{"id", "ghost"}, {"profileId", "Ghost"}}}}};
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "seed rollback probe global.json");
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("profiles").AppendASCII("Ghost.json"), "{}"), "seed rollback probe Ghost.json");
    Store s_ok_rb;
    DualHostStandIn origin_ok_rb, peer_ok_rb;
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    auto io_rb_ok = s_ok_rb.DeleteProfileOnIo(root, "Ghost", "Default");
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_all);
    Expect(!io_rb_ok.ok && io_rb_ok.error == "disk_delete_failed" && !io_rb_ok.global_updated, "successful rollback clears global_updated");
    auto cb_rb_ok = s_ok_rb.DispatchDeleteReply("Ghost", reinterpret_cast<uintptr_t>(&origin_ok_rb), false, std::move(io_rb_ok));
    g_host_write_reply(&origin_ok_rb, 1, cb_rb_ok->ok, cb_rb_ok->version, cb_rb_ok->error, cb_rb_ok->applied.Clone());
    Expect(cb_rb_ok->called && !cb_rb_ok->ok && cb_rb_ok->version == 0 && s_ok_rb.version_ == 0 && s_ok_rb.change_callbacks_.events.empty() && origin_ok_rb.events == 0 && peer_ok_rb.events == 0 && origin_ok_rb.rejects == 1 && origin_ok_rb.resolves == 0, "successful rollback keeps version and emits 0 notifications to both hosts");
    auto deliver_rb = [&](Store& st, DualHostStandIn& orig, DualHostStandIn& peer, const auto& cb, const char* msg) {
      orig.EmitSharedStateChange(st.change_callbacks_.events[0].first, st.change_callbacks_.events[0].second);
      peer.EmitSharedStateChange(st.change_callbacks_.events[0].first, st.change_callbacks_.events[0].second);
      g_host_write_reply(&orig, 1, cb->ok, cb->version, cb->error, cb->applied.Clone());
      Expect(orig.events == 1 && peer.events == 1 && orig.rejects == 1 && orig.resolves == 0, msg);
    };
    Store s_fail_rb; DualHostStandIn origin_fail_rb, peer_fail_rb;
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
    base::g_write_call_count = 0; base::g_fail_write_on_call = 2;
    auto io_rb_fail = s_fail_rb.DeleteProfileOnIo(root, "Ghost", "Default");
    base::g_fail_write_on_call = 0;
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_all);
    Expect(!io_rb_fail.ok && io_rb_fail.error == "disk_delete_failed" && io_rb_fail.global_updated, "failed rollback preserves global_updated=true on IoWriteResult");
    auto cb_rb_fail = s_fail_rb.DispatchDeleteReply("Ghost", reinterpret_cast<uintptr_t>(&origin_fail_rb), false, std::move(io_rb_fail));
    Expect(cb_rb_fail->called && !cb_rb_fail->ok && cb_rb_fail->version == 1 && s_fail_rb.version_ == 1 && s_fail_rb.change_callbacks_.events.size() == 1 && s_fail_rb.change_callbacks_.events[0].first == 0 && *s_fail_rb.change_callbacks_.events[0].second.FindString("scope") == "global", "failed rollback bumps version and broadcasts scope=global with origin=0");
    deliver_rb(s_fail_rb, origin_fail_rb, peer_fail_rb, cb_rb_fail, "both originating host and peer host receive committed global patch while origin request rejects");
    Expect(zan::WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"), *base::WriteJson(g)), "re-seed global.json for reconcile rollback-failed probe");
    Store s_rec_fail; DualHostStandIn origin_rec_fail, peer_rec_fail;
    std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec); base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto io_rec_fail = s_rec_fail.ReconcileOrphanedProfilesOnIo(root, {"Default"}, "Default"); base::g_fail_write_on_call = 0; std::filesystem::permissions(dir / "profiles", std::filesystem::perms::owner_all);
    Expect(!io_rec_fail.ok && io_rec_fail.error == "disk_delete_failed" && io_rec_fail.global_updated, "ReconcileOrphanedProfilesOnIo surfaces step.global_updated on failed rollback");
    auto cb_rec_fail = s_rec_fail.DispatchReconcileReply(reinterpret_cast<uintptr_t>(&origin_rec_fail), std::move(io_rec_fail));
    Expect(cb_rec_fail->called && !cb_rec_fail->ok && cb_rec_fail->version == 1 && s_rec_fail.change_callbacks_.events.size() == 1 && s_rec_fail.change_callbacks_.events[0].first == 0 && *s_rec_fail.change_callbacks_.events[0].second.FindString("scope") == "global", "ReconcileOrphanedProfiles reply broadcasts committed global delta with origin=0 on failed rollback");
    deliver_rb(s_rec_fail, origin_rec_fail, peer_rec_fail, cb_rec_fail, "ReconcileOrphanedProfiles partial commit reaches both origin and peer hosts");
  }
#endif
  {
    Store s_perm;
    for (int i = 0; i < 2; ++i) {
      Store::IoWriteResult ok_res; ok_res.ok = true;
      auto r = s_perm.DispatchDeleteReply(i == 0 ? "P1" : "P2", i + 1, i == 1, std::move(ok_res));
      Expect(r->called && r->ok && s_perm.change_callbacks_.events.size() == static_cast<size_t>(i + 1) && s_perm.change_callbacks_.events[i].second.FindBool("permanent") == (i == 1), "DeleteProfile broadcasts explicit permanent flag");
    }
  }

  const double kSyncNow = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
  auto put_j = [](const std::filesystem::path& p, const D& d) { base::ImportantFileWriter::WriteFileAtomically(base::FilePath(p), *base::WriteJson(d)); };
  auto mk_dir = [&](const char* name) { auto d = base_tmp / name; std::filesystem::create_directories(d / "profiles"); return d; };
  // Below tests pass pre-normalized inbox dicts directly to MergeSyncedSpacesOnIo (not linking zan_sync_data.cc).
  {
    auto dir = mk_dir("sync_write_reply_parity"), dir_all = mk_dir("sync_write_all_suppressed"); base::FilePath root(dir); std::string raw_g, raw_p;
    put_j(dir / "global.json", D{{"spaces", L{D{{"id", "sp-keep"}, {"profileId", "Default"}, {"name", "Keep"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "sp-stale"}, {"profileId", "Default"}, {"name", "Stale"}, {"updated_at_ms", kSyncNow - 9000.0}}}}, {"syncTombstones", D{{"spaces", L{D{{"id", "sp-stale"}, {"profileId", "Default"}, {"updated_at_ms", kSyncNow - 7000.0}, {"deleted_at_ms", kSyncNow - 7000.0}}}}}}}); Store sg;
    auto wr_g = sg.DispatchWriteReply("", sg.WriteGlobalOnIo(root, D{{"spaces", L{D{{"id", "sp-keep"}, {"profileId", "Default"}, {"name", "Keep2"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "sp-stale"}, {"profileId", "Default"}, {"name", "Stale"}, {"updated_at_ms", kSyncNow - 9000.0}}}}}));
    base::ReadFileToStringWithMaxSize(base::FilePath(dir / "global.json"), &raw_g, 1 << 20); auto disk_g = base::JSONReader::ReadDict(raw_g, 0);
    Expect(wr_g->ok && wr_g->applied.FindList("spaces")->size() == 1 && zan::TextOf((*wr_g->applied.FindList("spaces"))[0], "id") == "sp-keep" && *base::WriteJson(D{{"s", wr_g->applied.FindList("spaces")->Clone()}}) == *base::WriteJson(D{{"s", disk_g->FindList("spaces")->Clone()}}) && *base::WriteJson(D{{"s", sg.change_callbacks_.events.back().second.FindDict("data")->FindList("spaces")->Clone()}}) == *base::WriteJson(D{{"s", disk_g->FindList("spaces")->Clone()}}), "WriteGlobal reply applied==disk==Notify");
    put_j(dir_all / "global.json", D{{"spaces", L{D{{"id", "sp-stale"}, {"profileId", "Default"}, {"name", "Stale"}, {"updated_at_ms", kSyncNow - 9000.0}}}}, {"syncTombstones", D{{"spaces", L{D{{"id", "sp-stale"}, {"profileId", "Default"}, {"updated_at_ms", kSyncNow - 7000.0}, {"deleted_at_ms", kSyncNow - 7000.0}}}}}}}); Store s_all; auto wr_all = s_all.WriteGlobalOnIo(base::FilePath(dir_all), D{{"spaces", L{D{{"id", "sp-stale"}, {"profileId", "Default"}, {"name", "Stale"}, {"updated_at_ms", kSyncNow - 9000.0}}}}});
    Expect(wr_all.ok && wr_all.effective_patch.FindList("spaces") && wr_all.effective_patch.FindList("spaces")->empty(), "full tombstone suppression yields empty list");
    put_j(dir / "profiles" / "Default.json", D{{"favorites", L{D{{"id", "f-keep"}, {"url", "https://keep.test"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "f-stale"}, {"url", "https://stale.test"}, {"updated_at_ms", kSyncNow - 9000.0}}}}, {"syncTombstones", D{{"favorites", L{D{{"id", "f-stale"}, {"updated_at_ms", kSyncNow - 7000.0}, {"deleted_at_ms", kSyncNow - 7000.0}}}}}}});
    auto wr_p = sg.DispatchWriteReply("Default", sg.WriteProfileOnIo(root, "Default", D{{"favorites", L{D{{"id", "f-keep"}, {"url", "https://keep2.test"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "f-stale"}, {"url", "https://stale.test"}, {"updated_at_ms", kSyncNow - 9000.0}}}}}));
    base::ReadFileToStringWithMaxSize(base::FilePath(dir / "profiles" / "Default.json"), &raw_p, 1 << 20); auto disk_p = base::JSONReader::ReadDict(raw_p, 0);
    Expect(wr_p->ok && wr_p->applied.FindList("favorites")->size() == 1 && zan::TextOf((*wr_p->applied.FindList("favorites"))[0], "id") == "f-keep" && *base::WriteJson(D{{"f", wr_p->applied.FindList("favorites")->Clone()}}) == *base::WriteJson(D{{"f", disk_p->FindList("favorites")->Clone()}}) && *base::WriteJson(D{{"f", sg.change_callbacks_.events.back().second.FindDict("data")->FindList("favorites")->Clone()}}) == *base::WriteJson(D{{"f", disk_p->FindList("favorites")->Clone()}}), "WriteProfile reply applied==disk==Notify");
    auto mdir = mk_dir("sync_5col_and_boosts_untouched"); base::FilePath mroot(mdir);
    auto mk_sp = [&](const char* id, const char* pid, const char* nm, double u) { return D{{"id", id}, {"profileId", pid}, {"name", nm}, {"order", 0.0}, {"updated_at_ms", u}}; };
    auto mk_tb = [&](const char* id, double u, double d) { return D{{"id", id}, {"updated_at_ms", u}, {"deleted_at_ms", d}}; };
    D init_g{{"spaces", L{mk_sp("sp-1", "Default", "Local1", kSyncNow - 5000.0), mk_sp("sp-other", "Other", "Other1", kSyncNow - 5000.0)}}, {"syncTombstones", D{{"spaces", L{D{{"id", "sp-t"}, {"profileId", "Default"}, {"updated_at_ms", kSyncNow - 5000.0}, {"deleted_at_ms", kSyncNow - 5000.0}}, D{{"id", "sp-other-dead"}, {"profileId", "Other"}, {"updated_at_ms", kSyncNow - 5000.0}, {"deleted_at_ms", kSyncNow - 5000.0}}}}}}};
    D init_p{{"favorites", L{D{{"id", "fav-loc"}, {"url", "https://fav.test"}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"folders", L{D{{"id", "fld-loc"}, {"title", "Loc"}, {"spaceId", "sp-1"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-child"}, {"title", "Child"}, {"spaceId", "sp-1"}, {"parentId", "fld-loc"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-c1"}, {"title", "C1"}, {"spaceId", "sp-1"}, {"parentId", "fld-c2"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-c2"}, {"title", "C2"}, {"spaceId", "sp-1"}, {"parentId", "fld-c1"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-desc"}, {"title", "Desc"}, {"spaceId", "sp-1"}, {"parentId", "fld-c1"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-wild"}, {"title", "Wild"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-wchild"}, {"title", "WChild"}, {"spaceId", "sp-1"}, {"parentId", "fld-wild"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "fld-empty-sp"}, {"title", "EmptySp"}, {"parentId", "fld-c1"}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"pinnedTabs", L{D{{"id", "pin-loc"}, {"url", "https://loc.test"}, {"spaceId", "sp-1"}, {"folderId", "fld-loc"}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "pin-file"}, {"url", "file:///local.html"}, {"spaceId", "sp-1"}, {"folderId", "fld-loc"}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"archivedTabs", L{D{{"id", "a-file"}, {"url", "file:///local.txt"}, {"archivedAt", 9000.0}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "a-del"}, {"url", "https://del.test"}, {"spaceId", "sp-1"}, {"archivedAt", 4000.0}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"boosts", L{D{{"id", "proto-b1"}, {"host", "example.com"}, {"css", "old{}"}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"syncTombstones", D{{"favorites", L{mk_tb("fav-t", kSyncNow - 5000.0, kSyncNow - 5000.0)}}, {"folders", L{mk_tb("fld-t", kSyncNow - 5000.0, kSyncNow - 5000.0)}}, {"pinnedTabs", L{mk_tb("pin-t", kSyncNow - 5000.0, kSyncNow - 5000.0)}}, {"boosts", L{mk_tb("b-t", kSyncNow - 5000.0, kSyncNow - 5000.0)}}}}};
    put_j(mdir / "global.json", init_g); put_j(mdir / "profiles" / "Default.json", init_p); Store sm, sm_rel;
    Expect(!sm.MergeSyncedSpacesOnIo(mroot, "Default", D{}, std::make_shared<std::atomic<bool>>(true)).ok, "MergeSyncedSpacesOnIo honors cancel_flag");
    D inc{{"spaces", L{D{{"id", "sp-1"}, {"name", "Remote1"}, {"updated_at_ms", kSyncNow}}, D{{"id", "sp-other"}, {"name", "Hijack"}, {"updated_at_ms", kSyncNow}}, D{{"id", "sp-other-dead"}, {"name", "HijackDead"}, {"updated_at_ms", kSyncNow}}, D{{"id", "sp-new"}, {"name", "New"}, {"updated_at_ms", kSyncNow}}}}, {"favorites", L{D{{"id", "fav-loc"}, {"url", "https://fav-r.test"}, {"updated_at_ms", kSyncNow}}, D{{"id", "fav-new"}, {"url", "https://fav-n.test"}, {"updated_at_ms", kSyncNow}}}}, {"folders", L{mk_tb("fld-loc", kSyncNow, kSyncNow), D{{"id", "fld-new"}, {"title", "NewF"}, {"spaceId", "sp-new"}, {"parentId", "fld-child"}, {"updated_at_ms", kSyncNow}}, D{{"id", "fld-bad"}, {"title", "Bad"}, {"spaceId", "sp-other"}, {"updated_at_ms", kSyncNow}}}}, {"pinnedTabs", L{D{{"id", "pin-new"}, {"url", "https://new.test"}, {"spaceId", "sp-1"}, {"folderId", "fld-new"}, {"updated_at_ms", kSyncNow}}, D{{"id", "pin-bad"}, {"url", "https://bad.test"}, {"spaceId", "sp-other"}, {"updated_at_ms", kSyncNow}}}}, {"archivedTabs", L{D{{"id", "a-file"}, {"url", "https://spoof.test"}, {"spaceId", "sp-1"}, {"archivedAt", 9500.0}, {"updated_at_ms", kSyncNow}}, D{{"id", "a-bad-sp"}, {"url", "https://bad.test"}, {"spaceId", "sp-other"}, {"archivedAt", 6000.0}, {"updated_at_ms", kSyncNow}}, mk_tb("a-del", kSyncNow, kSyncNow), D{{"id", "a-ok"}, {"url", "https://ok.test"}, {"spaceId", "sp-1"}, {"archivedAt", 5000.0}, {"updated_at_ms", kSyncNow}}}}, {"boosts", L{D{{"id", "proto-b1"}, {"host", "example.com"}, {"css", "remote{}"}, {"updated_at_ms", kSyncNow}}, D{{"id", "b-new"}, {"host", "new.test"}, {"css", "n{}"}, {"updated_at_ms", kSyncNow}}}}};
    auto m_res = sm.MergeSyncedSpacesOnIo(mroot, "Default", inc.Clone(), std::make_shared<std::atomic<bool>>(false)); int wc_m = base::g_write_call_count; auto m_rep = sm.MergeSyncedSpacesOnIo(mroot, "Default", inc.Clone(), std::make_shared<std::atomic<bool>>(false));
    const auto* m_st = m_res.effective_patch.FindDict("syncTombstones");
    Expect(m_res.ok && m_res.global_updated && m_res.effective_patch.contains("boosts") && m_st && !m_st->contains("boosts") && m_res.effective_patch.contains("favorites") && m_res.effective_patch.contains("folders") && m_res.effective_patch.contains("pinnedTabs") && m_res.effective_patch.contains("archivedTabs") && m_rep.ok && !m_rep.global_updated && m_rep.effective_patch.empty() && base::g_write_call_count == wc_m, "6-col merge updates global+profile, emits changed collections, 2nd round 0 writes");
    Expect(sm_rel.MergeSyncedSpacesOnIo(mroot, "Default", inc.Clone(), nullptr).ok && base::g_write_call_count == wc_m, "reloaded store replays 6-col merge with 0 writes");
    const auto& dp = sm_rel.io_profiles_["Default"]; const auto* at = dp.FindList("archivedTabs"); const auto* pt = dp.FindList("pinnedTabs"); const auto* fl = dp.FindList("folders"); const auto* bt = dp.FindList("boosts"); const auto* dpt = dp.FindDict("syncTombstones");
    bool fl_ok = fl && fl->size() == 8, pt_ok = pt && pt->size() == 3;
    if (fl_ok) for (const auto& fv : *fl) { const std::string fid = zan::TextOf(fv, "id"), pid = zan::TextOf(fv, "parentId"); if (fid == "fld-desc" ? pid != "fld-c1" : (fid == "fld-wchild" ? pid != "fld-wild" : !pid.empty())) fl_ok = false; }
    if (pt_ok) for (const auto& pv : *pt) if (!zan::TextOf(pv, "folderId").empty()) pt_ok = false;
    Expect(sm_rel.io_global_.FindList("spaces")->size() == 3 && zan::TextOf((*sm_rel.io_global_.FindList("spaces"))[1], "name") == "Other1" && ReadFileText(mdir / "global.json").find("HijackDead") == string::npos && at->size() == 2 && zan::TextOf((*at)[0], "id") == "a-file" && zan::TextOf((*at)[1], "id") == "a-ok" && fl_ok && pt_ok, "cross-profile live+tombstone space hijack rejected, folders break cycle preserving fld-desc->fld-c1, pinnedTabs clear invalid folderId");
    const std::string h_ex = zan::BoostSyncIdForHost("example.com"), h_new = zan::BoostSyncIdForHost("new.test");
    auto b_clr = sm.MergeSyncedSpacesOnIo(mroot, "Default", D{{"boosts", L{D{{"id", "proto-b1"}, {"host", "example.com"}, {"css", ""}, {"customCss", "stale{}"}, {"updated_at_ms", kSyncNow + 10.0}}}}}, nullptr);
    const bool clr_ok = b_clr.ok && zan::TextOf((*sm.io_profiles_["Default"].FindList("boosts"))[0], "customCss").empty();
    auto b_rm = sm.WriteProfileOnIo(mroot, "Default", D{{"__ops", D{{"boosts", D{{"remove", L{"example.com"}}}}}}});
    const auto* bt_after = sm.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts");
    bool has_h_ex_tomb = false; for (const auto& tv : *bt_after) if (zan::TextOf(tv, "id") == h_ex) has_h_ex_tomb = true;
    auto eq_list = [](const D& a, const D& b, const char* k) { return *base::WriteJson(D{{"v", a.FindList(k)->Clone()}}) == *base::WriteJson(D{{"v", b.FindList(k)->Clone()}}); };
    Expect(bt && bt->size() == 2 && zan::TextOf((*bt)[0], "id") == h_ex && zan::TextOf((*bt)[1], "id") == h_new && zan::TextOf((*bt)[0], "css") == "remote{}" && zan::TextOf((*bt)[0], "customCss") == "remote{}" && clr_ok && zan::TextOf((*sm.io_profiles_["Default"].FindList("boosts"))[0], "id") == h_new && b_rm.ok && has_h_ex_tomb && eq_list(*dpt, *init_p.FindDict("syncTombstones"), "favorites") && dpt->FindList("folders")->size() == 2 && eq_list(*dpt, *init_p.FindDict("syncTombstones"), "pinnedTabs") && dpt->FindList("archivedTabs")->size() == 1, "boosts upgrade to h-<sha256>, clear customCss, emit hashed tombstones; merged tombstones persisted");
    // R5/R6 Boost regressions: unrelated write preserves timestamps/tombstones, legacy host tomb migration, order-independent dedup, Zap empty css.
    auto r5_dir = mk_dir("sync_boost_r5_regress"); base::FilePath r5_root(r5_dir); Store sr5;
    const double kDay = 86400000.0; const std::string h_x = zan::BoostSyncIdForHost("x.test"), h_y = zan::BoostSyncIdForHost("y.test"), h_z = zan::BoostSyncIdForHost("z.test"), kUuid = "550e8400-e29b-41d4-a716-446655440000";
    put_j(r5_dir / "profiles" / "Default.json", D{{"boosts", L{D{{"host", "x.test"}, {"customCss", "x{}"}, {"updated_at_ms", kSyncNow - 100.0}}, D{{"host", "y.test"}, {"customCss", "y{}"}}, D{{"id", kUuid}, {"host", "z.test"}, {"customCss", "z{}"}, {"updated_at_ms", kSyncNow - 100.0}}}}, {"syncTombstones", D{{"boosts", L{D{{"id", "del.test"}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}, D{{"id", kUuid}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}}}}}});
    Expect(sr5.WriteProfileOnIo(r5_root, "Default", D{{"favorites", L{D{{"id", "f1"}, {"url", "https://f.test"}}}}}).ok, "unrelated favorites write succeeds");
    const auto* r5_b = sr5.io_profiles_["Default"].FindList("boosts"); const auto* r5_t = sr5.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts");
    Expect(r5_b && r5_b->size() == 3 && (*r5_b)[0].GetDict().FindDouble("updated_at_ms").value_or(-1.0) == kSyncNow - 100.0 && !(*r5_b)[1].GetDict().contains("updated_at_ms") && (*r5_b)[2].GetDict().FindDouble("updated_at_ms").value_or(-1.0) == kSyncNow - 100.0 && r5_t && r5_t->size() == 2 && zan::TextOf((*r5_t)[0], "id") == zan::BoostSyncIdForHost("del.test") && (*r5_t)[0].GetDict().FindDouble("deleted_at_ms").value_or(0.0) == kSyncNow - kDay && zan::TextOf((*r5_t)[1], "id") == kUuid, "unrelated write preserves Boost updated_at_ms, migrates legacy host tomb, keeps UUID tomb");
    Expect(sr5.MergeSyncedSpacesOnIo(r5_root, "Default", D{{"boosts", L{D{{"id", h_x}, {"domain", "x.test"}, {"css", "x20{}"}, {"updated_at_ms", kSyncNow - 50.0}}, D{{"id", h_z}, {"updated_at_ms", kSyncNow - 50.0}, {"deleted_at_ms", kSyncNow - 50.0}}, D{{"id", zan::BoostSyncIdForHost("del.test")}, {"domain", "del.test"}, {"css", "old{}"}, {"updated_at_ms", kSyncNow - 2 * kDay}}}}}, nullptr).ok, "remote newer edit/delete win over migrated Boosts while legacy host tomb blocks older live");
    const auto* r5_b2 = sr5.io_profiles_["Default"].FindList("boosts");
    Expect(r5_b2 && r5_b2->size() == 2 && zan::TextOf((*r5_b2)[0], "customCss") == "x20{}" && zan::TextOf((*r5_b2)[1], "host") == "y.test", "x.test updated to x20{}, z.test deleted, del.test did not resurrect");
    auto r5_ed = sr5.WriteProfileOnIo(r5_root, "Default", D{{"__ops", D{{"boosts", D{{"upsert", L{D{{"host", "x.test"}, {"colorHex", "#112233"}}}}}}}}});
    Expect(r5_ed.ok && (*sr5.io_profiles_["Default"].FindList("boosts"))[0].GetDict().FindDouble("updated_at_ms").value_or(0.0) > kSyncNow - 50.0, "real Boost content edit still bumps updated_at_ms");
    const auto exp_leg = zan::sync_data_test::ExportLwwCollection(L{}, D{{"boosts", L{D{{"id", "x.test"}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}, D{{"id", kUuid}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}}}}, "boosts");
    Expect(exp_leg.size() == 1 && zan::TextOf(exp_leg[0], "id") == h_x, "ExportLwwCollection migrates legacy host tomb to h-<sha256> and omits plaintext/UUID");
    const auto inc_leg = zan::sync_data_test::PrepareSyncInboxSpacesPatch(D{{"updated_at_ms", kSyncNow}, {"spaces", L{}}, {"favorites", L{}}, {"folders", L{}}, {"pinnedTabs", L{}}, {"archivedTabs", L{}}, {"boosts", L{D{{"id", "y.test"}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}, D{{"id", kUuid}, {"updated_at_ms", kSyncNow - kDay}, {"deleted_at_ms", kSyncNow - kDay}}}}});
    Expect(inc_leg && inc_leg->FindList("boosts")->size() == 1 && zan::TextOf((*inc_leg->FindList("boosts"))[0], "id") == h_y, "PrepareSyncInboxSpacesPatch canonicalizes legacy host tomb to h-<sha256> and skips UUID");
    const D bx{{"host", "x.test"}, {"customCss", "x{}"}, {"updated_at_ms", 50.0}}, by{{"host", "x.test"}, {"customCss", "y{}"}, {"updated_at_ms", 50.0}};
    const auto exp_xy = zan::sync_data_test::ExportLwwCollection(L{bx.Clone(), by.Clone()}, D{}, "boosts"), exp_yx = zan::sync_data_test::ExportLwwCollection(L{by.Clone(), bx.Clone()}, D{}, "boosts");
    Expect(exp_xy.size() == 1 && exp_yx.size() == 1 && *base::WriteJson(D{{"b", exp_xy.Clone()}}) == *base::WriteJson(D{{"b", exp_yx.Clone()}}), "ExportLwwCollection same-host same-ms Boost dedup is order-independent");
    const D zap_b{{"host", "zap.test"}, {"zappedSelectors", L{".ad"}}, {"updated_at_ms", kSyncNow}};
    const auto exp_zap = zan::sync_data_test::ExportLwwCollection(L{zap_b.Clone()}, D{}, "boosts");
    const auto inc_zap = zan::sync_data_test::PrepareSyncInboxSpacesPatch(D{{"updated_at_ms", kSyncNow}, {"spaces", L{}}, {"favorites", L{}}, {"folders", L{}}, {"pinnedTabs", L{}}, {"archivedTabs", L{}}, {"boosts", L{D{{"id", zan::BoostSyncIdForHost("zap.test")}, {"domain", "zap.test"}, {"css", ""}, {"customCss", "body{color:red}"}, {"updated_at_ms", kSyncNow}}}}});
    Expect(exp_zap.size() == 1 && exp_zap[0].GetDict().FindString("css") && exp_zap[0].GetDict().FindString("css")->empty() && exp_zap[0].GetDict().FindString("customCss") && exp_zap[0].GetDict().FindString("customCss")->empty() && inc_zap && sr5.MergeSyncedSpacesOnIo(r5_root, "Default", inc_zap->Clone(), nullptr).ok, "Zap-only Boost emits empty css+customCss and incoming empty css clears stale customCss");
    bool zap_cleared = false; for (const auto& v : *sr5.io_profiles_["Default"].FindList("boosts")) if (zan::TextOf(v, "host") == "zap.test") zap_cleared = zan::TextOf(v, "customCss").empty();
    const D c_abs{{"host", "tie.test"}, {"updated_at_ms", 50.0}}, c_emp{{"host", "tie.test"}, {"customCss", ""}, {"updated_at_ms", 50.0}}, n_emp{{"host", "tie.test"}, {"name", ""}, {"updated_at_ms", 50.0}};
    auto exp_j = [](const D& a, const D& b) { return *base::WriteJson(D{{"b", zan::sync_data_test::ExportLwwCollection(L{a.Clone(), b.Clone()}, D{}, "boosts")}}); };
    Expect(zap_cleared && exp_j(c_abs, c_emp) == exp_j(c_emp, c_abs) && exp_j(c_abs, n_emp) == exp_j(n_emp, c_abs), "Zap merge has empty customCss and absent-vs-empty Boost export dedup is order-independent");
    // #1738: single-label legacy Boost tombstone alias bidirectional regression across PrepareSyncInboxSpacesPatch -> MergeSyncedSpacesOnIo.
    auto p1738 = [&](L bl) { return zan::sync_data_test::PrepareSyncInboxSpacesPatch(D{{"updated_at_ms", kSyncNow}, {"spaces", L{}}, {"favorites", L{}}, {"folders", L{}}, {"pinnedTabs", L{}}, {"archivedTabs", L{}}, {"boosts", std::move(bl)}}); };
    const std::string h_pr = zan::BoostSyncIdForHost("printer");
    auto pr1_d = mk_dir("sync_1738_loc_tomb"), pr2_d = mk_dir("sync_1738_rem_tomb"), pr3_d = mk_dir("sync_1738_same_batch"); Store spr1, spr2, spr3;
    put_j(pr1_d / "profiles" / "Default.json", D{{"syncTombstones", D{{"boosts", L{D{{"id", "printer"}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}}}}}});
    const auto p1 = p1738(L{D{{"id", "printer"}, {"domain", "printer"}, {"css", "old{}"}, {"updated_at_ms", kSyncNow - 200.0}}});
    Expect(p1 && spr1.MergeSyncedSpacesOnIo(base::FilePath(pr1_d), "Default", p1->Clone(), nullptr).ok && (!spr1.io_profiles_["Default"].FindList("boosts") || spr1.io_profiles_["Default"].FindList("boosts")->empty()) && zan::TextOf((*spr1.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts"))[0], "id") == h_pr && ReadFileText(pr1_d / "profiles" / "Default.json").find("__boost_") == string::npos, "local printer@20 legacy tomb suppresses remote printer@10 live via PrepareSyncInboxSpacesPatch without internal field leak");
    put_j(pr2_d / "profiles" / "Default.json", D{{"boosts", L{D{{"id", "printer"}, {"host", "printer"}, {"customCss", "old{}"}, {"updated_at_ms", kSyncNow - 200.0}}}}});
    const auto p2 = p1738(L{D{{"id", "printer"}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}, D{{"id", kUuid}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}, D{{"id", "bad..host"}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}, D{{"id", "javascript:alert(1)"}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}});
    const auto* pr2_t = (p2 && spr2.MergeSyncedSpacesOnIo(base::FilePath(pr2_d), "Default", p2->Clone(), nullptr).ok) ? spr2.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts") : nullptr;
    Expect(p2 && !p2->FindList("boosts") && spr2.io_profiles_["Default"].FindList("boosts")->empty() && pr2_t && pr2_t->size() == 1 && zan::TextOf((*pr2_t)[0], "id") == h_pr && ReadFileText(pr2_d / "profiles" / "Default.json").find("__boost_") == string::npos && ReadFileText(pr2_d / "profiles" / "Default.json").find(kUuid) == string::npos, "remote printer@20 legacy tomb deletes local printer@10 live and rejects UUID/invalid host tombs with clean disk JSON");
    const auto p3 = p1738(L{D{{"id", "printer"}, {"updated_at_ms", kSyncNow - 100.0}, {"deleted_at_ms", kSyncNow - 100.0}}, D{{"id", "printer"}, {"domain", "printer"}, {"css", "old{}"}, {"updated_at_ms", kSyncNow - 200.0}}});
    const auto* pr3_t = (p3 && spr3.MergeSyncedSpacesOnIo(base::FilePath(pr3_d), "Default", p3->Clone(), nullptr).ok) ? spr3.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts") : nullptr;
    Expect(p3 && (!spr3.io_profiles_["Default"].FindList("boosts") || spr3.io_profiles_["Default"].FindList("boosts")->empty()) && pr3_t && pr3_t->size() == 1 && zan::TextOf((*pr3_t)[0], "id") == h_pr && ReadFileText(pr3_d / "profiles" / "Default.json").find("__boost_") == string::npos, "same-batch inbox printer@20 legacy tomb beats printer@10 live with clean disk JSON");
    auto ls_dir = mk_dir("sync_last_space_guard"), cs_dir = mk_dir("sync_cascade_lower_bound"), ren_dir = mk_dir("sync_reorder_restart_order"), rb_dir = mk_dir("sync_prepend_no_order"), df_dir = mk_dir("sync_merge_double_fault"); Store sls, scasc, sren1, sren2, smdf;
    put_j(ls_dir / "global.json", D{{"spaces", L{mk_sp("sp-only", "Default", "Only", kSyncNow - 5000.0)}}});
    Expect(sls.MergeSyncedSpacesOnIo(base::FilePath(ls_dir), "Default", D{{"spaces", L{mk_tb("sp-only", kSyncNow, kSyncNow)}}}, nullptr).ok && sls.io_global_.FindList("spaces")->size() == 1 && (*sls.io_global_.FindList("spaces"))[0].GetDict().FindDouble("updated_at_ms").value_or(0.0) == kSyncNow - 5000.0, "last-space safeguard keeps sole space without bumping updated_at_ms");
    put_j(cs_dir / "global.json", D{{"spaces", L{mk_sp("S", "Default", "S", kSyncNow - 5000.0), mk_sp("T", "Default", "T", kSyncNow - 5000.0)}}});
    put_j(cs_dir / "profiles" / "Default.json", D{{"favorites", L{D{{"id", "fav-keep"}, {"url", "https://fav.test"}, {"spaceId", "S"}, {"updated_at_ms", kSyncNow - 1000.0}}}}, {"folders", L{D{{"id", "F1"}, {"title", "F1"}, {"spaceId", "S"}, {"updated_at_ms", kSyncNow - 1000.0}}, D{{"id", "F2"}, {"title", "F2"}, {"spaceId", "S"}, {"updated_at_ms", kSyncNow - 1000.0}}}}, {"pinnedTabs", L{D{{"id", "P1"}, {"url", "https://p.test"}, {"spaceId", "S"}, {"updated_at_ms", kSyncNow - 1000.0}}}}, {"archivedTabs", L{D{{"id", "A1"}, {"url", "https://a.test"}, {"spaceId", "S"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 1000.0}}}}, {"tabMetaByUrl", D{{"https://drop.test", D{{"spaceId", "S"}}}, {"https://keep.test", D{{"spaceId", "T"}}}}}});
    auto cs_r1 = scasc.MergeSyncedSpacesOnIo(base::FilePath(cs_dir), "Default", D{{"spaces", L{mk_tb("S", kSyncNow, kSyncNow)}}, {"folders", L{D{{"id", "F1"}, {"title", "Old"}, {"spaceId", "T"}, {"updated_at_ms", kSyncNow - 2000.0}}, mk_tb("F2", kSyncNow - 500.0, kSyncNow - 500.0)}}, {"pinnedTabs", L{D{{"id", "P1"}, {"url", "https://p.test"}, {"spaceId", "T"}, {"updated_at_ms", kSyncNow - 2000.0}}}}, {"archivedTabs", L{D{{"id", "A1"}, {"url", "https://a.test"}, {"spaceId", "T"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 2000.0}}}}}, nullptr);
    const auto& cs_p = scasc.io_profiles_["Default"]; const auto* cs_meta = cs_p.FindDict("tabMetaByUrl"); double f2_del = 0.0;
    if (const auto* ftl = cs_p.FindDict("syncTombstones") ? cs_p.FindDict("syncTombstones")->FindList("folders") : nullptr) for (const auto& tv : *ftl) if (zan::TextOf(tv, "id") == "F2") f2_del = tv.GetDict().FindDouble("deleted_at_ms").value_or(0.0);
    Expect(cs_r1.ok && f2_del >= kSyncNow && cs_p.FindList("folders")->empty() && cs_p.FindList("pinnedTabs")->empty() && cs_p.FindList("archivedTabs")->empty() && cs_p.FindList("favorites")->size() == 1 && zan::TextOf((*cs_p.FindList("favorites"))[0], "id") == "fav-keep" && cs_meta && !cs_meta->contains("https://drop.test") && cs_meta->contains("https://keep.test") && cs_r1.effective_patch.FindDict("tabMetaByUrl") != nullptr, "space-deletion cascade raises F2 tomb>=S_del, preserves profile favorites and surviving tabMetaByUrl");
    auto cs_r2 = scasc.MergeSyncedSpacesOnIo(base::FilePath(cs_dir), "Default", D{{"folders", L{D{{"id", "F1"}, {"title", "Replay"}, {"spaceId", "T"}, {"updated_at_ms", kSyncNow - 500.0}}, D{{"id", "F2"}, {"title", "Replay2"}, {"spaceId", "T"}, {"updated_at_ms", kSyncNow - 200.0}}}}, {"pinnedTabs", L{D{{"id", "P1"}, {"url", "https://p.test"}, {"spaceId", "T"}, {"updated_at_ms", kSyncNow - 500.0}}}}, {"archivedTabs", L{D{{"id", "A1"}, {"url", "https://a.test"}, {"spaceId", "T"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 500.0}}}}}, nullptr);
    Expect(cs_r2.ok && cs_p.FindList("folders")->empty() && cs_p.FindList("pinnedTabs")->empty() && cs_p.FindList("archivedTabs")->empty(), "cascade lower-bound tombstones block replay resurrection of F1/P1/A1");
    put_j(ren_dir / "profiles" / "Default.json", D{{"favorites", L{D{{"id", "B"}, {"url", "https://b.test"}, {"order", 1.0}, {"updated_at_ms", kSyncNow + 50.0}}, D{{"id", "A"}, {"url", "https://a.test"}, {"order", 0.0}, {"updated_at_ms", kSyncNow + 50.0}}}}});
    D inc_ra{{"favorites", L{D{{"id", "A"}, {"url", "https://a.test"}, {"order", 0.0}, {"updated_at_ms", kSyncNow}}, D{{"id", "B"}, {"url", "https://b.test"}, {"order", 1.0}, {"updated_at_ms", kSyncNow}}, D{{"id", "C"}, {"url", "https://c.test"}, {"order", 2.0}, {"updated_at_ms", kSyncNow + 50.0}}}}};
    auto m_ra1 = sren1.MergeSyncedSpacesOnIo(base::FilePath(ren_dir), "Default", inc_ra.Clone(), nullptr); int wc_ra = base::g_write_call_count; auto m_ra2 = sren1.MergeSyncedSpacesOnIo(base::FilePath(ren_dir), "Default", inc_ra.Clone(), nullptr); const auto* rfa = sren1.io_profiles_["Default"].FindList("favorites");
    Expect(m_ra1.ok && m_ra2.ok && wc_ra == base::g_write_call_count && rfa->size() == 3 && zan::TextOf((*rfa)[0], "id") == "B" && zan::TextOf((*rfa)[1], "id") == "A" && zan::TextOf((*rfa)[2], "id") == "C", "concurrent reorder after restart preserves [B,A,C] idempotently with 0 writes");
    Expect(sren2.WriteProfileOnIo(base::FilePath(rb_dir), "Default", D{{"favorites", L{D{{"id", "A"}, {"url", "https://a.test"}, {"updated_at_ms", kSyncNow}}}}}).ok, "seed A before export");
    const uint64_t r_rb = sren2.io_sync_rev_; const double a_ts = (*sren2.io_profiles_["Default"].FindList("favorites"))[0].GetDict().FindDouble("updated_at_ms").value_or(kSyncNow);
    Expect(sren2.WriteProfileOnIo(base::FilePath(rb_dir), "Default", D{{"favorites", L{D{{"id", "B"}, {"url", "https://b.test"}, {"updated_at_ms", a_ts + 10.0}}, D{{"id", "A"}, {"url", "https://a.test"}, {"updated_at_ms", a_ts}}}}}).ok, "local prepend B before A without explicit order");
    auto m_rb = sren2.MergeSyncedSpacesOnIo(base::FilePath(rb_dir), "Default", D{{"favorites", L{D{{"id", "A"}, {"url", "https://a.test"}, {"order", 0.0}, {"updated_at_ms", a_ts}}, D{{"id", "C"}, {"url", "https://c.test"}, {"order", 1.0}, {"updated_at_ms", a_ts}}}}}, nullptr, r_rb); const auto* rfb = sren2.io_profiles_["Default"].FindList("favorites");
    Expect(m_rb.ok && rfb->size() == 3 && zan::TextOf((*rfb)[0], "id") == "B" && zan::TextOf((*rfb)[1], "id") == "A" && zan::TextOf((*rfb)[2], "id") == "C", "local prepend without order merges mixed-order [B,A,C] cleanly");
    put_j(df_dir / "global.json", D{{"spaces", L{mk_sp("S", "Default", "S", kSyncNow - 5000.0)}}}); put_j(df_dir / "profiles" / "Default.json", D{{"arcImportCardDismissed", true}});
    D df_inc{{"spaces", L{D{{"id", "S2"}, {"name", "S2"}, {"updated_at_ms", kSyncNow}}}}, {"favorites", L{D{{"id", "f-rb"}, {"url", "https://rb.test"}, {"updated_at_ms", kSyncNow}}}}};
    base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto df_ok_rb = smdf.MergeSyncedSpacesOnIo(base::FilePath(df_dir), "Default", df_inc.Clone(), nullptr); base::g_fail_write_on_call = 0;
    Expect(!df_ok_rb.ok && df_ok_rb.error == "global_update_failed" && !df_ok_rb.left_changed && !smdf.io_profiles_["Default"].contains("favorites"), "merge 1st fault rolls back profile cleanly with left_changed=false");
    const uint64_t r_mdf = smdf.io_sync_rev_; std::filesystem::remove(df_dir / "global.json"); std::filesystem::create_directories(df_dir / "global.json" / "blk");
    base::g_write_call_count = 0; base::g_fail_write_on_call = 3; auto df_dbl = smdf.MergeSyncedSpacesOnIo(base::FilePath(df_dir), "Default", std::move(df_inc), nullptr); base::g_fail_write_on_call = 0;
    Expect(!df_dbl.ok && df_dbl.error == "global_update_failed" && df_dbl.left_changed && smdf.io_sync_rev_ > r_mdf && !smdf.io_profile_status_.contains("Default"), "merge 2nd double fault sets left_changed=true, bumps io_sync_rev_, and invalidates profile cache");
    auto edel_dir = mk_dir("sync_archived_all_deleted"); base::FilePath edel_root(edel_dir); put_j(edel_dir / "profiles" / "Default.json", D{{"archivedTabs", L{D{{"id", "a-only"}, {"url", "https://only.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 5000.0}}}}}); Store s_ed;
    auto ed_res = s_ed.MergeSyncedSpacesOnIo(edel_root, "Default", D{{"archivedTabs", L{D{{"id", "a-only"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}, nullptr);
    Expect(ed_res.ok && ed_res.effective_patch.FindList("archivedTabs") && ed_res.effective_patch.FindList("archivedTabs")->empty() && s_ed.io_profiles_["Default"].FindList("archivedTabs")->empty(), "deleting all archivedTabs via remote tomb emits empty archivedTabs in effective_patch");
    auto xdir = mk_dir("sync_ambiguous_space"); base::FilePath xroot(xdir); put_j(xdir / "global.json", D{{"spaces", L{D{{"id", "sp-x"}, {"profileId", "P2"}, {"name", "P2X"}}, D{{"id", "sp-y"}, {"profileId", "Default"}, {"name", "DefY"}}, D{{"id", "sp-x"}, {"profileId", "Default"}, {"name", "DefX"}}}}, {"atcRules", L{D{{"id", "r-p2"}, {"targetProfileId", "P2"}, {"targetSpaceId", "sp-x"}}}}}); Store sd; auto del_amb = sd.DeleteSpaceOnIo(xroot, "sp-x");
    Expect(!del_amb.ok && del_amb.error == "ambiguous_space_id" && sd.io_global_.FindList("spaces")->size() == 3 && sd.io_global_.FindList("atcRules")->size() == 1 && !sd.io_global_.FindDict("syncTombstones"), "DeleteSpaceOnIo fails closed on cross-profile duplicate space id");
    auto adir = mk_dir("sync_archived_200_and_rev"); base::FilePath aroot(adir); L arch200; for (int i = 0; i < 200; ++i) arch200.Append(D{{"id", "a-" + std::to_string(200 - i)}, {"url", "https://a.test/" + std::to_string(i)}, {"archivedAt", 1000.0 + i}, {"updated_at_ms", kSyncNow - 5000.0}});
    put_j(adir / "profiles" / "Default.json", D{{"archivedTabs", std::move(arch200)}}); Store su; D inc_arch{{"archivedTabs", L{D{{"id", "a-newest"}, {"url", "https://new.test"}, {"archivedAt", 9999.0}, {"updated_at_ms", kSyncNow}}}}};
    auto m_a1 = su.MergeSyncedSpacesOnIo(aroot, "Default", inc_arch.Clone(), nullptr); int wc_a1 = base::g_write_call_count; auto m_a2 = su.MergeSyncedSpacesOnIo(aroot, "Default", inc_arch.Clone(), nullptr); const auto* a_out = su.io_profiles_["Default"].FindList("archivedTabs");
    Expect(m_a1.ok && m_a2.ok && wc_a1 == base::g_write_call_count && a_out->size() == 200 && zan::TextOf((*a_out)[0], "id") == "a-newest" && zan::TextOf((*a_out)[199], "id") == "a-199", "archivedTabs keeps newest 200 (drops oldest a-200) and replays idempotently");
    auto bdir = mk_dir("sync_boost_host_canon_and_rev"); base::FilePath broot(bdir); Store sb, sb_rel;
    auto ins_bad = sb.WriteProfileOnIo(broot, "Default", D{{"__ops", D{{"boosts", D{{"insert", L{D{{"host", "bad..test"}, {"css", "x{}"}}, D{{"host", "example.com."}, {"css", "1{}"}}}}}}}}});
    Expect(ins_bad.ok && ins_bad.effective_patch.FindList("__inserted_boosts") && ins_bad.effective_patch.FindList("__inserted_boosts")->size() == 1 && sb.WriteProfileOnIo(broot, "Default", D{{"__ops", D{{"boosts", D{{"remove", L{"example.com:8443"}}}}}}}).ok && sb_rel.MergeSyncedSpacesOnIo(broot, "Default", D{}, nullptr).ok && sb_rel.io_profiles_["Default"].FindList("boosts")->empty(), "NormalizeBoostHost skips invalid insert, matches trailing-dot/port on remove, leaves no ghost across reload");
    const uint64_t rev0 = sb.io_sync_rev_; Expect(sb.WriteProfileOnIo(broot, "Default", D{{"archivedTabs", L{D{{"id", "ax"}, {"url", "https://x.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow}}}}}).ok && sb.WriteProfileOnIo(broot, "Default", D{{"archivedTabs", L{}}}).ok && sb.io_sync_rev_ > rev0, "local delete bumps io_sync_rev_");
    const double del_ts = (*sb.io_profiles_["Default"].FindDict("syncTombstones")->FindList("archivedTabs"))[0].GetDict().FindDouble("deleted_at_ms").value_or(0.0);
    auto tie_keep = sb.MergeSyncedSpacesOnIo(broot, "Default", D{{"archivedTabs", L{D{{"id", "ax"}, {"url", "https://remote.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", del_ts}}}}}, nullptr, rev0); const bool kept_deleted = sb.io_profiles_["Default"].FindList("archivedTabs")->empty();
    auto tie_conv = sb.MergeSyncedSpacesOnIo(broot, "Default", D{{"archivedTabs", L{D{{"id", "ax"}, {"url", "https://remote.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", del_ts}}}}}, nullptr, sb.io_sync_rev_);
    Expect(tie_keep.ok && tie_keep.resync_needed && kept_deleted && tie_conv.ok && !tie_conv.resync_needed && sb.io_profiles_["Default"].FindList("archivedTabs")->size() == 1, "post-export local edit preserves local on same-ms tie and sets resync_needed until fresh rev");
    const uint64_t r_iso = sb.io_sync_rev_; Expect(sb.WriteProfileOnIo(broot, "Other", D{{"archivedTabs", L{D{{"id", "o1"}, {"url", "https://o.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow}}}}}).ok && sb.WriteProfileOnIo(broot, "Default", D{{"favorites", L{D{{"id", "f1"}, {"url", "https://f.test"}, {"updated_at_ms", kSyncNow}}}}}).ok, "unrelated profile and unrelated collection writes");
    auto iso_m = sb.MergeSyncedSpacesOnIo(broot, "Default", D{{"archivedTabs", L{D{{"id", "ax"}, {"url", "https://remote2.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", del_ts}}}}}, nullptr, r_iso);
    Expect(iso_m.ok && !iso_m.resync_needed && zan::TextOf((*sb.io_profiles_["Default"].FindList("archivedTabs"))[0], "url") == "https://remote2.test", "unrelated profile/collection writes do not trigger prefer_local or resync_needed");
    auto ddir = mk_dir("sync_del_restore_space_rb"), rsdir = mk_dir("sync_restore_notfound_rb"); base::FilePath droot(ddir), rsroot(rsdir); Store sdel, sres; put_j(ddir / "global.json", D{{"spaces", L{D{{"id", "s1"}, {"profileId", "Default"}, {"name", "S1"}}, D{{"id", "s2"}, {"profileId", "Default"}, {"name", "S2"}}}}}); put_j(ddir / "profiles" / "Default.json", D{{"folders", L{D{{"id", "fld1"}, {"spaceId", "s1"}}}}}); const uint64_t r_del = sdel.io_sync_rev_; base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto dr_ok = sdel.DeleteSpaceOnIo(droot, "s1"); base::g_fail_write_on_call = 0; std::filesystem::remove(ddir / "global.json"); std::filesystem::create_directories(ddir / "global.json" / "blocker"); sdel.io_global_loaded_ = true; sdel.io_global_status_ = Store::FileStatus::kOk; base::g_write_call_count = 0; base::g_fail_write_on_call = 3; auto dr_fail = sdel.DeleteSpaceOnIo(droot, "s1"); base::g_fail_write_on_call = 0; put_j(rsdir / "global.json", D{{"spaces", L{D{{"id", "s2"}, {"profileId", "Fresh"}, {"name", "S2"}}}}}); base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto rs_rb = sres.RestoreSpaceOnIo(rsroot, D{{"space", D{{"id", "s1"}, {"profileId", "Fresh"}, {"name", "S1"}}}, {"ownerProfileId", "Fresh"}, {"folders", L{D{{"id", "f1"}, {"spaceId", "s1"}}}}}); base::g_fail_write_on_call = 0;
    Expect(!dr_ok.ok && !dr_ok.left_changed && !dr_fail.ok && dr_fail.left_changed && sdel.io_sync_rev_ > r_del && !sdel.io_global_loaded_ && !sdel.io_profile_status_.contains("Default") && !rs_rb.ok && !rs_rb.left_changed && !std::filesystem::exists(rsdir / "profiles" / "Fresh.json") && sres.io_profile_status_["Fresh"] == Store::FileStatus::kNotFound, "DeleteSpaceOnIo double-fault rollback invalidates+bumps rev, RestoreSpaceOnIo kNotFound deletes created profile");
    auto cdir = mk_dir("sync_dup_exp_and_501"), fdir = mk_dir("sync_501_archived"); Store sc, sf;
    put_j(cdir / "profiles" / "Default.json", D{{"syncTombstones", D{{"archivedTabs", L{D{{"id", "a-exp"}, {"updated_at_ms", kSyncNow - 31.0 * 86400000.0}, {"deleted_at_ms", kSyncNow - 31.0 * 86400000.0}}, D{{"id", "a-dup"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow - 31.0 * 86400000.0}}, D{{"id", "a-dup"}, {"updated_at_ms", kSyncNow - 86400000.0}, {"deleted_at_ms", kSyncNow - 86400000.0}}}}}}});
    D inc_c{{"archivedTabs", L{D{{"id", "a-exp"}, {"url", "https://exp.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 40.0 * 86400000.0}}, D{{"id", "a-dup"}, {"url", "https://stale.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 2.0 * 86400000.0}}}}};
    auto c2 = sc.MergeSyncedSpacesOnIo(base::FilePath(cdir), "Default", inc_c.Clone(), nullptr); auto c2_snap_p = sc.io_profiles_["Default"].Clone(); const int wc_before_rep = base::g_write_call_count; auto c2_rep = sc.MergeSyncedSpacesOnIo(base::FilePath(cdir), "Default", inc_c.Clone(), nullptr);
    Expect(c2.ok && sc.io_profiles_["Default"].FindList("archivedTabs")->size() == 1 && zan::TextOf((*sc.io_profiles_["Default"].FindList("archivedTabs"))[0], "id") == "a-exp" && c2_rep.ok && !c2_rep.global_updated && c2_rep.effective_patch.empty() && base::g_write_call_count == wc_before_rep && zan::SyncDictEqual(c2_snap_p, sc.io_profiles_["Default"], false), "dup-exp keeps valid a-dup tomb, 2nd round strictly idempotent 0 writes");
    L t501; t501.Append(D{{"id", "x-live"}, {"updated_at_ms", kSyncNow - 10.0}, {"deleted_at_ms", kSyncNow - 10.0}}); for (int i = 0; i < 500; ++i) t501.Append(D{{"id", "t-" + std::to_string(i)}, {"updated_at_ms", kSyncNow + i}, {"deleted_at_ms", kSyncNow + i}});
    put_j(fdir / "profiles" / "Default.json", D{{"archivedTabs", L{D{{"id", "x-live"}, {"url", "https://x.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 20.0}}}}});
    auto sf1 = sf.MergeSyncedSpacesOnIo(base::FilePath(fdir), "Default", D{{"archivedTabs", std::move(t501)}}, nullptr); auto snap1 = sf.io_profiles_["Default"].Clone(); auto sf2 = sf.MergeSyncedSpacesOnIo(base::FilePath(fdir), "Default", D{{"archivedTabs", L{D{{"id", "t-0"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}, nullptr);
    Expect(sf1.ok && sf2.ok && sf2.effective_patch.empty() && sf.io_profiles_["Default"].FindList("archivedTabs")->empty() && sf.io_profiles_["Default"].FindDict("syncTombstones")->FindList("archivedTabs")->size() == 500 && zan::SyncDictEqual(snap1, sf.io_profiles_["Default"], false), "501 incoming deletes clear x-live + full-500 in-range tombstones stay 2-round idempotent");
    // Store-layer `io_profile_deleted_rev_` gate (old coordinator halting is enforced by ZanSyncCoordinator via IsProfileDeletionCommitted + deleteProfile broadcast + permanently_deleted_) + KeepNewestArchived id tie-break.
    auto delp_dir = mk_dir("sync_deleted_profile_rev"), tie_a_dir = mk_dir("sync_arch_tie_a"), tie_b_dir = mk_dir("sync_arch_tie_b"); base::FilePath delp_root(delp_dir); Store sdp, sta, stb;
    put_j(delp_dir / "global.json", D{{"spaces", L{D{{"id", "sp-def"}, {"profileId", "Default"}, {"name", "D"}}, D{{"id", "sp-p"}, {"profileId", "P"}, {"name", "P"}}}}}); put_j(delp_dir / "profiles" / "P.json", D{{"archivedTabs", L{D{{"id", "a0"}, {"url", "https://a0.test"}, {"archivedAt", 100.0}, {"updated_at_ms", kSyncNow - 1000.0}}}}});
    const uint64_t r_old = sdp.io_sync_rev_; Expect(sdp.DeleteProfileOnIo(delp_root, "P", "Default").ok && sdp.WriteProfileOnIo(delp_root, "Default", D{{"favorites", L{D{{"id", "f-bump"}, {"url", "https://b.test"}, {"updated_at_ms", kSyncNow}}}}}).ok, "delete profile P and advance global rev via unrelated write");
    auto late_live = sdp.MergeSyncedSpacesOnIo(delp_root, "P", D{{"archivedTabs", L{D{{"id", "al"}, {"url", "https://l.test"}, {"archivedAt", 200.0}, {"updated_at_ms", kSyncNow}}}}}, nullptr, r_old);
    auto late_tomb = sdp.MergeSyncedSpacesOnIo(delp_root, "P", D{{"archivedTabs", L{D{{"id", "at"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}, nullptr, r_old);
    const bool p_absent_after_late = !std::filesystem::exists(delp_dir / "profiles" / "P.json");
    const uint64_t r_new = sdp.io_sync_rev_; auto rec_ok = sdp.MergeSyncedSpacesOnIo(delp_root, "P", D{{"archivedTabs", L{D{{"id", "ar"}, {"url", "https://r.test"}, {"archivedAt", 300.0}, {"updated_at_ms", kSyncNow}}}}}, nullptr, r_new);
    auto fresh_ok = sdp.MergeSyncedSpacesOnIo(delp_root, "BrandNew", D{{"archivedTabs", L{D{{"id", "ab"}, {"url", "https://b.test"}, {"archivedAt", 400.0}, {"updated_at_ms", kSyncNow}}}}}, nullptr, r_old);
    Expect(!late_live.ok && late_live.error == "profile_deleted" && !late_tomb.ok && late_tomb.error == "profile_deleted" && p_absent_after_late && r_new > r_old && rec_ok.ok && std::filesystem::exists(delp_dir / "profiles" / "P.json") && fresh_ok.ok && std::filesystem::exists(delp_dir / "profiles" / "BrandNew.json"), "store-layer rev gate rejects r_old<r_del (live+tomb) even after unrelated rev bump, allows r_new>=r_del and never-deleted BrandNew");
    L a_init, b_init, ab_inc; for (int i = 0; i < 199; ++i) { D it{{"id", "n-" + std::to_string(i)}, {"url", "https://n.test/" + std::to_string(i)}, {"archivedAt", 2000.0 + i}, {"updated_at_ms", kSyncNow}}; a_init.Append(it.Clone()); b_init.Append(it.Clone()); ab_inc.Append(std::move(it)); }
    D it_x{{"id", "X"}, {"url", "https://x.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow}}, it_y{{"id", "Y"}, {"url", "https://y.test"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow}}; a_init.Append(it_x.Clone()); b_init.Append(it_y.Clone()); ab_inc.Append(it_y.Clone()); ab_inc.Append(it_x.Clone());
    put_j(tie_a_dir / "profiles" / "Default.json", D{{"archivedTabs", std::move(a_init)}}); put_j(tie_b_dir / "profiles" / "Default.json", D{{"archivedTabs", std::move(b_init)}});
    Expect(sta.MergeSyncedSpacesOnIo(base::FilePath(tie_a_dir), "Default", D{{"archivedTabs", ab_inc.Clone()}}, nullptr).ok && stb.MergeSyncedSpacesOnIo(base::FilePath(tie_b_dir), "Default", D{{"archivedTabs", std::move(ab_inc)}}, nullptr).ok && sta.io_profiles_["Default"].FindList("archivedTabs")->size() == 200 && zan::TextOf((*sta.io_profiles_["Default"].FindList("archivedTabs"))[199], "id") == "X" && zan::SyncDictEqual(sta.io_profiles_["Default"], stb.io_profiles_["Default"], false), "KeepNewestArchived breaks archivedAt ties deterministically by id (keeps X, drops Y on both devices)");
    // PR 2b-2b-1: pin write-side location guards, archivedTabs real-item & exact-int ifTombstone compensation, tombstone-only notify (excluding boosts), SetSpaceProfile/MoveSpaceIntoFolder kNotFound rollback.
    auto pk_dir = mk_dir("sync_pin_guards_and_arch_comp"); base::FilePath pk_root(pk_dir); Store spk, stonly, ssp, smf;
    put_j(pk_dir / "global.json", D{{"spaces", L{D{{"id", "sp-live"}, {"profileId", "Default"}, {"name", "Live"}}, D{{"id", "sp-other"}, {"profileId", "Other"}, {"name", "O"}}}}});
    put_j(pk_dir / "profiles" / "Default.json", D{{"folders", L{D{{"id", "f-live"}, {"spaceId", "sp-live"}}, D{{"id", "f-other"}, {"spaceId", "sp-other"}}, D{{"id", "f-badtype"}, {"spaceId", 42}}}}, {"pinnedTabs", L{D{{"id", "p-ex"}, {"url", "https://ex.test"}, {"spaceId", "sp-live"}, {"updated_at_ms", kSyncNow}}}}, {"archivedTabs", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"spaceId", "sp-live"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 5000.0}}, D{{"id", "ar-2"}, {"url", "https://ar2.test"}, {"spaceId", "sp-live"}, {"archivedAt", 1000.0}, {"updated_at_ms", kSyncNow - 5000.0}}}}, {"syncTombstones", D{{"pinnedTabs", L{D{{"id", "p-tomb"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}}});
    int wc_pk = base::g_write_call_count; const uint64_t rev_pk = spk.io_sync_rev_, ver_pk = spk.version_;
    auto pk_rej = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"insert", L{D{{"id", "p-tomb"}, {"url", "https://t.test"}, {"spaceId", "sp-live"}}, D{{"id", "p-deadsp"}, {"url", "https://d.test"}, {"spaceId", "sp-other"}}, D{{"id", "p-deadf"}, {"url", "https://f.test"}, {"spaceId", "sp-live"}, {"folderId", "f-gone"}}, D{{"id", "p-badtf"}, {"url", "https://btf.test"}, {"spaceId", "sp-live"}, {"folderId", "f-badtype"}}}}, {"skipTombstoned", true}, {"requireLiveSpace", true}}}}}});
    const bool pk_rej_nowrite = base::g_write_call_count == wc_pk && spk.io_sync_rev_ == rev_pk && spk.version_ == ver_pk;
    auto pk_ok = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"insert", L{D{{"id", "p-ex"}, {"url", "https://ex.test"}, {"spaceId", "sp-live"}}, D{{"id", "p-legacy"}, {"url", "https://leg.test"}, {"spaceId", ""}}, D{{"id", "p-good"}, {"url", "https://g.test"}, {"spaceId", "sp-live"}, {"folderId", "f-live"}}}}, {"skipTombstoned", true}, {"requireLiveSpace", true}}}}}});
    int wc_bf = base::g_write_call_count; const uint64_t ver_bf = spk.version_;
    auto pk_p_badtf = spk.DispatchWriteReply("Default", spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"patch", L{D{{"id", "p-ex"}, {"folderId", "f-badtype"}}}}, {"requireLiveSpace", true}}}}}}));
    const bool badtf_nowrite = !pk_p_badtf->ok && pk_p_badtf->error == "invalid_pin_folder" && base::g_write_call_count == wc_bf && spk.version_ == ver_bf;
    auto pk_p_badsp = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"patch", L{D{{"id", "p-ex"}, {"spaceId", "sp-other"}}}}, {"requireLiveSpace", true}}}}}}), pk_p_badf = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"patch", L{D{{"id", "p-ex"}, {"folderId", "f-gone"}}}}, {"requireLiveSpace", true}}}}}}), pk_u_badf = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"upsert", L{D{{"id", "p-u"}, {"url", "https://u.test"}, {"spaceId", "sp-live"}, {"folderId", "f-other"}}}}, {"requireLiveSpace", true}}}}}}), pk_type_sp = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"patch", L{D{{"id", "p-ex"}, {"spaceId", 42}}}}, {"requireLiveSpace", true}}}}}}), pk_type_f = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"insert", L{D{{"id", "p-tf"}, {"url", "https://tf.test"}, {"spaceId", "sp-live"}, {"folderId", L{}}}}}, {"requireLiveSpace", true}}}}}});
    int wc_mix = base::g_write_call_count; const uint64_t ver_mix = spk.version_;
    auto pk_mix = spk.DispatchWriteReply("Default", spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"insert", L{D{{"id", "p-mix-ok"}, {"url", "https://mok.test"}, {"spaceId", "sp-live"}}, D{{"id", "p-mix-bad"}, {"url", "https://mbad.test"}, {"spaceId", "sp-other"}, {"folderId", 42}}}}, {"requireLiveSpace", true}}}}}}));
    Expect(!pk_mix->ok && pk_mix->error == "invalid_pin_folder" && base::g_write_call_count == wc_mix && spk.version_ == ver_mix && ReadFileText(pk_dir / "profiles" / "Default.json").find("p-mix-ok") == string::npos, "pinnedTabs insert pre-validates full batch atomically (0 writes, valid peer not persisted)");
    auto pk_p_ok = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"pinnedTabs", D{{"patch", L{D{{"id", "p-ex"}, {"folderId", "f-live"}}}}, {"requireLiveSpace", true}}}}}});
    Expect(pk_rej.ok && pk_rej.effective_patch.FindList("__inserted_pinnedTabs")->empty() && pk_rej.effective_patch.FindList("__skipped_pinnedTabs")->size() == 4 && pk_rej.effective_patch.FindList("__tombstoned_pinnedTabs")->size() == 1 && pk_rej_nowrite && pk_ok.ok && pk_ok.effective_patch.FindList("__inserted_pinnedTabs")->size() == 2 && pk_ok.effective_patch.FindList("__existing_pinnedTabs")->size() == 1 && badtf_nowrite && !pk_p_badsp.ok && pk_p_badsp.error == "invalid_pin_space" && !pk_p_badf.ok && pk_p_badf.error == "invalid_pin_folder" && !pk_u_badf.ok && pk_u_badf.error == "invalid_pin_folder" && !pk_type_sp.ok && pk_type_sp.error == "invalid_pin_space" && !pk_type_f.ok && pk_type_f.error == "invalid_pin_folder" && pk_p_ok.ok, "pinnedTabs insert/patch/upsert enforce live space, same-space folder, and string-type guards");
    auto rm1 = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"remove", L{"ar-1"}}}}}}}); const D t1 = rm1.effective_patch.FindDict("__removedTombstone_archivedTabs")->FindDict("ar-1")->Clone(); const auto* rm1_items = rm1.effective_patch.FindList("__removedItems_archivedTabs");
    auto comp_bad = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"archivedAt", 1000.0}}}}, {"ifTombstone", "bad"}}}}}}), comp_frac = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"archivedAt", 1000.0}}}}, {"ifTombstone", D{{"deleted_at_ms", 100.5}, {"updated_at_ms", 0.0}}}}}}}}), comp_big = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"archivedAt", 1000.0}}}}, {"ifTombstone", D{{"deleted_at_ms", 1e16}, {"updated_at_ms", 0.0}}}}}}}}), comp_type_sp = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"spaceId", 99}, {"archivedAt", 1000.0}}}}, {"ifTombstone", t1.Clone()}, {"requireLiveSpace", true}}}}}});
    int wc_sp = base::g_write_call_count; const uint64_t ver_sp = spk.version_; const size_t ev_sp = spk.change_callbacks_.events.size();
    auto comp_sp = spk.DispatchWriteReply("Default", spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-1"}, {"url", "https://ar1-v2.test"}, {"spaceId", "sp-other"}, {"archivedAt", 1000.0}}}}, {"ifTombstone", t1.Clone()}, {"requireLiveSpace", true}}}}}}));
    const bool sp_noop_ok = comp_sp->ok && base::g_write_call_count == wc_sp && spk.version_ == ver_sp && spk.change_callbacks_.events.size() == ev_sp && spk.io_profiles_["Default"].FindList("archivedTabs")->size() == 1;
    auto comp_ok = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{(*rm1_items)[0].Clone()}}, {"ifTombstone", t1.Clone()}, {"requireLiveSpace", true}}}}}}), rm2 = spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"remove", L{"ar-2"}}}}}}});
    const D t2 = rm2.effective_patch.FindDict("__removedTombstone_archivedTabs")->FindDict("ar-2")->Clone(); const double d2 = t2.FindDouble("deleted_at_ms").value_or(0.0);
    Expect(spk.MergeSyncedSpacesOnIo(pk_root, "Default", D{{"archivedTabs", L{D{{"id", "ar-2"}, {"updated_at_ms", d2 + 5000.0}, {"deleted_at_ms", d2}}}}}, nullptr).ok, "newer remote tombstone advances ar-2 updated_at_ms with same deleted_at_ms");
    int wc_c = base::g_write_call_count; const uint64_t ver_c = spk.version_; const size_t ev_c = spk.change_callbacks_.events.size();
    auto comp_rej = spk.DispatchWriteReply("Default", spk.WriteProfileOnIo(pk_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-2"}, {"url", "https://ar2.test"}, {"spaceId", "sp-live"}, {"archivedAt", 1000.0}}}}, {"ifTombstone", t2.Clone()}, {"requireLiveSpace", true}}}}}}));
    Expect(rm1_items && rm1_items->size() == 1 && zan::TextOf((*rm1_items)[0], "url") == "https://ar1-v2.test" && !comp_bad.ok && comp_bad.error == "invalid_if_tombstone" && !comp_frac.ok && comp_frac.error == "invalid_if_tombstone" && !comp_big.ok && comp_big.error == "invalid_if_tombstone" && !comp_type_sp.ok && comp_type_sp.error == "invalid_archived_space" && sp_noop_ok && comp_ok.ok && comp_rej->ok && base::g_write_call_count == wc_c && spk.version_ == ver_c && spk.change_callbacks_.events.size() == ev_c && spk.io_profiles_["Default"].FindList("archivedTabs")->size() == 1 && zan::TextOf((*spk.io_profiles_["Default"].FindList("archivedTabs"))[0], "id") == "ar-1", "archivedTabs remove returns real item; ifTombstone enforces exact safe ints, (d,u) match, liveSpace, string-type, and 0-write/0-version/0-notify on reject");
    auto dup_dir = mk_dir("sync_tomb_dup_and_noop"); base::FilePath dup_root(dup_dir); Store sdup, snf;
    put_j(dup_dir / "profiles" / "Default.json", D{{"syncTombstones", D{{"archivedTabs", L{D{{"id", "ar-dup"}, {"deleted_at_ms", 1000.0}, {"updated_at_ms", 0.0}}, D{{"id", "ar-dup"}, {"deleted_at_ms", 1000.0}, {"updated_at_ms", 1001.0}}, D{{"id", "ar-badu"}, {"deleted_at_ms", 1000.0}, {"updated_at_ms", "bad"}}}}}}});
    int wc_dup = base::g_write_call_count;
    auto c_dup = sdup.WriteProfileOnIo(dup_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-dup"}, {"url", "https://d.test"}, {"archivedAt", 100.0}}}}, {"ifTombstone", D{{"deleted_at_ms", 1000.0}, {"updated_at_ms", 0.0}}}}}}}}), c_badu = sdup.WriteProfileOnIo(dup_root, "Default", D{{"__ops", D{{"archivedTabs", D{{"upsert", L{D{{"id", "ar-badu"}, {"url", "https://b.test"}, {"archivedAt", 100.0}}}}, {"ifTombstone", D{{"deleted_at_ms", 1000.0}, {"updated_at_ms", 0.0}}}}}}}});
    Expect(c_dup.ok && !c_dup.wrote_profile && c_badu.ok && !c_badu.wrote_profile && base::g_write_call_count == wc_dup && !sdup.io_profiles_["Default"].FindList("archivedTabs"), "tomb_matches fails closed on duplicate-ID tombstones and non-numeric updated_at_ms (0 writes)");
    auto nf_emp = snf.WriteProfileOnIo(dup_root, "Fresh", D{}), nf_st = snf.WriteProfileOnIo(dup_root, "Fresh", D{{"syncTombstones", D{}}}); const bool nf_nowrote = !nf_emp.wrote_profile && !nf_st.wrote_profile; auto cb_emp = snf.DispatchWriteReply("Fresh", std::move(nf_emp)), cb_st = snf.DispatchWriteReply("Fresh", std::move(nf_st));
    Expect(cb_emp->ok && cb_st->ok && nf_nowrote && !std::filesystem::exists(dup_dir / "profiles" / "Fresh.json") && snf.version_ == 0 && snf.change_callbacks_.events.empty(), "kNotFound empty and stripped-syncTombstones writes do not create file, bump version, or notify");
    Expect(snf.DispatchWriteReply("NonList", snf.WriteProfileOnIo(dup_root, "NonList", D{{"pinnedTabs", L{D{{"id", "p1"}, {"url", "https://p1.test"}}}}}))->ok, "seed NonList profile pinnedTabs");
    int wc_nl = base::g_write_call_count; const uint64_t ver_nl = snf.version_; const size_t ev_nl = snf.change_callbacks_.events.size(); auto cb_nl = snf.DispatchWriteReply("NonList", snf.WriteProfileOnIo(dup_root, "NonList", D{{"pinnedTabs", D{}}}));
    Expect(!cb_nl->ok && cb_nl->error == "invalid_collection_type" && base::g_write_call_count == wc_nl && snf.version_ == ver_nl && snf.change_callbacks_.events.size() == ev_nl && !snf.io_profiles_["NonList"].FindDict("syncTombstones") && snf.io_profiles_["NonList"].FindList("pinnedTabs")->size() == 1, "non-list full-field collection write fails closed with invalid_collection_type (0 writes, no tombstones)");
    auto to_dir = mk_dir("sync_tomb_only_and_space_rb"); base::FilePath to_root(to_dir); put_j(to_dir / "profiles" / "Default.json", D{{"arcImportCardDismissed", true}, {"syncTombstones", D{{"boosts", L{D{{"id", "b-t"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}}});
    auto to_res = stonly.MergeSyncedSpacesOnIo(to_root, "Default", D{{"archivedTabs", L{D{{"id", "a-t1"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}}, nullptr); const auto* to_st = to_res.effective_patch.FindDict("syncTombstones"); const auto* to_at = to_st ? to_st->FindList("archivedTabs") : nullptr; const auto* to_bt = stonly.io_profiles_["Default"].FindDict("syncTombstones")->FindList("boosts");
    Expect(to_res.ok && to_st && !to_st->contains("boosts") && to_at && to_at->size() == 1 && zan::TextOf((*to_at)[0], "id") == "a-t1" && to_bt && to_bt->size() == 1 && zan::TextOf((*to_bt)[0], "id") == "b-t", "tombstone-only merge notifies archivedTabs without boosts key and leaves disk boosts tombstone intact");
    auto sp_rb_dir = mk_dir("sync_set_space_rb"), mf_dir = mk_dir("sync_move_folder_rb"); put_j(sp_rb_dir / "global.json", D{{"spaces", L{D{{"id", "s1"}, {"profileId", "Default"}, {"name", "S1"}}, D{{"id", "s2"}, {"profileId", "Default"}, {"name", "S2"}}}}}); put_j(sp_rb_dir / "profiles" / "Default.json", D{{"folders", L{D{{"id", "f1"}, {"spaceId", "s1"}}}}});
    base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto ssp_res = ssp.SetSpaceProfileOnIo(base::FilePath(sp_rb_dir), "s1", "FreshTo"); const int ssp_wc = base::g_write_call_count; base::g_fail_write_on_call = 0;
    Expect(!ssp_res.ok && ssp_res.error == "global_update_failed" && ssp_wc == 2 && !ssp_res.left_changed && !std::filesystem::exists(sp_rb_dir / "profiles" / "FreshTo.json") && ssp.io_profile_status_["FreshTo"] == Store::FileStatus::kNotFound, "SetSpaceProfileOnIo kNotFound rollback deletes created profile on global_update_failed");
    put_j(mf_dir / "global.json", D{{"spaces", L{D{{"id", "s1"}, {"profileId", "FreshOwn"}, {"name", "S1"}}, D{{"id", "s2"}, {"profileId", "FreshOwn"}, {"name", "S2"}}}}}); base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto smf_res = smf.MoveSpaceIntoFolderOnIo(base::FilePath(mf_dir), "s1", "s2", "fld-new"); const int smf_wc = base::g_write_call_count; base::g_fail_write_on_call = 0;
    Expect(!smf_res.ok && smf_res.error == "global_update_failed" && smf_wc == 2 && !smf_res.left_changed && !std::filesystem::exists(mf_dir / "profiles" / "FreshOwn.json") && smf.io_profile_status_["FreshOwn"] == Store::FileStatus::kNotFound, "MoveSpaceIntoFolderOnIo kNotFound rollback deletes created profile on global_update_failed");

    // pinnedTabs remove tombstone receipt + atomic ifTombstone CAS (2b-2-store).
    auto pt_dir = mk_dir("sync_pin_tombstone_cas"), pdup_dir = mk_dir("sync_pin_tomb_dup"), psat_dir = mk_dir("sync_pin_tomb_sat");
    base::FilePath pt_root(pt_dir), pdup_root(pdup_dir), psat_root(psat_dir); Store spt, spdup, spsat; const double kMaxSafe = static_cast<double>(zan::kSyncMaxSafeJsonInt);
    put_j(pt_dir / "global.json", D{{"spaces", L{D{{"id", "sp1"}, {"profileId", "Default"}, {"name", "S1"}}}}}); put_j(pt_dir / "profiles" / "Default.json", D{{"pinnedTabs", L{D{{"id", "p-1"}, {"url", "https://p1.test"}, {"spaceId", "sp1"}, {"updated_at_ms", kSyncNow}}, D{{"id", "p-live"}, {"url", "https://live.test"}, {"spaceId", "sp1"}, {"updated_at_ms", kSyncNow}}}}});
    put_j(psat_dir / "global.json", D{{"spaces", L{D{{"id", "sp1"}, {"profileId", "Default"}, {"name", "S1"}}}}}); put_j(psat_dir / "profiles" / "Default.json", D{{"pinnedTabs", L{D{{"id", "p-sat"}, {"url", "https://sat.test"}, {"spaceId", "sp1"}, {"updated_at_ms", kMaxSafe - 1.0}}}}});
    put_j(pdup_dir / "profiles" / "Default.json", D{{"syncTombstones", D{{"pinnedTabs", L{D{{"id", "p-dup"}, {"deleted_at_ms", 1000.0}, {"updated_at_ms", 0.0}}, D{{"id", "p-dup"}, {"deleted_at_ms", 1000.0}, {"updated_at_ms", 1001.0}}}}}}});
    auto has_id = [](const L* l, const char* s) { return l && l->size() == 1 && (*l)[0].GetIfString() && *(*l)[0].GetIfString() == s; };
    auto tomb_of = [](const Store::IoWriteResult& r, const char* id) -> const D* { const D* m = r.effective_patch.FindDict("__removedTombstone_pinnedTabs"); return m ? m->FindDict(id) : nullptr; };
    auto pin_ins = [&](Store& st, const base::FilePath& rt, const char* id, const char* url, D opts) { opts.Set("insert", L{D{{"id", id}, {"url", url}, {"spaceId", "sp1"}}}); return st.WriteProfileOnIo(rt, "Default", D{{"__ops", D{{"pinnedTabs", std::move(opts)}}}}); };
    auto pin_rm = [&](Store& st, const base::FilePath& rt, const char* id) { return st.WriteProfileOnIo(rt, "Default", D{{"__ops", D{{"pinnedTabs", D{{"remove", L{id}}}}}}}); };
    auto p_rm1 = pin_rm(spt, pt_root, "p-1"); const D* pt1 = tomb_of(p_rm1, "p-1"); Expect(p_rm1.ok && pt1 != nullptr && pt1->FindDouble("deleted_at_ms").value_or(0.0) > 0.0 && pt1->contains("updated_at_ms"), "pinnedTabs remove returns __removedTombstone_pinnedTabs receipt");
    auto sk1 = pin_ins(spt, pt_root, "p-1", "https://p1.test", D{{"skipTombstoned", true}, {"requireLiveSpace", true}}); Expect(sk1.ok && !sk1.wrote_profile && has_id(sk1.effective_patch.FindList("__tombstoned_pinnedTabs"), "p-1"), "skipTombstoned skips tombstoned pin");
    auto cas1 = pin_ins(spt, pt_root, "p-1", "https://p1.test", D{{"skipTombstoned", true}, {"requireLiveSpace", true}, {"ifTombstone", pt1->Clone()}}); const L* pl1 = spt.io_profiles_["Default"].FindList("pinnedTabs"); Expect(cas1.ok && cas1.wrote_profile && has_id(cas1.effective_patch.FindList("__inserted_pinnedTabs"), "p-1") && pl1 != nullptr, "exact ifTombstone CAS inserts p-1");
    double u1_ms = 0.0; for (const auto& v : *pl1) if (zan::TextOf(v, "id") == "p-1") u1_ms = v.GetDict().FindDouble("updated_at_ms").value_or(0.0);
    bool has_p1_tomb = false; if (const D* st1 = spt.io_profiles_["Default"].FindDict("syncTombstones")) if (const L* tl1 = st1->FindList("pinnedTabs")) for (const auto& v : *tl1) if (zan::TextOf(v, "id") == "p-1") has_p1_tomb = true;
    Expect(u1_ms > pt1->FindDouble("deleted_at_ms").value_or(0.0) && !has_p1_tomb, "ifTombstone CAS strictly advances updated_at_ms and clears p-1 tombstone");
    auto p_rm2 = pin_rm(spt, pt_root, "p-1"); const D* pt2 = tomb_of(p_rm2, "p-1"); Expect(p_rm2.ok && pt2 != nullptr, "D2 remove emits new tombstone receipt");
    auto rep1 = pin_ins(spt, pt_root, "p-1", "https://p1.test", D{{"skipTombstoned", true}, {"ifTombstone", pt1->Clone()}}); Expect(rep1.ok && !rep1.wrote_profile && has_id(rep1.effective_patch.FindList("__tombstoned_pinnedTabs"), "p-1"), "D1->U->D2 replay of D1 receipt fails closed with __tombstoned_pinnedTabs");
    spsat.EnsureProfileLoadedOnIo(psat_root, "Default"); const L* pre_sat_pl = spsat.io_profiles_["Default"].FindList("pinnedTabs"); Expect(pre_sat_pl && pre_sat_pl->size() == 1 && (*pre_sat_pl)[0].GetDict().FindDouble("updated_at_ms").value_or(0.0) == kMaxSafe - 1.0, "p-sat starts at M - 1 before remove");
    auto rm_sat = pin_rm(spsat, psat_root, "p-sat"); const D* t_sat = tomb_of(rm_sat, "p-sat"); const L* disk_sat_tl = spsat.io_profiles_["Default"].FindDict("syncTombstones") ? spsat.io_profiles_["Default"].FindDict("syncTombstones")->FindList("pinnedTabs") : nullptr;
    Expect(rm_sat.ok && t_sat && t_sat->FindDouble("deleted_at_ms").value_or(0.0) == kMaxSafe && t_sat->FindDouble("updated_at_ms").value_or(-1.0) == 0.0 && disk_sat_tl && disk_sat_tl->size() == 1 && (*disk_sat_tl)[0].GetDict().FindDouble("deleted_at_ms").value_or(0.0) == kMaxSafe && (*disk_sat_tl)[0].GetDict().FindDouble("updated_at_ms").value_or(0.0) == 0.0, "M-1 remove saturates receipt and disk tombstone at (M, 0)");
    auto rep_sat = pin_ins(spsat, psat_root, "p-sat", "https://sat.test", D{{"skipTombstoned", true}, {"ifTombstone", t_sat->Clone()}}); Expect(rep_sat.ok && !rep_sat.wrote_profile && has_id(rep_sat.effective_patch.FindList("__tombstoned_pinnedTabs"), "p-sat"), "saturated M tombstone blocks ifTombstone CAS replay");
    auto dup1 = pin_ins(spdup, pdup_root, "p-dup", "https://dup.test", D{{"skipTombstoned", true}, {"ifTombstone", D{{"deleted_at_ms", 1000.0}, {"updated_at_ms", 0.0}}}}), nt1 = pin_ins(spt, pt_root, "p-new", "https://new.test", D{{"skipTombstoned", true}, {"ifTombstone", pt2->Clone()}}), bad1 = pin_ins(spt, pt_root, "p-1", "https://p1.test", D{{"skipTombstoned", true}, {"ifTombstone", D{{"deleted_at_ms", 0.0}, {"updated_at_ms", 0.0}}}}), nsk1 = pin_ins(spt, pt_root, "p-1", "https://p1.test", D{{"ifTombstone", pt2->Clone()}}), ex1 = pin_ins(spt, pt_root, "p-live", "https://live.test", D{{"skipTombstoned", true}, {"ifTombstone", pt2->Clone()}});
    const L* ex1_l = ex1.effective_patch.FindList("__existing_pinnedTabs");
    Expect(dup1.ok && !dup1.wrote_profile && has_id(dup1.effective_patch.FindList("__tombstoned_pinnedTabs"), "p-dup") && nt1.ok && !nt1.wrote_profile && has_id(nt1.effective_patch.FindList("__skipped_pinnedTabs"), "p-new") && !nt1.effective_patch.FindList("__tombstoned_pinnedTabs") && !bad1.ok && bad1.error == "invalid_if_tombstone" && !nsk1.ok && nsk1.error == "invalid_insert" && ex1.ok && !ex1.wrote_profile && ex1_l && ex1_l->size() == 1 && zan::TextOf((*ex1_l)[0], "id") == "p-live", "ifTombstone CAS edge cases (dup, absent, invalid, missing skipTombstoned, existing live)");

    // PR 2b-2-store-fav: favorites receipts, ifTombstone CAS, cap, failOnSkip, requireRemoved, restoreOrder.
    auto fav_dir = mk_dir("sync_fav_prim"), full_dir = mk_dir("sync_fav_cap"), seq_dir = mk_dir("sync_fav_seq");
    base::FilePath fav_rt(fav_dir), full_rt(full_dir), seq_rt(seq_dir); Store sfav, sfull, sseq;
    auto fav_row = [&](const char* id, const char* u) { return D{{"id", id}, {"url", u}, {"updated_at_ms", kSyncNow}}; };
    auto fav_op = [&](Store& st, const base::FilePath& rt, D op) { return st.WriteProfileOnIo(rt, "Default", D{{"__ops", D{{"favorites", std::move(op)}}}}); };
    auto fav_pin = [&](D pin_op, const char* rm_id = "f-1") { return sfav.DispatchWriteReply("Default", sfav.WriteProfileOnIo(fav_rt, "Default", D{{"__ops", D{{"favorites", D{{"remove", L{rm_id}}}}, {"pinnedTabs", std::move(pin_op)}}}})); };
    auto fav_ids = [](Store& st) { std::string out; if (const L* l = st.io_profiles_["Default"].FindList("favorites")) for (const auto& v : *l) { if (!out.empty()) out += ","; out += zan::TextOf(v, "id"); } return out; };
    put_j(fav_dir / "global.json", D{{"spaces", L{D{{"id", "sp-live"}, {"profileId", "Default"}, {"name", "L"}}}}});
    put_j(fav_dir / "profiles" / "Default.json", D{{"favorites", L{fav_row("f-0", "https://f0.test"), fav_row("f-1", "https://f1.test"), fav_row("f-2", "https://f2.test")}}, {"syncTombstones", D{{"pinnedTabs", L{D{{"id", "p-tomb"}, {"updated_at_ms", kSyncNow}, {"deleted_at_ms", kSyncNow}}}}, {"favorites", L{D{{"id", "f-sat"}, {"updated_at_ms", 0.0}, {"deleted_at_ms", kMaxSafe}}}}}}});
    auto fav_rm1 = fav_op(sfav, fav_rt, D{{"remove", L{"f-1"}}}); const L* rmi = fav_rm1.effective_patch.FindList("__removedItems_favorites"); const D* rmt = fav_rm1.effective_patch.FindDict("__removedTombstone_favorites"), *ft1 = rmt ? rmt->FindDict("f-1") : nullptr; const D* rmp = fav_rm1.effective_patch.FindDict("__removedPrevId_favorites"), *rmx = fav_rm1.effective_patch.FindDict("__removedIndex_favorites");
    Expect(fav_rm1.ok && rmi && rmi->size() == 1 && zan::TextOf((*rmi)[0], "url") == "https://f1.test" && ft1 && ft1->FindDouble("deleted_at_ms").value_or(0.0) > 0.0 && ft1->contains("updated_at_ms") && rmp && *rmp->FindString("f-1") == "f-0" && rmx && rmx->FindInt("f-1") == 1, "favorites remove returns item, tomb, prevId, index");
    put_j(seq_dir / "profiles" / "Default.json", D{{"favorites", L{fav_row("a", "https://a.test"), fav_row("b", "https://b.test"), fav_row("c", "https://c.test")}}});
    auto rseq = fav_op(sseq, seq_rt, D{{"remove", L{"a", "b"}}}); const D* sprev = rseq.effective_patch.FindDict("__removedPrevId_favorites"), *sidx = rseq.effective_patch.FindDict("__removedIndex_favorites");
    Expect(rseq.ok && sprev && *sprev->FindString("a") == "" && *sprev->FindString("b") == "" && sidx && sidx->FindInt("a") == 0 && sidx->FindInt("b") == 1 && sseq.io_profiles_["Default"].FindList("favorites")->size() == 1, "first-item and consecutive favorites remove emit exact prevId and index");
    int wc0 = base::g_write_call_count; const uint64_t ver0 = sfav.version_; const size_t ev0 = sfav.change_callbacks_.events.size(); auto f_bad = fav_op(sfav, fav_rt, D{{"upsert", L{(*rmi)[0].Clone()}}, {"ifTombstone", "bad"}}); D bad_t{{"deleted_at_ms", ft1->FindDouble("deleted_at_ms").value_or(0.0) + 1.0}, {"updated_at_ms", ft1->FindDouble("updated_at_ms").value_or(0.0)}};
    auto f_mis = sfav.DispatchWriteReply("Default", fav_op(sfav, fav_rt, D{{"upsert", L{(*rmi)[0].Clone()}}, {"ifTombstone", bad_t.Clone()}, {"patch", L{}}, {"order", L{"f-2", "f-0"}}})); auto f_abs = fav_op(sfav, fav_rt, D{{"upsert", L{fav_row("f-none", "https://n.test")}}, {"ifTombstone", ft1->Clone()}}); auto f_sat = fav_op(sfav, fav_rt, D{{"upsert", L{fav_row("f-sat", "https://s.test")}}, {"ifTombstone", D{{"deleted_at_ms", kMaxSafe}, {"updated_at_ms", 0.0}}}}); const L* fl0 = sfav.io_profiles_["Default"].FindList("favorites");
    Expect(!f_bad.ok && f_bad.error == "invalid_if_tombstone" && f_mis->ok && f_abs.ok && f_sat.ok && base::g_write_call_count == wc0 && sfav.version_ == ver0 && sfav.change_callbacks_.events.size() == ev0 && fl0->size() == 2 && zan::TextOf((*fl0)[0], "id") == "f-0" && zan::TextOf((*fl0)[1], "id") == "f-2", "favorites ifTombstone rejects bad/mismatch+patch[]+order/absent/saturated (0 writes)");
    auto f_ok = fav_op(sfav, fav_rt, D{{"upsert", L{(*rmi)[0].Clone()}}, {"ifTombstone", ft1->Clone()}, {"order", L{"f-0", "f-1", "f-2"}}}); Expect(f_ok.ok && f_ok.wrote_profile && zan::TextOf((*sfav.io_profiles_["Default"].FindList("favorites"))[1], "id") == "f-1", "matching favorites ifTombstone restores f-1 in original slot");
    L twelve; for (int i = 0; i < 12; ++i) twelve.Append(fav_row(("ff-" + std::to_string(i)).c_str(), "https://ff.test"));
    put_j(full_dir / "profiles" / "Default.json", D{{"favorites", std::move(twelve)}, {"syncTombstones", D{{"favorites", L{D{{"id", "f-old"}, {"deleted_at_ms", 5000.0}, {"updated_at_ms", 4000.0}}}}}}});
    int wcf = base::g_write_call_count;
    auto ffull = fav_op(sfull, full_rt, D{{"upsert", L{fav_row("f-old", "https://o.test")}}, {"ifTombstone", D{{"deleted_at_ms", 5000.0}, {"updated_at_ms", 4000.0}}}});
    Expect(!ffull.ok && ffull.error == "favorites_full" && !ffull.wrote_profile && base::g_write_call_count == wcf && sfull.io_profiles_["Default"].FindList("favorites")->size() == 12 && sfull.io_profiles_["Default"].FindDict("syncTombstones")->FindList("favorites")->size() == 1, "favorites_full rejects matching ifTombstone rollback with 0 partial writes");
    const auto fsnap0 = *base::WriteJson(D{{"f", sfav.io_profiles_["Default"].FindList("favorites")->Clone()}});
    int wca = base::g_write_call_count; const uint64_t vera = sfav.version_; const size_t eva = sfav.change_callbacks_.events.size();
    auto fos_str = fav_pin(D{{"insert", L{D{{"id", "p1"}, {"url", "https://f1.test"}}}}, {"failOnSkip", "bad"}});
    auto fos_num = fav_pin(D{{"insert", L{D{{"id", "p1"}, {"url", "https://f1.test"}}}}, {"failOnSkip", 1}});
    auto fos_empty = fav_pin(D{{"insert", L{D{{"id", ""}, {"url", "https://f1.test"}, {"spaceId", "sp-live"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}});
    auto fos_mix = fav_pin(D{{"insert", L{D{{"id", "p-good"}, {"url", "https://f1.test"}, {"spaceId", "sp-live"}}, D{{"id", 42}, {"url", "https://bad.test"}, {"spaceId", "sp-live"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}});
    auto fos_dead = fav_pin(D{{"insert", L{D{{"id", "p-n"}, {"url", "https://f1.test"}, {"spaceId", "sp-dead"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}});
    auto fos_tomb = fav_pin(D{{"insert", L{D{{"id", "p-tomb"}, {"url", "https://f1.test"}, {"spaceId", "sp-live"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}});
    const auto fsnap1 = *base::WriteJson(D{{"f", sfav.io_profiles_["Default"].FindList("favorites")->Clone()}});
    const D* stat = sfav.io_profiles_["Default"].FindDict("syncTombstones");
    Expect(!fos_str->ok && fos_str->error == "invalid_fail_on_skip" && !fos_num->ok && fos_num->error == "invalid_fail_on_skip" && !fos_empty->ok && fos_empty->error == "invalid_insert" && !fos_mix->ok && fos_mix->error == "invalid_insert" && !fos_dead->ok && fos_dead->error == "invalid_pin_space" && !fos_tomb->ok && fos_tomb->error == "pin_tombstoned" && base::g_write_call_count == wca && sfav.version_ == vera && sfav.change_callbacks_.events.size() == eva && fsnap0 == fsnap1 && !sfav.io_profiles_["Default"].FindList("pinnedTabs") && stat->FindList("favorites")->size() == 1, "failOnSkip rejects invalid types/ids/mixed/dead-space/tombstoned atomically (0 writes)");
    // #1735 ClearSyncTombstonesOnIo: 5-col inline deleted_at_ms, multi-profile isolation, rollback, corrupt owner.
    auto cst_dir = mk_dir("sync_clear_tombs"), cst_rb = mk_dir("sync_clear_tombs_rb"), cst_bad = mk_dir("sync_clear_tombs_bad");
    base::FilePath cst_rt(cst_dir), cst_rb_rt(cst_rb), cst_bad_rt(cst_bad); Store scst, scst_rb, scst_bad;
    put_j(cst_dir / "global.json", D{{"spaces", L{D{{"id", "sp-live"}, {"profileId", "Default"}, {"name", "L"}}, D{{"id", "sp-del-def"}, {"deleted_at_ms", 100.0}}, D{{"id", "sp-del-p2"}, {"profileId", "P2"}, {"deleted_at_ms", 100.0}}}}, {"syncTombstones", D{{"extraKey", 7}, {"spaces", L{D{{"id", "sp-same"}, {"profileId", "Default"}, {"deleted_at_ms", 100.0}}, D{{"id", "sp-same"}, {"profileId", "P2"}, {"deleted_at_ms", 200.0}, {"k", "keep"}}, D{{"id", "sp-imp"}, {"deleted_at_ms", 300.0}}}}}}});
    put_j(cst_dir / "profiles" / "Default.json", D{{"syncPrefs", D{{"enabled", true}}}, {"favorites", L{D{{"id", "f1"}, {"url", "https://a.test"}}, D{{"id", "f2"}, {"deleted_at_ms", 10.0}}}}, {"folders", L{D{{"id", "d1"}, {"deleted_at_ms", 10.0}}}}, {"pinnedTabs", L{D{{"id", "p1"}, {"deleted_at_ms", 10.0}}}}, {"archivedTabs", L{D{{"id", "a1"}, {"deleted_at_ms", 10.0}}}}, {"boosts", L{D{{"id", "b1"}, {"deleted_at_ms", 10.0}}}}, {"syncTombstones", D{{"pinnedTabs", L{D{{"id", "pt1"}, {"deleted_at_ms", 10.0}}}}}}});
    auto r_cst = scst.ClearSyncTombstonesOnIo(cst_rt, "Default"); const D& cp = scst.io_profiles_["Default"]; const D& cg = scst.io_global_; const L* gtl = cg.FindDict("syncTombstones") ? cg.FindDict("syncTombstones")->FindList("spaces") : nullptr;
    Expect(r_cst.ok && !cp.contains("syncTombstones") && cp.FindDict("syncPrefs") && cp.FindList("favorites")->size() == 1 && cp.FindList("folders")->empty() && cp.FindList("pinnedTabs")->empty() && cp.FindList("archivedTabs")->empty() && cp.FindList("boosts")->empty(), "ClearSyncTombstonesOnIo removes syncTombstones and inline deleted_at_ms across all 5 profile cols");
    Expect(cg.FindList("spaces")->size() == 2 && cg.FindDict("syncTombstones")->FindInt("extraKey") == 7 && gtl && gtl->size() == 1 && zan::TextOf((*gtl)[0], "id") == "sp-same" && zan::TextOf((*gtl)[0], "profileId") == "P2" && zan::TextOf((*gtl)[0], "k") == "keep", "ClearSyncTombstonesOnIo preserves other-profile same-ID space tombstones and unknown keys");
    put_j(cst_rb / "global.json", D{{"syncTombstones", D{{"spaces", L{D{{"id", "sp-rb"}, {"profileId", "Default"}, {"deleted_at_ms", 100.0}}}}}}});
    put_j(cst_rb / "profiles" / "Default.json", D{{"syncTombstones", D{{"pinnedTabs", L{D{{"id", "pt-rb"}, {"deleted_at_ms", 10.0}}}}}}});
    base::g_write_call_count = 0; base::g_fail_write_on_call = 2; auto r_cst_rb = scst_rb.ClearSyncTombstonesOnIo(cst_rb_rt, "Default"); base::g_fail_write_on_call = 0;
    Expect(!r_cst_rb.ok && r_cst_rb.error == "global_update_failed" && !r_cst_rb.left_changed && scst_rb.io_profiles_["Default"].FindDict("syncTombstones") != nullptr, "ClearSyncTombstonesOnIo rolls back profile file on global.json write failure");
    put_j(cst_bad / "global.json", D{{"syncTombstones", D{{"spaces", L{D{{"id", "sp-bad"}, {"profileId", 42}, {"deleted_at_ms", 100.0}}}}}}});
    auto r_bad = scst_bad.ClearSyncTombstonesOnIo(cst_bad_rt, "Default");
    Expect(!r_bad.ok && r_bad.error == "global_sync_tombstones_corrupt", "ClearSyncTombstonesOnIo fails closed on non-string profileId");
    auto mskip = sfav.WriteProfileOnIo(fav_rt, "Default", D{{"__ops", D{{"tabMetaByUrl", D{{"upsert", D{{"https://f1.test", D{{"x", 1}}}}}}}, {"pinnedTabs", D{{"insert", L{D{{"id", "p-tomb"}, {"url", "https://f1.test"}, {"spaceId", "sp-live"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}}}}}});
    auto aok = fav_pin(D{{"insert", L{D{{"id", "p-ok"}, {"url", "https://f1.test"}, {"spaceId", "sp-live"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}});
    Expect(mskip.ok && has_id(mskip.effective_patch.FindList("__tombstoned_pinnedTabs"), "p-tomb") && aok->ok && sfav.io_profiles_["Default"].FindList("favorites")->size() == 2 && sfav.io_profiles_["Default"].FindList("pinnedTabs")->size() == 1 && zan::TextOf((*sfav.io_profiles_["Default"].FindList("pinnedTabs"))[0], "id") == "p-ok", "multi-op without failOnSkip keeps skip semantics; failOnSkip=true commits both");
    // requireRemoved + restoreOrder atomic favorites primitives.
    auto ro_dir = mk_dir("fav_require_removed_and_restore_order"); base::FilePath ro_rt(ro_dir); Store sro;
    put_j(ro_dir / "global.json", D{{"spaces", L{D{{"id", "sp1"}, {"profileId", "Default"}, {"name", "S1"}}}}});
    put_j(ro_dir / "profiles" / "Default.json", D{{"favorites", L{fav_row("A", "https://a.test"), fav_row("F", "https://f.test"), fav_row("B", "https://b.test")}}});
    auto rm_f = fav_op(sro, ro_rt, D{{"remove", L{"F"}}, {"requireRemoved", L{"F"}}});
    const D* tf = rm_f.effective_patch.FindDict("__removedTombstone_favorites")->FindDict("F");
    const L* rf_items = rm_f.effective_patch.FindList("__removedItems_favorites");
    Expect(rm_f.ok && tf && rf_items && rf_items->size() == 1 && fav_ids(sro) == "A,B", "requireRemoved succeeds when target favorite is actually removed");
    int wcr = base::g_write_call_count; const uint64_t verr = sro.version_; const size_t evr = sro.change_callbacks_.events.size();
    auto race_f = sro.DispatchWriteReply("Default", sro.WriteProfileOnIo(ro_rt, "Default", D{{"__ops", D{{"favorites", D{{"remove", L{"F"}}, {"requireRemoved", L{"F"}}}}, {"pinnedTabs", D{{"insert", L{D{{"id", "P2"}, {"url", "https://f.test"}, {"spaceId", "sp1"}}}}, {"requireLiveSpace", true}, {"skipTombstoned", true}, {"failOnSkip", true}}}}}}));
    Expect(!race_f->ok && race_f->error == "favorite_not_found" && base::g_write_call_count == wcr && sro.version_ == verr && sro.change_callbacks_.events.size() == evr && !sro.io_profiles_["Default"].FindList("pinnedTabs") && fav_ids(sro) == "A,B", "requireRemoved rejects second-window race atomically without inserting P2");
    Expect(fav_op(sro, ro_rt, D{{"order", L{"B", "A"}}}).ok && fav_ids(sro) == "B,A", "concurrent reorder to [B,A]");
    auto ro_prev = fav_op(sro, ro_rt, D{{"upsert", L{(*rf_items)[0].Clone()}}, {"ifTombstone", tf->Clone()}, {"restoreOrder", D{{"id", "F"}, {"prevId", "A"}, {"index", 1}}}});
    Expect(ro_prev.ok && ro_prev.wrote_profile && fav_ids(sro) == "B,A,F", "restoreOrder places F right after prevId=A without clobbering [B,A] reorder");
    auto rm_f2 = fav_op(sro, ro_rt, D{{"remove", L{"F", "A"}}}); const D* tf2 = rm_f2.effective_patch.FindDict("__removedTombstone_favorites")->FindDict("F");
    auto ro_fb = fav_op(sro, ro_rt, D{{"upsert", L{(*rf_items)[0].Clone()}}, {"ifTombstone", tf2->Clone()}, {"restoreOrder", D{{"id", "F"}, {"prevId", "A"}, {"index", 0}}}});
    Expect(ro_fb.ok && fav_ids(sro) == "F,B", "restoreOrder falls back to index when prevId was deleted");
    auto rm_f3 = fav_op(sro, ro_rt, D{{"remove", L{"F"}}}); const D* tf3 = rm_f3.effective_patch.FindDict("__removedTombstone_favorites")->FindDict("F");
    auto ro_head = fav_op(sro, ro_rt, D{{"upsert", L{(*rf_items)[0].Clone()}}, {"ifTombstone", tf3->Clone()}, {"restoreOrder", D{{"id", "F"}, {"prevId", ""}, {"index", 99}}}});
    Expect(ro_head.ok && fav_ids(sro) == "F,B", "restoreOrder prevId='' inserts at index 0");
    Expect(fav_op(sro, ro_rt, D{{"remove", L{"F"}}}).ok && fav_ids(sro) == "B", "remove F before mismatch test");
    int wcm = base::g_write_call_count; const uint64_t verm = sro.version_; const size_t evm = sro.change_callbacks_.events.size();
    auto ro_skip = sro.DispatchWriteReply("Default", fav_op(sro, ro_rt, D{{"upsert", L{(*rf_items)[0].Clone()}}, {"ifTombstone", D{{"deleted_at_ms", 1.0}, {"updated_at_ms", 0.0}}}, {"restoreOrder", D{{"id", "F"}, {"prevId", ""}, {"index", 0}}}}));
    Expect(ro_skip->ok && base::g_write_call_count == wcm && sro.version_ == verm && sro.change_callbacks_.events.size() == evm && fav_ids(sro) == "B", "restoreOrder silently skipped on ifTombstone mismatch (0 writes/version/notify)");
    auto rr_b1 = fav_op(sro, ro_rt, D{{"requireRemoved", "F"}}), rr_b2 = fav_op(sro, ro_rt, D{{"requireRemoved", L{""}}}), rr_b3 = fav_op(sro, ro_rt, D{{"requireRemoved", L{42}}});
    auto ro_b1 = fav_op(sro, ro_rt, D{{"restoreOrder", "bad"}}), ro_b2 = fav_op(sro, ro_rt, D{{"restoreOrder", D{{"id", "F"}, {"index", 0}}}}), ro_b3 = fav_op(sro, ro_rt, D{{"restoreOrder", D{{"id", "F"}, {"prevId", ""}, {"index", -1}}}}), ro_b4 = fav_op(sro, ro_rt, D{{"restoreOrder", D{{"id", "F"}, {"prevId", ""}, {"index", 1.5}}}});
    Expect(!rr_b1.ok && rr_b1.error == "invalid_require_removed" && !rr_b2.ok && rr_b2.error == "invalid_require_removed" && !rr_b3.ok && rr_b3.error == "invalid_require_removed" && !ro_b1.ok && ro_b1.error == "invalid_restore_order" && !ro_b2.ok && ro_b2.error == "invalid_restore_order" && !ro_b3.ok && ro_b3.error == "invalid_restore_order" && !ro_b4.ok && ro_b4.error == "invalid_restore_order", "invalid requireRemoved and restoreOrder shapes fail closed");
  }

  std::filesystem::remove_all(base_tmp, ec);
  std::cout << "STORE_IO_TEST_OK (" << g_assertions << " assertions passed)\n";
  return 0;
}
"""
)


def main() -> int:
    # Also verify source contract for explicit permanent broadcast semantics.
    assert 'ev.Set("permanent", permanent);' in STORE_SRC, (
        "DeleteProfile must include explicit permanent flag on broadcast"
    )
    code_lines = "\n".join(
        line.split("//", 1)[0] for line in STORE_SRC.splitlines()
    )
    assert "base::PathExists(" not in code_lines, (
        "zan_shared_store.cc must not call base::PathExists() (collapses EACCES into not_found)"
    )
    zan_overlay_dir = ROOT / "engine/overlay/chrome/browser/ui/zan"
    for src_file in sorted(
        list(zan_overlay_dir.glob("*.cc")) + list(zan_overlay_dir.glob("*.h"))
    ):
        text = src_file.read_text(encoding="utf-8")
        assert not re.search(
            r"^\s*#\s*undef\s+(DeleteFile|CreateDirectory)\b", text, re.M
        ), (
            f"{src_file.name} must not #undef Win32 DeleteFile/CreateDirectory "
            "(breaks Chromium base/files/file_util.h DeleteFileW/CreateDirectoryW macro mapping on Windows)"
        )

    src = HARNESS_CODE.replace(
        "  const string* GetIfString() const {",
        "  bool is_string() const { return kind == Kind::kString; }\n"
        "  const string& GetString() const { return str_val; }\n"
        "  const string* GetIfString() const {",
        1,
    )
    compile_and_run(src, "store_io_test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
