#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Pure C++20 policy for importing open and pinned tabs from Chromium SNSS (`Sessions/Session_<ts>`)
// and Firefox mozLz4 (`sessionstore.jsonlz4` / `sessionstore-backups/recovery.jsonlz4`). Zero Chromium headers.
namespace zan::arc {

inline constexpr size_t kMaxOpenTabs = 200;
inline constexpr size_t kMaxSessionFileBytes = 32u << 20;
inline constexpr size_t kMaxMozLz4OutputBytes = 64u << 20;
inline constexpr size_t kMaxSessionCommands = 500'000;
inline constexpr size_t kMaxNavigationsPerTab = 256;

// Chromium M160 components/sessions/core/command_storage_backend.cc:51-65 & session_service_commands.cc:60-96.
inline constexpr uint32_t kSnssSignature = 0x53534E53u;  // "SSNS" (little-endian)
inline constexpr int32_t kSnssVersionEncryptedV2 = 2;
inline constexpr int32_t kSnssVersionWithMarker = 3;
inline constexpr int32_t kSnssVersionEncryptedV4 = 4;
inline constexpr int32_t kSnssVersionEncryptedOSCrypt = 5;
inline constexpr uint8_t kSnssInitialStateMarkerCmd = 255;
inline constexpr uint8_t kCmdSetTabWindow = 0;
inline constexpr uint8_t kCmdSetTabIndexInWindow = 2;
inline constexpr uint8_t kCmdNavPrunedFromBack = 5;
inline constexpr uint8_t kCmdUpdateTabNavigation = 6;
inline constexpr uint8_t kCmdSetSelectedNavIndex = 7;
inline constexpr uint8_t kCmdSetWindowType = 9;
inline constexpr uint8_t kCmdNavPrunedFromFront = 11;
inline constexpr uint8_t kCmdSetPinnedState = 12;
inline constexpr uint8_t kCmdTabClosed = 16;
inline constexpr uint8_t kCmdWindowClosed = 17;
inline constexpr uint8_t kCmdNavPruned = 24;
inline constexpr std::string_view kMozLz4Magic("mozLz40\0", 8);

enum class OpenTabsStatus {
  kOk, kMissing, kPermissionDenied, kEncrypted, kUnsupportedVersion, kRunningIncomplete, kReadFailed,
};

struct OpenTab { std::string url, title; bool pinned = false; };
struct OpenTabsParseResult { OpenTabsStatus status = OpenTabsStatus::kOk; std::vector<OpenTab> tabs; bool truncated_file = false; };
struct OpenTabsFinal { std::vector<OpenTab> tabs; int truncated_count = 0, skipped_existing = 0, skipped_duplicate = 0, skipped_invalid = 0; };
struct OpenTabsSummary { std::string status; int count = 0; std::string error; };
struct OpenTabsWriteResult { int opened = 0, pinned = 0, skipped_existing = 0, truncated = 0; std::string error; };

inline std::string OpenTabsErrorCode(OpenTabsStatus st) {
  switch (st) {
    case OpenTabsStatus::kOk:
    case OpenTabsStatus::kMissing: return "";
    case OpenTabsStatus::kPermissionDenied: return "open_tabs_permission_denied";
    case OpenTabsStatus::kEncrypted: return "open_tabs_encrypted";
    case OpenTabsStatus::kUnsupportedVersion: return "open_tabs_unsupported_version";
    case OpenTabsStatus::kRunningIncomplete: return "open_tabs_source_running";
    case OpenTabsStatus::kReadFailed: return "open_tabs_read_failed";
  }
  return "open_tabs_read_failed";
}

inline OpenTabsSummary SummarizeOpenTabs(OpenTabsStatus st, int opened_count, int skipped_existing) {
  if (opened_count > 0 || skipped_existing > 0) return {"done", opened_count, ""};
  if (st == OpenTabsStatus::kOk || st == OpenTabsStatus::kMissing) return {"done", 0, ""};
  return {"error", 0, OpenTabsErrorCode(st)};
}

// Matches Chromium `Session_<digits>` filenames (`session_constants.cc:18-24`).
inline bool IsSessionFileName(std::string_view name, uint64_t& timestamp_out) {
  constexpr std::string_view kPrefix = "Session_";
  if (name.size() <= kPrefix.size() || !name.starts_with(kPrefix)) return false;
  uint64_t val = 0;
  for (char c : name.substr(kPrefix.size())) {
    if (c < '0' || c > '9') return false;
    const uint64_t d = static_cast<uint64_t>(c - '0');
    if (val > (std::numeric_limits<uint64_t>::max() - d) / 10u) return false;
    val = val * 10u + d;
  }
  timestamp_out = val;
  return true;
}

inline std::optional<std::string> PickLatestSessionFile(const std::vector<std::string>& names) {
  std::optional<std::string> best;
  uint64_t best_ts = 0;
  for (const std::string& name : names) {
    uint64_t ts = 0;
    if (IsSessionFileName(name, ts) && (!best || ts > best_ts || (ts == best_ts && name > *best))) {
      best = name;
      best_ts = ts;
    }
  }
  return best;
}

namespace detail {

inline uint16_t ReadU16Le(std::string_view s, size_t off) {
  return static_cast<uint16_t>(static_cast<uint8_t>(s.at(off)) |
                               (static_cast<uint16_t>(static_cast<uint8_t>(s.at(off + 1))) << 8));
}

inline uint32_t ReadU32Le(std::string_view s, size_t off) {
  return static_cast<uint32_t>(static_cast<uint8_t>(s.at(off))) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 1))) << 8) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 2))) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 3))) << 24);
}

