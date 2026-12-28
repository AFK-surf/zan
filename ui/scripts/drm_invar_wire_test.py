#!/usr/bin/env python3
"""Offline C++20/ASan/UBSan test of zan_drm_invar_wire.{h,cc}.

Compiles the real production codec (zan_drm_invar_wire.cc) against
zan_drm_container_host_invar.h + zan_drm_container_host.h + zan_drm_tab_policy.h
and strict RFC 8259 stubs for Chromium M159 base::DictValue / ListValue /
base::JSONReader::ReadDict / base::WriteJson. Also checks Windows min/max
macro safety and independently parses emitted JSON via Python's json.loads.
"""

from __future__ import annotations

import json
import pathlib
import platform
import sys
import tempfile

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
ZAN_DIR = REPO_ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"

sys.path.insert(0, str(SCRIPT_DIR))
from cpp_host_harness import compile_and_run as _compile_and_run
from cpp_host_harness import cxx_compiler, is_clang


STUB_BASE_VALUES_H = r"""
#ifndef BASE_VALUES_H_
#define BASE_VALUES_H_

#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace base {

class DictValue;
class ListValue;

class Value {
 public:
  using Storage = std::variant<std::monostate,
                               bool,
                               int,
                               double,
                               std::string,
                               std::shared_ptr<DictValue>,
                               std::shared_ptr<ListValue>>;

  Value() = default;
  explicit Value(bool b) : data_(b) {}
  explicit Value(int i) : data_(i) {}
  explicit Value(double d) : data_(d) {}
  explicit Value(std::string s) : data_(std::move(s)) {}
  explicit Value(std::string_view sv) : data_(std::string(sv)) {}
  explicit Value(const char* s) : data_(std::string(s)) {}
  explicit Value(DictValue d);
  explicit Value(ListValue l);

  bool is_none() const { return std::holds_alternative<std::monostate>(data_); }
  bool is_bool() const { return std::holds_alternative<bool>(data_); }
  bool is_int() const { return std::holds_alternative<int>(data_); }
  bool is_double() const { return std::holds_alternative<double>(data_); }
  bool is_string() const { return std::holds_alternative<std::string>(data_); }
  bool is_dict() const {
    return std::holds_alternative<std::shared_ptr<DictValue>>(data_);
  }
  bool is_list() const {
    return std::holds_alternative<std::shared_ptr<ListValue>>(data_);
  }

  std::optional<bool> GetIfBool() const {
    if (const auto* p = std::get_if<bool>(&data_)) return *p;
    return std::nullopt;
  }
  std::optional<int> GetIfInt() const {
    if (const auto* p = std::get_if<int>(&data_)) return *p;
    return std::nullopt;
  }
  std::optional<double> GetIfDouble() const {
    if (const auto* p = std::get_if<double>(&data_)) return *p;
    if (const auto* p = std::get_if<int>(&data_)) return static_cast<double>(*p);
    return std::nullopt;
  }
  const std::string* GetIfString() const {
    return std::get_if<std::string>(&data_);
  }
  const DictValue* GetIfDict() const {
    if (const auto* p = std::get_if<std::shared_ptr<DictValue>>(&data_)) {
      return p->get();
    }
    return nullptr;
  }
  const ListValue* GetIfList() const {
    if (const auto* p = std::get_if<std::shared_ptr<ListValue>>(&data_)) {
      return p->get();
    }
    return nullptr;
  }

 private:
  Storage data_;
};

class ListValue {
 public:
  ListValue() = default;
  ListValue(const ListValue&) = delete;
  ListValue& operator=(const ListValue&) = delete;
  ListValue(ListValue&&) = default;
  ListValue& operator=(ListValue&&) = default;
  void Append(Value v) { items_.push_back(std::move(v)); }
  void Append(bool b) { items_.emplace_back(b); }
  void Append(int i) { items_.emplace_back(i); }
  void Append(double d) { items_.emplace_back(d); }
  void Append(std::string s) { items_.emplace_back(std::move(s)); }
  void Append(DictValue d);
  void Append(ListValue l) { items_.emplace_back(std::move(l)); }

  size_t size() const { return items_.size(); }
  bool empty() const { return items_.empty(); }
  auto begin() const { return items_.begin(); }
  auto end() const { return items_.end(); }

 private:
  std::vector<Value> items_;
};

class DictValue {
 public:
  DictValue() = default;
  DictValue(const DictValue&) = delete;
  DictValue& operator=(const DictValue&) = delete;
  DictValue(DictValue&&) = default;
  DictValue& operator=(DictValue&&) = default;
  void Set(std::string_view key, Value v) {
    map_.insert_or_assign(std::string(key), std::move(v));
  }
  void Set(std::string_view key, bool b) { Set(key, Value(b)); }
  void Set(std::string_view key, int i) { Set(key, Value(i)); }
  void Set(std::string_view key, double d) { Set(key, Value(d)); }
  void Set(std::string_view key, std::string_view s) { Set(key, Value(s)); }
  void Set(std::string_view key, const char* s) { Set(key, Value(s)); }
  void Set(std::string_view key, std::string s) {
    Set(key, Value(std::move(s)));
  }
  void Set(std::string_view key, DictValue d) { Set(key, Value(std::move(d))); }
  void Set(std::string_view key, ListValue l) { Set(key, Value(std::move(l))); }

  const Value* Find(std::string_view key) const {
    auto it = map_.find(std::string(key));
    return it == map_.end() ? nullptr : &it->second;
  }
  std::optional<bool> FindBool(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfBool() : std::nullopt;
  }
  std::optional<int> FindInt(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfInt() : std::nullopt;
  }
  std::optional<double> FindDouble(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfDouble() : std::nullopt;
  }
  const std::string* FindString(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfString() : nullptr;
  }
  const ListValue* FindList(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfList() : nullptr;
  }
  const DictValue* FindDict(std::string_view key) const {
    const Value* v = Find(key);
    return v ? v->GetIfDict() : nullptr;
  }

  auto begin() const { return map_.begin(); }
  auto end() const { return map_.end(); }

 private:
  std::map<std::string, Value> map_;
};

inline Value::Value(DictValue d)
    : data_(std::make_shared<DictValue>(std::move(d))) {}
inline Value::Value(ListValue l)
    : data_(std::make_shared<ListValue>(std::move(l))) {}
inline void ListValue::Append(DictValue d) {
  items_.emplace_back(std::move(d));
}

}  // namespace base

#endif  // BASE_VALUES_H_
"""

STUB_BASE_JSON_WRITER_H = r"""
#ifndef BASE_JSON_JSON_WRITER_H_
#define BASE_JSON_JSON_WRITER_H_

#include <cmath>
#include <cstdio>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>

#include "base/values.h"

namespace base {
namespace detail {

inline void AppendEscaped(std::string& out, std::string_view s) {
  out.push_back('"');
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          static constexpr std::string_view kHex = "0123456789abcdef";
          out += "\\u00";
          out.push_back(kHex[(c >> 4) & 0xF]);
          out.push_back(kHex[c & 0xF]);
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
}

inline bool WriteValue(const Value& v, std::string& out);

inline bool WriteDict(const DictValue& d, std::string& out) {
  out.push_back('{');
  bool first = true;
  for (const auto& [k, v] : d) {
    if (!first) out.push_back(',');
    first = false;
    AppendEscaped(out, k);
    out.push_back(':');
    if (!WriteValue(v, out)) return false;
  }
  out.push_back('}');
  return true;
}

inline bool WriteList(const ListValue& l, std::string& out) {
  out.push_back('[');
  bool first = true;
  for (const Value& v : l) {
    if (!first) out.push_back(',');
    first = false;
    if (!WriteValue(v, out)) return false;
  }
  out.push_back(']');
  return true;
}

inline bool WriteValue(const Value& v, std::string& out) {
  if (v.is_none()) {
    out += "null";
    return true;
  }
  if (auto b = v.GetIfBool()) {
    out += (*b ? "true" : "false");
    return true;
  }
  if (auto i = v.GetIfInt()) {
    out += std::to_string(*i);
    return true;
  }
  if (v.is_double()) {
    double d = *v.GetIfDouble();
    if (!std::isfinite(d)) return false;
    std::ostringstream oss;
    oss.precision(15);
    oss << d;
    out += oss.str();
    return true;
  }
  if (const auto* s = v.GetIfString()) {
    AppendEscaped(out, *s);
    return true;
  }
  if (const auto* d = v.GetIfDict()) return WriteDict(*d, out);
  if (const auto* l = v.GetIfList()) return WriteList(*l, out);
  return false;
}

}  // namespace detail

inline std::optional<std::string> WriteJson(const DictValue& dict) {
  std::string out;
  if (!detail::WriteDict(dict, out)) return std::nullopt;
  return out;
}

}  // namespace base

#endif  // BASE_JSON_JSON_WRITER_H_
"""

