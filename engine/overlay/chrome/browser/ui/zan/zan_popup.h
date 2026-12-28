#ifndef CHROME_BROWSER_UI_ZAN_ZAN_POPUP_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_POPUP_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <string>
#include <string_view>

namespace zan {

// The surface and window are taken from the calling host, never from guest
// pointers. Generations remain unique across reuse of a warm overlay.
struct PopupSurface {
  int slot = -1;
  uint64_t instance = 0;
  bool operator==(const PopupSurface&) const = default;
};

// Replies carry a browser-local address. Two shells can both own ABI slot 1.
class OverlayAddress {
 public:
  static constexpr int kFirst = 1 << 30;
  static constexpr int ForInstance(uint64_t instance) {
    return instance && instance < kFirst ? kFirst + static_cast<int>(instance)
                                         : -1;
  }
  static constexpr bool IsOverlay(int slot) { return slot >= kFirst; }
};

struct PopupOrigin {
  std::string window;
  std::string profile;
  PopupSurface surface;
  uint64_t profile_revision = 0;
  bool operator==(const PopupOrigin&) const = default;
};

// The numeric ABI slot can be recycled. A reply may only settle a request
// in the instance that issued it, including when the result is rejection.
struct PopupCaller {
  PopupSurface surface;
  bool sidebar;

  bool IsLive(PopupSurface current_sidebar,
              PopupSurface current_overlay) const {
    return surface.slot > 0 &&
           surface == (sidebar ? current_sidebar : current_overlay);
  }
};

enum class PopupFocusReturn { kNone, kSidebar, kPrevious };

// Input is synchronous, but the popup opens after a geometry round trip.
template <class Target>
struct PopupPointerFocus {
  void Begin(Target current) {
    // A handoff may already have requested the old menu's close.
    if (!open)
      pending.reset();
    pressed = open.value_or(current);
  }
  void Request() {
    // A direct handoff requests close during the press, then geometry after
    // close completes. Only that next request may inherit the old owner.
    if (pressed || !handoff_requested)
      pending = pressed;
    handoff_requested = open.has_value() && pressed.has_value();
    pressed.reset();
  }
  Target Open(Target current, bool keyboard) {
    handoff_requested = false;
    auto previous = std::exchange(pending, {});
    open = keyboard ? current : previous.value_or(current);
    return *open;
  }

  std::optional<Target> pressed;
  std::optional<Target> pending;
  std::optional<Target> open;
  bool handoff_requested = false;
};

struct PopupOwner {
  PopupOrigin origin;
  std::string id;
  int generation = 0;
  PopupFocusReturn focus = PopupFocusReturn::kNone;
  std::optional<PopupOrigin> pending_origin = std::nullopt;
  std::string pending_id = {};
  std::string cancelled_pending_id = {};
  bool pending_keep_open = false;
  bool cancelled_anonymous_pending = false;

  void ExpirePendingKeepOpen() { pending_keep_open = false; }

  void CancelPending() {
    if (pending_origin.has_value()) {
      if (!pending_id.empty()) {
        cancelled_pending_id = std::move(pending_id);
      } else {
        cancelled_anonymous_pending = true;
      }
      pending_origin.reset();
      pending_id.clear();
    }
    pending_keep_open = false;
  }

  void ClearPendingMatching(std::string_view candidate_id) {
    if (pending_origin.has_value() &&
        (pending_id.empty() || candidate_id == pending_id)) {
      pending_origin.reset();
      pending_id.clear();
      pending_keep_open = false;
    }
  }

  bool ConsumeCancelledPending(std::string_view candidate_id) {
    if (!candidate_id.empty() && candidate_id == cancelled_pending_id) {
      cancelled_pending_id.clear();
      return true;
    }
    if (cancelled_anonymous_pending && !pending_origin.has_value()) {
      cancelled_anonymous_pending = false;
      return true;
    }
    return false;
  }

  void ClearPresented() {
    origin = {};
    id.clear();
    generation = 0;
    focus = PopupFocusReturn::kNone;
  }

  // Escape hands the keys back to where they were before the menu. A row that
  // opened a field in the sidebar sends them there with its own close.
  PopupFocusReturn FocusAfterClose(std::string_view reason,
                                   bool field_in_sidebar,
                                   bool owns_focus) const {
    if (generation <= 0 || !owns_focus)
      return PopupFocusReturn::kNone;
    if (reason == "escape")
      return focus;
    return reason == "action" && field_in_sidebar ? PopupFocusReturn::kSidebar
                                                  : PopupFocusReturn::kNone;
  }

  bool Matches(const PopupOrigin& candidate,
               std::string_view candidate_id,
               int candidate_generation) const {
    return generation > 0 && candidate == origin && candidate_id == id &&
           candidate_generation == generation;
  }

  bool HasSidebarPopupFor(const PopupOrigin& current,
                          std::string_view window_id) const {
    if (current.window != window_id)
      return false;
    if (generation > 0 && origin == current)
      return true;
    return pending_keep_open && pending_origin.has_value() &&
           *pending_origin == current;
  }

  bool HasPendingOrPresentedSidebarPopupFor(const PopupOrigin& current,
                                            std::string_view window_id) const {
    if (current.window != window_id)
      return false;
    if (generation > 0 && origin == current)
      return true;
    return pending_origin.has_value() && *pending_origin == current;
  }
};

// Selects the active sidebar popup surface. When the Windows texture host is
// active, only the texture surface (never the hidden legacy HWND surface) may
// own popups; if the texture surface is detached/invalid, returns an invalid
// surface rather than falling back to the hidden legacy slot.
inline constexpr PopupSurface ResolveActivePopupSurface(
    bool using_texture_host,
    PopupSurface texture_surface,
    PopupSurface legacy_surface) {
  if (using_texture_host) {
    return texture_surface.slot > 0 ? texture_surface : PopupSurface{};
  }
  return legacy_surface;
}

enum class SidebarPopupHostTarget { kNone, kTextureView, kLegacyNativeView };

// Selects which host view owns sidebar popup geometry and focus restoration.
inline constexpr SidebarPopupHostTarget ResolveSidebarPopupHostTarget(
    bool using_texture_host,
    bool has_texture_view,
    bool has_legacy_view) {
  if (using_texture_host) {
    return has_texture_view ? SidebarPopupHostTarget::kTextureView
                            : SidebarPopupHostTarget::kNone;
  }
  return has_legacy_view ? SidebarPopupHostTarget::kLegacyNativeView
                         : SidebarPopupHostTarget::kNone;
}

// Whether a host-mode or surface-epoch transition invalidates any active or
// pending popup owned by `previous_surface`.
inline constexpr bool ShouldDismissPopupOnSurfaceChange(
    PopupSurface previous_surface,
    PopupSurface current_surface) {
  return current_surface != previous_surface || current_surface.slot <= 0;
}

inline constexpr size_t kPopupPayloadBytes = 8192;

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_POPUP_H_