inline int32_t ReadI32Le(std::string_view s, size_t off) { return static_cast<int32_t>(ReadU32Le(s, off)); }
inline size_t Align4(size_t n) { return (n + 3u) & ~size_t{3u}; }

inline void AppendUtf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7Fu) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7FFu) {
    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0xFFFFu) {
    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  } else if (cp <= 0x10FFFFu) {
    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
  }
}

inline std::string Utf16LeToUtf8(std::string_view bytes, size_t code_units) {
  std::string out;
  out.reserve(std::min(code_units, kMaxTitleBytes * 2u));
  for (size_t i = 0; i < code_units; ++i) {
    const uint16_t u = ReadU16Le(bytes, i * 2u);
    if (u >= 0xD800u && u <= 0xDBFFu && i + 1 < code_units) {
      const uint16_t lo = ReadU16Le(bytes, (i + 1) * 2u);
      if (lo >= 0xDC00u && lo <= 0xDFFFu) {
        AppendUtf8(out, 0x10000u + ((static_cast<uint32_t>(u - 0xD800u) << 10) | (lo - 0xDC00u)));
        ++i;
        continue;
      }
    }
    AppendUtf8(out, (u >= 0xD800u && u <= 0xDFFFu) ? 0xFFFDu : u);
  }
  return out;
}

struct SnssNav { int32_t index = 0; std::string url, title; };
struct SnssTab { int32_t window_id = 0, visual_index = 0, current_nav_index = -1; bool pinned = false; std::vector<SnssNav> navs; };
struct SnssWindow { bool has_type = false; int32_t type = 0; };

inline std::vector<SnssNav>::iterator FindClosestNav(std::vector<SnssNav>& navs, int32_t index) {
  return std::lower_bound(navs.begin(), navs.end(), index, [](const SnssNav& n, int32_t idx) { return n.index < idx; });
}

inline void PruneNavs(SnssTab& tab, int32_t index, int32_t count) {
  if (index < 0 || count <= 0) return;
  const int64_t end_i64 = static_cast<int64_t>(index) + static_cast<int64_t>(count);
  const int32_t end = end_i64 > std::numeric_limits<int32_t>::max() ? std::numeric_limits<int32_t>::max() : static_cast<int32_t>(end_i64);
  if (tab.current_nav_index >= index && tab.current_nav_index < end) tab.current_nav_index = index - 1;
  else if (tab.current_nav_index >= end) tab.current_nav_index -= count;
  tab.navs.erase(FindClosestNav(tab.navs, index), FindClosestNav(tab.navs, end));
  for (SnssNav& n : tab.navs) { if (n.index >= index) n.index -= count; }
}