STUB_BASE_JSON_READER_H = r"""
#ifndef BASE_JSON_JSON_READER_H_
#define BASE_JSON_JSON_READER_H_

#include <cmath>
#include <cstdint>
#include <limits>
#include <sstream>
#include <optional>
#include <string>
#include <string_view>

#include "base/values.h"

namespace base {

inline constexpr int JSON_PARSE_RFC = 0;

class JSONReader {
 public:
  static std::optional<DictValue> ReadDict(std::string_view json,
                                           int /*options*/) {
    Parser p(json);
    p.SkipWs();
    auto val = p.ParseDict(0);
    if (!val) return std::nullopt;
    p.SkipWs();
    if (p.pos != p.src.size()) return std::nullopt;
    return val;
  }

 private:
  struct Parser {
    std::string_view src;
    size_t pos = 0;

    explicit Parser(std::string_view s) : src(s) {}

    void SkipWs() {
      while (pos < src.size()) {
        char c = src[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
          ++pos;
        } else {
          break;
        }
      }
    }

    bool Consume(char ch) {
      if (pos < src.size() && src[pos] == ch) {
        ++pos;
        return true;
      }
      return false;
    }

    std::optional<std::string> ParseString() {
      if (!Consume('"')) return std::nullopt;
      std::string out;
      while (pos < src.size()) {
        unsigned char c = static_cast<unsigned char>(src[pos++]);
        if (c == '"') return out;
        if (c < 0x20) return std::nullopt;
        if (c != '\\') {
          out.push_back(static_cast<char>(c));
          continue;
        }
        if (pos >= src.size()) return std::nullopt;
        char esc = src[pos++];
        switch (esc) {
          case '"': out.push_back('"'); break;
          case '\\': out.push_back('\\'); break;
          case '/': out.push_back('/'); break;
          case 'b': out.push_back('\b'); break;
          case 'f': out.push_back('\f'); break;
          case 'n': out.push_back('\n'); break;
          case 'r': out.push_back('\r'); break;
          case 't': out.push_back('\t'); break;
          case 'u': {
            if (pos + 4 > src.size()) return std::nullopt;
            unsigned cp = 0;
            for (int i = 0; i < 4; ++i) {
              char h = src[pos++];
              cp <<= 4;
              if (h >= '0' && h <= '9') cp |= static_cast<unsigned>(h - '0');
              else if (h >= 'a' && h <= 'f') cp |= static_cast<unsigned>(h - 'a' + 10);
              else if (h >= 'A' && h <= 'F') cp |= static_cast<unsigned>(h - 'A' + 10);
              else return std::nullopt;
            }
            if (cp < 0x80) {
              out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
              out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default:
            return std::nullopt;
        }
      }
      return std::nullopt;
    }

    std::optional<Value> ParseNumber() {
      size_t start = pos;
      if (pos < src.size() && src[pos] == '-') ++pos;
      if (pos >= src.size()) return std::nullopt;
      if (src[pos] == '0') {
        ++pos;
      } else if (src[pos] >= '1' && src[pos] <= '9') {
        while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
      } else {
        return std::nullopt;
      }
      bool is_float = false;
      if (pos < src.size() && src[pos] == '.') {
        is_float = true;
        ++pos;
        if (pos >= src.size() || src[pos] < '0' || src[pos] > '9') {
          return std::nullopt;
        }
        while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
      }
      if (pos < src.size() && (src[pos] == 'e' || src[pos] == 'E')) {
        is_float = true;
        ++pos;
        if (pos < src.size() && (src[pos] == '+' || src[pos] == '-')) ++pos;
        if (pos >= src.size() || src[pos] < '0' || src[pos] > '9') {
          return std::nullopt;
        }
        while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
      }
      std::string token(src.substr(start, pos - start));
      if (!is_float) {
        std::istringstream iss(token);
        long long iv = 0;
        char trail = 0;
        if ((iss >> iv) && !(iss >> trail) &&
            iv >= -2147483648LL && iv <= 2147483647LL) {
          return Value(static_cast<int>(iv));
        }
      }
      std::istringstream dss(token);
      double dv = 0.0;
      char dtrail = 0;
      if (!(dss >> dv) || (dss >> dtrail) || !std::isfinite(dv)) {
        return std::nullopt;
      }
      return Value(dv);
    }

    std::optional<Value> ParseValue(int depth) {
      if (depth > 64) return std::nullopt;
      SkipWs();
      if (pos >= src.size()) return std::nullopt;
      char c = src[pos];
      if (c == '"') {
        auto s = ParseString();
        if (!s) return std::nullopt;
        return Value(std::move(*s));
      }
      if (c == '{') {
        auto d = ParseDict(depth + 1);
        if (!d) return std::nullopt;
        return Value(std::move(*d));
      }
      if (c == '[') {
        auto l = ParseList(depth + 1);
        if (!l) return std::nullopt;
        return Value(std::move(*l));
      }
      if (c == 't' && src.substr(pos, 4) == "true") {
        pos += 4;
        return Value(true);
      }
      if (c == 'f' && src.substr(pos, 5) == "false") {
        pos += 5;
        return Value(false);
      }
      if (c == 'n' && src.substr(pos, 4) == "null") {
        pos += 4;
        return Value();
      }
      if (c == '-' || (c >= '0' && c <= '9')) {
        return ParseNumber();
      }
      return std::nullopt;
    }

    std::optional<ListValue> ParseList(int depth) {
      if (!Consume('[')) return std::nullopt;
      ListValue list;
      SkipWs();
      if (Consume(']')) return list;
      while (true) {
        auto v = ParseValue(depth);
        if (!v) return std::nullopt;
        list.Append(std::move(*v));
        SkipWs();
        if (Consume(']')) return list;
        if (!Consume(',')) return std::nullopt;
      }
    }

    std::optional<DictValue> ParseDict(int depth) {
      if (!Consume('{')) return std::nullopt;
      DictValue dict;
      SkipWs();
      if (Consume('}')) return dict;
      while (true) {
        SkipWs();
        auto key = ParseString();
        if (!key) return std::nullopt;
        SkipWs();
        if (!Consume(':')) return std::nullopt;
        auto v = ParseValue(depth);
        if (!v) return std::nullopt;
        dict.Set(*key, std::move(*v));
        SkipWs();
        if (Consume('}')) return dict;
        if (!Consume(',')) return std::nullopt;
      }
    }
  };
};

}  // namespace base

#endif  // BASE_JSON_JSON_READER_H_
"""

