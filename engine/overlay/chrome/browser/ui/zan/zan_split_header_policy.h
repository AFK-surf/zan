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

enum class SplitHeaderIntent {
  kActivate, kBack, kForward, kReload, kStop, kCopy, kAddress, kSite, kSplit, kClose,
};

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
    return std::nullopt;
  }
  if (fields == 4 && rect.x >= 0 && rect.y >= 0 && rect.w > 0 && rect.h > 0 &&
      rect.x <= width && rect.w <= width - rect.x && rect.h <= kSplitHeaderHeight - rect.y) {
    if (method == "focusAddressBar") return kAddress;
    if (method == "openSiteControls") return kSite;
  }
  return std::nullopt;
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_POLICY_H_
