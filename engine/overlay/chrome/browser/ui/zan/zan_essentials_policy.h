#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ESSENTIALS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ESSENTIALS_POLICY_H_

#include <cstddef>
#include <string_view>

#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"

namespace zan {

// Pure C++20 policy for Zen-aligned Essentials (up to 12 cross-Space persistent
// tabs per Profile). Zero Chromium header dependencies so offline ASan/UBSan
// tests compile and exercise the exact production logic.

inline constexpr size_t kMaxEssentialsPerProfile = 12;
inline constexpr size_t kMaxEssentialIdBytes = 64;

constexpr bool IsValidEssentialId(std::string_view id) noexcept {
  if (id.empty() || id.size() > kMaxEssentialIdBytes) {
    return false;
  }
  for (const char ch : id) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (u < 0x20u || u == 0x7fu) {
      return false;
    }
  }
  return true;
}

// Reuses the strict http:// / https:// allowlist from pinned tab policy so
// javascript:, data:, file:, chrome://crash, about:blank, etc. are rejected.
constexpr std::string_view NormalizeEssentialUrl(
    std::string_view raw_url) noexcept {
  return NormalizePinnedTabUrl(raw_url);
}

enum class EssentialTabAction {
  kIgnoreInvalid,           // Unbound tile with non-HTTP(S) or invalid URL
  kActivateBoundTab,        // Bound live tab exists: activate it
  kWakeAndActivateBoundTab, // Bound tab is discarded/unloaded: wake & activate
  kCreatePinnedTabAndBind,  // No bound tab: create pinned tab & bind essential_id
};

constexpr EssentialTabAction DecideEssentialClickAction(
    bool has_bound_tab,
    bool bound_tab_discarded,
    std::string_view essential_url) noexcept {
  if (has_bound_tab) {
    return bound_tab_discarded ? EssentialTabAction::kWakeAndActivateBoundTab
                               : EssentialTabAction::kActivateBoundTab;
  }
  if (NormalizeEssentialUrl(essential_url).empty()) {
    return EssentialTabAction::kIgnoreInvalid;
  }
  return EssentialTabAction::kCreatePinnedTabAndBind;
}

// Tabs bound to an Essential tile live exclusively in the top cross-Space
// Essentials grid and must not duplicate in per-Space Pinned or Today lists.
constexpr bool ShouldHideTabFromSpaceLists(bool is_essential_bound) noexcept {
  return is_essential_bound;
}

// Closing an Essential-bound tab via Ctrl/Cmd+W or row close reuses the #422
// unload-and-switch policy and never deletes the Essential tile.
constexpr PinnedTabCloseAction DecideEssentialCloseAction(
    bool is_essential_bound,
    bool is_pinned,
    bool is_discarded,
    PinnedCloseTrigger trigger,
    bool active = false,
    bool away_from_pin = false) noexcept {
  if (is_essential_bound && trigger == PinnedCloseTrigger::kSidebarRowClose) {
    trigger = PinnedCloseTrigger::kShortcut;
  }
  return DecidePinnedTabClose(is_pinned || is_essential_bound, is_discarded,
                              trigger, active, away_from_pin);
}

// Executing `resetFavorite` navigates a live/discarded Essential-bound tab back
// to its recorded HTTP(S) Essential URL.
constexpr bool ShouldExecuteResetEssential(
    std::string_view essential_url,
    bool has_bound_tab,
    std::string_view current_url,
    bool is_discarded) noexcept {
  if (!has_bound_tab) {
    return false;
  }
  const std::string_view recorded = NormalizeEssentialUrl(essential_url);
  if (recorded.empty()) {
    return false;
  }
  return is_discarded || recorded != NormalizeEssentialUrl(current_url);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ESSENTIALS_POLICY_H_
