#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_POLICY_H_

#include <array>
#include <cstddef>
#include <vector>

namespace zan {

// Pure C++20 policy for hiding Google-only items from the web page context
// menu. Zero Chromium header dependencies so offline tests exercise it; the
// ids are checked against chrome/app/chrome_command_ids.h (M160) by
// static_asserts in zan_context_menu_filter.cc.

// Google-account / Google-service entries. Translate, QR code, Live Caption
// and "Search <engine> for ..." (default search provider) stay.
inline constexpr std::array<int, 21> kZanGoogleOnlyContextMenuIds = {
    54034,  // IDC_CONTENT_CONTEXT_ASK_GOOGLE_ABOUT_THIS_PAGE
    50174,  // IDC_CONTENT_CONTEXT_LENS_REGION_SEARCH
    50127,  // IDC_CONTENT_CONTEXT_SEARCHLENSFORIMAGE
    50124,  // IDC_CONTENT_CONTEXT_SEARCHWEBFORIMAGE
    50134,  // IDC_CONTENT_CONTEXT_SEARCHLENSFORVIDEOFRAME
    50135,  // IDC_CONTENT_CONTEXT_SEARCHWEBFORVIDEOFRAME
    50234,  // IDC_CONTENT_CONTEXT_GLIC
    50235,  // IDC_CONTENT_CONTEXT_GLIC_SMART_SUGGESTION
    50128,  // IDC_CONTENT_CONTEXT_GLICSHAREIMAGE
    57309,  // IDC_CONTENT_CONTEXT_CONTEXTUAL_TASKS_SUBMENU
    50183,  // IDC_CONTENT_CONTEXT_SAVE_TO_MEMORY_BANKS
    50184,  // IDC_CONTENT_CONTEXT_BROWSE_MEMORY_BANKS
    50240,  // IDC_CONTENT_CONTEXT_INDIGO
    35016,  // IDC_SEND_TAB_TO_SELF
    51040,  // IDC_CONTENT_CONTEXT_SEND_TAB_TO_SELF_DEVICE1 (..DEVICE_LAST 51044)
    51041,
    51042,
    51043,
    51044,
    57315,  // IDC_CONTENT_CONTEXT_SHARING_CLICK_TO_CALL_MULTIPLE_DEVICES
    35011,  // IDC_ROUTE_MEDIA (Cast)
};

// Send Tab to Self submenu footer entries, outside the device range above.
inline constexpr int kZanSendTabToSelfManageDevicesId = 51045;
inline constexpr int kZanSendTabToSelfSignInId = 51046;

constexpr bool IsGoogleOnlyContextMenuCommand(int command_id) noexcept {
  if (command_id == kZanSendTabToSelfManageDevicesId ||
      command_id == kZanSendTabToSelfSignInId) {
    return true;
  }
  for (int id : kZanGoogleOnlyContextMenuIds) {
    if (id == command_id) {
      return true;
    }
  }
  return false;
}

struct ContextMenuEntry {
  bool is_separator = false;
  bool visible = true;
};

// Returns the visibility each entry should end up with once hidden items are
// gone: a separator stays visible only between two visible non-separator
// entries, and only the first of a run of separators survives. Leading and
// trailing separators are hidden, and an already hidden separator stays
// hidden. Non-separators keep their visibility.
inline std::vector<bool> CollapseContextMenuSeparators(
    const std::vector<ContextMenuEntry>& entries) {
  std::vector<bool> visible;
  visible.reserve(entries.size());
  bool seen_item = false;
  // Index of the separator waiting for a visible item after it.
  bool has_pending = false;
  size_t pending = 0;
  for (size_t i = 0; i < entries.size(); ++i) {
    const ContextMenuEntry& entry = entries[i];
    if (!entry.is_separator) {
      visible.push_back(entry.visible);
      if (entry.visible) {
        if (has_pending) {
          visible[pending] = true;
          has_pending = false;
        }
        seen_item = true;
      }
      continue;
    }
    visible.push_back(false);
    // A separator that was already hidden is never brought back.
    if (entry.visible && seen_item && !has_pending) {
      has_pending = true;
      pending = i;
    }
  }
  return visible;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CONTEXT_MENU_FILTER_POLICY_H_
