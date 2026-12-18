#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_POLICY_H_

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

struct ExtensionActionMeta {
  std::string id;
  std::string name;
  std::string tooltip;
  std::string badge_text;
  bool pinned = false;
  bool can_pin = true;
  bool enabled = true;
  bool has_popup = false;
};

// Zan floating-surface frame for extension action popups. Chromium's
// ExtensionPopup turns rounded corners off; Zan restores the shell's 12pt rim
// (PDR-001), an elevation-16 Material shadow and the 1px theme-aware
// `ui::kColorBubbleBorder` stroke, which BubbleBorder drops by default once an
// MD elevation is set.
struct ExtensionPopupStyle {
  int corner_radius_dip = 12;
  int shadow_elevation = 16;
  bool draw_border_stroke = true;
};

inline constexpr ExtensionPopupStyle GetExtensionPopupStyle() {
  return ExtensionPopupStyle{};
}

struct ExtensionAnchorRect {
  int x = 0;
  int y = 0;
  int w = 28;
  int h = 28;
};

inline std::string FormatExtensionIconKey(std::string_view extension_id) {
  std::string key("ext:");
  key.append(extension_id);
  return key;
}

// Per-window extension icon key so two windows in the same normal Profile
// never overwrite each other's tab-specific extension icons.
inline std::string FormatWindowExtensionIconKey(std::string_view window_id,
                                                std::string_view extension_id) {
  if (window_id.empty()) {
    return FormatExtensionIconKey(extension_id);
  }
  std::string key("ext:");
  key.append(window_id);
  key.push_back(':');
  key.append(extension_id);
  return key;
}

inline bool CanToggleExtensionPin(bool is_off_the_record,
                                  bool is_force_pinned) {
  return !is_off_the_record && !is_force_pinned;
}

inline bool ExtensionNameLessCI(std::string_view a, std::string_view b) {
  const size_t n = std::min(a.size(), b.size());
  for (size_t i = 0; i < n; ++i) {
    const unsigned char ca = static_cast<unsigned char>(
        std::tolower(static_cast<unsigned char>(a[i])));
    const unsigned char cb = static_cast<unsigned char>(
        std::tolower(static_cast<unsigned char>(b[i])));
    if (ca != cb) {
      return ca < cb;
    }
  }
  return a.size() < b.size();
}

inline std::vector<ExtensionActionMeta> OrderExtensionActions(
    const std::vector<ExtensionActionMeta>& actions,
    const std::vector<std::string>& pinned_order) {
  std::vector<ExtensionActionMeta> out;
  out.reserve(actions.size());
  std::set<std::string> emitted;

  for (const std::string& pid : pinned_order) {
    if (pid.empty() || emitted.contains(pid)) {
      continue;
    }
    for (const auto& act : actions) {
      if (act.id == pid) {
        ExtensionActionMeta copy = act;
        copy.pinned = true;
        out.push_back(std::move(copy));
        emitted.insert(pid);
        break;
      }
    }
  }

  std::vector<ExtensionActionMeta> unpinned;
  for (const auto& act : actions) {
    if (act.id.empty() || emitted.contains(act.id)) {
      continue;
    }
    ExtensionActionMeta copy = act;
    copy.pinned = false;
    unpinned.push_back(std::move(copy));
    emitted.insert(act.id);
  }
  std::sort(unpinned.begin(), unpinned.end(),
            [](const ExtensionActionMeta& a, const ExtensionActionMeta& b) {
              if (ExtensionNameLessCI(a.name, b.name)) {
                return true;
              }
              if (ExtensionNameLessCI(b.name, a.name)) {
                return false;
              }
              return a.id < b.id;
            });
  for (auto& act : unpinned) {
    out.push_back(std::move(act));
  }
  return out;
}

inline ExtensionAnchorRect ClampExtensionAnchorRect(int host_w,
                                                    int host_h,
                                                    int x,
                                                    int y,
                                                    int w,
                                                    int h) {
  ExtensionAnchorRect out;
  const int safe_hw = host_w > 0 ? host_w : 240;
  const int safe_hh = host_h > 0 ? host_h : 600;
  if (w <= 0 || h <= 0) {
    out.w = 28;
    out.h = 28;
    out.x = std::max(0, safe_hw - 36);
    out.y = 8;
    return out;
  }
  out.w = std::clamp(w, 16, safe_hw);
  out.h = std::clamp(h, 16, safe_hh);
  out.x = std::clamp(x, 0, std::max(0, safe_hw - out.w));
  out.y = std::clamp(y, 0, std::max(0, safe_hh - out.h));
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EXTENSIONS_POLICY_H_
