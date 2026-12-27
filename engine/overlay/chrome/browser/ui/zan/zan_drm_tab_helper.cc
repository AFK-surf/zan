#include "chrome/browser/ui/zan/zan_drm_tab_helper.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/no_destructor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/tab_list/tab_removed_reason.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_w2_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "components/prefs/scoped_user_pref_update.h"
#include "components/tabs/public/split_tab_data.h"
#include "components/zoom/zoom_controller.h"
#include "content/public/browser/media_session.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/navigation_throttle.h"
#include "content/public/browser/navigation_throttle_registry.h"
#include "content/public/browser/reload_type.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/restore_type.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/visibility.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/zan_drm_eme_observer.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "net/cookies/canonical_cookie.h"
#include "net/cookies/cookie_access_result.h"
#include "third_party/blink/public/mojom/frame/fullscreen.mojom.h"
#include "net/cookies/cookie_constants.h"
#include "net/cookies/cookie_options.h"
#include "net/cookies/cookie_partition_key.h"
#include "net/cookies/cookie_partition_key_collection.h"
#include "net/cookies/cookie_util.h"
#include "services/network/public/mojom/cookie_manager.mojom.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "ui/base/page_transition_types.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/rect.h"
#include "url/gurl.h"
#include "url/origin.h"

#if BUILDFLAG(IS_MAC)
#include "chrome/browser/ui/zan/zan_drm_webview_host.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_mac.h"
#elif BUILDFLAG(IS_WIN)
#include <windows.h>

