#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

// Pure C++20 policy SSOT for PDR-018 Live Pages (capability gating, strict
// 320 DIP base-pane floor, warm-pool LRU eviction protection, companion close
// routing, same-origin vs external-link classification, and binding-set diff).
// Avoids std::min/std::max so Windows <windows.h> macros never collide.
namespace live_pages_wire {

inline constexpr int kProtocolVersion = 1;
inline constexpr std::string_view kSurfaceKind = "live_pages_rail";
inline constexpr std::string_view kErrFolderNotFound = "folder_not_found";
inline constexpr std::string_view kErrLiveFolderConflict =
    "live_folder_conflict";
inline constexpr std::string_view kErrCapabilityMissing = "capability_missing";

}  // namespace live_pages_wire

inline constexpr int kLivePagesGapDip = 8;
inline constexpr int kLivePagesCardDefaultWidthDip = 420;
inline constexpr int kLivePagesCardHardFloorDip = 200;
inline constexpr int kLivePagesBaseMinFloorDip = 320;
inline constexpr size_t kLivePagesWarmPoolLimit = 3;

inline constexpr int LivePagesMinInt(int a, int b) { return a < b ? a : b; }
inline constexpr int LivePagesMaxInt(int a, int b) { return a > b ? a : b; }

inline constexpr bool ShouldGateLivePages(bool host_enabled,
                                          uint32_t ui_caps) {
  return host_enabled && (ui_caps & ZAN_INVAR_CAP_LIVE_PAGES) != 0u;
}

// Strict PDR-018 floor: base pane retains >= 320 DIP and companion >= 200 DIP.
inline constexpr bool CanPinLivePageToSplitWidth(int content_width_dip) {
  return content_width_dip >=
         kLivePagesBaseMinFloorDip + kLivePagesCardHardFloorDip +
             kLivePagesGapDip;
}

inline constexpr std::optional<double> ComputeLivePagesPinSplitRatio(
    int content_width_dip,
    int card_width_dip,
    bool rail_on_right) {
  if (!CanPinLivePageToSplitWidth(content_width_dip)) return std::nullopt;
  const int avail = content_width_dip - kLivePagesGapDip;
  const int max_companion = avail - kLivePagesBaseMinFloorDip;
  const int desired =
      card_width_dip > 0 ? card_width_dip : kLivePagesCardDefaultWidthDip;
  const int companion_w = LivePagesMinInt(
      LivePagesMaxInt(desired, kLivePagesCardHardFloorDip), max_companion);
  const int left_w = rail_on_right ? (avail - companion_w) : companion_w;
  return static_cast<double>(left_w) / static_cast<double>(avail);
}

enum class LivePageCloseAction {
  // Detach companion back into the warm pool without reopening the overlay
  // and without recording closed-tab history or undo state.
  kParkWarmNoOverlay,
  // Explicitly unload or release when no warm pool is active.
  kReleaseAndDestroy,
};

inline constexpr LivePageCloseAction ResolveLivePageCloseAction(
    bool unload_requested,
    bool has_warm_pool) {
  if (unload_requested || !has_warm_pool) {
    return LivePageCloseAction::kReleaseAndDestroy;
  }
  return LivePageCloseAction::kParkWarmNoOverlay;
}

struct LivePagesPoolEntryInfo {
  std::string pin_id;
  uint64_t last_used_seq = 0;
  bool is_warm_hidden = false;
  bool is_audible = false;
  bool is_capturing_media = false;
  bool has_unsaved_input = false;
  bool is_fullscreen = false;
};

inline constexpr bool ShouldProtectLivePageFromEviction(
    bool is_audible,
    bool is_capturing_media,
    bool has_unsaved_input,
    bool is_fullscreen,
    bool is_visible) {
  return is_visible || is_audible || is_capturing_media || has_unsaved_input ||
         is_fullscreen;
}