// Parses Chromium `base::Pickle` payload of `kCommandUpdateTabNavigation`
// (`base_session_service_commands.cc:43-56`, `serialized_navigation_entry.cc:116-126`).
inline bool ParseUpdateTabNavigation(std::string_view frame, int32_t& tab_id, SnssNav& nav) {
  if (frame.size() < 4u) return false;
  const uint32_t pickle_size = ReadU32Le(frame, 0);
  if (pickle_size > frame.size() - 4u) return false;
  const std::string_view body = frame.substr(4u, pickle_size);
  size_t off = 0;
  auto read_i32 = [&](int32_t& out) -> bool {
    if (body.size() - off < 4u) return false;
    out = ReadI32Le(body, off);
    off += 4u;
    return true;
  };
  int32_t tid = 0, nav_idx = 0, url_len = 0, title_len = 0;
  if (!read_i32(tid) || !read_i32(nav_idx) || !read_i32(url_len) || url_len < 0) return false;
  const size_t url_u = static_cast<size_t>(url_len), url_pad = Align4(url_u);
  if (url_pad < url_u || body.size() - off < url_pad) return false;
  const std::string_view url_sv = body.substr(off, url_u);
  off += url_pad;
  if (!read_i32(title_len) || title_len < 0) return false;
  const size_t title_units = static_cast<size_t>(title_len);
  if (title_units > std::numeric_limits<size_t>::max() / 2u) return false;
  const size_t title_bytes = title_units * 2u, title_pad = Align4(title_bytes);
  if (title_pad < title_bytes || body.size() - off < title_pad) return false;
  tab_id = tid;
  nav = SnssNav{nav_idx, std::string(url_sv), Utf16LeToUtf8(body.substr(off, title_bytes), title_units)};
  return true;
}

inline OpenTabsStatus FailStatus(bool running_hint) {
  return running_hint ? OpenTabsStatus::kRunningIncomplete : OpenTabsStatus::kReadFailed;
}

}  // namespace detail

