#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_POLICY_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

inline constexpr int kSplitHeaderHeight = 32;

constexpr bool UseNativeSplitHeader(uint32_t caps, bool shell_enabled, bool in_split) {
  return shell_enabled && in_split && (caps & ZAN_INVAR_CAP_SPLIT_HEADER) != 0;
}

// The header's ground (ARGB), as shell_ui/split_header.pion draws it.
constexpr uint32_t SplitHeaderGround(bool active, bool dark, bool is_private) {
  if (is_private) return active ? 0xFF26222E : 0xFF1F1C26;
  if (dark) return active ? 0xFF242529 : 0xFF1D1E22;
  return active ? 0xFFF7F7F5 : 0xFFF3F4F6;
}

enum class SplitHeaderIntent {
  kActivate, kBack, kForward, kReload, kStop, kCopy, kAddress, kSite, kDrmCard,
  kSplit, kClose,
  kBeginPaneDrag, kEndPaneDrag, kCancelPaneDrag, kOpenAsTab, kReturnToPeek,
};

// Peek's address field (DIP, in the header): between the same buttons on
// either side, where the address it stands for is centered. Empty: no room.
inline constexpr int kPeekFieldInset = 96;
inline constexpr int kPeekFieldMaxWidth = 560;
inline constexpr int kPeekFieldHeight = 24;
struct PeekField { int x = 0, y = 0, w = 0, h = 0; };
constexpr PeekField PlacePeekField(int width) {
  const int room = width - 2 * kPeekFieldInset;
  if (room < 80) return {};
  const int w = room < kPeekFieldMaxWidth ? room : kPeekFieldMaxWidth;
  return {(width - w) / 2, (kSplitHeaderHeight - 1 - kPeekFieldHeight) / 2, w,
          kPeekFieldHeight};
}

struct SplitHeaderAnchor { int x = 0, y = 0, w = 0, h = 0; };

constexpr std::optional<SplitHeaderIntent> SplitHeaderRoute(
    std::string_view method, size_t fields, SplitHeaderAnchor rect, int width) {
  using enum SplitHeaderIntent;
  if (fields == 0) {
    if (method == "activatePane") return kActivate;
    if (method == "goBack") return kBack;
    if (method == "goForward") return kForward;
    if (method == "reload") return kReload;
    if (method == "stopLoading") return kStop;
    if (method == "copyUrl") return kCopy;
    if (method == "toggleSplitView") return kSplit;
    if (method == "closePane") return kClose;
    if (method == "endPaneDrag") return kEndPaneDrag;
    if (method == "cancelPaneDrag") return kCancelPaneDrag;
    if (method == "openAsTab") return kOpenAsTab;
    if (method == "returnToPeek") return kReturnToPeek;
    return std::nullopt;
  }
  if (fields == 2 && method == "beginPaneDrag" && rect.x >= 0 && rect.y >= 0 &&
      rect.x < width && rect.y < kSplitHeaderHeight) {
    return kBeginPaneDrag;
  }
  if (fields == 4 && rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0 &&
      rect.x <= width && rect.w <= width - rect.x && rect.h <= kSplitHeaderHeight - rect.y) {
    if (method == "focusAddressBar") return kAddress;
    if (method == "openSiteControls") return kSite;
    if (method == "openDrmCard") return kDrmCard;
  }
  return std::nullopt;
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_POLICY_H_
