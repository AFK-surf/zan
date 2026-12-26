#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_WIRING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_WIRING_POLICY_H_

#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_tab_controller.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_state.h"

#if defined(__has_include) && __has_include("base/memory/raw_ptr_exclusion.h")
#include "base/memory/raw_ptr_exclusion.h"
#endif
#ifndef RAW_PTR_EXCLUSION
#define RAW_PTR_EXCLUSION
#endif

namespace zan {

// Pure C++20 wiring policy for Mixed DRM Tabs (docs/mixed-drm-tab.md).
// Free of bare std::min/std::max; conditionally includes Chromium's
// base/memory/raw_ptr_exclusion.h when compiled inside Chromium.

// 1. In-flight primary main-frame navigation & leaving-load tracker.
class DrmInFlightNavTracker {
 public:
  class ScopedLeavingLoad {
   public:
    explicit ScopedLeavingLoad(DrmInFlightNavTracker* tracker)
        : tracker_(tracker) { if (tracker_) tracker_->BeginLeavingLoad(); }
    ScopedLeavingLoad(const ScopedLeavingLoad&) = delete;
    ScopedLeavingLoad& operator=(const ScopedLeavingLoad&) = delete;
    ~ScopedLeavingLoad() { if (tracker_) tracker_->EndLeavingLoad(); }
   private:
    RAW_PTR_EXCLUSION DrmInFlightNavTracker* const tracker_;
  };

  void BeginLeavingLoad() {
    if (leaving_scope_depth_ == 0) leaving_claimed_in_scope_ = false;
    ++leaving_scope_depth_;
  }
  void EndLeavingLoad() {
    if (leaving_scope_depth_ > 0 && --leaving_scope_depth_ == 0)
      leaving_claimed_in_scope_ = false;
  }
  // LoadURLWithParams may fire DidStartNavigation synchronously inside
  // ScopedLeavingLoad (or asynchronously after beforeunload, where the caller
  // marks the returned handle via MarkLeavingLoad); claim the first in scope.
  void OnNavigationStarted(uint64_t nav_id) {
    in_flight_.insert(nav_id);
    if (leaving_scope_depth_ > 0 && !leaving_claimed_in_scope_) {
      leaving_loads_.insert(nav_id);
      leaving_claimed_in_scope_ = true;
    }
  }
  // Records a leaving load ID without inserting into in_flight_. If
  // beforeunload cancels the request before DidStartNavigation, in_flight_
  // never wedges; ZanDrmTabHelper tracks the pending handle via WeakPtr.
  void MarkLeavingLoad(uint64_t nav_id) { leaving_loads_.insert(nav_id); }
  bool IsNavigating() const { return !in_flight_.empty(); }
  bool IsLeavingLoad(uint64_t nav_id) const {
    return leaving_loads_.count(nav_id) > 0;
  }
  // Never report renderer-initiated, history, reload, restore, or leaving-load
  // navigations as new user requests to the container.
  bool ShouldThrottleAskController(uint64_t nav_id,
                                   bool is_renderer_initiated,
                                   bool is_history,
                                   bool is_reload,
                                   bool is_restore) const {
    if (is_renderer_initiated || is_history || is_reload || is_restore)
      return false;
    return leaving_loads_.count(nav_id) == 0;
  }
  // Marked leaving loads report kBrowser so DrmTabController pairs them with
  // leaving_load_sent_ into kLeavingLoad.
  DrmNavigationSource ClassifyCommittedNavigation(uint64_t nav_id,
                                                  bool is_renderer_initiated,
                                                  bool has_user_gesture) {
    const bool was_leaving = leaving_loads_.erase(nav_id) > 0;
    in_flight_.erase(nav_id);
    if (was_leaving) return DrmNavigationSource::kBrowser;
    return (is_renderer_initiated && !has_user_gesture)
               ? DrmNavigationSource::kPage
               : DrmNavigationSource::kBrowser;
  }
  void OnNavigationFinished(uint64_t nav_id) {
    in_flight_.erase(nav_id);
    leaving_loads_.erase(nav_id);
  }
  void Reset() {
    in_flight_.clear();
    leaving_loads_.clear();
    leaving_scope_depth_ = 0;
    leaving_claimed_in_scope_ = false;
  }