// Parses a cleartext Chromium SNSS v3 `Session_<timestamp>` command log (best-effort on trailing truncation).
inline OpenTabsParseResult ParseChromiumSession(std::string_view bytes, bool source_running_hint = false) {
  OpenTabsParseResult res;
  if (bytes.size() < 8u) {
    res.truncated_file = true;
    res.status = detail::FailStatus(source_running_hint);
    return res;
  }
  if (detail::ReadU32Le(bytes, 0) != kSnssSignature) { res.status = OpenTabsStatus::kReadFailed; return res; }
  const int32_t ver = detail::ReadI32Le(bytes, 4);
  if (ver == kSnssVersionEncryptedOSCrypt || ver == kSnssVersionEncryptedV4 || ver == kSnssVersionEncryptedV2) {
    res.status = OpenTabsStatus::kEncrypted;
    return res;
  }
  if (ver != kSnssVersionWithMarker) { res.status = OpenTabsStatus::kUnsupportedVersion; return res; }

  std::map<int32_t, detail::SnssWindow> windows;
  std::set<int32_t> closed_windows;
  std::map<int32_t, detail::SnssTab> tabs;
  for (size_t pos = 8u, cmds = 0; pos < bytes.size() && cmds < kMaxSessionCommands; ++cmds) {
    if (bytes.size() - pos < 2u) { res.truncated_file = true; break; }
    const uint16_t sz = detail::ReadU16Le(bytes, pos);
    pos += 2u;
    if (sz < 1u || bytes.size() - pos < sz) { res.truncated_file = true; break; }
    const uint8_t id = static_cast<uint8_t>(bytes.at(pos));
    const std::string_view pl = bytes.substr(pos + 1u, static_cast<size_t>(sz - 1u));
    pos += sz;
    if (id == kSnssInitialStateMarkerCmd) continue;
    switch (id) {
      case kCmdSetTabWindow:
        if (pl.size() == 8u) tabs[detail::ReadI32Le(pl, 4)].window_id = detail::ReadI32Le(pl, 0);
        break;
      case kCmdSetTabIndexInWindow:
        if (pl.size() == 8u) tabs[detail::ReadI32Le(pl, 0)].visual_index = detail::ReadI32Le(pl, 4);
        break;
      case kCmdNavPrunedFromBack:
        if (pl.size() == 8u) {
          auto& t = tabs[detail::ReadI32Le(pl, 0)];
          t.navs.erase(detail::FindClosestNav(t.navs, detail::ReadI32Le(pl, 4)), t.navs.end());
        }
        break;
      case kCmdNavPrunedFromFront:
        if (pl.size() == 8u) detail::PruneNavs(tabs[detail::ReadI32Le(pl, 0)], 0, detail::ReadI32Le(pl, 4));
        break;
      case kCmdNavPruned:
        if (pl.size() == 12u) detail::PruneNavs(tabs[detail::ReadI32Le(pl, 0)], detail::ReadI32Le(pl, 4), detail::ReadI32Le(pl, 8));
        break;
      case kCmdUpdateTabNavigation: {
        int32_t tid = 0;
        detail::SnssNav nav;
        if (detail::ParseUpdateTabNavigation(pl, tid, nav)) {
          auto& t = tabs[tid];
          auto it = detail::FindClosestNav(t.navs, nav.index);
          if (it != t.navs.end() && it->index == nav.index) *it = std::move(nav);
          else if (t.navs.size() < kMaxNavigationsPerTab) t.navs.insert(it, std::move(nav));
        }
        break;
      }
      case kCmdSetSelectedNavIndex:
        if (pl.size() == 8u) tabs[detail::ReadI32Le(pl, 0)].current_nav_index = detail::ReadI32Le(pl, 4);
        break;
      case kCmdSetWindowType:
        if (pl.size() == 8u) {
          const int32_t wid = detail::ReadI32Le(pl, 0);
          closed_windows.erase(wid);
          windows[wid] = detail::SnssWindow{true, detail::ReadI32Le(pl, 4)};
        }
        break;
      case kCmdSetPinnedState:  // int32 tab_id + bool pinned (+3B pad on desktop)
        if (pl.size() >= 5u && pl.size() <= 8u) tabs[detail::ReadI32Le(pl, 0)].pinned = (static_cast<uint8_t>(pl.at(4)) != 0);
        break;
      case kCmdTabClosed:  // int32 id + pad + int64 close_time
        if (pl.size() >= 4u) tabs.erase(detail::ReadI32Le(pl, 0));
        break;
      case kCmdWindowClosed:
        if (pl.size() >= 4u) {
          const int32_t wid = detail::ReadI32Le(pl, 0);
          windows.erase(wid);
          closed_windows.insert(wid);
        }
        break;
      default: break;
    }
  }

  struct OrderedTab { int32_t visual_index, tab_id; OpenTab tab; };
  std::map<int32_t, std::vector<OrderedTab>> by_window;
  for (auto& [tid, tab] : tabs) {
    if (tab.window_id == 0 || tab.navs.empty() || closed_windows.contains(tab.window_id)) continue;
    if (auto wit = windows.find(tab.window_id); wit != windows.end() && wit->second.has_type && wit->second.type != 0) continue;
    auto it = detail::FindClosestNav(tab.navs, tab.current_nav_index);
    const detail::SnssNav& cur = (it == tab.navs.end()) ? tab.navs.back() : *it;
    by_window[tab.window_id].push_back(OrderedTab{tab.visual_index, tid, OpenTab{cur.url, cur.title, tab.pinned}});
  }
  for (auto& [wid, list] : by_window) {
    std::sort(list.begin(), list.end(), [](const OrderedTab& a, const OrderedTab& b) {
      return a.visual_index != b.visual_index ? a.visual_index < b.visual_index : a.tab_id < b.tab_id;
    });
    for (OrderedTab& item : list) res.tabs.push_back(std::move(item.tab));
  }
  res.status = (res.tabs.empty() && res.truncated_file) ? detail::FailStatus(source_running_hint) : OpenTabsStatus::kOk;
  return res;
}