#include "chrome/browser/ui/views/frame/browser_view.h"
#include "chrome/browser/ui/views/frame/contents_web_view.h"
#include "chrome/browser/ui/zan/zan_drm_webview_host.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_invar_split_header.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "ui/views/widget/widget.h"
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {
namespace {

DrmTabCounters& GlobalCounters() {
  static DrmTabCounters counters;
  return counters;
}
std::map<TabStripModel*, std::unique_ptr<ZanDrmTabStripObserver>>&
DrmTabStripObservers() {
  static base::NoDestructor<
      std::map<TabStripModel*, std::unique_ptr<ZanDrmTabStripObserver>>>
      observers;
  return *observers;
}
std::vector<base::WeakPtr<ZanDrmTabHelper>>& LiveDrmTabHelpers() {
  static base::NoDestructor<std::vector<base::WeakPtr<ZanDrmTabHelper>>> helpers;
  return *helpers;
}
void BroadcastRuntimeUnavailable() {
  auto& live = LiveDrmTabHelpers();
  std::erase_if(live, [](const base::WeakPtr<ZanDrmTabHelper>& p) {
    return !p;
  });
  const std::vector<base::WeakPtr<ZanDrmTabHelper>> targets = live;
  for (const auto& weak : targets) {
    if (weak) weak->NotifyRuntimeUnavailable();
  }
}
DrmPlatform CurrentDrmPlatform() {
#if BUILDFLAG(IS_MAC)
  return DrmPlatform::kMacOS;
#elif BUILDFLAG(IS_WIN)
  return DrmPlatform::kWindows;
#elif BUILDFLAG(IS_LINUX)
  return DrmPlatform::kLinux;
#else
  return DrmPlatform::kOther;
#endif
}
DrmUrl GurlToDrmUrl(const GURL& gurl) {
  if (!gurl.is_valid()) return DrmUrl{};
  const std::string_view path = gurl.path();
  return DrmUrl{.spec = gurl.spec(),
                .scheme = std::string(gurl.scheme()),
                .host = std::string(gurl.host()),
                .path = path.empty() ? std::string("/") : std::string(path),
                .query = std::string(gurl.query())};
}
DrmSameSite FromNetSameSite(net::CookieSameSite same_site) {
  switch (same_site) {
    case net::CookieSameSite::NO_RESTRICTION: return DrmSameSite::kNone;
    case net::CookieSameSite::LAX_MODE: return DrmSameSite::kLax;
    case net::CookieSameSite::STRICT_MODE: return DrmSameSite::kStrict;
    case net::CookieSameSite::UNSPECIFIED: return DrmSameSite::kUnspecified;
  }
  return DrmSameSite::kUnspecified;
}
net::CookieSameSite ToNetSameSite(DrmSameSite same_site) {
  switch (same_site) {
    case DrmSameSite::kNone: return net::CookieSameSite::NO_RESTRICTION;
    case DrmSameSite::kLax: return net::CookieSameSite::LAX_MODE;
    case DrmSameSite::kStrict: return net::CookieSameSite::STRICT_MODE;
    case DrmSameSite::kUnspecified: return net::CookieSameSite::UNSPECIFIED;
  }
  return net::CookieSameSite::UNSPECIFIED;
}

std::optional<DrmCookieRecord> CanonicalToDrmCookie(
    const net::CanonicalCookie& cookie) {
  DrmRawCookieFields raw;
  raw.name = cookie.Name();
  raw.value = cookie.Value();
  raw.raw_domain = cookie.Domain();
  raw.path = cookie.Path();
  raw.is_persistent = cookie.IsPersistent();
  raw.expires_unix_sec =
      cookie.IsPersistent()
          ? (cookie.ExpiryDate() - base::Time::UnixEpoch()).InSeconds()
          : 0;
  raw.secure = cookie.SecureAttribute();
  raw.http_only = cookie.IsHttpOnly();
  raw.same_site = FromNetSameSite(cookie.SameSite());
  if (const auto& pk = cookie.PartitionKey()) {
    raw.has_partition = true;
    const GURL site_url = pk->site().GetURL();
    raw.partition_is_opaque = pk->site().opaque() || pk->nonce().has_value();
    raw.partition_scheme = std::string(site_url.scheme());
    raw.partition_registrable_domain =
        net::registry_controlled_domains::GetDomainAndRegistry(
            site_url,
            net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
    raw.partition_cross_site_ancestor = pk->IsThirdParty();
  }
  return DrmCookieFromChromiumFields(raw);
}
std::unique_ptr<net::CanonicalCookie> DrmToCanonicalCookie(
    const DrmCookieRecord& cookie,
    base::Time now) {
  const auto raw = DrmChromiumFieldsFromCookie(cookie);
  if (!raw) return nullptr;
  std::optional<net::CookiePartitionKey> partition_key;
  if (raw->has_partition) {
    auto parsed = net::CookiePartitionKey::FromUntrustedInput(
        "https://" + raw->partition_registrable_domain,
        raw->partition_cross_site_ancestor);
    if (!parsed.has_value()) return nullptr;
    partition_key = std::move(parsed.value());
  }
  const base::Time expiry =
      raw->is_persistent
          ? base::Time::UnixEpoch() + base::Seconds(raw->expires_unix_sec)
          : base::Time();
  return net::CanonicalCookie::FromStorage(
      raw->name, raw->value, raw->raw_domain, raw->path, now, expiry, now, now,
      raw->secure, raw->http_only, ToNetSameSite(raw->same_site),
      net::COOKIE_PRIORITY_DEFAULT, std::move(partition_key),
      net::CookieSourceScheme::kSecure, 443, net::CookieSourceType::kOther,
      net::CanonicalCookieFromStorageCallSite::kSqlitePersistentCookieStore);
}
Profile* ProfileFor(content::WebContents* wc) {
  return wc ? Profile::FromBrowserContext(wc->GetBrowserContext()) : nullptr;
}
Profile* WritableProfile(content::WebContents* wc) {
  Profile* p = ProfileFor(wc);
  return (p && !p->IsOffTheRecord() && !p->ShutdownStarted()) ? p : nullptr;
}
network::mojom::CookieManager* CookieManagerFor(Profile* p) {
  auto* part = p ? p->GetDefaultStoragePartition() : nullptr;
  return part ? part->GetCookieManagerForBrowserProcess() : nullptr;
}
void MarkInactive(content::WebContents* wc) {
  if (auto* h = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr)
    h->SetActiveInStrip(false);
}
void AppendCanonicalDomains(const PrefService* prefs,
                            const char* pref_name,
                            std::vector<std::string>& out) {
  if (!prefs || !prefs->FindPreference(pref_name)) return;
  for (const base::Value& item : prefs->GetList(pref_name)) {
    if (item.is_string() && IsCanonicalDrmDomain(item.GetString()))
      out.push_back(item.GetString());
  }
}
void AddPrefDomain(PrefService* prefs,
                   const char* pref_name,
                   std::string_view domain) {
  if (!prefs || !prefs->FindPreference(pref_name) ||
      !IsCanonicalDrmDomain(domain)) {
    return;
  }
  ScopedListPrefUpdate update(prefs, pref_name);
  const std::string entry(domain);
  for (const base::Value& existing : *update) {
    if (existing.is_string() && existing.GetString() == entry) return;
  }
  update->Append(entry);
}
void RemovePrefDomain(PrefService* prefs,
                      const char* pref_name,
                      std::string_view domain) {
  if (!prefs || !prefs->FindPreference(pref_name) ||
      !IsCanonicalDrmDomain(domain)) {
    return;
  }
  ScopedListPrefUpdate update(prefs, pref_name);
  update->EraseIf([domain](const base::Value& item) {
    return item.is_string() && item.GetString() == domain;
  });
}

class DrmNavigationThrottle final : public content::NavigationThrottle {
 public:
  explicit DrmNavigationThrottle(content::NavigationThrottleRegistry& registry)
      : content::NavigationThrottle(registry) {}
  DrmNavigationThrottle(const DrmNavigationThrottle&) = delete;
  DrmNavigationThrottle& operator=(const DrmNavigationThrottle&) = delete;
  ~DrmNavigationThrottle() override = default;

  ThrottleCheckResult WillStartRequest() override { return CheckNavigation(); }
  const char* GetNameForLogging() override {
    return "ZanDrmNavigationThrottle";
  }

 private:
  ThrottleCheckResult CheckNavigation() {
    content::NavigationHandle* handle = navigation_handle();
    if (!handle || !handle->IsInPrimaryMainFrame()) return PROCEED;
    content::WebContents* wc = handle->GetWebContents();
    auto* helper = wc ? ZanDrmTabHelper::FromWebContents(wc) : nullptr;
    if (!helper) return PROCEED;
    const uint64_t nav_id = static_cast<uint64_t>(handle->GetNavigationId());
    const bool is_reload = handle->GetReloadType() != content::ReloadType::NONE;
    const bool is_restore =
        handle->GetRestoreType() != content::RestoreType::kNotRestored;
    if (!helper->ShouldThrottleAskController(
            nav_id, handle->IsRendererInitiated(), handle->IsHistory(),
            is_reload, is_restore))
      return PROCEED;
    return helper->OnNavigationRequested(GurlToDrmUrl(handle->GetURL()))
               ? CANCEL_AND_IGNORE
               : PROCEED;
  }
};

}  // namespace

void RegisterDrmTabProfilePrefs(PrefRegistrySimple* registry) {
  if (!registry) return;
  registry->RegisterBooleanPref(kDrmTabAutoDedicatedPref, true);
  registry->RegisterBooleanPref(kDrmTabAutoEmePref, false);
  registry->RegisterListPref(kDrmTabAllowlistPref);
  registry->RegisterListPref(kDrmTabOnDemandAllowlistPref);
  registry->RegisterListPref(kDrmTabDenylistPref);
}
bool IsSystemDrmAvailable() {
#if BUILDFLAG(IS_WIN)
  if (!IsWinRemoteLoadAttempted()) return true;
  return IsDrmWebViewRuntimeReady(GetWinRemoteWebViewApi());
#elif BUILDFLAG(IS_MAC)
  if (!IsMacRemoteLoadAttempted()) return true;
  return IsDrmWebViewRuntimeReady(GetMacRemoteWebViewApi());
#else
  return false;
#endif
}
DrmRoutingConfig DrmRoutingConfigFromPrefs(Profile* profile) {
  DrmRoutingConfig cfg;
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs) return cfg;
  if (prefs->FindPreference(kDrmTabAutoDedicatedPref))
    cfg.auto_switch_dedicated_domains =
        prefs->GetBoolean(kDrmTabAutoDedicatedPref);
  if (prefs->FindPreference(kDrmTabAutoEmePref))
    cfg.auto_switch_on_demand_eme = prefs->GetBoolean(kDrmTabAutoEmePref);
  AppendCanonicalDomains(prefs, kDrmTabAllowlistPref, cfg.user_allowlist);
  AppendCanonicalDomains(prefs, kDrmTabOnDemandAllowlistPref,
                         cfg.user_on_demand_allowlist);
  AppendCanonicalDomains(prefs, kDrmTabDenylistPref, cfg.user_denylist);
  return cfg;
}
base::DictValue BuildDrmSnapshotDict(const DrmDisplaySnapshot& snap) {
  base::DictValue d;
  d.Set("activating", snap.activating);
  d.Set("inContainer", snap.in_container);
  d.Set("backend", snap.backend);
  d.Set("fallbackReason", snap.fallback_reason);
  d.Set("canReenter", snap.can_reenter);
  if (!snap.remembered.empty()) {
    d.Set("remembered", snap.remembered);
  }
  if (snap.has_prompt) {
    base::DictValue prompt;
    prompt.Set("id", static_cast<double>(snap.prompt_id));
    prompt.Set("backend", snap.prompt_backend);
    prompt.Set("url", snap.prompt_url);
    d.Set("prompt", std::move(prompt));
  }
  return d;
}
const DrmTabCounters& GetDrmTabCounters() { return GlobalCounters(); }
WEB_CONTENTS_USER_DATA_KEY_IMPL(ZanDrmTabHelper);
ZanDrmTabHelper::ZanDrmTabHelper(content::WebContents* contents)
    : content::WebContentsObserver(contents),
      content::WebContentsUserData<ZanDrmTabHelper>(*contents),
      parking_mute_(contents->IsAudioMuted()),
      shown_tracker_(
          contents->GetVisibility() != content::Visibility::HIDDEN,
          contents->GetVisibility() == content::Visibility::HIDDEN),
      eme_last_origin_and_path_(
          contents->GetLastCommittedURL().is_valid()
              ? contents->GetLastCommittedURL().GetWithEmptyPath().spec() +
                    std::string(contents->GetLastCommittedURL().path())
              : std::string()),
      eme_last_media_scope_(ComputeProtectedMediaScope(
          GurlToDrmUrl(contents->GetLastCommittedURL()))) {
  ++GlobalCounters().helpers_created;
  ++GlobalCounters().helpers_alive;
  LiveDrmTabHelpers().push_back(weak_factory_.GetWeakPtr());
  Profile* profile = ProfileFor(contents);
  const bool is_otr = !profile || profile->IsOffTheRecord();
  const std::string raw_key =
      profile ? profile->GetPath().BaseName().AsUTF8Unsafe() : std::string();
  controller_ = std::make_unique<DrmTabController>(
      this, CurrentDrmPlatform(), IsSystemDrmAvailable(), is_otr,
      DrmProfileIdFromKey(is_otr, raw_key), DrmRoutingConfigFromPrefs(profile),
      shown_tracker_.shown());
  controller_->OnTabMutedChanged(contents->IsAudioMuted());
  SyncZoomFromWebContents();
  SetDrmEmeObserverHost(
      contents,
      base::BindRepeating(
          [](base::WeakPtr<ZanDrmTabHelper> self) -> uint64_t {
            return self ? self->eme_signal_serial_ : 0;
          },
          weak_factory_.GetWeakPtr()),
      base::BindRepeating(&ZanDrmTabHelper::OnDrmEmeSignal,
                          weak_factory_.GetWeakPtr()));
  if (profile && !profile->ShutdownStarted()) {
    if (PrefService* prefs = profile->GetPrefs(); prefs) {
      pref_registrar_.Init(prefs);
      auto cb = base::BindRepeating(&ZanDrmTabHelper::OnPrefsChanged,
                                    base::Unretained(this));
      for (const char* pref : {kDrmTabAutoDedicatedPref, kDrmTabAutoEmePref,
                               kDrmTabAllowlistPref,
                               kDrmTabOnDemandAllowlistPref,
                               kDrmTabDenylistPref}) {
        if (prefs->FindPreference(pref)) pref_registrar_.Add(pref, cb);
      }
    }
  }
  RefreshSnapshot();
}
ZanDrmTabHelper::~ZanDrmTabHelper() {
  pref_registrar_.RemoveAll();
  pending_leaving_handle_.reset();
  CancelPendingEmeFailure();
  ClearDrmEmeObserverHost(web_contents());
  activation_timer_.Stop();
  cookie_writeback_timer_.Stop();
  controller_.reset();
  std::erase_if(LiveDrmTabHelpers(),
                [this](const base::WeakPtr<ZanDrmTabHelper>& p) {
                  return !p || p.get() == this;
                });
  if (GlobalCounters().helpers_alive > 0) --GlobalCounters().helpers_alive;
}
void ZanDrmTabHelper::SyncZoomFromWebContents() {
  if (!controller_ || !web_contents()) return;
  if (auto* zc = zoom::ZoomController::FromWebContents(web_contents())) {
    controller_->OnTabZoomChanged(
        blink::ZoomLevelToZoomFactor(zc->GetZoomLevel()));
  }
}
void ZanDrmTabHelper::NotifyRuntimeUnavailable() {
  if (controller_) controller_->OnRuntimeUnavailable();
}
void ZanDrmTabHelper::OnEmePlaybackFailure(uint64_t s) {
  if (!controller_) return;
  ++counters_.eme_failures_reported;
  ++GlobalCounters().eme_failures_reported;
  controller_->OnEmePlaybackFailure(s);
}
void ZanDrmTabHelper::CancelPendingEmeFailure() {
  deferred_eme_failure_.Cancel();
  eme_defer_timer_.Stop();
}
void ZanDrmTabHelper::HandleShownChanged(bool shown) {
  if (!shown) {
    eme_defer_timer_.Stop();
    deferred_eme_failure_.StashPendingOnHidden();
  } else if (controller_ && controller_->state() == DrmTabState::kChromium) {
    if (const uint64_t hidden_serial =
            deferred_eme_failure_.TakeHiddenOnShown(eme_signal_serial_);
        hidden_serial != 0 && deferred_eme_failure_.Arm(hidden_serial)) {
      eme_defer_timer_.Start(
          FROM_HERE, base::Milliseconds(kDrmEmeDeferredFailureMs),
          base::BindOnce(&ZanDrmTabHelper::OnDeferredEmeFailureFired,
                         weak_factory_.GetWeakPtr()));
    }
  } else {
    CancelPendingEmeFailure();
  }
  if (controller_) controller_->OnTabShownChanged(shown);
}
void ZanDrmTabHelper::OnDrmEmeSignal(const DrmEmeSignal& signal) {
  if (!controller_ || controller_->state() != DrmTabState::kChromium) {
    CancelPendingEmeFailure();
    return;
  }
  DrmEmePolicyInput input;
  switch (signal.kind) {
    case DrmEmeSignalKind::kCdmCreationResult:
      input.kind = DrmEmeEventKind::kCdmCreationResult;
      break;
    case DrmEmeSignalKind::kPipelineError:
      input.kind = DrmEmeEventKind::kPipelineError;
      break;
    case DrmEmeSignalKind::kWaitingForKeyStalled:
      input.kind = DrmEmeEventKind::kWaitingForKeyStalled;
      break;
    case DrmEmeSignalKind::kWaitingForKeyTeardown:
      input.kind = DrmEmeEventKind::kWaitingForKeyTeardown;
      break;
    case DrmEmeSignalKind::kPlaybackHealthy:
      input.kind = DrmEmeEventKind::kPlaybackHealthy;
      break;
  }
  input.signal_serial = signal.navigation_serial;
  input.current_serial = eme_signal_serial_;
  input.tab_shown = shown_tracker_.shown();
  input.key_system = signal.key_system;
  input.status_code = signal.status_code;
  input.cdm_created = signal.cdm_created;
  input.has_waiting_for_key = signal.has_waiting_for_key;
  input.has_reached_have_enough = signal.has_reached_have_enough;
  input.has_first_frame = signal.has_first_frame;

  switch (EvaluateDrmEmeSignal(input)) {
    case DrmEmeSignalDecision::kIgnore:
      return;
    case DrmEmeSignalDecision::kCancelDeferred:
      CancelPendingEmeFailure();
      return;
    case DrmEmeSignalDecision::kDeferUntilShown:
      deferred_eme_failure_.ArmWhileHidden(signal.navigation_serial);
      return;
    case DrmEmeSignalDecision::kDeferFailure:
      if (deferred_eme_failure_.Arm(signal.navigation_serial)) {
        eme_defer_timer_.Start(
            FROM_HERE, base::Milliseconds(kDrmEmeDeferredFailureMs),
            base::BindOnce(&ZanDrmTabHelper::OnDeferredEmeFailureFired,
                           weak_factory_.GetWeakPtr()));
      }
      return;
    case DrmEmeSignalDecision::kReportNow:
      CancelPendingEmeFailure();
      OnEmePlaybackFailure(controller_->navigation_serial());
      return;
  }
}
void ZanDrmTabHelper::OnDeferredEmeFailureFired() {
  if (!controller_ || controller_->state() != DrmTabState::kChromium) {
    CancelPendingEmeFailure();
    return;
  }
  if (deferred_eme_failure_.Fire(eme_signal_serial_, shown_tracker_.shown()) !=
      0) {
    OnEmePlaybackFailure(controller_->navigation_serial());
  }
}
void ZanDrmTabHelper::OnPrefsChanged() {
  if (Profile* profile = ProfileFor(web_contents()))
    OnConfigChanged(DrmRoutingConfigFromPrefs(profile));
}
void ZanDrmTabHelper::OnUserToggleMute(bool muted) {
  if (parking_mute_.parked()) {
    parking_mute_.SetUserMutedWhileParked(muted);
    if (controller_) controller_->OnTabMutedChanged(muted);
    return;
  }
  if (web_contents()) web_contents()->SetAudioMuted(muted);
}
void ZanDrmTabHelper::SetActiveInStrip(bool active) {
  if (active) SyncZoomFromWebContents();
  if (const auto next = shown_tracker_.SetActiveInStrip(active);
      next.has_value()) {
    HandleShownChanged(*next);
  }
}
void ZanDrmTabHelper::DidStartNavigation(content::NavigationHandle* handle) {
  if (!handle || !handle->IsInPrimaryMainFrame()) return;
  if (pending_leaving_handle_ && pending_leaving_handle_.get() == handle)
    pending_leaving_handle_.reset();
  nav_tracker_.OnNavigationStarted(
      static_cast<uint64_t>(handle->GetNavigationId()));
}
void ZanDrmTabHelper::DidFinishNavigation(content::NavigationHandle* handle) {
  if (!handle || !handle->IsInPrimaryMainFrame()) return;
  if (pending_leaving_handle_ && pending_leaving_handle_.get() == handle)
    pending_leaving_handle_.reset();
  const uint64_t nav_id = static_cast<uint64_t>(handle->GetNavigationId());
  if (!handle->HasCommitted()) {
    nav_tracker_.OnNavigationFinished(nav_id);
    return;
  }
  const std::string next_origin_and_path =
      handle->GetURL().is_valid()
          ? handle->GetURL().GetWithEmptyPath().spec() +
                std::string(handle->GetURL().path())
          : std::string();
  const std::string next_media_scope =
      ComputeProtectedMediaScope(GurlToDrmUrl(handle->GetURL()));
  if (ShouldResetDrmEmeSerialOnNavigation(
          handle->IsSameDocument(), eme_last_origin_and_path_,
          next_origin_and_path, eme_last_media_scope_, next_media_scope)) {
    ++eme_signal_serial_;
    CancelPendingEmeFailure();
  }
  eme_last_origin_and_path_ = next_origin_and_path;
  eme_last_media_scope_ = next_media_scope;
  const DrmNavigationSource source = nav_tracker_.ClassifyCommittedNavigation(
      nav_id, handle->IsRendererInitiated(), handle->HasUserGesture());
  SyncZoomFromWebContents();
  if (controller_)
    controller_->OnChromiumNavigationCommitted(GurlToDrmUrl(handle->GetURL()),
                                               source);
}
void ZanDrmTabHelper::DidUpdateAudioMutingState(bool muted) {
  const DrmMuteEventAction action = parking_mute_.OnChromiumMuteChanged(muted);
  if (action.reassert_park_mute && web_contents()) {
    DrmParkingMuteState::ScopedApply guard(&parking_mute_);
    web_contents()->SetAudioMuted(true);
  }
  if (action.forward_to_controller && controller_)
    controller_->OnTabMutedChanged(action.controller_muted);
}
void ZanDrmTabHelper::OnVisibilityChanged(content::Visibility visibility) {
  const bool hidden = visibility == content::Visibility::HIDDEN;
  if (const auto next = shown_tracker_.SetVisibilityHidden(hidden);
      next.has_value()) {
    HandleShownChanged(*next);
  }
}
void ZanDrmTabHelper::WebContentsDestroyed() {
  if (container_fullscreen_) {
    OnDrmContainerFullscreenChanged(false);
  }
  pref_registrar_.RemoveAll();
  pending_leaving_handle_.reset();
  CancelPendingEmeFailure();
  ClearDrmEmeObserverHost(web_contents());
  activation_timer_.Stop();
  cookie_writeback_timer_.Stop();
  nav_tracker_.Reset();
  if (controller_) {
    controller_->OnTabClosed();
    controller_.reset();
  }
}
void ZanDrmTabHelper::OnDetachingFromWindow() {
  CancelPendingEmeFailure();
  // Tear down any active/activating container BEFORE the tab moves to another
  // top-level window so the child HWND is never stranded under the old parent,
  // without recording user take-off so the tab can re-enter in its new window.
  if (controller_ && (snapshot_.in_container || snapshot_.activating)) {
    controller_->OnTabDetachedFromWindow();
  }
}
std::unique_ptr<DrmContainerHost> ZanDrmTabHelper::CreateDrmContainerHost(
    DrmContainerBackend backend) {
#if BUILDFLAG(IS_WIN) || BUILDFLAG(IS_MAC)
#if BUILDFLAG(IS_WIN)
  if (backend != DrmContainerBackend::kWebView2) return nullptr;
  ZanInvarLoader::ForSurface("sidebar");
  const ZanWebViewApi* api = GetWinRemoteWebViewApi();
#else
  if (backend != DrmContainerBackend::kWebKitFairPlay) return nullptr;
  ZanInvarLoader::ForSurface("sidebar");
  const ZanWebViewApi* api = GetMacRemoteWebViewApi();
#endif
  if (!IsDrmWebViewRuntimeReady(api)) {
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&BroadcastRuntimeUnavailable));
    return nullptr;
  }
  auto psl_normalizer = [](std::string_view site) -> std::string {
    const GURL site_url(site);
    if (!site_url.is_valid() || !site_url.SchemeIs("https")) return {};
    return net::registry_controlled_domains::GetDomainAndRegistry(
        site_url,
        net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
  };
  DrmWebViewContainerHost::OrderResolver order_resolver;
#if BUILDFLAG(IS_WIN)
  order_resolver = [](void* parent_raw, void* self_raw,
                      bool visible) -> DrmWebViewOrderTarget {
    HWND parent = static_cast<HWND>(parent_raw);
    HWND self_hwnd = static_cast<HWND>(self_raw);
    if (!parent || !::IsWindow(parent)) return {};
    HWND flyout = visible ? reinterpret_cast<HWND>(
                                ::GetPropW(parent, kDrmWinFlyoutSidebarProp))
                          : nullptr;
    const bool flyout_is_window = flyout && ::IsWindow(flyout);
    const DrmWinPlaceDecision decision = ComputeDrmWinPlaceDecision(
        visible, flyout != nullptr, flyout != self_hwnd, flyout_is_window,
        flyout_is_window && ::GetParent(flyout) == parent,
        flyout_is_window && ::IsWindowVisible(flyout));
    if (decision.no_zorder) return {};
    return DrmWebViewOrderTarget{
        .apply = true,
        .sibling =
            decision.insert_after_flyout ? static_cast<void*>(flyout) : nullptr,
        .above = decision.insert_after_flyout ? -1 : 1,
    };
  };
#endif
  auto host = std::make_unique<DrmWebViewContainerHost>(
      api, backend, std::function<int64_t()>{}, std::move(psl_normalizer),
      std::move(order_resolver));
  ++counters_.containers_created;
  ++GlobalCounters().containers_created;
  return host;
#else
  (void)backend;
  return nullptr;
#endif
}
void* ZanDrmTabHelper::GetDrmNativeParentView() {
  if (!web_contents()) return nullptr;
#if BUILDFLAG(IS_MAC)
  return DrmMacNativeViewHandle(web_contents()->GetNativeView());
#elif BUILDFLAG(IS_WIN)
  return views::HWNDForNativeWindow(web_contents()->GetTopLevelNativeWindow());
#else
  return nullptr;
#endif
}
DrmContainerBounds ZanDrmTabHelper::GetDrmContainerBounds() {
  DrmContainerBounds bounds;
  if (!web_contents()) return bounds;
  const gfx::Rect rect = web_contents()->GetContainerBounds();
  bounds.width = rect.width();
  bounds.height = rect.height();
#if BUILDFLAG(IS_WIN)
  gfx::NativeWindow top_window = web_contents()->GetTopLevelNativeWindow();
  auto* widget = views::Widget::GetWidgetForNativeWindow(top_window);
  if (!widget) return DrmContainerBounds{};
  BrowserView* browser_view =
      BrowserView::GetBrowserViewForNativeWindow(top_window);
  ContentsWebView* hosting_web_view = nullptr;
  bool is_in_split = false;
  if (browser_view) {
    const auto visible_views = browser_view->GetAllVisibleContentsWebViews();
    is_in_split = visible_views.size() > 1;
    for (ContentsWebView* wv : visible_views) {
      if (wv && wv->web_contents() == web_contents()) {
        hosting_web_view = wv;
        break;
      }
    }
  }
  if (hosting_web_view) {
    const gfx::Rect dip_bounds = hosting_web_view->ConvertRectToWidget(
        hosting_web_view->GetLocalBounds());
    bounds.x = dip_bounds.x();
    bounds.y = dip_bounds.y();
    bounds.width = dip_bounds.width();
    bounds.height = dip_bounds.height();
  } else {
    const gfx::Rect client = widget->GetClientAreaBoundsInScreen();
    bounds.x = rect.x() - client.x();
    bounds.y = rect.y() - client.y();
  }
  if (const views::View* root_view = widget->GetRootView()) {
    const gfx::Rect root_bounds = root_view->GetLocalBounds();
    bounds.root_width_dip = root_bounds.width();
    bounds.root_height_dip = root_bounds.height();
  }
  if (HWND hwnd = views::HWNDForWidget(widget)) {
    RECT client_rect{};
    if (::GetClientRect(hwnd, &client_rect) != 0) {
      bounds.client_width_px = static_cast<int>(client_rect.right);
      bounds.client_height_px = static_cast<int>(client_rect.bottom);
    }
  }
  const bool is_fullscreen = widget->IsFullscreen();
  const views::View* pane_container =
      (is_in_split && hosting_web_view) ? hosting_web_view->parent() : nullptr;
  const bool has_split_header =
      pane_container && SplitHeaderHeight(pane_container) > 0;
  const float split_radius =
      pane_container ? SplitHeaderCornerRadiusDip(pane_container) : 0.0f;
  const DrmCornerRadii corners = ComputeDrmContainerCornersDip(
      DrmCornerRadiusInput{
          .is_windows = true,
          .shell_enabled = IsShellEnabled(),
          .is_normal_type = browser_view && browser_view->GetIsNormalType(),
          .is_fullscreen = is_fullscreen,
          .is_in_split = is_in_split,
          .has_split_header = has_split_header,
          .inset_card_radius_dip = kZanInsetCornerRadius,
          .split_pane_radius_dip = split_radius,
      });
  bounds.corner_radii_dip = corners;
  bounds.corner_radius_dip =
      corners.IsUniform()
          ? detail::ClampRoundToInt(static_cast<double>(corners.top_left))
          : 0;
#endif
  if (display::Screen* screen = display::Screen::Get()) {
    bounds.device_scale_factor =
        screen->GetDisplayNearestView(web_contents()->GetNativeView())
            .device_scale_factor();
  }
  return bounds;
}
void ZanDrmTabHelper::DeleteDrmContainerHostSoon(
    std::unique_ptr<DrmContainerHost> host) {
  if (host)
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(host));
}
void ZanDrmTabHelper::ScheduleDrmActivationTimeout(uint64_t generation) {
  activation_timer_.Start(
      FROM_HERE, base::Seconds(kDrmActivationTimeoutSec),
      base::BindOnce(&ZanDrmTabHelper::OnActivationTimeoutFired,
                     weak_factory_.GetWeakPtr(), generation));
}
DrmUrl ZanDrmTabHelper::CanonicalizeDrmUrl(std::string_view url) {
  return GurlToDrmUrl(GURL(url));
}
void ZanDrmTabHelper::SetChromiumPageParked(bool parked) {
  const DrmParkMuteAction action = parking_mute_.SetParked(parked);
  if (!action.apply_chromium_mute && !action.stop_and_suspend) return;
  ++counters_.park_transitions;
  if (!web_contents()) return;
  if (action.stop_and_suspend) {
    web_contents()->Stop();
    if (auto* session = content::MediaSession::GetIfExists(web_contents()))
      session->Suspend(content::MediaSession::SuspendType::kSystem);
  }
  if (action.apply_chromium_mute) {
    DrmParkingMuteState::ScopedApply guard(&parking_mute_);
    web_contents()->SetAudioMuted(action.chromium_muted);
  }
}
void ZanDrmTabHelper::LoadUrlInChromium(const DrmUrl& url) {
  if (!web_contents()) return;
  const DrmUrl leaving_from =
      last_container_url_.is_https()
          ? last_container_url_
          : GurlToDrmUrl(web_contents()->GetLastCommittedURL());
  const DrmLeavingLoadPlan plan = PlanDrmLeavingLoad(url, leaving_from);
  if (!plan.valid) return;
  content::NavigationController::LoadURLParams params(GURL(plan.target_spec));
  params.is_renderer_initiated = plan.is_renderer_initiated;
  params.has_user_gesture = plan.has_user_gesture;
  params.transition_type = ui::PAGE_TRANSITION_LINK;
  params.initiator_origin =
      plan.initiator_spec.empty()
          ? url::Origin()
          : url::Origin::Create(GURL(plan.initiator_spec));
  DrmInFlightNavTracker::ScopedLeavingLoad scope(&nav_tracker_);
  ++counters_.leaving_loads_sent;
  if (auto h = web_contents()->GetController().LoadURLWithParams(params)) {
    pending_leaving_handle_ = h;
    nav_tracker_.MarkLeavingLoad(static_cast<uint64_t>(h->GetNavigationId()));
  }
}
bool ZanDrmTabHelper::DrmPageAreaHasKeyboard() {
  auto* view =
      web_contents() ? web_contents()->GetRenderWidgetHostView() : nullptr;
  return view && view->HasFocus();
}
void ZanDrmTabHelper::OnDrmContainerFullscreenChanged(bool fullscreen) {
  container_fullscreen_ = fullscreen;
  content::WebContents* contents = web_contents();
  if (!contents) return;
  content::WebContentsDelegate* delegate = contents->GetDelegate();
  if (!delegate) return;
  if (fullscreen) {
    if (delegate->IsFullscreenForTabOrPending(contents)) return;
    content::RenderFrameHost* rfh = contents->GetPrimaryMainFrame();
    if (rfh && delegate->CanEnterFullscreenModeForTab(rfh)) {
      delegate->EnterFullscreenModeForTab(
          rfh, blink::mojom::FullscreenOptions{});
    }
  } else if (delegate->IsFullscreenForTabOrPending(contents)) {
    delegate->ExitFullscreenModeForTab(contents);
  }
}
void ZanDrmTabHelper::RunDrmHostShortcut(DrmHostShortcut shortcut) {
  ++counters_.shortcuts_run;
  if (on_shortcut_) on_shortcut_.Run(web_contents(), shortcut);
}

