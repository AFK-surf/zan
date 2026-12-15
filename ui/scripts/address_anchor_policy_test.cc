#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

#include "chrome/browser/ui/zan/zan_address_anchor_policy.h"

namespace {

using zan::AddressAnchorInOverlay;
using zan::AddressAnchorRect;

constexpr AddressAnchorRect kCapsule{8, 52, 224, 36};

void TestMovesIntoOverlaySpace() {
  // A sidebar flush with the client area: the capsule stays where it is.
  auto a = AddressAnchorInOverlay(kCapsule, true, 0, 0, 240, 800);
  assert(a && a->x == 8 && a->y == 52 && a->w == 224 && a->h == 36);
  // A sidebar inset by the window's padding (or on the right): offset by it.
  a = AddressAnchorInOverlay(kCapsule, true, 6, 4, 240, 800);
  assert(a && a->x == 14 && a->y == 56 && a->w == 224 && a->h == 36);
  a = AddressAnchorInOverlay(kCapsule, true, 1040, 0, 240, 800);
  assert(a && a->x == 1048);
}

void TestNoCapsuleCenters() {
  // Not drawn (collapsed, hidden, fullscreen): centered palette.
  assert(!AddressAnchorInOverlay(kCapsule, false, 0, 0, 240, 800));
  // The sidebar reported none (top toolbar, capsule let go): w == 0.
  assert(!AddressAnchorInOverlay({0, 0, 0, 0}, true, 0, 0, 240, 800));
  assert(!AddressAnchorInOverlay({8, 52, 224, 0}, true, 0, 0, 240, 800));
}

void TestStaleOrBadReportsCenter() {
  // A report from a wider sidebar, now narrowed: no longer inside it.
  assert(!AddressAnchorInOverlay({8, 52, 324, 36}, true, 0, 0, 240, 800));
  assert(!AddressAnchorInOverlay({8, 790, 224, 36}, true, 0, 0, 240, 800));
  assert(!AddressAnchorInOverlay({-4, 52, 224, 36}, true, 0, 0, 240, 800));
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  assert(!AddressAnchorInOverlay({nan, 52, 224, 36}, true, 0, 0, 240, 800));
  assert(!AddressAnchorInOverlay({8, 52, inf, 36}, true, 0, 0, 240, 800));
  // Half a DIP of rounding at the trailing edge is still inside.
  assert(AddressAnchorInOverlay({8, 52, 232.4, 36}, true, 0, 0, 240, 800));
}

void TestWholeSidebar() {
  // The theme editor of Create a Space opens beside the whole sidebar, at once
  // and after the capsule went (reported as none): the same rectangle.
  const auto a = zan::SidebarAnchorInOverlay(true, 0, 38, 240, 762);
  assert(a && a->x == 0 && a->y == 38 && a->w == 240 && a->h == 762);
  assert(!zan::SidebarAnchorInOverlay(false, 0, 38, 240, 762));
  assert(!zan::SidebarAnchorInOverlay(true, 0, 38, 0, 762));
  assert(!zan::SidebarAnchorInOverlay(
      true, std::numeric_limits<double>::quiet_NaN(), 38, 240, 762));
}

}  // namespace

int main() {
  TestMovesIntoOverlaySpace();
  TestWholeSidebar();
  TestNoCapsuleCenters();
  TestStaleOrBadReportsCenter();
  std::cout << "address_anchor_policy_test: OK\n";
  return 0;
}