// Decompresses a Mozilla mozLz40 container (`"mozLz40\0"` + uint32 LE uncompressed size + raw LZ4 block).
inline OpenTabsStatus DecompressMozLz4(std::string_view input,
                                       std::string& output,
                                       size_t max_output = kMaxMozLz4OutputBytes,
                                       bool source_running_hint = false) {
  output.clear();
  if (input.size() < 12u || input.substr(0, 8u) != kMozLz4Magic) return detail::FailStatus(source_running_hint);
  const uint32_t expected = detail::ReadU32Le(input, 8u);
  if (static_cast<size_t>(expected) > max_output) return OpenTabsStatus::kReadFailed;
  output.reserve(expected);
  auto fail = [&](bool maybe_trunc) { output.clear(); return maybe_trunc ? detail::FailStatus(source_running_hint) : OpenTabsStatus::kReadFailed; };
  auto read_ext = [&](size_t& ip, size_t& len) -> int {
    while (true) {
      if (ip >= input.size()) return -1;
      const uint8_t s = static_cast<uint8_t>(input.at(ip++));
      if (len > max_output - s) return -2;
      len += s;
      if (s != 255u) return 0;
    }
  };
  for (size_t ip = 12u, iend = input.size(); ip < iend;) {
    const uint8_t token = static_cast<uint8_t>(input.at(ip++));
    size_t lit_len = token >> 4;
    if (lit_len == 15u) { if (int rc = read_ext(ip, lit_len); rc != 0) return fail(rc == -1); }
    if (lit_len > iend - ip || lit_len > expected - output.size()) return fail(true);
    output.append(input.substr(ip, lit_len));
    ip += lit_len;
    if (ip == iend) break;
    if (iend - ip < 2u) return fail(true);
    const uint16_t offset = detail::ReadU16Le(input, ip);
    ip += 2u;
    if (offset == 0u || static_cast<size_t>(offset) > output.size()) return fail(false);
    size_t match_len = static_cast<size_t>(token & 0x0Fu) + 4u;
    if ((token & 0x0Fu) == 15u) { if (int rc = read_ext(ip, match_len); rc != 0) return fail(rc == -1); }
    if (match_len > expected - output.size()) return fail(true);
    const size_t start = output.size() - static_cast<size_t>(offset);
    for (size_t k = 0; k < match_len; ++k) output.push_back(output.at(start + k));
  }
  return output.size() == expected ? OpenTabsStatus::kOk : fail(true);
}

// Parses Firefox sessionstore JSON (`windows[].tabs[]`) or Zen `zen-sessions.jsonlz4` (`tabs[]`).
// When `skip_zen_pinned` is true (Zen source, whose pinned/essential tabs are imported separately as Spaces/Favorites),
// drops `pinned`, `zenEssential`, and `zenIsEmpty` tabs.
inline OpenTabsParseResult ParseFirefoxSessionJson(const Json& root, bool skip_zen_pinned = false) {
  OpenTabsParseResult res;
  if (root.type != Json::Type::kDict) { res.status = OpenTabsStatus::kReadFailed; return res; }
  auto append_tabs = [&](const Json* tabs) {
    if (!tabs || tabs->type != Json::Type::kList) return;
    for (const Json& tab : tabs->items) {
      if (tab.type != Json::Type::kDict) continue;
      if (skip_zen_pinned && (Flag(tab, "pinned") || Flag(tab, "zenEssential") || Flag(tab, "zenIsEmpty"))) continue;
      const Json* entries = tab.Get("entries");
      if (!entries || entries->type != Json::Type::kList || entries->items.empty()) continue;
      const int64_t idx1 = Int(tab.Get("index"));
      size_t idx = entries->items.size() - 1u;
      if (idx1 >= 1 && static_cast<size_t>(idx1) <= entries->items.size()) idx = static_cast<size_t>(idx1 - 1);
      else if (idx1 <= 0 && tab.Get("index") != nullptr) continue;
      const Json& entry = entries->items.at(idx);
      if (entry.type == Json::Type::kDict) {
        res.tabs.push_back(OpenTab{StrOr(&entry, {"url"}), StrOr(&entry, {"title"}), Flag(tab, "pinned")});
      }
    }
  };
  if (const Json* windows = root.Get("windows"); windows && windows->type == Json::Type::kList) {
    for (const Json& win : windows->items) {
      if (win.type == Json::Type::kDict) append_tabs(win.Get("tabs"));
    }
  } else if (skip_zen_pinned) {
    append_tabs(root.Get("tabs"));
  }
  return res;
}

// Filters to http/https, deduplicates by normalized URL (first seen wins), skips URLs already open in the
// target Zan Space, cleans titles, and truncates at `limit` (default 200).
inline OpenTabsFinal FinalizeOpenTabs(const std::vector<OpenTab>& raw,
                                      const std::set<std::string>& existing_urls,
                                      size_t limit = kMaxOpenTabs) {
  OpenTabsFinal out;
  std::set<std::string> seen;
  for (const OpenTab& t : raw) {
    const std::string safe = SafeUrl(t.url);
    if (safe.empty()) { ++out.skipped_invalid; continue; }
    if (!seen.insert(safe).second) { ++out.skipped_duplicate; continue; }
    if (existing_urls.contains(safe)) { ++out.skipped_existing; continue; }
    if (out.tabs.size() >= limit) { ++out.truncated_count; continue; }
    std::string title = CleanTitle(t.title);
    out.tabs.push_back(OpenTab{safe, title.empty() ? safe : std::move(title), t.pinned});
  }
  return out;
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_OPEN_TABS_POLICY_H_
