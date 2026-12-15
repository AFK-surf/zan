#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

namespace {

using zan::NormalizeSpaceThemeColor;
using zan::SpaceOwner;
using zan::SpaceTheme;
using zan::SpaceThemeAccent;
using zan::SpaceThemePoint;
using zan::SpaceThemeWriteRefusal;
using zan::ValidateSpaceTheme;

SpaceTheme Valid() {
  SpaceTheme t;
  t.points = {SpaceThemePoint{0.1, 0.2, "#aabbcc"},
              SpaceThemePoint{0.9, 0.4, "#112233"}};
  t.mode = "auto";
  t.grain = 0.3;
  t.intensity = 0.5;
  return t;
}

void TestColors() {
  assert(NormalizeSpaceThemeColor("#aabbcc") == "#AABBCC");
  assert(NormalizeSpaceThemeColor("#A0b1C2") == "#A0B1C2");
  assert(NormalizeSpaceThemeColor("").empty());
  assert(NormalizeSpaceThemeColor("#abc").empty());
  assert(NormalizeSpaceThemeColor("aabbcc").empty());
  assert(NormalizeSpaceThemeColor("#aabbccdd").empty());
  assert(NormalizeSpaceThemeColor("#gg0000").empty());
  assert(NormalizeSpaceThemeColor("#00 000").empty());
  assert(NormalizeSpaceThemeColor(std::string("#00") + '\0' + "000").empty());
}

void TestValidTheme() {
  SpaceTheme t = Valid();
  assert(ValidateSpaceTheme(t).empty());
  assert(t.points[0].color == "#AABBCC");
  assert(SpaceThemeAccent(t) == "#AABBCC");
  for (const char* mode : {"auto", "light", "dark"}) {
    SpaceTheme m = Valid();
    m.mode = mode;
    assert(ValidateSpaceTheme(m).empty());
  }
  // The range ends themselves are kept.
  SpaceTheme edges = Valid();
  edges.points = {SpaceThemePoint{0.0, 1.0, "#000000"}};
  edges.grain = 0.0;
  edges.intensity = 1.0;
  assert(ValidateSpaceTheme(edges).empty());
  SpaceTheme three = Valid();
  three.points.push_back(SpaceThemePoint{0.5, 0.5, "#FFFFFF"});
  assert(ValidateSpaceTheme(three).empty());
}

void TestRefusedThemes() {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();

  SpaceTheme none = Valid();
  none.points.clear();
  assert(ValidateSpaceTheme(none) == "invalid_theme_points");
  SpaceTheme four = Valid();
  four.points.push_back(SpaceThemePoint{0.5, 0.5, "#FFFFFF"});
  four.points.push_back(SpaceThemePoint{0.5, 0.5, "#FFFFFF"});
  assert(ValidateSpaceTheme(four) == "invalid_theme_points");

  for (double bad : {-0.01, 1.01, nan, inf, -inf}) {
    SpaceTheme px = Valid();
    px.points[1].x = bad;
    assert(ValidateSpaceTheme(px) == "invalid_theme_point");
    SpaceTheme py = Valid();
    py.points[0].y = bad;
    assert(ValidateSpaceTheme(py) == "invalid_theme_point");
    SpaceTheme g = Valid();
    g.grain = bad;
    assert(ValidateSpaceTheme(g) == "invalid_theme_grain");
    SpaceTheme i = Valid();
    i.intensity = bad;
    assert(ValidateSpaceTheme(i) == "invalid_theme_intensity");
  }

  SpaceTheme color = Valid();
  color.points[1].color = "red";
  assert(ValidateSpaceTheme(color) == "invalid_theme_color");

  for (const char* mode : {"", "Auto", "system", "dark "}) {
    SpaceTheme m = Valid();
    m.mode = mode;
    assert(ValidateSpaceTheme(m) == "invalid_theme_mode");
  }
}

void TestWriteRefusal() {
  const std::vector<SpaceOwner> spaces = {{"sp-a", "Default"},
                                          {"sp-b", "Profile 1"}};
  assert(SpaceThemeWriteRefusal(true, "sp-a", "Default", spaces).empty());
  // Off the record and Guest windows keep no Spaces.
  assert(SpaceThemeWriteRefusal(false, "sp-a", "Default", spaces) ==
         "global_store_unavailable");
  assert(SpaceThemeWriteRefusal(true, "", "Default", spaces) == "missing_id");
  // Another Profile's Space is not this window's to theme.
  assert(SpaceThemeWriteRefusal(true, "sp-b", "Default", spaces) ==
         "space_not_found");
  // A Space another window deleted before the write is gone.
  const std::vector<SpaceOwner> after_delete = {{"sp-b", "Profile 1"}};
  assert(SpaceThemeWriteRefusal(true, "sp-a", "Default", after_delete) ==
         "space_not_found");
  assert(SpaceThemeWriteRefusal(true, "sp-a", "Default", {}) ==
         "space_not_found");
}

}  // namespace

int main() {
  TestColors();
  TestValidTheme();
  TestRefusedThemes();
  TestWriteRefusal();
  std::cout << "SPACE_THEME_POLICY_TEST_OK\n";
  return 0;
}
