#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ADDRESS_ANCHOR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ADDRESS_ANCHOR_POLICY_H_

#include <cmath>
#include <optional>

namespace zan {

// A rectangle in DIPs: the sidebar's address capsule as the sidebar surface
// last laid it out, or the same capsule in the command overlay's space (the
// browser window's client area).
struct AddressAnchorRect {
  double x = 0;
  double y = 0;
  double w = 0;
  double h = 0;
};

// Where the address popover opens from, in the overlay's space: the capsule
// the sidebar reported, moved by where the sidebar surface sits in the client
// area. None (the overlay centers its palette, as before) when the sidebar
// reported no capsule (collapsed, top toolbar, not laid out), when it is not
// drawn, or when the capsule does not lie inside the sidebar surface: a stale
// report from before a resize never places the popover off the sidebar.
inline std::optional<AddressAnchorRect> AddressAnchorInOverlay(
    const AddressAnchorRect& capsule_in_sidebar,
    bool sidebar_drawn,
    double sidebar_x_in_client,
    double sidebar_y_in_client,
    double sidebar_w,
    double sidebar_h) {
  const AddressAnchorRect& c = capsule_in_sidebar;
  if (!sidebar_drawn || !std::isfinite(c.x) || !std::isfinite(c.y) ||
      !std::isfinite(c.w) || !std::isfinite(c.h) || c.w < 1 || c.h < 1 ||
      c.x < 0 || c.y < 0 || c.x + c.w > sidebar_w + 0.5 ||
      c.y + c.h > sidebar_h + 0.5) {
    return std::nullopt;
  }
  return AddressAnchorRect{c.x + sidebar_x_in_client,
                           c.y + sidebar_y_in_client, c.w, c.h};
}

// The whole sidebar in the overlay's space: what the theme editor of Create a
// Space opens beside (the address capsule is hidden under Create a Space, and
// reported as none). None when the sidebar is not drawn or has no size.
inline std::optional<AddressAnchorRect> SidebarAnchorInOverlay(
    bool sidebar_drawn,
    double sidebar_x_in_client,
    double sidebar_y_in_client,
    double sidebar_w,
    double sidebar_h) {
  if (!sidebar_drawn || !std::isfinite(sidebar_x_in_client) ||
      !std::isfinite(sidebar_y_in_client) || !std::isfinite(sidebar_w) ||
      !std::isfinite(sidebar_h) || sidebar_w < 1 || sidebar_h < 1) {
    return std::nullopt;
  }
  return AddressAnchorRect{sidebar_x_in_client, sidebar_y_in_client, sidebar_w,
                           sidebar_h};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ADDRESS_ANCHOR_POLICY_H_
