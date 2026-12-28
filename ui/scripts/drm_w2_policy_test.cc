#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_controller.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#undef min
#undef max
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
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
  CHECK(ParseDrmPromptChoice("always_for_site") ==
        DrmPromptChoice::kAlwaysForSite);
  CHECK(ParseDrmPromptChoice("alwaysForSite") ==
        DrmPromptChoice::kAlwaysForSite);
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

void TestLazyWinDrmAvailability() {
  CHECK(!zan::IsWinDrmInvarCandidateAvailable(false, false, false, false));
  CHECK(!zan::IsWinDrmInvarCandidateAvailable(false, true, true, true));
  CHECK(zan::IsWinDrmInvarCandidateAvailable(true, false, false, false));
  CHECK(!zan::IsWinDrmInvarCandidateAvailable(true, true, false, false));
  CHECK(!zan::IsWinDrmInvarCandidateAvailable(true, true, true, false));
  CHECK(!zan::IsWinDrmInvarCandidateAvailable(true, true, false, true));
  CHECK(zan::IsWinDrmInvarCandidateAvailable(true, true, true, true));
}

void TestPinnedRowCustomTitlePreservedInContainer() {
  const auto normal = zan::ResolveDrmPinnedPageSource(
      false, "https://netflix.com/watch/1", "Show Title",
      "https://netflix.com/browse", "Chromium Browse");
  CHECK(normal.url == "https://netflix.com/browse");
  CHECK(normal.title == "Chromium Browse");
  CHECK(!normal.has_container_title);

  const auto at_pin = zan::ResolveDrmPinnedPageSource(
      true, "https://www.netflix.com/browse", "Home - Netflix",
      "https://www.netflix.com/parked", "Parked");
  CHECK(at_pin.url == "https://www.netflix.com/browse");
  CHECK(at_pin.title == "Home - Netflix");
  CHECK(at_pin.has_container_title);
  CHECK(zan::PinnedRowTitle("My Cinema", "Netflix", at_pin.title,
                            at_pin.url == "https://www.netflix.com/browse",
                            at_pin.has_container_title) == "My Cinema");
  CHECK(zan::PinnedRowTitle("", "Netflix", at_pin.title,
                            at_pin.url == "https://www.netflix.com/browse",
                            at_pin.has_container_title) == "Home - Netflix");

  // Full merge -> pinned-row chain when DRM container is at the pinned URL but
  // has not reported a title yet: MergeDrmTabDisplayFields keeps Chromium's
  // "Parked" title on the snapshot, yet ResolveDrmPinnedPageSource reads raw
  // `ds.title` (`""`) so `has_container_title` stays false and PinnedRowTitle
  // falls back to saved `"Netflix"` rather than displaying `"Parked"`.
  {
    zan::DrmEffectiveTabFields chromium;
    chromium.url = "https://www.netflix.com/parked";
    chromium.title = "Parked";
    zan::DrmDisplaySnapshot ds;
    ds.in_container = true;
    ds.url = "https://www.netflix.com/browse";
    ds.title = "";
    const auto merged = zan::MergeDrmTabDisplayFields(chromium, ds, false);
    CHECK(merged.url == "https://www.netflix.com/browse");
    CHECK(merged.title == "Parked");
    const auto src = zan::ResolveDrmPinnedPageSource(
        ds.in_container, ds.url, ds.title, chromium.url, chromium.title);
    CHECK(src.url == "https://www.netflix.com/browse");
    CHECK(src.title == "Parked");
    CHECK(!src.has_container_title);
    CHECK(zan::PinnedRowTitle("", "Netflix", src.title,
                              src.url == "https://www.netflix.com/browse",
                              src.has_container_title) == "Netflix");
    // Whitespace-only container title also falls back to saved pin title.
    const auto blank_src = zan::ResolveDrmPinnedPageSource(
        true, ds.url, "  \t ", chromium.url, chromium.title);
    CHECK(!blank_src.has_container_title);
    CHECK(zan::PinnedRowTitle("", "Netflix", blank_src.title, true,
                              blank_src.has_container_title) == "Netflix");
  }

  const auto away = zan::ResolveDrmPinnedPageSource(
      true, "https://www.netflix.com/watch/42", "Episode 1 - Netflix",
      "https://www.netflix.com/browse", "Parked");
  CHECK(away.has_container_title);
  CHECK(zan::PinnedRowTitle("", "Netflix", away.title,
                            away.url == "https://www.netflix.com/browse",
                            away.has_container_title) == "Episode 1 - Netflix");
  CHECK(zan::PinnedRowTitle("My Cinema", "Netflix", away.title,
                            away.url == "https://www.netflix.com/browse",
                            away.has_container_title) == "My Cinema");

  const auto empty_fallback = zan::ResolveDrmPinnedPageSource(
      true, "", "", "https://www.netflix.com/browse", "Fallback Title");
  CHECK(empty_fallback.url == "https://www.netflix.com/browse");
  CHECK(empty_fallback.title == "Fallback Title");
  CHECK(!empty_fallback.has_container_title);
}