PROBE_SRC = r"""
// Include standard headers before simulating Windows min/max macros: libstdc++
// headers (<functional>, <cmath>, etc.) use unqualified std::max internally.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

// Simulate Windows <windows.h> without NOMINMAX before including production headers.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

#include "chrome/browser/ui/zan/zan_drm_invar_wire.h"
#include "chrome/browser/ui/zan/zan_drm_invar_wire.cc"

#undef min
#undef max

#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

using namespace zan;

int g_checks = 0;
int g_parent = 1;
std::vector<std::string> g_emitted_json;

void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

std::string FakePslNormalize(std::string_view host) {
  std::string lower;
  lower.reserve(host.size());
  for (char c : host) {
    lower.push_back(DrmAsciiToLower(c));
  }
  if (lower == "com" || lower == "co.uk" || lower.empty()) {
    return "";
  }
  if (lower == "www.netflix.com" || lower == "sub.netflix.com" ||
      lower == "netflix.com") {
    return "netflix.com";
  }
  if (lower == "cdn.example.com" || lower == "example.com") {
    return "example.com";
  }
  return lower;
}

DrmInvarWireOptions DefaultWireOptions() {
  DrmInvarWireOptions opts;
  opts.normalize_partition_site = &FakePslNormalize;
  return opts;
}

DrmCookieRecord MakeCookie(std::string name,
                           std::string value,
                           std::string domain,
                           bool host_only = true,
                           DrmSameSite ss = DrmSameSite::kLax,
                           std::string partition_site = "",
                           bool cross_site = false,
                           int64_t expires = 1900000000LL) {
  DrmCookieRecord c;
  c.name = std::move(name);
  c.value = std::move(value);
  c.domain = std::move(domain);
  c.path = "/";
  c.secure = true;
  c.http_only = true;
  c.same_site = ss;
  c.expires_unix_sec = expires;
  c.host_only = host_only;
  c.partition_site = std::move(partition_site);
  c.partition_cross_site_ancestor = cross_site;
  return c;
}

struct WireLog {
  std::vector<std::string> pushed;
  std::vector<std::function<void()>> posted;
  void Drain() {
    while (!posted.empty()) {
      auto q = std::move(posted);
      posted.clear();
      for (auto& fn : q) fn();
    }
  }
};

class WireFakeSurface final : public DrmInvarSurface {
 public:
  explicit WireFakeSurface(WireLog* log) : log_(log) {}
  bool Create(void*) override { return true; }
  void Destroy() override {}
  void DropPartition(std::string_view p) override {
    auto s = SerializeDrmInvarDropPartition(p);
    check(s.has_value(), "dropPartition serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void Place(const DrmContainerBounds&, bool) override {}
  void Open(const DrmInvarOpen& open) override {
    auto s = SerializeDrmInvarOpen(open);
    check(s.has_value(), "open serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void Close(uint64_t gen) override {
    auto s = SerializeDrmInvarClose(gen);
    check(s.has_value(), "close serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void Command(uint64_t gen,
               DrmInvarCommand cmd,
               std::string_view url,
               double number) override {
    auto s = SerializeDrmInvarCommand(gen, cmd, url, number);
    check(s.has_value(), "command serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void ReadCookiesForUrl(uint64_t gen,
                         uint64_t req_id,
                         std::string_view partition,
                         bool persistent,
                         std::string_view url) override {
    auto s = SerializeDrmInvarReadCookiesForUrl(gen, req_id, partition,
                                                persistent, url, false);
    check(s.has_value(), "readCookiesForUrl serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void DeleteCookies(uint64_t gen,
                     uint64_t req_id,
                     std::string_view partition,
                     bool persistent,
                     const std::vector<DrmCookieRecord>& cookies) override {
    auto s = SerializeDrmInvarDeleteCookies(gen, req_id, partition, persistent,
                                            cookies);
    check(s.has_value(), "deleteCookies serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void WriteCookies(uint64_t gen,
                    uint64_t req_id,
                    std::string_view partition,
                    bool persistent,
                    const std::vector<DrmCookieRecord>& cookies) override {
    auto s = SerializeDrmInvarWriteCookies(gen, req_id, partition, persistent,
                                           cookies);
    check(s.has_value(), "writeCookies serialized");
    log_->pushed.push_back(*s);
    g_emitted_json.push_back(*s);
  }
  void Unsupported(uint32_t) override {}
  void Post(std::function<void()> task) override {
    log_->posted.push_back(std::move(task));
  }

 private:
  WireLog* log_;
};

struct RecordingDelegate final : public DrmContainerHostDelegate {
  std::vector<uint64_t> activated;
  std::vector<std::pair<uint64_t, std::string>> failed;
  std::vector<uint64_t> crashed;
  std::vector<DrmNavigationState> navs;
  std::vector<bool> focuses;
  std::vector<bool> fullscreens;
  std::vector<DrmHostShortcut> shortcuts;
  std::vector<std::pair<std::string, std::vector<DrmCookieRecord>>> cookie_changes;

  void OnDrmContainerActivated(uint64_t g) override { activated.push_back(g); }
  void OnDrmContainerActivationFailed(uint64_t g, std::string_view r) override {
    failed.emplace_back(g, std::string(r));
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& s) override {
    navs.push_back(s);
  }
  void OnDrmContainerCrashed(uint64_t g) override { crashed.push_back(g); }
  void OnDrmContainerFocusChanged(bool f) override { focuses.push_back(f); }
  void OnDrmContainerFullscreenChanged(bool fs) override {
    fullscreens.push_back(fs);
  }
  void OnDrmHostShortcut(DrmHostShortcut sc) override {
    shortcuts.push_back(sc);
  }
  void OnDrmCookiesChanged(std::string_view url,
                           std::vector<DrmCookieRecord> cookies) override {
    cookie_changes.emplace_back(std::string(url), std::move(cookies));
  }
};

void TestOutboundSerializers() {
  // Open valid + invalid
  DrmInvarOpen open;
  open.generation = 7;
  open.url = "https://netflix.com/watch/1";
  open.partition = "zan-drm-profile-1";
  open.persistent = true;
  open.corner_radius_dip = 12;
  open.initially_muted = true;
  open.report_cookies = true;
  DrmCookieRecord open_c =
      MakeCookie("sid", "sec\"ret\\1", "netflix.com", false,
                 DrmSameSite::kUnspecified, "netflix.com", true, 2208988800LL);
  open_c.secure = true;
  open_c.http_only = false;  // Asymmetric so swapping secure/httpOnly fails.
  open.cookies.push_back(open_c);
  auto open_json = SerializeDrmInvarOpen(open);
  check(open_json.has_value(), "valid open serializes");
  g_emitted_json.push_back(*open_json);
  auto parsed = base::JSONReader::ReadDict(*open_json, base::JSON_PARSE_RFC);
  check(parsed.has_value(), "open json parses");
  check(*parsed->FindString("op") == "open", "open op");
  check(*parsed->FindInt("gen") == 7, "open gen");
  check(parsed->FindString("url") && *parsed->FindString("url") == "https://netflix.com/watch/1", "open url");
  check(parsed->FindString("partition") && *parsed->FindString("partition") == "zan-drm-profile-1", "open partition");
  check(parsed->FindBool("persistent") && *parsed->FindBool("persistent") == true, "open persistent=true");
  check(*parsed->FindBool("initiallyMuted") == true, "open initiallyMuted");
  check(*parsed->FindBool("reportCookies") == true, "open reportCookies");
  check(*parsed->FindInt("cornerRadius") == 12, "open cornerRadius");
  const auto* clist = parsed->FindList("cookies");
  check(clist && clist->size() == 1, "open cookies count");
  const auto* c0 = clist->begin()->GetIfDict();
  check(c0 && c0->FindString("name") && *c0->FindString("name") == "sid", "cookie name");
  check(c0->FindString("value") && *c0->FindString("value") == "sec\"ret\\1", "cookie value round-trip");
  check(c0->FindString("domain") && *c0->FindString("domain") == "netflix.com", "cookie domain");
  check(c0->FindBool("hostOnly") && *c0->FindBool("hostOnly") == false, "cookie hostOnly");
  check(c0->FindString("path") && *c0->FindString("path") == "/", "cookie path");
  check(c0->FindBool("secure") && *c0->FindBool("secure") == true, "cookie secure");
  check(c0->FindBool("httpOnly") && *c0->FindBool("httpOnly") == false, "cookie httpOnly");
  check(*c0->FindString("sameSite") == "unspecified", "sameSite unspec");
  check(*c0->FindString("partitionSite") == "netflix.com", "partitionSite");
  check(c0->FindBool("partitionCrossSiteAncestor") && *c0->FindBool("partitionCrossSiteAncestor") == true, "partitionCrossSiteAncestor");
  check(*c0->FindDouble("expires") == 2208988800.0, "year 2040 expires");
  // Also verify persistent=false on open.
  DrmInvarOpen ephem_open = open;
  ephem_open.persistent = false;
  ephem_open.initially_muted = false;
  ephem_open.report_cookies = false;
  auto ephem_json = SerializeDrmInvarOpen(ephem_open);
  check(ephem_json.has_value(), "ephem open serializes");
  auto ephem_p = base::JSONReader::ReadDict(*ephem_json, base::JSON_PARSE_RFC);
  check(ephem_p && ephem_p->FindBool("persistent") && *ephem_p->FindBool("persistent") == false, "open persistent=false");
  check(ephem_p->FindBool("initiallyMuted") && *ephem_p->FindBool("initiallyMuted") == false, "open initiallyMuted=false");
  check(ephem_p->FindBool("reportCookies") && *ephem_p->FindBool("reportCookies") == false, "open reportCookies=false");

  // Invalid open checks
  DrmInvarOpen bad_open = open;
  bad_open.generation = 0;
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "gen=0 refused");
  bad_open = open;
  bad_open.generation = kDrmInvarMaxGeneration + 1;
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "gen>max refused");
  bad_open = open;
  bad_open.partition = "";
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "empty partition refused");
  bad_open = open;
  bad_open.corner_radius_dip = -1;
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "neg corner refused");
  bad_open = open;
  bad_open.cookies[0].expires_unix_sec = -5;
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "neg expires refused");
  bad_open = open;
  bad_open.cookies[0].domain = ".netflix.com";
  check(!SerializeDrmInvarOpen(bad_open).has_value(), "dot domain refused");

  // Close & dropPartition
  check(!SerializeDrmInvarClose(0).has_value(), "close gen=0 refused");
  check(!SerializeDrmInvarClose(kDrmInvarMaxGeneration + 1).has_value(),
        "close gen>max refused");
  auto close_json = SerializeDrmInvarClose(7);
  check(close_json.has_value(), "close serializes");
  auto p_close = base::JSONReader::ReadDict(*close_json, base::JSON_PARSE_RFC);
  check(p_close && p_close->FindString("op") && *p_close->FindString("op") == "close" &&
        p_close->FindInt("gen") && *p_close->FindInt("gen") == 7, "close exact fields");
  g_emitted_json.push_back(*close_json);

  check(!SerializeDrmInvarDropPartition("").has_value(),
        "empty dropPartition refused");
  auto drop_json = SerializeDrmInvarDropPartition("zan-drm-private-1");
  check(drop_json.has_value(), "dropPartition serializes");
  auto p_drop = base::JSONReader::ReadDict(*drop_json, base::JSON_PARSE_RFC);
  check(p_drop && p_drop->FindString("op") && *p_drop->FindString("op") == "dropPartition" &&
        p_drop->FindString("partition") && *p_drop->FindString("partition") == "zan-drm-private-1",
        "dropPartition exact fields");
  g_emitted_json.push_back(*drop_json);

  // All 11 DrmInvarCommand values
  auto c_load = SerializeDrmInvarCommand(1, DrmInvarCommand::kLoad,
                                         "https://a.example/", 0.0);
  check(c_load.has_value(), "kLoad");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kLoad, "", 0.0).has_value(),
        "kLoad empty url refused");
  auto c_back = SerializeDrmInvarCommand(1, DrmInvarCommand::kBack, {}, 0.0);
  auto c_fwd = SerializeDrmInvarCommand(1, DrmInvarCommand::kForward, {}, 0.0);
  auto c_rel = SerializeDrmInvarCommand(1, DrmInvarCommand::kReload, {}, 0.0);
  auto c_relb =
      SerializeDrmInvarCommand(1, DrmInvarCommand::kReloadBypassCache, {}, 0.0);
  auto c_stop = SerializeDrmInvarCommand(1, DrmInvarCommand::kStop, {}, 0.0);
  auto c_zoom = SerializeDrmInvarCommand(1, DrmInvarCommand::kZoom, {}, 1.25);
  auto c_corner =
      SerializeDrmInvarCommand(1, DrmInvarCommand::kCornerRadius, {}, 10.0);
  auto c_mute1 = SerializeDrmInvarCommand(1, DrmInvarCommand::kMute, {}, 1.0);
  auto c_mute0 = SerializeDrmInvarCommand(1, DrmInvarCommand::kMute, {}, 0.0);
  auto c_focus = SerializeDrmInvarCommand(1, DrmInvarCommand::kFocus, {}, 0.0);
  auto c_rep =
      SerializeDrmInvarCommand(1, DrmInvarCommand::kReportCookies, {}, 0.0);
  auto c_rep_url = SerializeDrmInvarCommand(
      1, DrmInvarCommand::kReportCookies, "https://netflix.com/watch", 0.0);
  for (const auto& opt : {c_load, c_back, c_fwd, c_rel, c_relb, c_stop, c_zoom,
                          c_corner, c_mute1, c_mute0, c_focus, c_rep,
                          c_rep_url}) {
    check(opt.has_value(), "command serialized");
    g_emitted_json.push_back(*opt);
  }
  auto p_load = base::JSONReader::ReadDict(*c_load, base::JSON_PARSE_RFC);
  auto p_back = base::JSONReader::ReadDict(*c_back, base::JSON_PARSE_RFC);
  auto p_fwd = base::JSONReader::ReadDict(*c_fwd, base::JSON_PARSE_RFC);
  auto p_rel = base::JSONReader::ReadDict(*c_rel, base::JSON_PARSE_RFC);
  auto p_relb = base::JSONReader::ReadDict(*c_relb, base::JSON_PARSE_RFC);
  auto p_stop = base::JSONReader::ReadDict(*c_stop, base::JSON_PARSE_RFC);
  auto p_corner = base::JSONReader::ReadDict(*c_corner, base::JSON_PARSE_RFC);
  auto p_zoom = base::JSONReader::ReadDict(*c_zoom, base::JSON_PARSE_RFC);
  auto p_m1 = base::JSONReader::ReadDict(*c_mute1, base::JSON_PARSE_RFC);
  auto p_m0 = base::JSONReader::ReadDict(*c_mute0, base::JSON_PARSE_RFC);
  auto p_focus = base::JSONReader::ReadDict(*c_focus, base::JSON_PARSE_RFC);
  auto p_rep = base::JSONReader::ReadDict(*c_rep, base::JSON_PARSE_RFC);
  auto p_rep_url = base::JSONReader::ReadDict(*c_rep_url, base::JSON_PARSE_RFC);
  check(p_load && p_load->FindString("op") && *p_load->FindString("op") == "load" &&
        p_load->FindInt("gen") && *p_load->FindInt("gen") == 1 &&
        p_load->FindString("url") && *p_load->FindString("url") == "https://a.example/", "kLoad exact");
  check(p_back && p_back->FindString("op") && *p_back->FindString("op") == "back" &&
        p_back->FindInt("gen") && *p_back->FindInt("gen") == 1, "kBack exact");
  check(p_fwd && p_fwd->FindString("op") && *p_fwd->FindString("op") == "forward" &&
        p_fwd->FindInt("gen") && *p_fwd->FindInt("gen") == 1, "kForward exact");
  check(p_rel && *p_rel->FindString("op") == "reload" &&
        *p_rel->FindBool("bypassCache") == false, "kReload exact");
  check(p_relb && *p_relb->FindString("op") == "reload" &&
        *p_relb->FindBool("bypassCache") == true, "kReloadBypassCache exact");
  check(p_stop && p_stop->FindString("op") && *p_stop->FindString("op") == "stop" &&
        p_stop->FindInt("gen") && *p_stop->FindInt("gen") == 1, "kStop exact");
  check(p_corner && *p_corner->FindString("op") == "corner" &&
        *p_corner->FindDouble("value") == 10.0, "kCornerRadius exact");
  check(p_zoom && *p_zoom->FindString("op") == "zoom" &&
        *p_zoom->FindDouble("value") == 1.25, "kZoom exact");
  check(p_m1 && *p_m1->FindString("op") == "mute" && *p_m1->FindBool("muted") == true &&
        p_m0 && *p_m0->FindString("op") == "mute" && *p_m0->FindBool("muted") == false,
        "kMute exact");
  check(p_focus && p_focus->FindString("op") && *p_focus->FindString("op") == "focus" &&
        p_focus->FindInt("gen") && *p_focus->FindInt("gen") == 1, "kFocus exact");
  check(p_rep && p_rep->FindString("op") && *p_rep->FindString("op") == "reportCookies" &&
        !p_rep->Find("url"), "kReportCookies without url");
  check(p_rep_url && p_rep_url->FindString("op") && *p_rep_url->FindString("op") == "reportCookies" &&
        p_rep_url->FindString("url") && *p_rep_url->FindString("url") == "https://netflix.com/watch",
        "kReportCookies with url");

  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kZoom, {}, 0.0).has_value(),
        "zoom 0 refused");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kZoom, {},
                                  std::numeric_limits<double>::quiet_NaN())
             .has_value(),
        "zoom NaN refused");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kZoom, {},
                                  std::numeric_limits<double>::infinity())
             .has_value(),
        "zoom +Inf refused");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kZoom, {},
                                  -std::numeric_limits<double>::infinity())
             .has_value(),
        "zoom -Inf refused");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kCornerRadius, {}, -1.0)
             .has_value(),
        "neg corner refused");
  check(!SerializeDrmInvarCommand(1, DrmInvarCommand::kCornerRadius, {},
                                  std::numeric_limits<double>::infinity())
             .has_value(),
        "corner +Inf refused");

  // DeleteCookies MUST NOT emit "value" secret on the wire
  std::vector<DrmCookieRecord> del_vec = {
      MakeCookie("auth", "SUPER_SECRET_TOKEN", "netflix.com", false,
                 DrmSameSite::kLax, "netflix.com", false)};
  auto del_json = SerializeDrmInvarDeleteCookies(1, 2, "zan-drm-p", true,
                                                 del_vec);
  check(del_json.has_value(), "deleteCookies serialized");
  check(del_json->find("SUPER_SECRET_TOKEN") == std::string::npos,
        "deleteCookies never emits secret value");
  check(del_json->find("\"value\"") == std::string::npos,
        "deleteCookies omits value key");
  auto p_del = base::JSONReader::ReadDict(*del_json, base::JSON_PARSE_RFC);
  check(p_del && *p_del->FindString("op") == "deleteCookies" &&
        *p_del->FindInt("gen") == 1 && *p_del->FindInt("reqId") == 2 &&
        *p_del->FindString("partition") == "zan-drm-p" &&
        *p_del->FindBool("persistent") == true, "deleteCookies envelope exact");
  const auto* del_c0 = p_del->FindList("cookies")->begin()->GetIfDict();
  check(del_c0 && *del_c0->FindString("name") == "auth" &&
        *del_c0->FindString("domain") == "netflix.com" &&
        *del_c0->FindBool("hostOnly") == false &&
        *del_c0->FindString("path") == "/" &&
        *del_c0->FindString("partitionSite") == "netflix.com" &&
        *del_c0->FindBool("partitionCrossSiteAncestor") == false,
        "deleteCookies item exact");
  g_emitted_json.push_back(*del_json);

  // WriteCookies exact check + asymmetric secure/httpOnly + persistent=false
  DrmCookieRecord wc = MakeCookie("w", "v\"\\x", "netflix.com", true,
                                  DrmSameSite::kStrict, "", false, 1900000001LL);
  wc.secure = false;
  wc.http_only = true;
  auto w_json = SerializeDrmInvarWriteCookies(3, 4, "zan-drm-w", false, {wc});
  check(w_json.has_value(), "writeCookies serialized");
  auto p_w = base::JSONReader::ReadDict(*w_json, base::JSON_PARSE_RFC);
  check(p_w && *p_w->FindString("op") == "writeCookies" &&
        *p_w->FindInt("gen") == 3 && *p_w->FindInt("reqId") == 4 &&
        *p_w->FindString("partition") == "zan-drm-w" &&
        *p_w->FindBool("persistent") == false, "writeCookies envelope exact");
  const auto* wc0 = p_w->FindList("cookies")->begin()->GetIfDict();
  check(wc0 && *wc0->FindString("name") == "w" &&
        *wc0->FindString("value") == "v\"\\x" &&
        *wc0->FindBool("hostOnly") == true &&
        *wc0->FindBool("secure") == false &&
        *wc0->FindBool("httpOnly") == true &&
        *wc0->FindString("sameSite") == "strict" &&
        *wc0->FindDouble("expires") == 1900000001.0, "writeCookies item exact");
  auto w_lax_none = SerializeDrmInvarWriteCookies(
      3, 5, "zan-drm-w", true,
      {MakeCookie("cl", "1", "netflix.com", true, DrmSameSite::kLax),
       MakeCookie("cn", "2", "netflix.com", true, DrmSameSite::kNone)});
  check(w_lax_none.has_value(), "writeCookies lax+none serialized");
  auto p_wln = base::JSONReader::ReadDict(*w_lax_none, base::JSON_PARSE_RFC);
  const auto* wln_list = p_wln->FindList("cookies");
  auto wln_it = wln_list->begin();
  check(*wln_it->GetIfDict()->FindString("sameSite") == "lax", "outbound sameSite lax");
  ++wln_it;
  check(*wln_it->GetIfDict()->FindString("sameSite") == "none", "outbound sameSite none");
  g_emitted_json.push_back(*w_json);

  // ReadCookiesForUrl exact check (both persistent & includeValues states)
  auto r_json = SerializeDrmInvarReadCookiesForUrl(5, 6, "zan-drm-r", false, "https://netflix.com/a", true);
  check(r_json.has_value(), "readCookiesForUrl serialized");
  auto p_r = base::JSONReader::ReadDict(*r_json, base::JSON_PARSE_RFC);
  check(p_r && *p_r->FindString("op") == "readCookiesForUrl" &&
        *p_r->FindInt("gen") == 5 && *p_r->FindInt("reqId") == 6 &&
        *p_r->FindString("partition") == "zan-drm-r" &&
        *p_r->FindBool("persistent") == false &&
        *p_r->FindString("url") == "https://netflix.com/a" &&
        *p_r->FindBool("includeValues") == true, "readCookiesForUrl exact");
  g_emitted_json.push_back(*r_json);

  // Outbound cookie count cap: 4096 passes, 4097 rejected
  std::vector<DrmCookieRecord> cap_cookies(kDrmInvarMaxCookiesPerMessage,
                                           MakeCookie("k", "v", "netflix.com"));
  check(SerializeDrmInvarWriteCookies(1, 1, "p", true, cap_cookies).has_value(),
        "writeCookies at 4096 passes");
  check(SerializeDrmInvarDeleteCookies(1, 1, "p", true, cap_cookies).has_value(),
        "deleteCookies at 4096 passes");
  cap_cookies.push_back(MakeCookie("k2", "v", "netflix.com"));
  check(!SerializeDrmInvarWriteCookies(1, 1, "p", true, cap_cookies).has_value(),
        "writeCookies at 4097 rejected");
  check(!SerializeDrmInvarDeleteCookies(1, 1, "p", true, cap_cookies).has_value(),
        "deleteCookies at 4097 rejected");
}

void TestFullFourStepCookieReconcileAndLifecycle() {
  WireLog log;
  RecordingDelegate del;
  DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                             DrmContainerBackend::kWebView2,
                             /*unsupported=*/0);
  DrmContainerCreateParams params;
  params.backend = DrmContainerBackend::kWebView2;
  params.generation = 1;
  params.initial_url = "https://www.netflix.com/browse";
  params.storage = ComputeDrmStoragePolicy(false, "Profile 1");
  params.initially_visible = true;
  params.bounds = {0, 0, 1280, 800, 1.0f};
  DrmCookieRecord want_reg = MakeCookie("nf_sess", "v1", "netflix.com", false,
                                        DrmSameSite::kUnspecified, "", false, 0);
  DrmCookieRecord want_chips = MakeCookie("nf_chips", "v2", "netflix.com", true,
                                          DrmSameSite::kNone, "netflix.com",
                                          false, 2208988800LL);
  params.initial_cookies = {want_reg, want_chips};

  check(host.Attach(&g_parent, params, &del), "attach started 4-step reconcile");
  check(log.pushed.size() == 1, "step 1 pushed readCookiesForUrl");
  auto step1 = base::JSONReader::ReadDict(log.pushed[0], base::JSON_PARSE_RFC);
  check(*step1->FindString("op") == "readCookiesForUrl", "step 1 op");
  check(*step1->FindBool("includeValues") == false,
        "step 1 read omits secret values");
  int req1 = *step1->FindInt("reqId");

  // Step 1 reply: 1 stale cookie (.NETFLIX.COM with leading dot + uppercase) +
  // 1 existing CHIPS cookie with subdomain "www.netflix.com" normalized via PSL.
  const std::string read1_json =
      "{\"gen\":1,\"reqId\":" + std::to_string(req1) +
      ",\"ok\":true,\"cookies\":["
      "{\"name\":\"stale_tok\",\"value\":\"\",\"domain\":\".NETFLIX.COM\","
      "\"hostOnly\":false,\"path\":\"/\",\"secure\":true,\"httpOnly\":true,"
      "\"expires\":0,\"sameSite\":\"lax\",\"partitionSite\":\"\","
      "\"partitionCrossSiteAncestor\":false},"
      "{\"name\":\"nf_chips\",\"value\":\"\",\"domain\":\"netflix.com\","
      "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,\"httpOnly\":true,"
      "\"expires\":2208988800,\"sameSite\":\"none\","
      "\"partitionSite\":\"www.netflix.com\","
      "\"partitionCrossSiteAncestor\":false}"
      "]}";
  check(DispatchDrmInvarInvoke("drmCookiesRead", read1_json, host,
                               DefaultWireOptions()),
        "dispatch step 1 read");
  log.Drain();
  check(log.pushed.size() == 2, "step 2 pushed deleteCookies");
  auto step2 = base::JSONReader::ReadDict(log.pushed[1], base::JSON_PARSE_RFC);
  check(*step2->FindString("op") == "deleteCookies", "step 2 op");
  check(step2->FindList("cookies")->size() == 1, "only stale cookie deleted");
  check(*step2->FindList("cookies")->begin()->GetIfDict()->FindString("name") ==
            "stale_tok",
        "stale_tok deleted");
  int req2 = *step2->FindInt("reqId");

  // Step 2 reply: deleted
  check(DispatchDrmInvarInvoke(
            "drmCookiesDeleted",
            "{\"gen\":1,\"reqId\":" + std::to_string(req2) +
                ",\"ok\":true,\"statuses\":[\"deleted\"]}",
            host, DefaultWireOptions()),
        "dispatch step 2 deleted");
  log.Drain();
  check(log.pushed.size() == 3, "step 3 pushed writeCookies");
  auto step3 = base::JSONReader::ReadDict(log.pushed[2], base::JSON_PARSE_RFC);
  check(*step3->FindString("op") == "writeCookies", "step 3 op");
  check(step3->FindList("cookies")->size() == 2, "2 cookies written");
  int req3 = *step3->FindInt("reqId");

  // Step 3 reply: written
  check(DispatchDrmInvarInvoke(
            "drmCookiesWritten",
            "{\"gen\":1,\"reqId\":" + std::to_string(req3) +
                ",\"ok\":true,\"statuses\":[\"written\",\"written\"]}",
            host, DefaultWireOptions()),
        "dispatch step 3 written");
  log.Drain();
  check(log.pushed.size() == 4, "step 4 pushed readCookiesForUrl readback");
  auto step4 = base::JSONReader::ReadDict(log.pushed[3], base::JSON_PARSE_RFC);
  int req4 = *step4->FindInt("reqId");

  // Step 4 reply: exact readback matching want_reg & want_chips
  const std::string read4_json =
      "{\"gen\":1,\"reqId\":" + std::to_string(req4) +
      ",\"ok\":true,\"cookies\":["
      "{\"name\":\"nf_sess\",\"value\":\"\",\"domain\":\".netflix.com\","
      "\"hostOnly\":false,\"path\":\"/\",\"secure\":true,\"httpOnly\":true,"
      "\"expires\":0,\"sameSite\":\"unspecified\",\"partitionSite\":\"\","
      "\"partitionCrossSiteAncestor\":false},"
      "{\"name\":\"nf_chips\",\"value\":\"\",\"domain\":\"netflix.com\","
      "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,\"httpOnly\":true,"
      "\"expires\":2208988800,\"sameSite\":\"none\","
      "\"partitionSite\":\"www.netflix.com\","
      "\"partitionCrossSiteAncestor\":false}"
      "]}";
  check(DispatchDrmInvarInvoke("drmCookiesRead", read4_json, host,
                               DefaultWireOptions()),
        "dispatch step 4 readback");
  log.Drain();
  check(log.pushed.size() == 5, "open pushed after 4-step pass");
  auto step5 = base::JSONReader::ReadDict(log.pushed[4], base::JSON_PARSE_RFC);
  check(*step5->FindString("op") == "open", "step 5 op is open");
  check(*step5->FindBool("reportCookies") == true, "open sets reportCookies");
  check(step5->FindList("cookies")->empty(),
        "open has empty inline cookies after 4-step reconcile");

  // Activate, page update, focus, fullscreen, openTab, shortcut, hide->reportCookies,
  // cookiesChanged, renderer crash.
  check(DispatchDrmInvarInvoke(
            "drmActivated", "{\"gen\":1,\"ok\":true,\"reason\":\"\"}", host),
        "dispatch drmActivated");
  log.Drain();
  check(del.activated.size() == 1 && del.activated[0] == 1, "activated");

  check(DispatchDrmInvarInvoke(
            "drmPage",
            "{\"gen\":1,\"url\":\"https://www.netflix.com/watch/42\","
            "\"title\":\"Movie\",\"loading\":false,\"can_back\":true,"
            "\"can_forward\":false,\"icon\":\"https://netflix.com/f.ico\","
            "\"error\":\"\",\"audible\":true}",
            host),
        "dispatch drmPage");
  log.Drain();
  check(del.navs.size() == 1, "nav state delivered");
  check(del.navs[0].url == "https://www.netflix.com/watch/42" &&
            del.navs[0].title == "Movie" &&
            del.navs[0].favicon_url == "https://netflix.com/f.ico" &&
            del.navs[0].can_go_back && !del.navs[0].can_go_forward &&
            !del.navs[0].is_loading && del.navs[0].is_audible,
        "all DrmNavigationState fields mapped");

  check(DispatchDrmInvarInvoke("drmFocus", "{\"gen\":1,\"value\":true}", host),
        "dispatch drmFocus");
  check(DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1,\"value\":true}",
                               host),
        "dispatch drmFullscreen");
  check(DispatchDrmInvarInvoke(
            "drmOpenTab",
            "{\"gen\":1,\"url\":\"https://help.netflix.com\",\"gesture\":true}",
            host),
        "dispatch drmOpenTab");
  log.Drain();
  check(del.focuses.size() == 1 && del.focuses[0], "focus delivered");
  check(del.fullscreens.size() == 1 && del.fullscreens[0],
        "Windows WebView2 drmFullscreen=true forwarded to delegate");
  // Duplicate true is deduplicated; false exits fullscreen.
  check(DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1,\"value\":true}",
                               host),
        "duplicate drmFullscreen=true accepted");
  check(DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1,\"value\":false}",
                               host),
        "dispatch drmFullscreen=false");
  check(!DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1}", host),
        "drmFullscreen missing value rejected");
  log.Drain();
  check(del.fullscreens.size() == 2 && !del.fullscreens[1],
        "duplicate drmFullscreen=true deduplicated and false delivered");

  // macOS WKWebView handles native fullscreen presentation itself: wire accepts
  // envelope cleanly without invoking OnDrmContainerFullscreenChanged.
  {
    WireLog mac_log;
    RecordingDelegate mac_del;
    DrmInvarContainerHost mac_host(
        std::make_unique<WireFakeSurface>(&mac_log),
        DrmContainerBackend::kWebKitFairPlay,
        /*unsupported=*/kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams mac_p;
    mac_p.backend = DrmContainerBackend::kWebKitFairPlay;
    mac_p.generation = 1;
    mac_p.initial_url = "https://tv.apple.com/";
    mac_p.storage = ComputeDrmStoragePolicy(true, "");
    mac_p.bounds = {0, 0, 800, 600, 2.0f, 0};
    mac_p.initially_visible = true;
    check(mac_host.Attach(&g_parent, mac_p, &mac_del),
          "mac host attach for fullscreen gate test");
    check(DispatchDrmInvarInvoke("drmActivated", "{\"gen\":1,\"ok\":true}",
                                 mac_host),
          "mac host activate");
    mac_log.Drain();
    check(DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1,\"value\":true}",
                                 mac_host),
          "mac drmFullscreen envelope accepted");
    mac_log.Drain();
    check(mac_del.fullscreens.empty(),
          "macOS WKWebView drmFullscreen does not forward browser tab fullscreen");
    mac_host.DetachAndDestroy();
  }

  // Windows shortcuts: valid vs blocked (AltGr, Win+W, Ctrl+Shift+F5)
  check(DispatchDrmInvarInvoke(
            "drmShortcut",
            "{\"gen\":1,\"shortcut\":\"close_tab\",\"key\":\"w\","
            "\"ctrl\":true,\"shift\":false,\"alt\":false,\"cmd\":false}",
            host),
        "win Ctrl+W");
  check(DispatchDrmInvarInvoke(
            "drmShortcut",
            "{\"gen\":1,\"shortcut\":\"reload_bypass_cache\",\"key\":\"F5\","
            "\"ctrl\":true,\"shift\":false,\"alt\":false,\"cmd\":false}",
            host),
        "win Ctrl+F5");
  check(DispatchDrmInvarInvoke(
            "drmShortcut",
            "{\"gen\":1,\"shortcut\":\"spoof\",\"key\":\"F5\","
            "\"ctrl\":true,\"shift\":true,\"alt\":false,\"cmd\":false}",
            host),
        "win Ctrl+Shift+F5 accepted envelope but classified kNone");
  check(DispatchDrmInvarInvoke(
            "drmShortcut",
            "{\"gen\":1,\"shortcut\":\"spoof\",\"key\":\"w\","
            "\"ctrl\":true,\"shift\":false,\"alt\":true,\"cmd\":false}",
            host),
        "win AltGr Ctrl+Alt+W classified kNone");
  check(DispatchDrmInvarInvoke(
            "drmShortcut",
            "{\"gen\":1,\"shortcut\":\"spoof\",\"key\":\"w\","
            "\"ctrl\":true,\"shift\":false,\"alt\":false,\"cmd\":true}",
            host),
        "win Win+Ctrl+W classified kNone");
  log.Drain();
  check(del.shortcuts.size() == 2 &&
            del.shortcuts[0] == DrmHostShortcut::kCloseTab &&
            del.shortcuts[1] == DrmHostShortcut::kReloadBypassCache,
        "only authoritative Windows whitelist shortcuts forwarded");

  // Hide triggers kReportCookies, then drmCookiesChanged delivers cookies with values
  host.SetVisible(false);
  // Hidden WebView2 must ignore drmFullscreen=true.
  check(DispatchDrmInvarInvoke("drmFullscreen", "{\"gen\":1,\"value\":true}",
                               host),
        "hidden drmFullscreen=true envelope accepted");
  log.Drain();
  check(del.fullscreens.size() == 2,
        "hidden WebView2 drops drmFullscreen=true");
  check(log.pushed.size() == 6, "SetVisible(false) pushed reportCookies");
  auto rep_cmd = base::JSONReader::ReadDict(log.pushed[5], base::JSON_PARSE_RFC);
  check(*rep_cmd->FindString("op") == "reportCookies", "op is reportCookies");

  check(DispatchDrmInvarInvoke(
            "drmCookiesChanged",
            "{\"gen\":1,\"url\":\"https://www.netflix.com/watch/42\","
            "\"cookies\":[{\"name\":\"nf_sess\",\"value\":\"fresh-val\","
            "\"domain\":\".netflix.com\",\"hostOnly\":false,\"path\":\"/\","
            "\"secure\":true,\"httpOnly\":true,\"expires\":0,"
            "\"sameSite\":\"unspecified\",\"partitionSite\":\"\","
            "\"partitionCrossSiteAncestor\":false}]}",
            host, DefaultWireOptions()),
        "dispatch drmCookiesChanged");
  log.Drain();
  check(del.cookie_changes.size() == 1 &&
            del.cookie_changes[0].second.size() == 1 &&
            del.cookie_changes[0].second[0].value == "fresh-val" &&
            del.cookie_changes[0].second[0].domain == "netflix.com" &&
            del.cookie_changes[0].second[0].http_only == true &&
            del.cookie_changes[0].second[0].expires_unix_sec == 0 &&
            del.cookie_changes[0].second[0].same_site == DrmSameSite::kUnspecified,
        "drmCookiesChanged canonicalized and delivered");
  // P2-B: verify inbound httpOnly=false, non-zero expires, sameSite=lax & strict.
  check(DispatchDrmInvarInvoke(
            "drmCookiesChanged",
            "{\"gen\":1,\"url\":\"https://www.netflix.com/watch/42\","
            "\"cookies\":[{\"name\":\"c_lax\",\"value\":\"v1\","
            "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
            "\"secure\":true,\"httpOnly\":false,\"expires\":1900000123,"
            "\"sameSite\":\"lax\",\"partitionSite\":\"\","
            "\"partitionCrossSiteAncestor\":false},"
            "{\"name\":\"c_strict\",\"value\":\"v2\","
            "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
            "\"secure\":true,\"httpOnly\":true,\"expires\":1900000456,"
            "\"sameSite\":\"strict\",\"partitionSite\":\"\","
            "\"partitionCrossSiteAncestor\":false}]}",
            host, DefaultWireOptions()),
        "dispatch drmCookiesChanged lax+strict");
  log.Drain();
  check(del.cookie_changes.size() == 2 &&
            del.cookie_changes[1].second.size() == 2 &&
            del.cookie_changes[1].second[0].http_only == false &&
            del.cookie_changes[1].second[0].expires_unix_sec == 1900000123LL &&
            del.cookie_changes[1].second[0].same_site == DrmSameSite::kLax &&
            del.cookie_changes[1].second[1].http_only == true &&
            del.cookie_changes[1].second[1].expires_unix_sec == 1900000456LL &&
            del.cookie_changes[1].second[1].same_site == DrmSameSite::kStrict,
        "inbound httpOnly, expires, sameSite lax/strict exact");

  // Non-HTTPS CHIPS in drmCookiesChanged drops the entire batch
  check(DispatchDrmInvarInvoke(
            "drmCookiesChanged",
            "{\"gen\":1,\"url\":\"https://www.netflix.com/watch/42\","
            "\"cookies\":[{\"name\":\"bad\",\"value\":\"x\","
            "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
            "\"secure\":true,\"httpOnly\":true,\"expires\":0,"
            "\"sameSite\":\"lax\",\"partitionSite\":\"http://netflix.com\","
            "\"partitionCrossSiteAncestor\":false}]}",
            host, DefaultWireOptions()),
        "non-HTTPS CHIPS in drmCookiesChanged handled");
  log.Drain();
  check(del.cookie_changes.size() == 2,
        "non-HTTPS CHIPS batch dropped completely");

  // Renderer crash while active
  check(DispatchDrmInvarInvoke(
            "drmFailed", "{\"gen\":1,\"reason\":\"renderer_exited\"}", host),
        "dispatch drmFailed renderer_exited");
  log.Drain();
  check(del.crashed.size() == 1 && del.crashed[0] == 1, "active crash");
}

void TestMacShortcutAuthorityAndFailClosedCases() {
  // 1. macOS shortcut routing: Cmd+W ok, Ctrl+Tab ok, Cmd+Tab / Cmd+\t / Option+W blocked
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebKitFairPlay,
                               /*unsupported=*/kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebKitFairPlay;
    p.generation = 2;
    p.initial_url = "https://tv.apple.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "mac attach");
    check(DispatchDrmInvarInvoke(
              "drmActivated", "{\"gen\":2,\"ok\":true,\"reason\":\"\"}", host),
          "mac activate");
    log.Drain();

    check(DispatchDrmInvarInvoke(
              "drmShortcut",
              "{\"gen\":2,\"shortcut\":\"close_tab\",\"key\":\"w\","
              "\"ctrl\":false,\"shift\":false,\"alt\":false,\"cmd\":true}",
              host),
          "mac Cmd+W");
    check(DispatchDrmInvarInvoke(
              "drmShortcut",
              "{\"gen\":2,\"shortcut\":\"next_tab\",\"key\":\"Tab\","
              "\"ctrl\":true,\"shift\":false,\"alt\":false,\"cmd\":false}",
              host),
          "mac Ctrl+Tab");
    check(DispatchDrmInvarInvoke(
              "drmShortcut",
              "{\"gen\":2,\"shortcut\":\"spoof\",\"key\":\"\\t\","
              "\"ctrl\":false,\"shift\":false,\"alt\":false,\"cmd\":true}",
              host),
          "mac Cmd+tab char blocked");
    check(DispatchDrmInvarInvoke(
              "drmShortcut",
              "{\"gen\":2,\"shortcut\":\"spoof\",\"key\":\"w\","
              "\"ctrl\":false,\"shift\":false,\"alt\":true,\"cmd\":true}",
              host),
          "mac Cmd+Option+W blocked");
    log.Drain();
    check(del.shortcuts.size() == 2 &&
              del.shortcuts[0] == DrmHostShortcut::kCloseTab &&
              del.shortcuts[1] == DrmHostShortcut::kNextTab,
          "mac shortcuts exact");
  }

  // 2. Non-HTTPS CHIPS in drmCookiesRead fails activation immediately (never hangs)
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, 0);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 3;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "attach for non-https CHIPS test");
    auto s1 = base::JSONReader::ReadDict(log.pushed[0], base::JSON_PARSE_RFC);
    int req1 = *s1->FindInt("reqId");
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":3,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{"
                  "\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\","
                  "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,"
                  "\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
                  "\"partitionSite\":\"http://netflix.com\","
                  "\"partitionCrossSiteAncestor\":false}]}",
              host, DefaultWireOptions()),
          "non-https CHIPS fails closed");
    log.Drain();
    check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "failed activation with cookie-store-unread");
  }

  // 3. Missing PSL normalizer fails closed when partitionSite is non-empty
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, 0);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 4;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "attach for null PSL test");
    auto s1 = base::JSONReader::ReadDict(log.pushed[0], base::JSON_PARSE_RFC);
    int req1 = *s1->FindInt("reqId");
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":4,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{"
                  "\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\","
                  "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,"
                  "\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
                  "\"partitionSite\":\"netflix.com\","
                  "\"partitionCrossSiteAncestor\":false}]}",
              host, DrmInvarWireOptions{}),
          "null PSL callback fails closed");
    log.Drain();
    check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "null PSL failed activation");
  }

  // 4. partitionCrossSiteAncestor=true passes to DrmInitialCookies safety net -> fails activation
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, 0);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 5;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "attach for cross-site test");
    auto s1 = base::JSONReader::ReadDict(log.pushed[0], base::JSON_PARSE_RFC);
    int req1 = *s1->FindInt("reqId");
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":5,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{"
                  "\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\","
                  "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,"
                  "\"httpOnly\":true,\"expires\":0,\"sameSite\":\"none\","
                  "\"partitionSite\":\"www.netflix.com\","
                  "\"partitionCrossSiteAncestor\":true}]}",
              host, DefaultWireOptions()),
          "cross-site ancestor cookie passed to host safety net");
    log.Drain();
    check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "cross-site ancestor rejected by DrmInitialCookies");
  }

  // 5. Unknown delete/write statuses & renderer_exited before activation
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, 0);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 6;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "attach for bad delete status");
    auto s1 = base::JSONReader::ReadDict(log.pushed[0], base::JSON_PARSE_RFC);
    int req1 = *s1->FindInt("reqId");
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":6,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{"
                  "\"name\":\"stale\",\"value\":\"\",\"domain\":\"netflix.com\","
                  "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,"
                  "\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
                  "\"partitionSite\":\"\",\"partitionCrossSiteAncestor\":false}]}",
              host, DefaultWireOptions()),
          "step 1 read");
    log.Drain();
    auto s2 = base::JSONReader::ReadDict(log.pushed[1], base::JSON_PARSE_RFC);
    int req2 = *s2->FindInt("reqId");
    check(DispatchDrmInvarInvoke(
              "drmCookiesDeleted",
              "{\"gen\":6,\"reqId\":" + std::to_string(req2) +
                  ",\"ok\":true,\"statuses\":[\"bogus\"]}",
              host, DefaultWireOptions()),
          "unknown delete status fails closed");
    log.Drain();
    check(del.failed.size() == 1 &&
              del.failed[0].second == kDrmStaleCookieFailure,
          "unknown delete status -> stale-cookie");
  }

  // 6. Malformed envelopes, oversized payloads, invalid gen/method rejected
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, 0);
    check(!DispatchDrmInvarInvoke("", "{\"gen\":1}", host), "empty method");
    check(!DispatchDrmInvarInvoke(std::string(65, 'a'), "{\"gen\":1}", host),
          "method > 64 bytes");
    check(!DispatchDrmInvarInvoke("drmPage",
                                  std::string(kDrmInvarMaxInvokePayloadBytes + 1,
                                              ' '),
                                  host),
          "oversized non-cookie payload");
    check(!DispatchDrmInvarInvoke("drmPage", "{not json", host),
          "malformed json");
    check(!DispatchDrmInvarInvoke("drmPage", "{\"gen\":0,\"url\":\"a\",\"loading\":false}",
                                  host),
          "gen=0 rejected");
    check(!DispatchDrmInvarInvoke(
              "drmPage",
              "{\"gen\":2147483647,\"url\":\"a\",\"loading\":false}", host),
          "gen=2147483647 rejected");
    check(!DispatchDrmInvarInvoke("drmUnknown", "{\"gen\":1}", host),
          "unknown method rejected");
    check(!DispatchDrmInvarInvoke("drmFocus", "{\"gen\":1}", host),
          "drmFocus missing value rejected");
  }
}

}  // namespace


void TestExhaustiveInboundBoundariesAndMutations() {
  // Helper: start a 4-step reconcile host, return reqId of step 1 read.
  auto make_reconcile_host = [](uint64_t gen, WireLog& log, RecordingDelegate& del,
                                std::vector<DrmCookieRecord> initial = {}) {
    auto host = std::make_unique<DrmInvarContainerHost>(
        std::make_unique<WireFakeSurface>(&log), DrmContainerBackend::kWebView2, 0);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = gen;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    p.initial_cookies = std::move(initial);
    check(host->Attach(&g_parent, p, &del), "reconcile host attach");
    return host;
  };

  auto req_id_from = [](const std::string& json) {
    auto d = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
    check(d && d->FindInt("reqId").has_value(), "reqId present");
    return *d->FindInt("reqId");
  };

  // A. Valid-JSON size caps: exact 64 KiB passes, 64 KiB + 1 rejected (non-cookie/non-page).
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2,
                               kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 10;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "size cap host attach");
    check(DispatchDrmInvarInvoke("drmActivated", "{\"gen\":10,\"ok\":true,\"reason\":\"\"}", host),
          "size cap activate");
    log.Drain();

    const std::string base_focus = "{\"gen\":10,\"value\":true}";
    std::string exact_64k = base_focus;
    exact_64k.insert(exact_64k.size() - 1,
                     kDrmInvarMaxInvokePayloadBytes - base_focus.size(), ' ');
    check(exact_64k.size() == kDrmInvarMaxInvokePayloadBytes, "exact 64 KiB valid json");
    check(DispatchDrmInvarInvoke("drmFocus", exact_64k, host),
          "drmFocus exact 64 KiB accepted");
    log.Drain();
    check(del.focuses.size() == 1 && del.focuses[0] == true,
          "drmFocus exact 64 KiB delivered");

    std::string over_64k = base_focus;
    over_64k.insert(over_64k.size() - 1,
                    kDrmInvarMaxInvokePayloadBytes - base_focus.size() + 1, ' ');
    check(over_64k.size() == kDrmInvarMaxInvokePayloadBytes + 1, "64 KiB + 1 valid json");
    check(!DispatchDrmInvarInvoke("drmFocus", over_64k, host),
          "drmFocus 64 KiB + 1 rejected");

    // P1-1: drmPage > 64 KiB (e.g. 90 KiB data: favicon + 5000-byte multibyte UTF-8 title)
    // MUST succeed, preserve url, UTF-8-safely truncate title <= 4096, and drop oversized icon.
    std::string big_icon = "data:image/png;base64," + std::string(90 * 1024, 'A');
    // Construct title with 3-byte UTF-8 char (U+4E2D = E4 B8 AD) crossing byte 4096 boundary.
    std::string big_title(4094, 'T');
    big_title += "\xE4\xB8\xAD";  // bytes 4094..4096 -> must NOT be split; truncated to 4094!
    big_title += "TAIL";
    std::string big_page =
        "{\"gen\":10,\"url\":\"https://netflix.com/watch/long\","
        "\"title\":\"" + big_title + "\","
        "\"loading\":false,\"can_back\":true,\"can_forward\":true,"
        "\"icon\":\"" + big_icon + "\",\"audible\":false}";
    check(big_page.size() > kDrmInvarMaxInvokePayloadBytes &&
              big_page.size() < kDrmInvarMaxPagePayloadBytes,
          "big drmPage is between 64 KiB and 2 MiB");
    check(DispatchDrmInvarInvoke("drmPage", big_page, host),
          "big drmPage > 64 KiB accepted");
    log.Drain();
    check(del.navs.size() == 1, "big drmPage delivered to delegate");
    check(del.navs[0].url == "https://netflix.com/watch/long", "big drmPage preserves url");
    check(del.navs[0].title.size() == 4094 && del.navs[0].title == std::string(4094, 'T'),
          "big drmPage UTF-8-safely truncates title without splitting 3-byte char");
    // P2-A: exact-fit 2-byte, 3-byte, and 4-byte UTF-8 chars ending at byte 4096.
    for (const auto& [prefix_len, mb_char, expected_len] : std::vector<std::tuple<size_t, std::string, size_t>>{
             {4094, "\xC3\xA9", 4096},           // 2-byte exact fit
             {4095, "\xC3\xA9", 4095},           // 2-byte split
             {4093, "\xE4\xB8\xAD", 4096},      // 3-byte exact fit
             {4095, "\xE4\xB8\xAD", 4095},      // 3-byte split at lead
             {4092, "\xF0\x9F\x98\x80", 4096}, // 4-byte exact fit
             {4093, "\xF0\x9F\x98\x80", 4093}, // 4-byte split after 3 bytes
             {4094, "\xF0\x9F\x98\x80", 4094}, // 4-byte split after 2 bytes
             {4095, "\xF0\x9F\x98\x80", 4095}, // 4-byte split at lead
         }) {
      std::string t(prefix_len, 'a');
      t += mb_char;
      t += "Z";
      std::string page_j = "{\"gen\":10,\"url\":\"https://netflix.com/u/" +
                           std::to_string(prefix_len) + "_" + std::to_string(mb_char.size()) +
                           "\",\"title\":\"" + t + "\",\"loading\":false}";
      check(DispatchDrmInvarInvoke("drmPage", page_j, host), "utf8 boundary drmPage");
      log.Drain();
      check(!del.navs.empty() && del.navs.back().title.size() == expected_len,
            "utf8 boundary exact truncated length");
      if (expected_len == 4096) {
        check(del.navs.back().title == std::string(prefix_len, 'a') + mb_char,
              "utf8 exact-fit preserves complete multibyte char");
      }
    }
    check(del.navs[0].favicon_url.empty(), "big drmPage clears oversized icon");
    check(del.navs[0].can_go_back && del.navs[0].can_go_forward && !del.navs[0].is_loading,
          "big drmPage preserves nav flags");

    // drmPage > 2 MiB rejected
    std::string huge_page = "{\"gen\":10,\"url\":\"https://a/\",\"loading\":false}";
    huge_page.insert(huge_page.size() - 1,
                     kDrmInvarMaxPagePayloadBytes - huge_page.size() + 1, ' ');
    check(!DispatchDrmInvarInvoke("drmPage", huge_page, host),
          "drmPage > 2 MiB rejected");

    // Optional field wrong types fail-closed (P2-2)
    check(!DispatchDrmInvarInvoke("drmPage", "{\"gen\":10,\"url\":\"https://a/\",\"loading\":false,\"title\":123}", host),
          "drmPage wrong title type rejected");
    check(!DispatchDrmInvarInvoke("drmPage", "{\"gen\":10,\"url\":\"https://a/\",\"loading\":false,\"can_back\":\"yes\"}", host),
          "drmPage wrong can_back type rejected");
    check(!DispatchDrmInvarInvoke("drmOpenTab", "{\"gen\":10,\"url\":\"https://a/\",\"gesture\":\"yes\"}", host),
          "drmOpenTab wrong gesture type rejected");
    check(!DispatchDrmInvarInvoke("drmFailed", "{\"gen\":10,\"reason\":123}", host),
          "drmFailed wrong reason type rejected");
  }

  // B. Cookie method > 64 KiB (valid JSON) passes; > 2 MiB rejected; 4096 vs 4097 inbound cookies.
  {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(11, log, del);
    int req1 = req_id_from(log.pushed[0]);
    std::string padded_read =
        "{\"gen\":11,\"reqId\":" + std::to_string(req1) +
        ",\"ok\":true,\"cookies\":[]}";
    padded_read.insert(padded_read.size() - 1, 80 * 1024, ' ');
    check(padded_read.size() > kDrmInvarMaxInvokePayloadBytes,
          "padded drmCookiesRead > 64 KiB");
    check(DispatchDrmInvarInvoke("drmCookiesRead", padded_read, *host, DefaultWireOptions()),
          "drmCookiesRead > 64 KiB accepted");
    log.Drain();
    // Should advance to readback (step 4) or open, NOT fail activation.
    check(del.failed.empty(), "drmCookiesRead > 64 KiB did not fail");
  }
  {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(12, log, del);
    int req1 = req_id_from(log.pushed[0]);
    std::string over_2m =
        "{\"gen\":12,\"reqId\":" + std::to_string(req1) +
        ",\"ok\":true,\"cookies\":[]}";
    over_2m.insert(over_2m.size() - 1,
                   kDrmInvarMaxCookiePayloadBytes - over_2m.size() + 1, ' ');
    check(!DispatchDrmInvarInvoke("drmCookiesRead", over_2m, *host, DefaultWireOptions()),
          "drmCookiesRead > 2 MiB rejected");
  }
  {
    // 4097 inbound cookies in drmCookiesRead fails closed (cookie-store-unread).
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(13, log, del);
    int req1 = req_id_from(log.pushed[0]);
    const std::string one =
        "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\","
        "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,"
        "\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
        "\"partitionSite\":\"\",\"partitionCrossSiteAncestor\":false}";
    std::string big_list;
    big_list.reserve(one.size() * 4098 + 128);
    big_list += "{\"gen\":13,\"reqId\":" + std::to_string(req1) + ",\"ok\":true,\"cookies\":[";
    for (size_t i = 0; i < kDrmInvarMaxCookiesPerMessage + 1; ++i) {
      if (i > 0) big_list.push_back(',');
      big_list += one;
    }
    big_list += "]}";
    check(big_list.size() < kDrmInvarMaxCookiePayloadBytes, "4097 cookies fit in 2 MiB");
    check(DispatchDrmInvarInvoke("drmCookiesRead", big_list, *host, DefaultWireOptions()),
          "4097 inbound cookies envelope handled");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "4097 inbound cookies fails closed with cookie-store-unread");
  }

  // C. Every bad inbound cookie variant fails closed to delegate (cookie-store-unread).
  const std::vector<std::pair<const char*, std::string>> bad_cookies = {
      {"negative expires",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":-1,\"sameSite\":\"lax\"}"},
      {"expires > 9999",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":253402300800,\"sameSite\":\"lax\"}"},
      {"fractional expires in (0,1)",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0.5,\"sameSite\":\"lax\"}"},
      {"unknown sameSite",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"bogus\"}"},
      {"empty name",
       "{\"name\":\"\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}"},
      {"path missing leading slash",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"watch\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}"},
      {"hostOnly true with leading-dot domain",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\".netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}"},
      {"partitionSite leading dot",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
       "\"partitionSite\":\".netflix.com\",\"partitionCrossSiteAncestor\":false}"},
      {"partitionSite wrong type",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
       "\"partitionSite\":123}"},
      {"crossSite without partitionSite",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
       "\"partitionSite\":\"\",\"partitionCrossSiteAncestor\":true}"},
      {"partitionCrossSiteAncestor wrong type",
       "{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\",\"hostOnly\":true,"
       "\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\","
       "\"partitionSite\":\"netflix.com\",\"partitionCrossSiteAncestor\":\"yes\"}"},
  };
  uint64_t next_gen = 20;
  for (const auto& [label, cookie_json] : bad_cookies) {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(next_gen, log, del);
    int req1 = req_id_from(log.pushed[0]);
    std::string msg = "{\"gen\":" + std::to_string(next_gen) +
                      ",\"reqId\":" + std::to_string(req1) +
                      ",\"ok\":true,\"cookies\":[" + cookie_json + "]}";
    check(DispatchDrmInvarInvoke("drmCookiesRead", msg, *host, DefaultWireOptions()),
          label);
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == kDrmCookieStoreUnreadFailure,
          label);
    ++next_gen;
  }

  // C2. Pre-normalizer guard: :// and leading '.' MUST be rejected before calling normalize_partition_site.
  for (const auto& [gen_p, bad_part] : std::vector<std::pair<uint64_t, std::string>>{
           {38, "http://netflix.com"},
           {39, ".netflix.com"},
       }) {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(gen_p, log, del);
    int req1 = req_id_from(log.pushed[0]);
    int norm_calls = 0;
    DrmInvarWireOptions lenient_opts;
    lenient_opts.normalize_partition_site = [&norm_calls](std::string_view) {
      ++norm_calls;
      return std::string("netflix.com");
    };
    std::string msg =
        "{\"gen\":" + std::to_string(gen_p) + ",\"reqId\":" + std::to_string(req1) +
        ",\"ok\":true,\"cookies\":[{\"name\":\"c\",\"value\":\"\",\"domain\":\"netflix.com\","
        "\"hostOnly\":true,\"path\":\"/\",\"secure\":true,\"httpOnly\":true,\"expires\":0,"
        "\"sameSite\":\"lax\",\"partitionSite\":\"" + bad_part +
        "\",\"partitionCrossSiteAncestor\":false}]}";
    check(DispatchDrmInvarInvoke("drmCookiesRead", msg, *host, lenient_opts),
          "pre-normalizer bad partition handled");
    log.Drain();
    check(norm_calls == 0, "normalize_partition_site never invoked on :// or leading dot");
    check(del.failed.size() == 1 && del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "pre-normalizer bad partition fails activation");
  }

  // D. drmCookiesRead ok:false -> fails activation with cookie-store-unread.
  {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(40, log, del);
    int req1 = req_id_from(log.pushed[0]);
    check(DispatchDrmInvarInvoke("drmCookiesRead",
                                 "{\"gen\":40,\"reqId\":" + std::to_string(req1) + ",\"ok\":false}",
                                 *host, DefaultWireOptions()),
          "drmCookiesRead ok:false handled");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == kDrmCookieStoreUnreadFailure,
          "drmCookiesRead ok:false fails activation");
  }

  // E. drmCookiesDeleted: wasAbsent succeeds, stillThere fails, ok:false fails.
  {
    // wasAbsent -> advances to write/readback (no failure)
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(41, log, del);
    int req1 = req_id_from(log.pushed[0]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":41,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{\"name\":\"stale\",\"value\":\"\","
                  "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
                  "\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}]}",
              *host, DefaultWireOptions()),
          "wasAbsent step1");
    log.Drain();
    int req2 = req_id_from(log.pushed[1]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesDeleted",
              "{\"gen\":41,\"reqId\":" + std::to_string(req2) +
                  ",\"ok\":true,\"statuses\":[\"wasAbsent\"]}",
              *host, DefaultWireOptions()),
          "wasAbsent step2");
    log.Drain();
    check(del.failed.empty() && log.pushed.size() == 3,
          "wasAbsent advances without failing");
  }
  {
    // stillThere -> fails activation with stale-cookie
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(42, log, del);
    int req1 = req_id_from(log.pushed[0]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":42,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{\"name\":\"stale\",\"value\":\"\","
                  "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
                  "\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}]}",
              *host, DefaultWireOptions()),
          "stillThere step1");
    log.Drain();
    int req2 = req_id_from(log.pushed[1]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesDeleted",
              "{\"gen\":42,\"reqId\":" + std::to_string(req2) +
                  ",\"ok\":true,\"statuses\":[\"stillThere\"]}",
              *host, DefaultWireOptions()),
          "stillThere step2");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == kDrmStaleCookieFailure,
          "stillThere fails with stale-cookie");
  }
  {
    // drmCookiesDeleted ok:false -> fails activation with stale-cookie
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(43, log, del);
    int req1 = req_id_from(log.pushed[0]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":43,\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[{\"name\":\"stale\",\"value\":\"\","
                  "\"domain\":\"netflix.com\",\"hostOnly\":true,\"path\":\"/\","
                  "\"secure\":true,\"httpOnly\":true,\"expires\":0,\"sameSite\":\"lax\"}]}",
              *host, DefaultWireOptions()),
          "del ok:false step1");
    log.Drain();
    int req2 = req_id_from(log.pushed[1]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesDeleted",
              "{\"gen\":43,\"reqId\":" + std::to_string(req2) + ",\"ok\":false}",
              *host, DefaultWireOptions()),
          "del ok:false step2");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == kDrmStaleCookieFailure,
          "del ok:false fails with stale-cookie");
  }

  // F. drmCookiesWritten: unknown status, notWritten, ok:false all fail closed (never treated as written).
  for (const auto& [gen_w, status_payload] : std::vector<std::pair<uint64_t, std::string>>{
           {44, "\"ok\":true,\"statuses\":[\"bogus\"]"},
           {45, "\"ok\":true,\"statuses\":[\"notWritten\"]"},
           {46, "\"ok\":false"},
       }) {
    WireLog log;
    RecordingDelegate del;
    auto host = make_reconcile_host(gen_w, log, del, {MakeCookie("a", "1", "netflix.com")});
    int req1 = req_id_from(log.pushed[0]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesRead",
              "{\"gen\":" + std::to_string(gen_w) + ",\"reqId\":" + std::to_string(req1) +
                  ",\"ok\":true,\"cookies\":[]}",
              *host, DefaultWireOptions()),
          "write fail step1");
    log.Drain();
    int req3 = req_id_from(log.pushed[1]);
    check(DispatchDrmInvarInvoke(
              "drmCookiesWritten",
              "{\"gen\":" + std::to_string(gen_w) + ",\"reqId\":" + std::to_string(req3) +
                  "," + status_payload + "}",
              *host, DefaultWireOptions()),
          "write fail step3");
    log.Drain();
    check(del.failed.size() == 1, "drmCookiesWritten failure fails activation");
  }

  // G. drmCookiesChanged empty url rejected & delegate untouched.
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 47;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(false, "Profile 1");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "changed empty url attach");
    check(DispatchDrmInvarInvoke("drmActivated", "{\"gen\":47,\"ok\":true,\"reason\":\"\"}", host),
          "changed empty url activate");
    log.Drain();
    check(!DispatchDrmInvarInvoke("drmCookiesChanged",
                                  "{\"gen\":47,\"url\":\"\",\"cookies\":[]}", host,
                                  DefaultWireOptions()),
          "drmCookiesChanged empty url rejected");
    log.Drain();
    check(del.cookie_changes.empty(), "empty url did not call delegate");
  }

  // H. drmActivated failure reason forwarded verbatim; drmFailed distinguishes renderer_exited vs browser_exited.
  {
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 48;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "act fail attach");
    check(DispatchDrmInvarInvoke("drmActivated",
                                 "{\"gen\":48,\"ok\":false,\"reason\":\"webview2_init_error\"}",
                                 host),
          "act fail dispatch");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].first == 48 &&
              del.failed[0].second == "webview2_init_error",
          "drmActivated reason forwarded verbatim");
  }
  {
    // drmFailed before activation: renderer_exited -> "renderer_exited"
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 49;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "pre-act renderer fail attach");
    check(DispatchDrmInvarInvoke("drmFailed", "{\"gen\":49,\"reason\":\"renderer_exited\"}", host),
          "pre-act renderer_exited");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == "renderer_exited" &&
              del.crashed.empty(),
          "pre-act renderer_exited maps to activation failed renderer_exited");
  }
  {
    // drmFailed before activation: browser_exited -> "web_view_exited"
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 50;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "pre-act browser fail attach");
    check(DispatchDrmInvarInvoke("drmFailed", "{\"gen\":50,\"reason\":\"browser_exited\"}", host),
          "pre-act browser_exited");
    log.Drain();
    check(del.failed.size() == 1 && del.failed[0].second == "web_view_exited" &&
              del.crashed.empty(),
          "pre-act browser_exited maps to activation failed web_view_exited");
  }
  {
    // drmFailed after activation: browser_exited -> crashed
    WireLog log;
    RecordingDelegate del;
    DrmInvarContainerHost host(std::make_unique<WireFakeSurface>(&log),
                               DrmContainerBackend::kWebView2, kDrmInvarNoCookieReconcile);
    DrmContainerCreateParams p;
    p.backend = DrmContainerBackend::kWebView2;
    p.generation = 51;
    p.initial_url = "https://netflix.com/";
    p.storage = ComputeDrmStoragePolicy(true, "");
    p.initially_visible = true;
    check(host.Attach(&g_parent, p, &del), "post-act browser fail attach");
    check(DispatchDrmInvarInvoke("drmActivated", "{\"gen\":51,\"ok\":true,\"reason\":\"\"}", host),
          "post-act activate");
    log.Drain();
    check(DispatchDrmInvarInvoke("drmFailed", "{\"gen\":51,\"reason\":\"browser_exited\"}", host),
          "post-act browser_exited");
    log.Drain();
    check(del.crashed.size() == 1 && del.crashed[0] == 51 && del.failed.empty(),
          "post-act browser_exited maps to crash");
  }
}

int main() {
  TestOutboundSerializers();
  TestFullFourStepCookieReconcileAndLifecycle();
  TestMacShortcutAuthorityAndFailClosedCases();
  TestExhaustiveInboundBoundariesAndMutations();
  for (const std::string& j : g_emitted_json) {
    std::cout << "EMITTED_JSON:" << j << "\n";
  }
  std::cout << "DRM_INVAR_WIRE_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def check_raw_ptr_exclusions() -> None:
    """Guard against unannotated raw pointer data members in Chromium-included DRM headers."""
    import re
    for rel in ("zan_drm_container_host_invar.h", "zan_drm_invar_wire.h"):
        text = (ZAN_DIR / rel).read_text(encoding="utf-8")
        if rel == "zan_drm_container_host_invar.h":
            assert 'base/memory/raw_ptr_exclusion.h' in text, (
                f"{rel}: missing guarded base/memory/raw_ptr_exclusion.h include"
            )
            assert "#define ZAN_DRM_RAW_PTR_EXCLUSION RAW_PTR_EXCLUSION" in text, (
                f"{rel}: missing ZAN_DRM_RAW_PTR_EXCLUSION -> RAW_PTR_EXCLUSION mapping"
            )
        # Check member declarations of the form `Type* name = nullptr;` or `Type* name_;`
        # inside classes/structs (ignoring function parameters/locals by checking line indent == 2 or 4).
        for lineno, line in enumerate(text.splitlines(), 1):
            stripped = line.strip()
            if not stripped or stripped.startswith("//") or stripped.startswith("#"):
                continue
            if re.match(r"^(?:const\s+)?[A-Za-z_][A-Za-z0-9_:<>]*\s*\*\s*[A-Za-z_][A-Za-z0-9_]*\s*(?:=\s*nullptr)?\s*;$", stripped):
                # Local variables inside inline method bodies are indented >= 4 spaces;
                # class/struct members in these headers are at 2 or 4 spaces and end with `_` or are `host`.
                if stripped.endswith("_ = nullptr;") or stripped.endswith("_;") or " host = nullptr;" in line:
                    raise AssertionError(
                        f"{rel}:{lineno}: unannotated raw pointer member `{stripped}` "
                        "(add ZAN_DRM_RAW_PTR_EXCLUSION or RAW_PTR_EXCLUSION)"
                    )


def main() -> int:
    check_raw_ptr_exclusions()
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    name = "drm_invar_wire_probe" + (".exe" if platform.system() == "Windows" else "")
    with tempfile.TemporaryDirectory(prefix="zan_drm_invar_wire_probe_") as tmp:
        tmp_path = pathlib.Path(tmp)
        (tmp_path / "base" / "json").mkdir(parents=True, exist_ok=True)
        (tmp_path / "base" / "values.h").write_text(STUB_BASE_VALUES_H)
        (tmp_path / "base" / "json" / "json_writer.h").write_text(STUB_BASE_JSON_WRITER_H)
        (tmp_path / "base" / "json" / "json_reader.h").write_text(STUB_BASE_JSON_READER_H)
        out = _compile_and_run(
            PROBE_SRC,
            name,
            tmp_dir=tmp_path,
            include_overlay=True,
            include_dirs=[tmp_path, ZAN_DIR],
            extra_flags=extra_flags,
            capture_output=True,
            cxx=compiler,
        )
    emitted_count = 0
    pass_line = ""
    for line in out.splitlines():
        if line.startswith("EMITTED_JSON:"):
            payload = line[len("EMITTED_JSON:") :]
            obj = json.loads(payload)
            assert isinstance(obj, dict) and "op" in obj, f"bad json object: {payload}"
            emitted_count += 1
        elif line.startswith("DRM_INVAR_WIRE_PASS"):
            pass_line = line
    assert emitted_count >= 15, f"expected >=15 emitted JSON messages, got {emitted_count}"
    assert pass_line, f"missing pass line in output:\n{out}"
    print(f"{pass_line} emitted_json_verified={emitted_count}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