 private:
  std::set<uint64_t> in_flight_;
  std::set<uint64_t> leaving_loads_;
  int leaving_scope_depth_ = 0;
  bool leaving_claimed_in_scope_ = false;
};

// 2. Cross-site leaving-load request plan (SameSite=Strict safe).
struct DrmLeavingLoadPlan {
  bool valid = false;
  std::string target_spec;
  bool is_renderer_initiated = true;
  bool has_user_gesture = false;
  std::string initiator_spec;  // Empty => opaque initiator origin.
  bool operator==(const DrmLeavingLoadPlan&) const = default;
};
inline DrmLeavingLoadPlan PlanDrmLeavingLoad(const DrmUrl& target,
                                             const DrmUrl& leaving_from) {
  DrmLeavingLoadPlan plan;
  plan.valid = !target.spec.empty() &&
               (target.scheme == "https" || target.scheme == "http");
  if (!plan.valid) return plan;
  plan.target_spec = target.spec;
  plan.is_renderer_initiated = true;
  plan.has_user_gesture = false;
  plan.initiator_spec =
      leaving_from.is_https() ? leaving_from.spec : std::string();
  return plan;
}
// 3. Parked-page mute vs. user mute reconciliation.
struct DrmParkMuteAction {
  bool apply_chromium_mute = false;
  bool chromium_muted = false;
  bool stop_and_suspend = false;
  bool operator==(const DrmParkMuteAction&) const = default;
};
struct DrmMuteEventAction {
  bool forward_to_controller = false;
  bool controller_muted = false;
  bool reassert_park_mute = false;
  bool operator==(const DrmMuteEventAction&) const = default;
};
class DrmParkingMuteState {
 public:
  class ScopedApply {
   public:
    explicit ScopedApply(DrmParkingMuteState* state) : state_(state) {
      if (state_) state_->BeginApplyingParkMute();
    }
    ScopedApply(const ScopedApply&) = delete;
    ScopedApply& operator=(const ScopedApply&) = delete;
    ~ScopedApply() { if (state_) state_->EndApplyingParkMute(); }
   private:
    RAW_PTR_EXCLUSION DrmParkingMuteState* const state_;
  };
  explicit DrmParkingMuteState(bool initial_user_muted = false)
      : user_muted_(initial_user_muted) {}
  bool parked() const { return parked_; }
  bool user_muted() const { return user_muted_; }
  bool applying_park_mute() const { return apply_depth_ > 0; }
  void BeginApplyingParkMute() { ++apply_depth_; }
  void EndApplyingParkMute() { if (apply_depth_ > 0) --apply_depth_; }
  DrmParkMuteAction SetParked(bool parked) {
    if (parked == parked_) return DrmParkMuteAction{};
    parked_ = parked;
    if (parked_) return {true, true, true};
    return {true, user_muted_, false};
  }
  DrmMuteEventAction OnChromiumMuteChanged(bool muted) {
    if (apply_depth_ > 0) return DrmMuteEventAction{};
    user_muted_ = muted;
    return {true, muted, parked_ && !muted};
  }
  void SetUserMutedWhileParked(bool muted) { user_muted_ = muted; }
 private:
  bool parked_ = false;
  bool user_muted_ = false;
  int apply_depth_ = 0;
};
// 4. Fail-closed Profile storage id normalization.
inline std::string DrmProfileIdFromKey(bool is_otr, std::string_view raw_key) {
  if (is_otr || raw_key.empty()) return {};
  bool has_non_space = false;
  for (const char c : raw_key) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte < 0x20 || byte == 0x7f) return {};
    if (byte > 0x20) has_non_space = true;
  }
  return has_non_space ? std::string(raw_key) : std::string();
}
// 5. Chromium cookie raw fields <-> DrmCookieRecord bidirectional conversion.
struct DrmRawCookieFields {
  std::string name;
  std::string value;
  std::string raw_domain;
  std::string path = "/";
  bool is_persistent = false;
  int64_t expires_unix_sec = 0;
  bool secure = false;
  bool http_only = false;
  DrmSameSite same_site = DrmSameSite::kUnspecified;
  bool has_partition = false;
  std::string partition_scheme;
  std::string partition_registrable_domain;
  bool partition_cross_site_ancestor = false;
  bool partition_is_opaque = false;
  bool operator==(const DrmRawCookieFields&) const = default;
};