void ZanDrmTabHelper::ReadProfileCookies(
    const DrmUrl& url,
    std::function<void(DrmCookieList)> callback) {
  ++counters_.cookies_read_calls;
  auto* manager = CookieManagerFor(WritableProfile(web_contents()));
  const GURL target(url.spec);
  if (!manager || !target.is_valid()) return;
  manager->GetCookieList(
      target, net::CookieOptions::MakeAllInclusive(),
      net::CookiePartitionKeyCollection::ContainsAll(),
      base::BindOnce(
          [](std::function<void(DrmCookieList)> cb,
             const net::CookieAccessResultList& included,
             const net::CookieAccessResultList&) {
            DrmCookieList out;
            out.reserve(included.size());
            for (const auto& entry : included) {
              if (auto rec = CanonicalToDrmCookie(entry.cookie))
                out.push_back(std::move(*rec));
            }
            if (cb) cb(std::move(out));
          },
          std::move(callback)));
}
void ZanDrmTabHelper::WriteProfileCookies(const DrmUrl& url,
                                          const DrmCookieList& set,
                                          const DrmCookieList& gone) {
  ++counters_.cookies_write_calls;
  Profile* profile = WritableProfile(web_contents());
  auto* manager = CookieManagerFor(profile);
  if (!manager) return;
  const base::Time now = base::Time::Now();
  const net::CookieOptions options = net::CookieOptions::MakeAllInclusive();
  for (const DrmCookieRecord& cookie : set) {
    if (auto cc = DrmToCanonicalCookie(cookie, now)) {
      const GURL src = net::cookie_util::SimulatedCookieSource(*cc, "https");
      manager->SetCanonicalCookie(*cc, src, options, base::DoNothing());
    }
  }
  const GURL target(url.spec);
  if (gone.empty() || !target.is_valid()) return;
  manager->GetCookieList(
      target, options, net::CookiePartitionKeyCollection::ContainsAll(),
      base::BindOnce(
          [](base::WeakPtr<Profile> weak_profile, DrmCookieList to_delete,
             const net::CookieAccessResultList& included,
             const net::CookieAccessResultList&) {
            if (!weak_profile || weak_profile->ShutdownStarted()) return;
            auto* mgr = CookieManagerFor(weak_profile.get());
            if (!mgr) return;
            for (const auto& entry : included) {
              const auto rec = CanonicalToDrmCookie(entry.cookie);
              if (rec && DrmCookieMatchesAny(*rec, to_delete))
                mgr->DeleteCanonicalCookie(entry.cookie, base::DoNothing());
            }
          },
          profile->GetWeakPtr(), gone));
}
int64_t ZanDrmTabHelper::NowUnixSec() {
  return (base::Time::Now() - base::Time::UnixEpoch()).InSeconds();
}
void ZanDrmTabHelper::PersistDrmAutoSwitchOnEme() {
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (prefs && prefs->FindPreference(kDrmTabAutoEmePref))
    prefs->SetBoolean(kDrmTabAutoEmePref, true);
}
void ZanDrmTabHelper::PersistDrmDenylistDomain(std::string_view domain) {
  if (!IsCanonicalDrmDomain(domain)) return;
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  RemovePrefDomain(prefs, kDrmTabOnDemandAllowlistPref, domain);
  AddPrefDomain(prefs, kDrmTabDenylistPref, domain);
}
void ZanDrmTabHelper::PersistDrmOnDemandAllowlistDomain(
    std::string_view domain) {
  if (!IsCanonicalDrmDomain(domain)) return;
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  RemovePrefDomain(prefs, kDrmTabDenylistPref, domain);
  AddPrefDomain(prefs, kDrmTabOnDemandAllowlistPref, domain);
}
void ZanDrmTabHelper::RemoveDrmDenylistDomain(std::string_view domain) {
  if (!IsCanonicalDrmDomain(domain)) return;
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  RemovePrefDomain(prefs, kDrmTabDenylistPref, domain);
}
void ZanDrmTabHelper::RemoveDrmOnDemandAllowlistDomain(
    std::string_view domain) {
  if (!IsCanonicalDrmDomain(domain)) return;
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  RemovePrefDomain(prefs, kDrmTabOnDemandAllowlistPref, domain);
}
void ZanDrmTabHelper::ClearDrmAutoSwitchOnEme() {
  Profile* profile = WritableProfile(web_contents());
  PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (prefs && prefs->FindPreference(kDrmTabAutoEmePref))
    prefs->SetBoolean(kDrmTabAutoEmePref, false);
}
void ZanDrmTabHelper::ShowDrmPrompt(const DrmPromptRequest& request) {
  ++counters_.prompts_shown;
  active_prompt_ = request;
  RefreshSnapshot();
}
void ZanDrmTabHelper::HideDrmPrompt() {
  ++counters_.prompts_hidden;
  active_prompt_.reset();
  RefreshSnapshot();
}
void ZanDrmTabHelper::OnDrmDisplayStateChanged() {
  if (controller_ && controller_->display_state().in_container) {
    const DrmUrl current =
        CanonicalizeDrmUrl(controller_->display_state().navigation.url);
    if (current.is_https()) last_container_url_ = current;
  }
  RefreshSnapshot();
}
void ZanDrmTabHelper::OnActivationTimeoutFired(uint64_t generation) {
  ++counters_.activations_timed_out;
  if (controller_) controller_->OnDrmActivationTimeout(generation);
}
void ZanDrmTabHelper::OnPeriodicCookieWritebackTick() {
  if (controller_) controller_->PollPeriodicCookieWriteback();
}
void ZanDrmTabHelper::RefreshSnapshot() {
  if (!controller_) return;
  const bool was_active_or_activating =
      snapshot_.in_container || snapshot_.activating;
  const DrmTabDisplayState& display = controller_->display_state();
  snapshot_ = BuildDrmDisplaySnapshot(display, active_prompt_);
  const bool now_active_or_activating =
      snapshot_.in_container || snapshot_.activating;
  if (snapshot_.in_container && controller_->NeedsPeriodicCookieWriteback()) {
    if (!cookie_writeback_timer_.IsRunning()) {
      cookie_writeback_timer_.Start(
          FROM_HERE, base::Seconds(kDrmCookieReportMinIntervalSec), this,
          &ZanDrmTabHelper::OnPeriodicCookieWritebackTick);
    }
  } else {
    cookie_writeback_timer_.Stop();
  }
  const bool should_toast = ShouldEmitDrmFallbackToast(
      was_active_or_activating, now_active_or_activating,
      display.last_fallback_reason);
  const DrmFallbackReason toast_reason = display.last_fallback_reason;
  auto weak = weak_factory_.GetWeakPtr();
  if (on_display_changed_) on_display_changed_.Run();
  if (weak && should_toast && on_fallback_toast_) {
    on_fallback_toast_.Run(web_contents(), toast_reason);
  }
}
void MaybeAddDrmNavigationThrottle(
    content::NavigationThrottleRegistry& registry) {
  content::NavigationHandle& handle = registry.GetNavigationHandle();
  if (!handle.IsInPrimaryMainFrame()) return;
  content::WebContents* wc = handle.GetWebContents();
  if (!wc || !ZanDrmTabHelper::FromWebContents(wc)) return;
  ++GlobalCounters().throttles_added;
  registry.AddThrottle(std::make_unique<DrmNavigationThrottle>(registry));
}
void EnsureDrmTabStripObserver(TabStripModel* model) {
  if (!model) return;
  auto& observers = DrmTabStripObservers();
  if (observers.find(model) != observers.end()) return;
  observers.emplace(model, std::make_unique<ZanDrmTabStripObserver>(model));
}
void NotifyDrmTabBoundsChanged(TabStripModel* model) {
  if (GlobalCounters().helpers_alive == 0 || !model) return;
  const int active_index = model->active_index();
  if (active_index == TabStripModel::kNoTab) return;
  const auto active_split = model->GetSplitForTab(active_index);
  if (!active_split.has_value()) {
    if (auto* wc = model->GetWebContentsAt(active_index)) {
      if (auto* helper = ZanDrmTabHelper::FromWebContents(wc))
        helper->OnTabBoundsChanged();
    }
    return;
  }
  if (const auto* data = model->GetSplitData(*active_split)) {
    for (tabs::TabInterface* tab : data->ListTabs()) {
      if (auto* wc = tab ? tab->GetContents() : nullptr) {
        if (auto* helper = ZanDrmTabHelper::FromWebContents(wc))
          helper->OnTabBoundsChanged();
      }
    }
  }
}
std::optional<bool> DrmTabCanGoBack(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return std::nullopt;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h ? DrmTabSnapshotCanGoBack(h->snapshot()) : std::nullopt;
}
bool DrmTabGoBack(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return false;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h && h->GoBack();
}
std::optional<bool> DrmTabCanGoForward(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return std::nullopt;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h ? DrmTabSnapshotCanGoForward(h->snapshot()) : std::nullopt;
}
bool DrmTabGoForward(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return false;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h && h->GoForward();
}
bool DrmTabReload(content::WebContents* wc, bool bypass_cache) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return false;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h && h->Reload(bypass_cache);
}
bool DrmTabStop(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return false;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  return h && h->Stop();
}
void DrmTabFocusPage(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return;
  if (auto* h = ZanDrmTabHelper::FromWebContents(wc)) h->FocusPage();
}
std::optional<std::string> DrmTabVisibleUrl(content::WebContents* wc) {
  if (GlobalCounters().helpers_alive == 0 || !wc) return std::nullopt;
  auto* h = ZanDrmTabHelper::FromWebContents(wc);
  if (!h || !h->snapshot().in_container || h->snapshot().url.empty()) {
    return std::nullopt;
  }
  return h->snapshot().url;
}
ZanDrmTabStripObserver::ZanDrmTabStripObserver(TabStripModel* model)
    : model_(model) {
  if (!model_) return;
  model_->AddObserver(this);
  SyncVisibleInStrip();
  for (int i = 0; i < model_->count(); ++i)
    if (auto* wc = model_->GetWebContentsAt(i);
        wc && !ZanDrmTabHelper::FromWebContents(wc))
      AttachHelper(wc, false);
}
ZanDrmTabStripObserver::~ZanDrmTabStripObserver() = default;
void ZanDrmTabStripObserver::OnTabStripModelDestroyed(
    TabStripModel* tab_strip_model) {
  if (tab_strip_model == model_) {
    model_ = nullptr;
    visible_helpers_.clear();
    DrmTabStripObservers().erase(tab_strip_model);
  }
}
void ZanDrmTabStripObserver::ApplyCallbacksToHelper(ZanDrmTabHelper* helper) {
  if (!helper) return;
  helper->SetDisplayStateChangedCallback(on_display_changed_);
  helper->SetShortcutHandler(on_shortcut_);
  helper->SetFallbackToastHandler(on_fallback_toast_);
}
void ZanDrmTabStripObserver::SetCallbacks(
    base::RepeatingClosure on_display_changed,
    ZanDrmTabHelper::ShortcutCallback on_shortcut,
    ZanDrmTabHelper::FallbackToastCallback on_fallback_toast) {
  on_display_changed_ = std::move(on_display_changed);
  on_shortcut_ = std::move(on_shortcut);
  on_fallback_toast_ = std::move(on_fallback_toast);
  if (!model_) return;
  for (int i = 0; i < model_->count(); ++i) {
    if (auto* wc = model_->GetWebContentsAt(i)) {
      ApplyCallbacksToHelper(ZanDrmTabHelper::FromWebContents(wc));
    }
  }
}
void SetDrmTabStripCallbacks(
    TabStripModel* model,
    base::RepeatingClosure on_display_changed,
    ZanDrmTabHelper::ShortcutCallback on_shortcut,
    ZanDrmTabHelper::FallbackToastCallback on_fallback_toast) {
  if (!model) return;
  const bool has_callbacks = static_cast<bool>(on_display_changed) ||
                             static_cast<bool>(on_shortcut) ||
                             static_cast<bool>(on_fallback_toast);
  if (has_callbacks) EnsureDrmTabStripObserver(model);
  auto& observers = DrmTabStripObservers();
  auto it = observers.find(model);
  if (it != observers.end() && it->second) {
    it->second->SetCallbacks(std::move(on_display_changed),
                             std::move(on_shortcut),
                             std::move(on_fallback_toast));
  }
}
void ZanDrmTabStripObserver::AttachHelper(content::WebContents* contents,
                                          bool active_in_strip) {
  if (!contents) return;
  auto* helper = ZanDrmTabHelper::FromWebContents(contents);
  if (!helper) {
    if (!IsSystemDrmAvailable()) return;
    ZanDrmTabHelper::CreateForWebContents(contents);
    helper = ZanDrmTabHelper::FromWebContents(contents);
  }
  if (helper) {
    ApplyCallbacksToHelper(helper);
    helper->SetActiveInStrip(active_in_strip);
  }
}
void ZanDrmTabStripObserver::SyncVisibleInStrip() {
  if (!model_) return;
  std::vector<content::WebContents*> cur;
  const int idx = model_->active_index();
  if (idx != TabStripModel::kNoTab) {
    if (const auto split = model_->GetSplitForTab(idx)) {
      if (const auto* data = model_->GetSplitData(*split)) {
        for (tabs::TabInterface* t : data->ListTabs())
          if (auto* wc = t ? t->GetContents() : nullptr) cur.push_back(wc);
      }
    }
    if (cur.empty())
      if (auto* wc = model_->GetWebContentsAt(idx)) cur.push_back(wc);
  }
  if (visible_helpers_.empty() && GlobalCounters().helpers_alive == 0 &&
      !IsSystemDrmAvailable())
    return;
  auto prev = std::move(visible_helpers_);
  visible_helpers_.clear();
  for (const auto& old : prev) {
    if (old && std::find(cur.begin(), cur.end(), old->web_contents()) ==
                   cur.end())
      old->SetActiveInStrip(false);
  }
  for (content::WebContents* wc : cur) {
    AttachHelper(wc, true);
    if (auto* h = ZanDrmTabHelper::FromWebContents(wc))
      visible_helpers_.push_back(h->GetWeakPtr());
  }
}
void ZanDrmTabStripObserver::OnSplitTabChanged(const SplitTabChange&) {
  SyncVisibleInStrip();
  if (GlobalCounters().helpers_alive > 0) NotifyDrmTabBoundsChanged(model_);
}
void ZanDrmTabStripObserver::OnTabStripModelChanged(
    TabStripModel*,
    const TabStripModelChange& change,
    const TabStripSelectionChange& selection) {
  std::vector<content::WebContents*> moved;
  const auto type = change.type();
  if (type == TabStripModelChange::kInserted) {
    for (const auto& item : change.GetInsert()->contents)
      if (item.contents && ZanDrmTabHelper::FromWebContents(item.contents))
        moved.push_back(item.contents);
  } else if (type == TabStripModelChange::kReplaced) {
    content::WebContents* old_wc = change.GetReplace()->old_contents;
    MarkInactive(old_wc);
    if (auto* h = old_wc ? ZanDrmTabHelper::FromWebContents(old_wc) : nullptr) {
      h->SetDisplayStateChangedCallback(base::RepeatingClosure());
      h->SetShortcutHandler(ZanDrmTabHelper::ShortcutCallback());
      h->SetFallbackToastHandler(ZanDrmTabHelper::FallbackToastCallback());
    }
  } else if (type == TabStripModelChange::kRemoved) {
    for (const auto& r : change.GetRemove()->contents) {
      MarkInactive(r.contents);
      if (auto* h = r.contents ? ZanDrmTabHelper::FromWebContents(r.contents)
                               : nullptr) {
        h->SetDisplayStateChangedCallback(base::RepeatingClosure());
        h->SetShortcutHandler(ZanDrmTabHelper::ShortcutCallback());
        h->SetFallbackToastHandler(ZanDrmTabHelper::FallbackToastCallback());
        if (r.remove_reason == TabRemovedReason::kInsertedIntoOtherTabStrip ||
            r.remove_reason == TabRemovedReason::kInsertedIntoSidePanel) {
          h->OnDetachingFromWindow();
        }
      }
    }
  }
  if (type == TabStripModelChange::kInserted ||
      type == TabStripModelChange::kReplaced ||
      type == TabStripModelChange::kRemoved ||
      selection.active_tab_changed()) {
    SyncVisibleInStrip();
  }
  if (type == TabStripModelChange::kInserted) {
    for (const auto& item : change.GetInsert()->contents)
      if (item.contents && !ZanDrmTabHelper::FromWebContents(item.contents))
        AttachHelper(item.contents, false);
    for (content::WebContents* wc : moved)
      if (auto* h = ZanDrmTabHelper::FromWebContents(wc)) {
        ApplyCallbacksToHelper(h);
        h->OnTabBoundsChanged();
      }
  } else if (type == TabStripModelChange::kReplaced) {
    if (content::WebContents* wc = change.GetReplace()->new_contents) {
      if (auto* h = ZanDrmTabHelper::FromWebContents(wc)) {
        ApplyCallbacksToHelper(h);
      } else {
        AttachHelper(wc, false);
      }
    }
  }
}

}  // namespace zan
