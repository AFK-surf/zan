#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(expr)                                                  \
  do {                                                               \
    ++g_checks;                                                      \
    if (!(expr)) {                                                   \
      std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr);   \
      ++g_failed;                                                    \
    }                                                                \
  } while (0)

void TestShortcutMapping() {
  using zan::DrmHostShortcut;
  using zan::DrmShortcutCommandName;
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kNone).empty());
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kCloseTab) == "closeTab");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kNewTab) == "newTab");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kFocusLocation) ==
        "focusLocation");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kReload) == "reload");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kReloadBypassCache) ==
        "reloadBypassCache");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kNextTab) == "nextTab");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kPrevTab) == "prevTab");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kZoomIn) == "zoomIn");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kZoomOut) == "zoomOut");
  CHECK(DrmShortcutCommandName(DrmHostShortcut::kZoomReset) == "zoomReset");
}

void TestPromptChoiceAndIdParsing() {
  using zan::DrmPromptChoice;
  using zan::ParseDrmPromptChoice;
  using zan::ParseDrmPromptId;

  CHECK(ParseDrmPromptChoice("this_film_only") ==
        DrmPromptChoice::kThisFilmOnly);
  CHECK(ParseDrmPromptChoice("thisFilmOnly") ==
        DrmPromptChoice::kThisFilmOnly);
  CHECK(ParseDrmPromptChoice("auto_switch") ==
        DrmPromptChoice::kAutoSwitchProtectedFilms);
  CHECK(ParseDrmPromptChoice("autoSwitchProtectedFilms") ==
        DrmPromptChoice::kAutoSwitchProtectedFilms);
  CHECK(ParseDrmPromptChoice("dismiss") ==
        DrmPromptChoice::kDismissForSession);
  CHECK(ParseDrmPromptChoice("dismissForSession") ==
        DrmPromptChoice::kDismissForSession);
  CHECK(ParseDrmPromptChoice("never_for_domain") ==
        DrmPromptChoice::kNeverForDomain);
  CHECK(ParseDrmPromptChoice("neverForDomain") ==
        DrmPromptChoice::kNeverForDomain);
  CHECK(!ParseDrmPromptChoice("").has_value());
  CHECK(!ParseDrmPromptChoice("allow_all").has_value());
  CHECK(!ParseDrmPromptChoice("THIS_FILM_ONLY").has_value());

  CHECK(ParseDrmPromptId(1.0) == 1u);
  CHECK(ParseDrmPromptId(42.0) == 42u);
  CHECK(ParseDrmPromptId(9007199254740991.0) == 9007199254740991ull);
  CHECK(!ParseDrmPromptId(0.0).has_value());
  CHECK(!ParseDrmPromptId(-1.0).has_value());
  CHECK(!ParseDrmPromptId(1.5).has_value());
  CHECK(!ParseDrmPromptId(9007199254740992.0).has_value());
  CHECK(!ParseDrmPromptId(std::numeric_limits<double>::quiet_NaN()).has_value());
  CHECK(!ParseDrmPromptId(std::numeric_limits<double>::infinity()).has_value());
}

void TestBackendUnsupportedMask() {
  using zan::DrmContainerBackend;
  using zan::DrmInvarHostUnsupportedMask;
  const auto wv2 = DrmInvarHostUnsupportedMask(DrmContainerBackend::kWebView2);
  CHECK(wv2.has_value() && *wv2 == 0u);
  // macOS mounts via libzan_remote.dylib (ZanWebViewApi), not ZanInvarLoader.
  CHECK(!DrmInvarHostUnsupportedMask(DrmContainerBackend::kWebKitFairPlay)
             .has_value());
  CHECK(!DrmInvarHostUnsupportedMask(DrmContainerBackend::kChromiumNative)
             .has_value());
}

