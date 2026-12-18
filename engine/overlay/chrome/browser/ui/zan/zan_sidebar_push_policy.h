#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_PUSH_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_PUSH_POLICY_H_

#include <algorithm>

namespace zan {

// A sidebar panel that needs more room than the docked sidebar has (Arc's
// Library: its rail beside a list, one column per Space) does not resize the
// page. The sidebar takes the extra width and the toolbar and the page move
// aside by as much, whole and at the size they had, their far side past the
// window's edge; they stay live and take input where they still show.

// What is always left of the page inside the window, so it can be seen, and
// pressed to come back to.
inline constexpr int kSidebarPushMinPageVisibleDip = 48;

// How long the page takes to move aside or come back.
inline constexpr int kSidebarPushSlideMs = 300;

// The widest push a shell may ask for (a guard against a broken request, far
// past any window).
inline constexpr int kSidebarPushMaxAskDip = 16384;

// How far the page moves for a push of `extra_dip`: none unless the sidebar is
// docked, expanded and at rest (`docked`), and never so far that less than
// kSidebarPushMinPageVisibleDip of the page stays inside a client area
// `client_width_dip` wide beside a strip `strip_width_dip` wide.
constexpr int ClampSidebarPushDip(int extra_dip,
                                  int client_width_dip,
                                  int strip_width_dip,
                                  bool docked) {
  if (!docked || extra_dip <= 0 || client_width_dip <= 0 ||
      strip_width_dip <= 0) {
    return 0;
  }
  const int room =
      client_width_dip - strip_width_dip - kSidebarPushMinPageVisibleDip;
  return std::clamp(extra_dip, 0, std::max(0, room));
}

// One push on its way: from what was shown when it was asked to what was
// asked. A new ask while it moves starts from where the page is.
struct SidebarPushMove {
  int from_dip = 0;
  int to_dip = 0;

  // Whether any of it shows or is still asked for.
  constexpr bool active(double progress) const {
    return to_dip > 0 || shown_dip(progress) > 0;
  }

  // What shows at `progress` (0 at the ask, 1 once there).
  constexpr int shown_dip(double progress) const {
    const double p = progress < 0.0 ? 0.0 : (progress > 1.0 ? 1.0 : progress);
    const double v = from_dip + (to_dip - from_dip) * p;
    return static_cast<int>(v + 0.5);
  }

  // Asks for `extra_dip` from what shows at `progress`. False when that is
  // what is asked already.
  constexpr bool Retarget(int extra_dip, double progress) {
    const int asked = std::clamp(extra_dip, 0, kSidebarPushMaxAskDip);
    if (asked == to_dip) {
      return false;
    }
    from_dip = shown_dip(progress);
    to_dip = asked;
    return true;
  }
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_PUSH_POLICY_H_
