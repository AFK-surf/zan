// Offline C++20 unit test for the Google-only context menu filter policy
// (`zan_context_menu_filter_policy.h`): which command ids are hidden and how
// separators collapse once they are.
// Evidence tier: Mock host (ids mirror Real Chromium 160 chrome_command_ids.h;
// zan_context_menu_filter.cc static_asserts them against the real macros).

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "chrome/browser/ui/zan/zan_context_menu_filter_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "CONTEXT_MENU_FILTER_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

constexpr zan::ContextMenuEntry kItem{.is_separator = false, .visible = true};
constexpr zan::ContextMenuEntry kHidden{.is_separator = false,
                                        .visible = false};
constexpr zan::ContextMenuEntry kSep{.is_separator = true, .visible = true};
constexpr zan::ContextMenuEntry kHiddenSep{.is_separator = true,
                                           .visible = false};

bool Collapses(const std::vector<zan::ContextMenuEntry>& in,
               const std::vector<bool>& expected) {
  return zan::CollapseContextMenuSeparators(in) == expected;
}

void TestHiddenIds() {
  const int hidden[] = {54034, 50174, 50127, 50134, 50234, 50235, 50128,
                        57309, 50183, 50184, 50240, 35016, 51040, 51041,
                        51042, 51043, 51044, 51045, 51046, 57315, 35011};
  for (int id : hidden) {
    Check(zan::IsGoogleOnlyContextMenuCommand(id), "Google-only id hidden");
  }
  // Google Lens search entries stay hidden, while non-Google default search
  // provider entries stay visible.
  Check(zan::IsGoogleOnlyContextMenuCommand(50174), "Lens region search hidden");
  Check(zan::IsGoogleOnlyContextMenuCommand(50127), "Lens image search hidden");
  Check(zan::IsGoogleOnlyContextMenuCommand(50134),
        "Lens video frame search hidden");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50191),
        "Search Web for selection kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50124),
        "Search Web for image kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50135),
        "Search Web for video frame kept");
  // Kept entries (values from M160 chrome_command_ids.h).
  Check(!zan::IsGoogleOnlyContextMenuCommand(51034), "QR code kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(51035), "sharing submenu kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(35021), "QR generator kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50110), "Open link in Peek kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50111), "split view kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(50100), "new tab kept");
  Check(!zan::IsGoogleOnlyContextMenuCommand(51047), "past send-tab range");
  Check(!zan::IsGoogleOnlyContextMenuCommand(51039), "before send-tab range");
  Check(!zan::IsGoogleOnlyContextMenuCommand(-1), "separator id kept");
}

void TestSeparatorCollapse() {
  Check(Collapses({}, {}), "empty menu");
  Check(Collapses({kItem, kSep, kItem}, {true, true, true}),
        "separator between items kept");
  Check(Collapses({kSep, kItem}, {false, true}), "leading separator dropped");
  Check(Collapses({kItem, kSep}, {true, false}), "trailing separator dropped");
  Check(Collapses({kItem, kSep, kSep, kItem}, {true, true, false, true}),
        "adjacent separators keep the first");
  Check(Collapses({kItem, kSep, kHidden, kSep, kItem},
                  {true, true, false, false, true}),
        "separators around a hidden item collapse to one");
  Check(Collapses({kItem, kSep, kHidden, kHidden, kSep},
                  {true, false, false, false, false}),
        "hidden tail group leaves no trailing separator");
  Check(Collapses({kSep, kHidden, kSep, kItem}, {false, false, false, true}),
        "hidden head group leaves no leading separator");
  Check(Collapses({kHidden, kSep, kHidden}, {false, false, false}),
        "all hidden");
  Check(Collapses({kItem, kHiddenSep, kItem}, {true, false, true}),
        "already hidden separator stays hidden");
  Check(Collapses({kItem, kHiddenSep, kSep, kItem}, {true, false, true, true}),
        "visible separator after a hidden one survives");
  Check(Collapses({kHidden, kItem}, {false, true}),
        "non-separators keep their visibility");
}

}  // namespace

int main() {
  TestHiddenIds();
  TestSeparatorCollapse();
  std::printf("context_menu_filter_policy_test: PASS (%d checks)\n", g_checks);
  return 0;
}