struct StubPromptClient final : zan::DrmTabControllerClient {
  uint64_t shown_prompt_id = 0;
  bool prompt_visible = false;

  std::unique_ptr<zan::DrmContainerHost> CreateDrmContainerHost(
      zan::DrmContainerBackend) override {
    return nullptr;
  }
  void* GetDrmNativeParentView() override { return nullptr; }
  zan::DrmContainerBounds GetDrmContainerBounds() override { return {}; }
  std::string GetDrmUserAgent(zan::DrmContainerBackend) override { return {}; }
  void DeleteDrmContainerHostSoon(
      std::unique_ptr<zan::DrmContainerHost>) override {}
  void ScheduleDrmActivationTimeout(uint64_t) override {}
  zan::DrmUrl CanonicalizeDrmUrl(std::string_view) override { return {}; }
  void SetChromiumPageParked(bool) override {}
  bool IsChromiumPageNavigating() override { return false; }
  void LoadUrlInChromium(const zan::DrmUrl&) override {}
  bool DrmPageAreaHasKeyboard() override { return false; }
  void OnDrmContainerFocusChanged(bool) override {}
  void RunDrmHostShortcut(zan::DrmHostShortcut) override {}
  void ReadProfileCookies(const zan::DrmUrl&,
                          std::function<void(zan::DrmCookieList)>) override {}
  void WriteProfileCookies(const zan::DrmUrl&,
                           const zan::DrmCookieList&,
                           const zan::DrmCookieList&) override {}
  int64_t NowUnixSec() override { return 1000; }
  void PersistDrmAutoSwitchOnEme() override {}
  void PersistDrmDenylistDomain(std::string_view) override {}
  void ShowDrmPrompt(const zan::DrmPromptRequest& request) override {
    shown_prompt_id = request.prompt_id;
    prompt_visible = true;
  }
  void HideDrmPrompt() override { prompt_visible = false; }
  void OnDrmDisplayStateChanged() override {}
};

void TestPromptDecisionAcceptanceReturn() {
  StubPromptClient client;
  zan::DrmRoutingConfig cfg;
  cfg.auto_switch_dedicated_domains = false;
  cfg.auto_switch_on_demand_eme = false;
  zan::DrmTabController ctrl(&client, zan::DrmPlatform::kWindows, true, false,
                             "p1", cfg, true);
  CHECK(!ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession, 0));
  CHECK(!ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession, 1));

  zan::DrmUrl url;
  url.scheme = "https";
  url.host = "www.youtube.com";
  url.path = "/watch";
  url.query = "v=1";
  url.spec = "https://www.youtube.com/watch?v=1";
  ctrl.OnChromiumNavigationCommitted(url, zan::DrmNavigationSource::kBrowser);
  ctrl.OnEmePlaybackFailure(ctrl.navigation_serial());
  const uint64_t pid = client.shown_prompt_id;
  CHECK(client.prompt_visible && pid > 0);

  CHECK(!ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession, 0));
  CHECK(!ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession,
                               pid + 99));
  CHECK(client.prompt_visible);

  CHECK(ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession, pid));
  CHECK(!client.prompt_visible);
  CHECK(!ctrl.OnPromptDecision(zan::DrmPromptChoice::kDismissForSession, pid));
}

}  // namespace

int main() {
  TestShortcutMapping();
  TestPromptChoiceAndIdParsing();
  TestBackendUnsupportedMask();
  TestMergeDisplayFields();
  TestRuntimeCapabilityGate();
  TestWindowDetachDoesNotPoisonStateMachine();
  TestLazyWinDrmAvailability();
  TestPinnedRowCustomTitlePreservedInContainer();
  TestPromptDecisionAcceptanceReturn();
  if (g_failed != 0) {
    std::fprintf(stderr, "DRM_W2_POLICY_FAIL failed=%d/%d\n", g_failed,
                 g_checks);
    return 1;
  }
  std::printf("DRM_W2_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
