#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

namespace {

using zan::NormalizeSpaceIcon;
using zan::NormalizeSpaceThemeColor;
using zan::SpaceOwner;
using zan::SpaceTheme;
using zan::SpaceThemeAccent;
using zan::SpaceThemePoint;
using zan::SpaceWriteRefusal;
using zan::ValidateSpaceEdit;
using zan::ValidateSpaceName;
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
  assert(SpaceWriteRefusal(true, "sp-a", "Default", spaces).empty());
  // Off the record and Guest windows keep no Spaces.
  assert(SpaceWriteRefusal(false, "sp-a", "Default", spaces) ==
         "global_store_unavailable");
  assert(SpaceWriteRefusal(true, "", "Default", spaces) == "missing_id");
  // Another Profile's Space is not this window's to theme.
  assert(SpaceWriteRefusal(true, "sp-b", "Default", spaces) ==
         "space_not_found");
  // A Space another window deleted before the write is gone.
  const std::vector<SpaceOwner> after_delete = {{"sp-b", "Profile 1"}};
  assert(SpaceWriteRefusal(true, "sp-a", "Default", after_delete) ==
         "space_not_found");
  assert(SpaceWriteRefusal(true, "sp-a", "Default", {}) ==
         "space_not_found");
}

void TestSpaceEdit() {
  std::string name = "\t\r Work Space \v\f\n";
  const std::string glyph = "icon:heart";
  const std::string clear;
  const std::string bad = "icon:Bad";
  assert(ValidateSpaceEdit(nullptr, nullptr) == "missing_fields");
  assert(ValidateSpaceEdit(nullptr, &glyph).empty());
  assert(ValidateSpaceEdit(nullptr, &clear).empty());
  assert(ValidateSpaceEdit(&name, &bad) == "invalid_icon");
  assert(ValidateSpaceEdit(&name, &glyph).empty());
  assert(name == "Work Space");
  name = " \r\n\t";
  assert(ValidateSpaceEdit(&name, &clear) == "missing_name");
  name.clear();
  assert(ValidateSpaceName(name) == "missing_name");
  name = "\xC0\xAF";
  assert(ValidateSpaceName(name) == "invalid_name");

  std::string limit;
  for (size_t i = 0; i < zan::kMaxSpaceNameCodePoints; ++i) {
    limit += "\xF0\x9F\x9A\x80";
  }
  name = " " + limit + "\t";
  assert(ValidateSpaceEdit(&name, nullptr).empty() && name == limit);
  name += 'a';
  assert(ValidateSpaceName(name) == "name_too_long");
}

