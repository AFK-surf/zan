#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_top_toolbar_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

void CheckContrast(const zan::FrameThemeSpec& theme, uint32_t ink) {
  using namespace zan;
  constexpr double kStep = 0.05;
  for (int i = 0; i < 20; ++i) {
    const double left = i * kStep;
    const auto backing =
        ToolbarIconBacking(theme, ink, left, 0, left + kStep, 0.1);
    for (int j = 0; j <= 10; ++j) {
      for (int k = 0; k <= 5; ++k) {
        const auto color = EvaluateFrameThemeGradientArgb(
            theme, left + kStep * j / 10, 0.02 * k);
        const double grain = theme.paper ? kPaperGrainMaxAlpha / 255.0
                                         : theme.grain * kCustomGrainMaxAlpha *
                                               kCustomGrainPeakAlpha / 255.0;
        for (auto pixel : {color, MixArgbSrgb(color, 0xFF000000u, grain),
                           MixArgbSrgb(color, 0xFFFFFFFFu,
                                      theme.paper ? 0.0 : grain)}) {
          const auto rendered = BlendSidebarResizeBar(backing, pixel);
          assert(SidebarResizeContrast(ink, rendered) >= 4.5);
        }
      }
    }
  }
}

}  // namespace

int main() {
  using namespace zan;
  auto paper = MakeSolidFrameTheme(kPaperWarmLightArgb);
  paper.paper = true;
  auto dark = paper;
  dark.dark = true;
  auto space = MakeSolidFrameTheme(0xFF172338u);
  space.stops = {space.solid_argb, 0xFF558695u, 0xFFFFEBC1u};
  space.stop_count = 3;
  space.grain = 1.0;
  for (int leading : {78, 0}) {  // macOS traffic lights, Windows trailing buttons.
    for (int height : {0, 46, 48, 56}) {
      const int y = SidebarCaptionHeight(SidebarMode::kArc, height, leading);
      const auto shell = ComputeSidebarShellLayout(
          260, 800, y, 6, 260, 6, false, false, false, false, 0, 0);
      assert(shell.visible && shell.y == 0 && shell.h == 800);
      assert(SidebarCaptionHeight(SidebarMode::kIconRail, height, leading) ==
             (leading ? height : 0));
      assert(UseToolbarFrame(true, height > 0, false) == (height > 0));
      assert(!UseToolbarFrame(false, height > 0, false));
      assert(!UseToolbarFrame(true, height > 0, true));
    }
  }
  constexpr uint32_t kDarkIcon = 0xFF444746u;
  constexpr uint32_t kLightIcon = 0xFFE3E3E3u;
  assert(!ToolbarIconBacking(paper, kDarkIcon, 0, 0, 1, 0.1));
  assert(!ToolbarIconBacking(dark, kLightIcon, 0, 0, 1, 0.1));
  assert(ToolbarIconBacking(space, kDarkIcon, 0, 0, 0.05, 0.1));
  assert(!ToolbarIconBacking(space, kDarkIcon, 0.95, 0, 1, 0.1));
  for (const auto& theme : {paper, dark, space, MakeSolidFrameTheme(0xFF777777u),
                            MakeSolidFrameTheme(0xFF000000u),
                            MakeSolidFrameTheme(0xFFFFFFFFu)}) {
    for (auto icon : {kDarkIcon, kLightIcon, 0xFF757575u, 0xFF767676u}) {
      CheckContrast(theme, icon);
    }
  }
  std::puts("TOP_TOOLBAR_OK: shared caption row, rail clearance, native icon contrast >= 4.5");
}