void TestMergeDisplayFields() {
  zan::DrmEffectiveTabFields chromium;
  chromium.url = "https://www.netflix.com/browse";
  chromium.title = "Netflix (Parked)";
  chromium.favicon_url = "https://www.netflix.com/favicon.ico";
  chromium.can_go_back = true;
  chromium.can_go_forward = true;
  chromium.is_loading = true;
  chromium.audible = false;
  chromium.muted = true;  // Parked Chromium WebContents is force-muted.

  // 1a. Idle (neither in_container nor activating) -> Chromium owns verbatim.
  zan::DrmDisplaySnapshot idle;
  idle.in_container = false;
  idle.activating = false;
  idle.url = "https://www.netflix.com/watch/1";
  idle.title = "Episode 1";
  idle.is_audible = true;
  CHECK(zan::MergeDrmTabDisplayFields(chromium, idle, false) == chromium);

  // 1b. Activating -> Chromium URL/title/nav stay verbatim, but parked Chromium
  // mute must not leak; user_muted wins.
  zan::DrmDisplaySnapshot activating = idle;
  activating.activating = true;
  const auto act_unmuted =
      zan::MergeDrmTabDisplayFields(chromium, activating, false);
  CHECK(act_unmuted.url == chromium.url);
  CHECK(act_unmuted.title == chromium.title);
  CHECK(act_unmuted.can_go_back == chromium.can_go_back);
  CHECK(act_unmuted.can_go_forward == chromium.can_go_forward);
  CHECK(act_unmuted.is_loading == chromium.is_loading);
  CHECK(!act_unmuted.muted);
  CHECK(zan::MergeDrmTabDisplayFields(chromium, activating, true).muted);

  // 2. In container -> container owns nav/media and user_muted wins over parked mute.
  zan::DrmDisplaySnapshot active;
  active.in_container = true;
  active.url = "https://www.netflix.com/watch/42";
  active.title = "Episode 42";
  active.favicon_url = "https://assets.nflxext.com/icon.png";
  active.can_go_back = false;
  active.can_go_forward = true;
  active.is_loading = false;
  active.is_audible = true;
  const auto merged = zan::MergeDrmTabDisplayFields(chromium, active, false);
  CHECK(merged.url == "https://www.netflix.com/watch/42");
  CHECK(merged.title == "Episode 42");
  CHECK(merged.favicon_url == "https://assets.nflxext.com/icon.png");
  CHECK(merged.can_go_back);
  CHECK(merged.can_go_forward);
  CHECK(!merged.is_loading);
  CHECK(merged.audible);
  CHECK(!merged.muted);

  // Both container and Chromium lack back history -> can_go_back is false.
  zan::DrmEffectiveTabFields no_back = chromium;
  no_back.can_go_back = false;
  CHECK(!zan::MergeDrmTabDisplayFields(no_back, active, false).can_go_back);

  // Container can go back while Chromium cannot -> merged can_go_back is true.
  zan::DrmDisplaySnapshot container_back = active;
  container_back.can_go_back = true;
  CHECK(zan::MergeDrmTabDisplayFields(no_back, container_back, false)
            .can_go_back);

  // User explicitly muted -> muted is true.
  CHECK(zan::MergeDrmTabDisplayFields(chromium, active, true).muted);

  // Empty container url/title/favicon fall back to Chromium values; forward false
  // overrides Chromium's parked forward history.
  zan::DrmDisplaySnapshot sparse;
  sparse.in_container = true;
  sparse.can_go_back = true;
  sparse.can_go_forward = false;
  sparse.is_loading = true;
  sparse.is_audible = false;
  const auto sm = zan::MergeDrmTabDisplayFields(chromium, sparse, false);
  CHECK(sm.url == chromium.url);
  CHECK(sm.title == chromium.title);
  CHECK(sm.favicon_url == chromium.favicon_url);
  CHECK(sm.can_go_back);
  CHECK(!sm.can_go_forward);
  CHECK(sm.is_loading);
  CHECK(!sm.audible);
  CHECK(!sm.muted);
}

void TestRuntimeCapabilityGate() {
  CHECK(zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DRM_CONTAINER, true, true, true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DOWNLOAD_FLIGHT, true, true, true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DRM_CONTAINER, false, true, true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DRM_CONTAINER, true, false, true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DRM_CONTAINER, true, true, false, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(
      ZAN_INVAR_CAP_DRM_CONTAINER, true, true, true, false));
}

void TestWindowDetachDoesNotPoisonStateMachine() {
  using zan::DrmFallbackReason;
  using zan::DrmPlatform;
  using zan::DrmRoutingConfig;
  using zan::DrmTabActionKind;
  using zan::DrmTabState;
  using zan::DrmTabStateMachine;
  using zan::DrmUrl;

  DrmRoutingConfig cfg;
  cfg.enabled = true;
  cfg.auto_switch_dedicated_domains = true;

  DrmTabStateMachine sm(DrmPlatform::kWindows, /*system_drm_available=*/true);
  DrmUrl watch;
  watch.scheme = "https";
  watch.host = "www.netflix.com";
  watch.path = "/watch/12345";
  watch.spec = "https://www.netflix.com/watch/12345";

  // Idle tab detach is a no-op.
  CHECK(sm.OnTabDetachedFromWindow().kind == DrmTabActionKind::kNone);

  // Enter container and activate.
  const auto enter = sm.OnChromiumNavigationCommitted(watch, zan::DrmNavigationSource::kBrowser, cfg);
  CHECK(enter.kind == DrmTabActionKind::kActivateContainer);
  CHECK(sm.state() == DrmTabState::kActivating);
  CHECK(sm.OnContainerActivated(enter.generation));
  CHECK(sm.state() == DrmTabState::kSystemContainer);

  // Detach from window tears down container, loads URL in Chromium, uses kNone
  // fallback reason, and does NOT poison taken_off_.
  const auto detach = sm.OnTabDetachedFromWindow();
  CHECK(detach.kind == DrmTabActionKind::kLeaveContainer);
  CHECK(detach.fallback_reason == DrmFallbackReason::kNone);
  CHECK(detach.load_in_chromium);
  CHECK(detach.target_url.spec == watch.spec);
  CHECK(sm.state() == DrmTabState::kChromium);

  // Subsequent navigation to same site/film re-enters container cleanly!
  const auto reenter =
      sm.OnChromiumNavigationCommitted(watch, zan::DrmNavigationSource::kBrowser, cfg);
  CHECK(reenter.kind == DrmTabActionKind::kActivateContainer);
  CHECK(sm.state() == DrmTabState::kActivating);

  // Detach while still activating tears down without reloading Chromium.
  const auto detach_act = sm.OnTabDetachedFromWindow();
  CHECK(detach_act.kind == DrmTabActionKind::kLeaveContainer);
  CHECK(detach_act.fallback_reason == DrmFallbackReason::kNone);
  CHECK(!detach_act.load_in_chromium);
  CHECK(sm.state() == DrmTabState::kChromium);
  CHECK(sm.OnChromiumNavigationCommitted(watch, zan::DrmNavigationSource::kBrowser, cfg).kind ==
        DrmTabActionKind::kActivateContainer);
}

}  // namespace

int main() {
  TestShortcutMapping();
  TestPromptChoiceAndIdParsing();
  TestBackendUnsupportedMask();
  TestMergeDisplayFields();
  TestRuntimeCapabilityGate();
  TestWindowDetachDoesNotPoisonStateMachine();
  if (g_failed != 0) {
    std::fprintf(stderr, "DRM_W2_POLICY_FAIL failed=%d/%d\n", g_failed,
                 g_checks);
    return 1;
  }
  std::printf("DRM_W2_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