void TestIcons() {
  // A glyph of the shell's set, and emoji (keycaps, joined sequences, flags).
  for (const char* ok : {"icon:heart", "icon:layers-2", "icon:a",
                         "\xF0\x9F\x9A\x80",                  // rocket
                         "\xE2\x9D\xA4\xEF\xB8\x8F",          // red heart + VS16
                         "1\xEF\xB8\x8F\xE2\x83\xA3",         // keycap 1
                         "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5",  // flag JP
                         "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x92\xBB"}) {
    assert(NormalizeSpaceIcon(ok) == ok);
  }
  // A family with skin tones: 11 code points, 41 bytes.
  const std::string family =
      "\xF0\x9F\x91\xA8\xF0\x9F\x8F\xBB\xE2\x80\x8D\xF0\x9F\x91\xA9\xF0\x9F\x8F"
      "\xBB\xE2\x80\x8D\xF0\x9F\x91\xA7\xF0\x9F\x8F\xBB\xE2\x80\x8D\xF0\x9F\x91"
      "\xA6\xF0\x9F\x8F\xBB";
  assert(NormalizeSpaceIcon(family) == family);

  // Not a glyph name.
  for (const char* bad : {"icon:", "icon:Heart", "icon:-a", "icon:a-",
                          "icon:a b", "icon:a/b", "icon:a_b", "icon:\xC3\xA9"}) {
    assert(NormalizeSpaceIcon(bad).empty());
  }
  assert(NormalizeSpaceIcon("icon:" + std::string(40, 'a')).size() == 45);
  assert(NormalizeSpaceIcon("icon:" + std::string(41, 'a')).empty());
  // Words, controls, spaces, bidi marks, broken or overlong UTF-8.
  for (const char* bad :
       {"", "a", "abc", "12", "\xF0\x9F\x9A\x80 ", " \xF0\x9F\x9A\x80",
        "\xF0\x9F\x9A\x80\n", "\xF0\x9F\x9A\x80\x7F", "\xC2\x85\xF0\x9F\x9A\x80",
        "\xE2\x80\xAE\xF0\x9F\x9A\x80", "\xE2\x80\x8B\xF0\x9F\x9A\x80",
        "\xE2\x80\xA8", "\xEF\xBB\xBF\xF0\x9F\x9A\x80", "\xC2\xA0",
        "\xF0\x9F\x9A", "\xF0\x9F\x9A\x80\xF0", "\x80", "\xC0\xBF",
        "\xE0\x80\xBF", "\xED\xA0\x80", "\xF4\x90\x80\x80", "\xF8\x88\x80\x80\x80"}) {
    assert(NormalizeSpaceIcon(bad).empty());
  }
  assert(NormalizeSpaceIcon(std::string("\xF0\x9F\x9A\x80\0", 5)).empty());
  // Only emoji: no bidi or other invisible mark alone or around one, no
  // joiner or selector alone, first, last or doubled, no words or digits.
  for (const char* bad :
       {"\xD8\x9C", "\xD8\x9C\xF0\x9F\x9A\x80", "\xE2\x80\x8D",
        "\xEF\xB8\x8F", "\xE1\x9A\x80", "\xCD\x8F", "\xF3\xA0\x80\x81",
        "\xF0\x9F\x9A\x80\xF3\xA0\x80\x81", "\xE2\x80\x8D\xF0\x9F\x9A\x80",
        "\xF0\x9F\x9A\x80\xE2\x80\x8D",
        "\xF0\x9F\x91\xA8\xE2\x80\x8D\xE2\x80\x8D\xF0\x9F\x92\xBB",
        "\xF0\x9F\x8F\xBB", "\xF0\x9F\x87\xAF", "1\xEF\xB8\x8F",
        "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C",
        "0123456789\xC3\xA9", "icon:a--b", "\xF0\x9F\x9A\x80\xF0\x9F\x9A\x80"}) {
    assert(NormalizeSpaceIcon(bad).empty());
  }
  // A black flag's tag letters (England), and a skin-toned emoji.
  const std::string england =
      "\xF0\x9F\x8F\xB4\xF3\xA0\x81\xA7\xF3\xA0\x81\xA2\xF3\xA0\x81\xA5"
      "\xF3\xA0\x81\xAE\xF3\xA0\x81\xA7\xF3\xA0\x81\xBF";
  assert(NormalizeSpaceIcon(england) == england);
  assert(!NormalizeSpaceIcon("\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD").empty());
  // At most 16 code points: five white flags (with U+FE0F) and a fire, joined.
  const std::string flag = "\xF0\x9F\x8F\xB3\xEF\xB8\x8F";
  const std::string zwj = "\xE2\x80\x8D";
  std::string sixteen = flag;
  for (int k = 0; k < 4; ++k) {
    sixteen += zwj + flag;
  }
  sixteen += zwj + "\xF0\x9F\x94\xA5";
  assert(NormalizeSpaceIcon(sixteen) == sixteen);
  assert(NormalizeSpaceIcon(sixteen + "\xEF\xB8\x8F").empty());
}

}  // namespace

int main() {
  TestColors();
  TestValidTheme();
  TestRefusedThemes();
  TestWriteRefusal();
  TestSpaceEdit();
  TestIcons();
  std::cout << "SPACE_THEME_POLICY_TEST_OK\n";
  return 0;
}