inline std::optional<DrmCookieRecord> DrmCookieFromChromiumFields(
    const DrmRawCookieFields& raw) {
  if (raw.name.empty() || raw.raw_domain.empty() || raw.path.empty() ||
      raw.path.front() != '/')
    return std::nullopt;
  const bool had_leading_dot = raw.raw_domain.front() == '.';
  const std::string_view domain_view =
      had_leading_dot ? std::string_view(raw.raw_domain).substr(1)
                      : std::string_view(raw.raw_domain);
  if (!IsCanonicalDrmDomain(domain_view)) return std::nullopt;
  if (raw.is_persistent && raw.expires_unix_sec <= 0) return std::nullopt;
  DrmCookieRecord out;
  out.name = raw.name;
  out.value = raw.value;
  out.domain = std::string(domain_view);
  out.path = raw.path;
  out.secure = raw.secure;
  out.http_only = raw.http_only;
  out.same_site = raw.same_site;
  out.expires_unix_sec = raw.is_persistent ? raw.expires_unix_sec : 0;
  out.host_only = !had_leading_dot;
  if (raw.has_partition) {
    if (raw.partition_is_opaque || raw.partition_scheme != "https" ||
        !IsCanonicalDrmDomain(raw.partition_registrable_domain))
      return std::nullopt;
    out.partition_site = raw.partition_registrable_domain;
    out.partition_cross_site_ancestor = raw.partition_cross_site_ancestor;
  }
  return IsWellFormedDrmCookie(out) ? std::optional<DrmCookieRecord>(out)
                                    : std::nullopt;
}

inline std::optional<DrmRawCookieFields> DrmChromiumFieldsFromCookie(
    const DrmCookieRecord& cookie) {
  if (cookie.name.empty() || cookie.expires_unix_sec < 0 ||
      !IsWellFormedDrmCookie(cookie))
    return std::nullopt;
  DrmRawCookieFields raw;
  raw.name = cookie.name;
  raw.value = cookie.value;
  raw.raw_domain = cookie.host_only ? cookie.domain : ("." + cookie.domain);
  raw.path = cookie.path;
  raw.is_persistent = cookie.expires_unix_sec > 0;
  raw.expires_unix_sec = raw.is_persistent ? cookie.expires_unix_sec : 0;
  raw.secure = cookie.secure;
  raw.http_only = cookie.http_only;
  raw.same_site = cookie.same_site;
  if (!cookie.partition_site.empty()) {
    raw.has_partition = true;
    raw.partition_scheme = "https";
    raw.partition_registrable_domain = cookie.partition_site;
    raw.partition_cross_site_ancestor = cookie.partition_cross_site_ancestor;
    raw.partition_is_opaque = false;
  }
  return raw;
}

inline bool DrmCookieMatchesAny(const DrmCookieRecord& candidate,
                                const DrmCookieList& gone) {
  for (const DrmCookieRecord& item : gone)
    if (IsSameDrmCookie(candidate, item)) return true;
  return false;
}

