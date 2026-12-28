#include "chrome/browser/ui/zan/zan_window_backdrop_policy.h"

#include <cstdlib>
#include <iostream>
#include <optional>

namespace {

int g_checks = 0;

void Check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "WINDOW_BACKDROP_POLICY_FAIL: " << msg << "\n";
    std::exit(1);
  }
}

zan::WindowBackdropInput EligibleInput() {
  return zan::WindowBackdropInput{
      .shell_enabled = true,
      .is_normal = true,
      .is_fullscreen = false,
      .is_off_the_record = false,
      .is_member = false,
      .os_supported = true,
      .reduce_transparency = false,
      .software_renderer = false,
  };
}

}  // namespace

int main() {
  // 1. Default-constructed input is opaque (safe default).
  Check(!zan::ResolveWindowBackdropTranslucent(zan::WindowBackdropInput{}),
        "default input must resolve to opaque");

  // 2. All prerequisites satisfied -> translucent.
  Check(zan::ResolveWindowBackdropTranslucent(EligibleInput()),
        "eligible normal windowed browser must be translucent");

  // 3. Each individual disqualifier forces opaque fallback.
  {
    auto in = EligibleInput();
    in.shell_enabled = false;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "shell disabled forces opaque");
  }
  {
    auto in = EligibleInput();
    in.is_normal = false;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "non-normal browser window forces opaque");
  }
  {
    auto in = EligibleInput();
    in.is_fullscreen = true;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "fullscreen forces opaque");
  }
  {
    auto in = EligibleInput();
    in.is_off_the_record = true;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "off-the-record/private window forces opaque");
  }
  {
    auto in = EligibleInput();
    in.is_member = true;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "Route D member browser forces opaque");
  }
  {
    auto in = EligibleInput();
    in.os_supported = false;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "unsupported OS forces opaque");
  }
  {
    auto in = EligibleInput();
    in.reduce_transparency = true;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "reduce transparency forces opaque");
  }
  {
    auto in = EligibleInput();
    in.software_renderer = true;
    Check(!zan::ResolveWindowBackdropTranslucent(in),
          "software renderer (WARP/disabled GPU) forces opaque");
  }

  // 4. Appearance resolution for forced light/dark Space vs system auto.
  Check(zan::ResolveBackdropAppearance(std::nullopt) ==
            zan::BackdropAppearance::kAuto,
        "unset forced_dark resolves to kAuto");
  Check(zan::ResolveBackdropAppearance(false) ==
            zan::BackdropAppearance::kLight,
        "forced_dark=false resolves to kLight");
  Check(zan::ResolveBackdropAppearance(true) ==
            zan::BackdropAppearance::kDark,
        "forced_dark=true resolves to kDark");

  std::cout << "WINDOW_BACKDROP_POLICY_TEST_PASS checks=" << g_checks << "\n";
  return 0;
}