inline std::vector<std::string> SelectLivePagesEvictions(
    const std::vector<LivePagesPoolEntryInfo>& entries,
    size_t limit) {
  size_t warm_count = 0;
  std::vector<const LivePagesPoolEntryInfo*> candidates;
  for (const auto& entry : entries) {
    if (!entry.is_warm_hidden) continue;
    ++warm_count;
    if (!ShouldProtectLivePageFromEviction(
            entry.is_audible, entry.is_capturing_media, entry.has_unsaved_input,
            entry.is_fullscreen, /*is_visible=*/false)) {
      candidates.push_back(&entry);
    }
  }
  std::vector<std::string> victims;
  if (warm_count <= limit) return victims;
  const size_t need = warm_count - limit;
  std::vector<bool> picked(candidates.size(), false);
  for (size_t k = 0; k < need && k < candidates.size(); ++k) {
    size_t best = candidates.size();
    for (size_t i = 0; i < candidates.size(); ++i) {
      if (!picked[i] &&
          (best == candidates.size() ||
           candidates[i]->last_used_seq < candidates[best]->last_used_seq)) {
        best = i;
      }
    }
    if (best == candidates.size()) break;
    picked[best] = true;
    victims.push_back(candidates[best]->pin_id);
  }
  return victims;
}

inline constexpr bool ShouldSyncLivePagesStoreSnapshot(bool folders_loaded,
                                                       bool profile_matches) {
  return folders_loaded && profile_matches;
}

inline std::vector<std::string> SelectRemovedLivePagePinIds(
    const std::vector<std::string>& tracked_pin_ids,
    const std::vector<std::string>& next_bound_pin_ids) {
  std::vector<std::string> removed;
  for (const std::string& id : tracked_pin_ids) {
    bool kept = false;
    for (const std::string& next : next_bound_pin_ids) {
      if (next == id) {
        kept = true;
        break;
      }
    }
    if (!kept) removed.push_back(id);
  }
  return removed;
}

namespace live_pages_detail {

inline constexpr char AsciiLower(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

inline std::string LowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (char ch : input) out.push_back(AsciiLower(ch));
  return out;
}

struct ParsedHttpOrigin {
  std::string scheme;
  std::string host;
  uint16_t port = 0;
};

inline std::optional<ParsedHttpOrigin> ParseHttpOrigin(std::string_view url) {
  const size_t sep = url.find("://");
  if (sep == std::string_view::npos || sep == 0) return std::nullopt;
  const std::string scheme = LowerAscii(url.substr(0, sep));
  uint16_t default_port = 0;
  if (scheme == "http") {
    default_port = 80;
  } else if (scheme == "https") {
    default_port = 443;
  } else {
    return std::nullopt;
  }
  const std::string_view rest = url.substr(sep + 3);
  const size_t auth_end = rest.find_first_of("/?#");
  std::string_view authority =
      auth_end == std::string_view::npos ? rest : rest.substr(0, auth_end);
  if (authority.empty()) return std::nullopt;
  if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
    authority = authority.substr(at + 1);
  }
  if (authority.empty()) return std::nullopt;

  std::string_view host_part;
  std::string_view port_part;
  if (authority.front() == '[') {
    const size_t close = authority.find(']');
    if (close == std::string_view::npos || close <= 1) return std::nullopt;
    host_part = authority.substr(0, close + 1);
    const std::string_view tail = authority.substr(close + 1);
    if (!tail.empty()) {
      if (tail.front() != ':') return std::nullopt;
      port_part = tail.substr(1);
    }
  } else {
    const size_t colon = authority.rfind(':');
    if (colon != std::string_view::npos) {
      host_part = authority.substr(0, colon);
      port_part = authority.substr(colon + 1);
    } else {
      host_part = authority;
    }
    if (host_part.find(':') != std::string_view::npos) return std::nullopt;
  }
  if (host_part.empty()) return std::nullopt;

  uint16_t port = default_port;
  if (!port_part.empty()) {
    uint32_t acc = 0;
    for (char ch : port_part) {
      if (ch < '0' || ch > '9') return std::nullopt;
      acc = acc * 10u + static_cast<uint32_t>(ch - '0');
      if (acc > 65535u) return std::nullopt;
    }
    if (acc == 0u) return std::nullopt;
    port = static_cast<uint16_t>(acc);
  }
  return ParsedHttpOrigin{scheme, LowerAscii(host_part), port};
}

}  // namespace live_pages_detail

// Same-origin HTTP(S) navigations stay inside the Live Page; cross-origin
// links open externally in the active base browser.
inline bool IsSameOriginForLivePage(std::string_view base_url,
                                    std::string_view target_url) {
  auto base = live_pages_detail::ParseHttpOrigin(base_url);
  auto target = live_pages_detail::ParseHttpOrigin(target_url);
  if (!base.has_value() || !target.has_value()) return false;
  return base->scheme == target->scheme && base->host == target->host &&
         base->port == target->port;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_POLICY_H_