// 6. Pion/Invar display snapshot projection.
inline constexpr std::string_view DrmBackendName(DrmContainerBackend backend) {
  switch (backend) {
    case DrmContainerBackend::kChromiumNative: return "chromium";
    case DrmContainerBackend::kWebKitFairPlay: return "webkit-fairplay";
    case DrmContainerBackend::kWebView2: return "webview2";
  }
  return "chromium";
}
inline constexpr std::string_view DrmFallbackReasonName(
    DrmFallbackReason reason) {
  switch (reason) {
    case DrmFallbackReason::kNone: return "none";
    case DrmFallbackReason::kUserRequested: return "user-requested";
    case DrmFallbackReason::kNavigatedAway: return "navigated-away";
    case DrmFallbackReason::kContainerKeptLeaving:
      return "container-kept-leaving";
    case DrmFallbackReason::kContainerCrashed: return "container-crashed";
    case DrmFallbackReason::kActivationFailed: return "activation-failed";
    case DrmFallbackReason::kPolicyDisabled: return "policy-disabled";
    case DrmFallbackReason::kPlatformUnsupported: return "platform-unsupported";
    case DrmFallbackReason::kTabClosed: return "tab-closed";
    case DrmFallbackReason::kPromptDismissed: return "prompt-dismissed";
  }
  return "none";
}
struct DrmDisplaySnapshot {
  bool activating = false;
  bool in_container = false;
  std::string backend = "chromium";
  std::string fallback_reason = "none";
  std::string url;
  std::string title;
  std::string favicon_url;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool is_loading = false;
  bool is_audible = false;
  bool has_prompt = false;
  uint64_t prompt_id = 0;
  std::string prompt_backend = "chromium";
  std::string prompt_url;
  bool can_reenter = false;
  std::string remembered;
  bool operator==(const DrmDisplaySnapshot&) const = default;
};
inline DrmDisplaySnapshot BuildDrmDisplaySnapshot(
    const DrmTabDisplayState& display,
    const std::optional<DrmPromptRequest>& prompt) {
  DrmDisplaySnapshot snap;
  snap.activating = display.activating;
  snap.in_container = display.in_container;
  snap.backend = std::string(DrmBackendName(display.backend));
  snap.fallback_reason =
      std::string(DrmFallbackReasonName(display.last_fallback_reason));
  snap.url = display.navigation.url;
  snap.title = display.navigation.title;
  snap.favicon_url = display.navigation.favicon_url;
  snap.can_go_back = display.navigation.can_go_back;
  snap.can_go_forward = display.navigation.can_go_forward;
  snap.is_loading = display.navigation.is_loading;
  snap.is_audible = display.navigation.is_audible;
  snap.can_reenter = display.can_reenter;
  snap.remembered = display.remembered;
  if (prompt && prompt->prompt_id != 0) {
    snap.has_prompt = true;
    snap.prompt_id = prompt->prompt_id;
    snap.prompt_backend = std::string(DrmBackendName(prompt->backend));
    snap.prompt_url = prompt->url.spec;
  }
  return snap;
}
// Edge-triggered check for showing the DRM fallback toast: only fires when a
// tab actually drops out of an active or activating container due to a crash or
// activation failure (never on user-requested switch-back, navigation away, or
// unrelated snapshot refreshes).
inline constexpr bool ShouldEmitDrmFallbackToast(
    bool was_active_or_activating,
    bool now_active_or_activating,
    DrmFallbackReason reason) {
  if (!was_active_or_activating || now_active_or_activating) {
    return false;
  }
  return reason == DrmFallbackReason::kContainerCrashed ||
         reason == DrmFallbackReason::kActivationFailed;
}
// Resolves split-header forward action so a tab inside a container never falls
// back to Chromium forward, while outside a container it still calls
// `DrmTabGoForward` / Chromium forward cleanly.
enum class SplitHeaderForwardAction {
  kNone,
  kDrmContainer,
  kChromium,
};
inline constexpr SplitHeaderForwardAction ResolveSplitHeaderForwardAction(
    std::optional<bool> drm_can_forward,
    bool chromium_can_forward) {
  if (drm_can_forward.has_value()) {
    return *drm_can_forward ? SplitHeaderForwardAction::kDrmContainer
                            : SplitHeaderForwardAction::kNone;
  }
  return chromium_can_forward ? SplitHeaderForwardAction::kChromium
                              : SplitHeaderForwardAction::kNone;
}
// Shared URL resolution for copy-URL paths: prefers non-empty DRM container
// visible URL, otherwise visible URL, otherwise last committed URL.
inline std::string_view ResolveDrmCopyUrl(
    std::optional<std::string_view> drm_url,
    std::string_view visible_url,
    std::string_view committed_url) {
  if (drm_url.has_value() && !drm_url->empty()) {
    return *drm_url;
  }
  return !visible_url.empty() ? visible_url : committed_url;
}
inline std::optional<bool> DrmTabSnapshotCanGoBack(
    const DrmDisplaySnapshot& snap) {
  return (snap.in_container && snap.can_go_back)
             ? std::optional<bool>(true)
             : std::nullopt;
}
inline std::optional<bool> DrmTabSnapshotCanGoForward(
    const DrmDisplaySnapshot& snap) {
  return snap.in_container ? std::optional<bool>(snap.can_go_forward)
                           : std::nullopt;
}
// 7. Active-tab + window-hidden visibility tracker (OCCLUDED is not hidden).
class DrmTabShownTracker {
 public:
  DrmTabShownTracker(bool active_in_strip, bool window_hidden)
      : active_in_strip_(active_in_strip), window_hidden_(window_hidden) {}
  bool shown() const { return active_in_strip_ && !window_hidden_; }
  bool active_in_strip() const { return active_in_strip_; }
  bool window_hidden() const { return window_hidden_; }
  std::optional<bool> SetActiveInStrip(bool active) {
    const bool before = shown();
    active_in_strip_ = active;
    const bool after = shown();
    return after != before ? std::optional<bool>(after) : std::nullopt;
  }
  std::optional<bool> SetVisibilityHidden(bool hidden) {
    const bool before = shown();
    window_hidden_ = hidden;
    const bool after = shown();
    return after != before ? std::optional<bool>(after) : std::nullopt;
  }
 private:
  bool active_in_strip_ = false;
  bool window_hidden_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_WIRING_POLICY_H_
