#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_HOST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_HOST_POLICY_H_

#include <array>
#include <optional>
#include <string_view>

#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_top_toolbar.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_policy.h"

namespace zan {

constexpr bool UseNativeTopToolbar(uint32_t capabilities,
                                   bool vertical,
                                   bool visible,
                                   bool fullscreen) {
  return (capabilities & ZAN_INVAR_CAP_TOP_TOOLBAR) &&
         UseToolbarFrame(vertical, visible, fullscreen);
}

struct ToolbarInsets {
  int left = 0;
  int right = 0;
};

// Chromium removes the width already occupied by the docked sidebar from
// its exclusions. Invar lays out in physical window coordinates even in RTL.
constexpr ToolbarInsets TopToolbarInsets(int leading, int trailing, bool rtl) {
  return rtl ? ToolbarInsets{trailing, leading}
             : ToolbarInsets{leading, trailing};
}

using ToolbarDragRects = std::array<ZanInvarRect, 2>;

constexpr std::optional<ToolbarHit> TopToolbarHitAt(
    const auto& view, const ToolbarDragRects& rects, ToolbarInsets inset,
    int logical_x, int y) {
  const int width = view.width();
  if (logical_x < 0 || logical_x >= width || y < 0 || y >= kTopToolbarHeight)
    return std::nullopt;
  // Views mirrors a coordinate as width - x, so the leftmost pixel can
  // land on the open right edge. Keep that pixel inside the caption zone.
  const int x = std::min(width - 1, view.GetMirroredXInView(logical_x));
  if (x < inset.left || x >= width - inset.right)
    return ToolbarHit::kPassThrough;
  for (const auto& r : rects) {
    if (r.x >= 0 && r.y >= 0 && r.w > 0 && r.h > 0 && r.x + r.w <= width &&
        r.y + r.h <= kTopToolbarHeight && x >= r.x && x < r.x + r.w &&
        y >= r.y && y < r.y + r.h)
      return ToolbarHit::kCaption;
  }
  return ToolbarHit::kClient;
}

enum class ToolbarIntent {
  kSidebar,
  kBack,
  kForward,
  kReload,
  kStop,
  kAddress,
  kCopy,
  kSplit,
  kSite,
  kDrmCard,
  kExtension,
  kExtensions,
  // Consumed by PDR-011 UI (PR #1398); do not prune as unused.
  kAppMenu
};

struct ToolbarAnchor {
  int x, y, w, h;
};

constexpr std::optional<ToolbarIntent> TopToolbarRoute(std::string_view method,
                                                       size_t fields,
                                                       ToolbarAnchor rect,
                                                       std::string_view id,
                                                       int width,
                                                       ToolbarInsets insets) {
  using enum ToolbarIntent;
  if (fields == 0) {
    if (method == "toggleSidebar")
      return kSidebar;
    if (method == "goBack")
      return kBack;
    if (method == "goForward")
      return kForward;
    if (method == "reload")
      return kReload;
    if (method == "stopLoading")
      return kStop;
    if (method == "copyUrl")
      return kCopy;
    if (method == "toggleSplitView")
      return kSplit;
    return std::nullopt;
  }
  if (rect.x < insets.left || rect.y < 0 || rect.w <= 0 || rect.h <= 0 ||
      rect.x > width - insets.right || rect.w > width - insets.right - rect.x ||
      rect.h > kTopToolbarHeight - rect.y)
    return std::nullopt;
  if (fields == 5 && method == "activateExtension" && id.size() == 32 &&
      id.find_first_not_of("abcdefghijklmnop") == std::string_view::npos)
    return kExtension;
  if (fields == 4) {
    if (method == "focusAddressBar")
      return kAddress;
    if (method == "openSiteControls")
      return kSite;
    if (method == "openDrmCard")
      return kDrmCard;
    if (method == "openExtensionsMenu")
      return kExtensions;
    if (method == "openAppMenu")
      return kAppMenu;
  }
  return std::nullopt;
}

}  // namespace zan
#endif
