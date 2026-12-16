#include <cassert>
#include <iostream>
#include <string_view>

#include "chrome/browser/ui/zan/zan_context_menu_filter_policy.h"
#include "chrome/browser/ui/zan/zan_context_menu_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

int main() {
  using zan::AllowLittleZan;
  using zan::LittleZanSource;
  using zan::LittleZanSpaceMatches;

  static_assert(zan::LittleZanInsets(82, false) == std::pair{82, 0});
  static_assert(zan::LittleZanInsets(82, true) == std::pair{0, 82});
  static_assert(zan::ValidLittleZanMenu(true, 128));
  static_assert(zan::ValidLittleZanMenu(true, 284));
  static_assert(zan::ValidLittleZanMenu(false, 0));
  static_assert(!zan::ValidLittleZanMenu(true, 0));
  static_assert(!zan::ValidLittleZanMenu(true, 285));
  static_assert(!zan::ValidLittleZanMenu(false, 1));
  static_assert(!zan::ValidLittleZanMenu(false, -1));
  static_assert(zan::kLittleZanCommandId == 50114);
  static_assert(!zan::IsGoogleOnlyContextMenuCommand(zan::kLittleZanCommandId));
  assert(zan::GlyphForContextMenuCommand(zan::kLittleZanCommandId) == "zap");
  assert(zan::GlyphForContextMenuCommand(50110) == "eye");
  assert(zan::GlyphForContextMenuCommand(50111).empty());

  for (auto scheme : {"http", "https"}) {
    for (bool enabled : {false, true}) {
      assert(AllowLittleZan(scheme, LittleZanSource::kMenu, enabled));
      assert(AllowLittleZan(scheme, LittleZanSource::kExternal, enabled) ==
             enabled);
      assert(!AllowLittleZan(scheme, LittleZanSource::kIndirect, enabled));
    }
  }
  for (auto scheme : {"", "file", "chrome", "data", "javascript", "mailto",
                      "blob", "chrome-extension", "httpsx"}) {
    assert(!AllowLittleZan(scheme, LittleZanSource::kMenu, true));
    assert(!AllowLittleZan(scheme, LittleZanSource::kExternal, true));
  }

  assert(LittleZanSpaceMatches("Default", "", "legacy"));
  assert(!LittleZanSpaceMatches("Profile 2", "", "legacy"));
  assert(!LittleZanSpaceMatches("Default", "Profile 2", "work"));
  assert(LittleZanSpaceMatches("Profile 2", "Profile 2", "work"));
  assert(!LittleZanSpaceMatches("Profile 2", "Profile 2", ""));
  std::cout << "Little Zan routing, menu and profile isolation passed\n";
}
