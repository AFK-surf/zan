#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_HOST_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_HOST_H_

#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_container_host_invar.h"
#include "chrome/browser/ui/zan/zan_drm_container_partition.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_webview_api.h"

#if defined(__has_include)
#if __has_include("base/memory/raw_ptr_exclusion.h")
#include "base/memory/raw_ptr_exclusion.h"
#ifndef ZAN_DRM_RAW_PTR_EXCLUSION
#define ZAN_DRM_RAW_PTR_EXCLUSION RAW_PTR_EXCLUSION
#endif
#endif
#endif
#ifndef ZAN_DRM_RAW_PTR_EXCLUSION
#define ZAN_DRM_RAW_PTR_EXCLUSION
#endif

namespace zan {

// Pure runtime capability mask from `iv_web_capabilities()`.
inline constexpr uint32_t DrmWebViewCapabilitiesUnsupportedMask(uint64_t caps) {
  if ((caps & IV_WEB_CAN_SHOW) == 0) {
    return kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
           kDrmInvarNoBackForward | kDrmInvarNoRendererCrash |
           kDrmInvarNoShortcuts | kDrmInvarNoCookieReport |
           kDrmInvarNoUnspecifiedSameSite | kDrmInvarNoCookieReconcile;
  }
  uint32_t mask = 0;
  if ((caps & IV_WEB_CAN_KEEP) == 0) mask |= kDrmInvarNoCookieReconcile;
  if ((caps & IV_WEB_CAN_MUTE) == 0) mask |= kDrmInvarNoMute;
  if ((caps & IV_WEB_CAN_HEAR) == 0) mask |= kDrmInvarNoAudible;
  if ((caps & IV_WEB_KEYS_BEFORE_PAGE) == 0) mask |= kDrmInvarNoShortcuts;
  return mask;
}

// Effective runtime unsupported mask for `DrmWebViewContainerHost`.
// Slice M3 verified real macOS window lifecycle, Normal/OTR cookie round-trip,
// CHIPS partitioning, SetMuted, and FairPlay/HLS playback on Real Chromium
// 159.0.8154.113; readiness is determined purely by runtime
// `iv_web_capabilities()` (0 on full macOS 14+ caps; missing CAN_SHOW /
// CAN_KEEP / CAN_MUTE / KEYS_BEFORE_PAGE blocks container activation).
inline constexpr uint32_t DrmWebViewUnsupportedMask(uint64_t caps) {
  return DrmWebViewCapabilitiesUnsupportedMask(caps);
}

inline bool HasValidDrmWebViewApi(const ZanWebViewApi* api) {
  return api != nullptr && api->struct_size >= sizeof(ZanWebViewApi) &&
         api->abi_version == ZAN_WEBVIEW_API_V1 && api->capabilities &&
         api->store_open && api->store_close && api->cookies_for_url &&
         api->cookies_set && api->cookies_delete && api->cancel &&
         api->create && api->destroy && api->set_place && api->set_visible &&
         api->set_parent && api->load && api->go && api->reload && api->stop &&
         api->set_zoom && api->set_muted && api->set_background_playback &&
         api->focus;
}

inline bool IsDrmWebViewRuntimeReady(const ZanWebViewApi* api) {
  return HasValidDrmWebViewApi(api) &&
         (DrmWebViewUnsupportedMask(api->capabilities()) &
          kDrmInvarBlocksRuntimeReady) == 0u;
}

inline bool IsMacDrmWebViewRuntimeReady(const ZanWebViewApi* api) {
  return IsDrmWebViewRuntimeReady(api);
}

namespace detail {

inline constexpr bool IsWebViewAsciiText(std::string_view text) {
  if (text.empty()) return false;
  for (char c : text) {
    if ((static_cast<unsigned char>(c) & 0x80u) != 0) return false;
  }
  return true;
}

inline constexpr std::string_view MapMacAnsiKeyCodeFallback(uint32_t key_code) {
  switch (key_code) {
    case 13: return "w"; case 17: return "t"; case 37: return "l";
    case 15: return "r"; case 48: return "\t"; case 24: return "=";
    case 27: case 78: return "-"; case 29: case 82: return "0";
    case 69: return "+"; default: return {};
  }
}

inline constexpr std::string_view MapWinVkKeyCodeFallback(uint32_t key_code) {
  switch (key_code) {
    case 0x57: return "w"; case 0x54: return "t"; case 0x4C: return "l";
    case 0x52: return "r"; case 0x30: case 0x60: return "0";
    case 0x09: return "Tab"; case 0x74: return "F5";
    case 0x21: return "PageUp"; case 0x22: return "PageDown";
    case 0xBB: return "="; case 0xBD: case 0x6D: return "-";
    case 0x6B: return "+"; default: return {};
  }
}

inline std::string ExtractCookieThrottleHost(std::string_view url) {
  if (url.empty()) return {};
  const size_t sep = url.find("://");
  const size_t host_start = sep == std::string_view::npos ? 0 : sep + 3;
  size_t host_end = url.find_first_of("/?#", host_start);
  if (host_end == std::string_view::npos) host_end = url.size();
  if (host_end <= host_start) return {};
  std::string out(url.substr(0, host_end));
  for (char& c : out) c = DrmAsciiToLower(c);
  return out;
}

}  // namespace detail

// Classifies an `iv_web_key` event into a browser shortcut.
// Logical `ev.key` is always tried first so Latin non-QWERTY layouts (AZERTY,
// Dvorak) keep their logical bindings; hardware key_code / VK fallback runs
// only when `ev.key` is empty or contains non-ASCII bytes.
inline constexpr DrmHostShortcut ClassifyWebViewDrmKey(
    DrmContainerBackend backend,
    const iv_web_key& ev) {
  if (ev.phase != IV_WEB_KEY_BEFORE_PAGE || ev.down == 0) {
    return DrmHostShortcut::kNone;
  }
  const bool shift = (ev.mods & IV_WEB_MOD_SHIFT) != 0;
  const bool ctrl = (ev.mods & IV_WEB_MOD_CONTROL) != 0;
  const bool alt = (ev.mods & IV_WEB_MOD_ALT) != 0;
  const bool cmd = (ev.mods & IV_WEB_MOD_COMMAND) != 0;
  const std::string_view key_sv =
      (ev.key.utf8 != nullptr && ev.key.length > 0)
          ? std::string_view(ev.key.utf8, ev.key.length)
          : std::string_view{};

  if (backend == DrmContainerBackend::kWebKitFairPlay) {
    if (!key_sv.empty()) {
      const DrmHostShortcut direct = ClassifyMacDrmKey(key_sv, cmd, ctrl, shift, alt);
      if (direct != DrmHostShortcut::kNone) return direct;
      if (detail::IsWebViewAsciiText(key_sv)) return DrmHostShortcut::kNone;
    }
    const std::string_view fb = detail::MapMacAnsiKeyCodeFallback(ev.key_code);
    return fb.empty() ? DrmHostShortcut::kNone : ClassifyMacDrmKey(fb, cmd, ctrl, shift, alt);
  }
  if (backend == DrmContainerBackend::kWebView2) {
    if (!key_sv.empty()) {
      const DrmHostShortcut direct = ClassifyWindowsDrmKey(key_sv, ctrl, shift, alt);
      if (direct != DrmHostShortcut::kNone) return direct;
      if (detail::IsWebViewAsciiText(key_sv)) return DrmHostShortcut::kNone;
    }
    const std::string_view fb = detail::MapWinVkKeyCodeFallback(ev.key_code);
    return fb.empty() ? DrmHostShortcut::kNone : ClassifyWindowsDrmKey(fb, ctrl, shift, alt);
  }
  return DrmHostShortcut::kNone;
}

// Z-order placement directive returned by `OrderResolver` for `iv_web_set_order`.
struct DrmWebViewOrderTarget {
  bool apply = false;
  ZAN_DRM_RAW_PTR_EXCLUSION void* sibling = nullptr;
  int32_t above = 1;  // +1: above sibling (or top if null); -1: below sibling
};

// Pure C++20 `DrmContainerHost` backed by Invar's standalone C web view ABI v1.
// Ownership: `api_` and `parent_` are borrowed raw pointers; caller must keep
// both alive until `DetachAndDestroy()` returns (detach before destroying parent).
// Scope (M2): `CreateView` leaves `asks`/`engine_ui`/`popup` unset (default-deny
// confirm/download/HTTP-auth/popup; evaluated on real windows in M3). No OS
// timer thread is owned here: the tab helper drives `PollPeriodicCookieWriteback()`
// every `kDrmCookieReportMinIntervalSec` while active.
class DrmWebViewContainerHost final : public DrmContainerHost {
 public:
  using PartitionSiteNormalizer = std::function<std::string(std::string_view)>;
  using OrderResolver =
      std::function<DrmWebViewOrderTarget(void* parent, void* self_view, bool visible)>;

  explicit DrmWebViewContainerHost(
      const ZanWebViewApi* api,
      DrmContainerBackend backend = DrmContainerBackend::kWebKitFairPlay,
      std::function<int64_t()> now_sec_fn = {},
      PartitionSiteNormalizer partition_site_normalizer = {},
      OrderResolver order_resolver = {})
      : api_(api),
        backend_(backend),
        now_sec_fn_(std::move(now_sec_fn)),
        partition_site_normalizer_(std::move(partition_site_normalizer)),
        order_resolver_(std::move(order_resolver)) {}

  DrmWebViewContainerHost(const DrmWebViewContainerHost&) = delete;
  DrmWebViewContainerHost& operator=(const DrmWebViewContainerHost&) = delete;
  ~DrmWebViewContainerHost() override { DetachAndDestroy(); }

  DrmContainerBackend backend() const override { return backend_; }
  bool ReportsCookies() const override {
    return HasValidApi() && (api_->capabilities() & IV_WEB_CAN_SHOW) != 0;
  }
  uint32_t unsupported() const {
    return HasValidApi() ? DrmWebViewUnsupportedMask(api_->capabilities())
                         : DrmWebViewUnsupportedMask(0);
  }

  bool Attach(void* native_parent_view,
              const DrmContainerCreateParams& params,
              DrmContainerHostDelegate* delegate) override {
    if (attached_once_ || !HasValidApi() || !native_parent_view || !delegate ||
        (backend_ != DrmContainerBackend::kWebKitFairPlay &&
         backend_ != DrmContainerBackend::kWebView2) ||
        params.backend != backend_ || params.generation == 0 ||
        params.initial_url.empty()) {
      return false;
    }
    if (!params.storage.allow_cookie_sync_from_profile &&
        !params.initial_cookies.empty()) {
      return false;
    }
    const uint32_t caps = api_->capabilities();
    if ((caps & IV_WEB_CAN_SHOW) == 0) return false;
    const DrmContainerPartition partition = DrmContainerPartitionFor(params.storage);
    if (partition.persistent && (caps & IV_WEB_CAN_KEEP) == 0) return false;

    attached_once_ = true;
    iv_web_store_options store_opts{};
    store_opts.struct_size = sizeof(store_opts);
    store_opts.persistent = partition.persistent ? 1 : 0;
    store_opts.name = ToIvText(partition.name);

    iv_web_store store = 0;
    if (api_->store_open(&store_opts, &store) != IV_WEB_OK || store == 0) return false;

    caps_ = caps;
    store_ = store;
    parent_ = native_parent_view;
    delegate_ = delegate;
    storage_ = params.storage;
    generation_ = params.generation;
    initial_url_ = params.initial_url;
    user_agent_ = params.user_agent;
    bounds_ = params.bounds;
    visible_ = params.initially_visible;
    muted_ = params.initially_muted;
    focused_ = false;
    fullscreen_ = false;
    phase_ = Phase::kActivating;

    if (params.storage.allow_cookie_sync_from_profile) {
      initial_cookies_ = params.initial_cookies;
      cookie_reconcile_ = std::make_unique<DrmInitialCookies>(params.initial_cookies);
      cookie_step_ = CookieStep::kReadingInitial;
      if (api_->cookies_for_url(store_, ToIvText(initial_url_),
                                &OnInitialCookiesReadStatic, this,
                                &cookie_req_) != IV_WEB_OK) {
        DetachAndDestroy();
        return false;
      }
      return true;
    }
    if (!CreateView()) {
      DetachAndDestroy();
      return false;
    }
    return true;
  }

  void DetachAndDestroy() override {
    delegate_ = nullptr;
    parent_ = nullptr;
    phase_ = Phase::kGone;
    focused_ = false;
    fullscreen_ = false;
    ClearCookieReconcile();
    writeback_url_.clear();
    writeback_inflight_host_.clear();
    writeback_pending_ = false;
    writeback_pending_url_.clear();
    pending_focus_ = false;

    const iv_web_request creq = cookie_req_;
    cookie_req_ = 0;
    const iv_web_request wreq = writeback_req_;
    writeback_req_ = 0;
    const iv_web_view view = view_;
    view_ = 0;
    const iv_web_store store = store_;
    store_ = 0;

    if (api_) {
      if (creq != 0 && api_->cancel) api_->cancel(creq);
      if (wreq != 0 && api_->cancel) api_->cancel(wreq);
      if (view != 0 && api_->destroy) api_->destroy(view);
      if (store != 0 && api_->store_close) api_->store_close(store);
    }
  }

  void SetBounds(const DrmContainerBounds& bounds) override {
    if (!attached() || !IsAlive() || bounds == bounds_) return;
    bounds_ = bounds;
    if (view_ != 0) {
      const iv_web_place place = ToIvPlace(bounds_);
      api_->set_place(view_, &place);
      if (visible_) ApplyOrderIfNeeded();
    }
  }

  void SetVisible(bool visible) override {
    if (!attached() || !IsAlive() || visible == visible_) return;
    if (!visible && phase_ == Phase::kActive &&
        storage_.allow_cookie_writeback_to_profile && !state_.url.empty()) {
      MaybeStartCookieWriteback(state_.url, /*force=*/true);
    }
    visible_ = visible;
    if (!visible_) {
      focused_ = false;
      pending_focus_ = false;
    }
    if (view_ != 0) {
      api_->set_visible(view_, visible_ ? 1 : 0);
      ApplyOrderIfNeeded();
    }
  }

  void SetMuted(bool muted) override {
    if (!attached() || !IsAlive() || muted == muted_) return;
    muted_ = muted;
    if (view_ != 0 && (caps_ & IV_WEB_CAN_MUTE) != 0) {
      api_->set_muted(view_, muted_ ? 1 : 0);
    }
  }

  void Focus() override {
    if (!attached() || phase_ != Phase::kActive || !visible_ || view_ == 0) return;
    api_->focus(view_);
  }

  void Navigate(std::string_view url) override {
    if (attached() && IsAlive() && view_ != 0) api_->load(view_, ToIvText(url));
  }
  void GoBack() override {
    if (attached() && IsAlive() && view_ != 0) api_->go(view_, -1);
  }
  void GoForward() override {
    if (attached() && IsAlive() && view_ != 0) api_->go(view_, 1);
  }
  void Reload(bool bypass_cache) override {
    if (attached() && IsAlive() && view_ != 0) api_->reload(view_, bypass_cache ? 1 : 0);
  }
  void Stop() override {
    if (attached() && IsAlive() && view_ != 0) api_->stop(view_);
  }
  void SetZoomFactor(double zoom_factor) override {
    if (!attached() || !IsAlive() || !std::isfinite(zoom_factor) || !(zoom_factor > 0.0)) return;
    if (view_ == 0) {
      pending_zoom_ = zoom_factor;
      return;
    }
    api_->set_zoom(view_, zoom_factor);
  }

  bool IsAlive() const override {
    return phase_ == Phase::kActivating || phase_ == Phase::kActive;
  }

  bool Reparent(void* new_parent, const DrmContainerBounds& bounds) {
    if (!attached() || !IsAlive() || !new_parent) return false;
    if (view_ != 0) {
      const iv_web_place place = ToIvPlace(bounds);
      if (api_->set_parent(view_, new_parent, &place) != IV_WEB_OK) return false;
    }
    parent_ = new_parent;
    bounds_ = bounds;
    if (view_ != 0) ApplyOrderIfNeeded();
    return true;
  }

  bool NeedsPeriodicCookieWriteback() const override {
    return storage_.allow_cookie_writeback_to_profile;
  }

  void PollPeriodicCookieWriteback() override {
    if (!attached() || phase_ != Phase::kActive ||
        !storage_.allow_cookie_writeback_to_profile || state_.url.empty() ||
        writeback_req_ != 0) {
      return;
    }
    const std::string host = detail::ExtractCookieThrottleHost(state_.url);
    if (host.empty()) return;
    if (has_last_writeback_ && last_writeback_host_ == host) {
      const int64_t elapsed = NowMonotonicSec() - last_writeback_sec_;
      if (elapsed >= 0 && elapsed < kDrmCookieReportMinIntervalSec) return;
    }
    writeback_pending_ = false;
    writeback_pending_url_.clear();
    MaybeStartCookieWriteback(state_.url, /*force=*/false);
  }

  void FlushPendingCookieWritebackIfDue() {
    if (!attached() || phase_ != Phase::kActive ||
        !storage_.allow_cookie_writeback_to_profile || !writeback_pending_ ||
        writeback_req_ != 0) {
      return;
    }
    const std::string& target_url =
        !state_.url.empty() ? state_.url : writeback_pending_url_;
    if (target_url.empty()) return;
    const std::string host = detail::ExtractCookieThrottleHost(target_url);
    if (host.empty()) return;
    if (has_last_writeback_ && last_writeback_host_ == host) {
      const int64_t elapsed = NowMonotonicSec() - last_writeback_sec_;
      if (elapsed >= 0 && elapsed < kDrmCookieReportMinIntervalSec) return;
    }
    const std::string url = target_url;
    writeback_pending_ = false;
    writeback_pending_url_.clear();
    MaybeStartCookieWriteback(url, /*force=*/false);
  }

 private:
  enum class Phase { kIdle, kActivating, kActive, kGone };
  enum class CookieStep { kNone, kReadingInitial, kDeleting, kWriting, kReadingBack };

  bool HasValidApi() const { return HasValidDrmWebViewApi(api_); }

  bool attached() const { return delegate_ != nullptr; }
  int64_t NowMonotonicSec() const {
    if (now_sec_fn_) return now_sec_fn_();
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  static iv_web_text ToIvText(std::string_view s) {
    return s.empty() ? iv_web_text{nullptr, 0} : iv_web_text{s.data(), s.size()};
  }
  static bool IsValidIvText(iv_web_text t) { return t.length == 0 || t.utf8 != nullptr; }
  static std::string FromIvText(iv_web_text t) {
    return (t.utf8 && t.length > 0) ? std::string(t.utf8, t.length) : std::string{};
  }

  static int32_t ToIvSameSite(DrmSameSite s) {
    switch (s) {
      case DrmSameSite::kUnspecified: return IV_WEB_SAME_SITE_UNSPECIFIED;
      case DrmSameSite::kNone: return IV_WEB_SAME_SITE_NONE;
      case DrmSameSite::kLax: return IV_WEB_SAME_SITE_LAX;
      case DrmSameSite::kStrict: return IV_WEB_SAME_SITE_STRICT;
    }
    return IV_WEB_SAME_SITE_UNSPECIFIED;
  }

  DrmSameSite FromIvSameSite(int32_t s) const {
    switch (s) {
      case IV_WEB_SAME_SITE_UNSPECIFIED: return DrmSameSite::kUnspecified;
      case IV_WEB_SAME_SITE_NONE:
        // WKWebView cannot distinguish Secure+Unspecified from SameSite=None.
        return backend_ == DrmContainerBackend::kWebKitFairPlay
                   ? DrmSameSite::kUnspecified : DrmSameSite::kNone;
      case IV_WEB_SAME_SITE_LAX: return DrmSameSite::kLax;
      case IV_WEB_SAME_SITE_STRICT: return DrmSameSite::kStrict;
      default: return DrmSameSite::kUnspecified;
    }
  }

  static std::string_view ErrorReason(int32_t error) {
    switch (error) {
      case IV_WEB_ERROR_LOAD: return "load_failed";
      case IV_WEB_ERROR_RENDERER_GONE: return "renderer_gone";
      case IV_WEB_ERROR_BROWSER_GONE: return "browser_gone";
      case IV_WEB_ERROR_UNRESPONSIVE: return "unresponsive";
      case IV_WEB_ERROR_CREATE: return "create_failed";
      case IV_WEB_ERROR_STORE_CLEARED: return "store_cleared";
      default: return "unknown_error";
    }
  }

  void ApplyOrderIfNeeded() {
    if (!order_resolver_ || !api_ || !api_->set_order || view_ == 0 || !parent_) {
      return;
    }
    void* self_view = api_->native_view ? api_->native_view(view_) : nullptr;
    const DrmWebViewOrderTarget target =
        order_resolver_(parent_, self_view, visible_);
    if (!target.apply) return;
    api_->set_order(view_, target.sibling, target.above);
  }

  iv_web_place ToIvPlace(const DrmContainerBounds& b) const {
    iv_web_place p{};
    p.struct_size = sizeof(p);
    const bool scale_ok =
        std::isfinite(b.device_scale_factor) && b.device_scale_factor > 0.0f;
    p.scale_known = scale_ok ? 1u : 0u;
    const double scale =
        scale_ok ? static_cast<double>(b.device_scale_factor) : 0.0;
    p.scale = scale;
    if (backend_ == DrmContainerBackend::kWebView2 && scale_ok) {
      // Match `win_webview.cpp:apply_place` (`llround(dip * scale)`): snap
      // trailing/bottom edges to exact Win32 physical client pixels via
      // `DrmDipToWinPixels`, then divide by `scale` so `llround` round-trips
      // to the exact integer pixel rect at fractional DPIs (125%/150%/175%).
      const DrmInvarPixelRect px = DrmDipToWinPixels(b, /*dpi=*/0);
      p.x = static_cast<double>(px.x) / scale;
      p.y = static_cast<double>(px.y) / scale;
      p.width = static_cast<double>(px.width) / scale;
      p.height = static_cast<double>(px.height) / scale;
    } else {
      p.x = static_cast<double>(b.x);
      p.y = static_cast<double>(b.y);
      p.width = b.width > 0 ? static_cast<double>(b.width) : 0.0;
      p.height = b.height > 0 ? static_cast<double>(b.height) : 0.0;
    }
    const DrmCornerRadii corners = b.EffectiveCornerRadii();
    auto safe_radius = [](float r) -> double {
      return (std::isfinite(r) && r > 0.0f) ? static_cast<double>(r) : 0.0;
    };
    p.radii[0] = safe_radius(corners.top_left);
    p.radii[1] = safe_radius(corners.top_right);
    p.radii[2] = safe_radius(corners.bottom_right);
    p.radii[3] = safe_radius(corners.bottom_left);
    return p;
  }

  std::string NormalizePartitionSite(std::string_view site) const {
    constexpr std::string_view kHttpsPrefix = "https://";
    if (site.size() <= kHttpsPrefix.size()) {
      return {};
    }
    for (size_t i = 0; i < kHttpsPrefix.size(); ++i) {
      if (DrmAsciiToLower(site[i]) != kHttpsPrefix[i]) {
        return {};
      }
    }
    std::string out;
    if (partition_site_normalizer_) {
      out = partition_site_normalizer_(site);
    } else {
      const std::string_view rest = site.substr(kHttpsPrefix.size());
      const size_t end = rest.find_first_of(":/?#");
      out.assign(end == std::string_view::npos ? rest : rest.substr(0, end));
    }
    for (char& ch : out) ch = DrmAsciiToLower(ch);
    return IsCanonicalDrmDomain(out) ? out : std::string{};
  }

  bool ConvertIvCookies(const iv_web_cookie* cookies, size_t count,
                        std::vector<DrmCookieRecord>* out) const {
    out->clear();
    if (count > 0 && cookies == nullptr) return false;
    out->reserve(count);
    constexpr double kMaxSafeUnixDouble = 9223372036854774784.0;
    for (size_t i = 0; i < count; ++i) {
      const iv_web_cookie* c = zan_wv_cookie_at(cookies, i);
      if (!c || c->struct_size < sizeof(iv_web_cookie) ||
          !IsValidIvText(c->name) || !IsValidIvText(c->value) ||
          !IsValidIvText(c->domain) || !IsValidIvText(c->path) ||
          !IsValidIvText(c->partition_site) ||
          !std::isfinite(c->expires_unix) || c->expires_unix < 0.0 ||
          c->expires_unix > kMaxSafeUnixDouble) {
        out->clear();
        return false;
      }
      const std::string raw_partition = FromIvText(c->partition_site);
      std::string partition_site;
      bool partition_cross_site_ancestor = false;
      if (raw_partition.empty()) {
        if (c->partition_cross_site_ancestor != 0) {
          out->clear();
          return false;
        }
      } else {
        partition_site = NormalizePartitionSite(raw_partition);
        if (partition_site.empty()) {
          continue;
        }
        partition_cross_site_ancestor = (c->partition_cross_site_ancestor != 0);
      }

      std::string domain = FromIvText(c->domain);
      if (c->host_only == 0 && !domain.empty() && domain.front() == '.') {
        domain.erase(domain.begin());
      }
      for (char& ch : domain) ch = DrmAsciiToLower(ch);

      DrmCookieRecord rec;
      rec.name = FromIvText(c->name);
      rec.value = FromIvText(c->value);
      rec.domain = std::move(domain);
      rec.path = FromIvText(c->path);
      rec.secure = c->secure != 0;
      rec.http_only = c->http_only != 0;
      rec.same_site = FromIvSameSite(c->same_site);
      rec.expires_unix_sec = static_cast<int64_t>(c->expires_unix);
      rec.host_only = c->host_only != 0;
      rec.partition_site = std::move(partition_site);
      rec.partition_cross_site_ancestor = partition_cross_site_ancestor;
      out->push_back(std::move(rec));
    }
    return true;
  }

  void ClearCookieReconcile() {
    cookie_reconcile_.reset();
    initial_cookies_.clear();
    pending_zoom_.reset();
    cookie_step_ = CookieStep::kNone;
  }

  void FailActivation(std::string_view reason) {
    DrmContainerHostDelegate* d = delegate_;
    const uint64_t gen = generation_;
    const std::string reason_copy(reason);
    DetachAndDestroy();
    if (d) d->OnDrmContainerActivationFailed(gen, reason_copy);
  }

  bool CreateView() {
    const iv_web_place place = ToIvPlace(bounds_);
    callbacks_ = iv_web_callbacks{};
    callbacks_.struct_size = sizeof(callbacks_);
    callbacks_.abi_version = IV_WEB_ABI_V1;
    callbacks_.context = this;
    callbacks_.state = &OnStateStatic;
    callbacks_.opened = &OnOpenedStatic;
    callbacks_.key = &OnKeyStatic;

    iv_web_options opts{};
    opts.struct_size = sizeof(opts);
    opts.visible = visible_ ? 1 : 0;
    opts.parent = parent_;
    opts.store = store_;
    opts.place = &place;
    opts.url = ToIvText(initial_url_);
    opts.muted = (muted_ && (caps_ & IV_WEB_CAN_MUTE) != 0) ? 1 : 0;
    opts.background_playback = 1;
    opts.soft_corners =
        (backend_ == DrmContainerBackend::kWebView2 && (caps_ & IV_WEB_CAN_ROUND_SOFT) != 0) ? 1 : 0;
    opts.user_agent = ToIvText(user_agent_);
    opts.callbacks = &callbacks_;

    iv_web_view view = 0;
    if (api_->create(&opts, &view) != IV_WEB_OK || view == 0) return false;
    view_ = view;
    ApplyOrderIfNeeded();
    if (pending_zoom_) {
      const double z = *pending_zoom_;
      pending_zoom_.reset();
      api_->set_zoom(view_, z);
    }
    return true;
  }

  void StartCookieWriteOrReadBack() {
    const auto& to_write = cookie_reconcile_->to_write();
    if (to_write.empty()) {
      if (!cookie_reconcile_->OnWritten({})) {
        FailActivation(cookie_reconcile_->failure());
        return;
      }
      StartCookieReadBack();
      return;
    }
    for (const DrmCookieRecord& rec : to_write) {
      if (rec.partition_site.empty()) {
        if (rec.partition_cross_site_ancestor) {
          cookie_reconcile_->OnWritten(
              std::vector<DrmCookieWrite>(to_write.size(), DrmCookieWrite::kNotWritten));
          FailActivation(cookie_reconcile_->failure());
          return;
        }
      } else {
        if (!IsCanonicalDrmDomain(rec.partition_site) ||
            (backend_ == DrmContainerBackend::kWebKitFairPlay &&
             rec.partition_cross_site_ancestor)) {
          cookie_reconcile_->OnWritten(
              std::vector<DrmCookieWrite>(to_write.size(), DrmCookieWrite::kNotWritten));
          FailActivation(cookie_reconcile_->failure());
          return;
        }
      }
    }
    std::vector<std::string> partition_storage;
    partition_storage.reserve(to_write.size());
    std::vector<iv_web_cookie> iv_cookies;
    iv_cookies.reserve(to_write.size());
    for (const DrmCookieRecord& rec : to_write) {
      iv_web_cookie c{};
      c.struct_size = sizeof(c);
      c.host_only = rec.host_only ? 1 : 0;
      c.secure = rec.secure ? 1 : 0;
      c.http_only = rec.http_only ? 1 : 0;
      c.same_site = ToIvSameSite(rec.same_site);
      c.expires_unix = static_cast<double>(rec.expires_unix_sec);
      c.name = ToIvText(rec.name);
      c.value = ToIvText(rec.value);
      c.domain = ToIvText(rec.domain);
      c.path = ToIvText(rec.path);
      if (!rec.partition_site.empty()) {
        partition_storage.push_back("https://" + rec.partition_site);
        c.partition_site = ToIvText(partition_storage.back());
        c.partition_cross_site_ancestor = rec.partition_cross_site_ancestor ? 1 : 0;
      }
      iv_cookies.push_back(c);
    }
    cookie_step_ = CookieStep::kWriting;
    if (api_->cookies_set(store_, iv_cookies.data(), iv_cookies.size(),
                          &OnInitialCookiesWrittenStatic, this,
                          &cookie_req_) != IV_WEB_OK) {
      cookie_req_ = 0;
      cookie_reconcile_->OnWritten(
          std::vector<DrmCookieWrite>(to_write.size(), DrmCookieWrite::kNotWritten));
      FailActivation(cookie_reconcile_->failure());
    }
  }

  void StartCookieReadBack() {
    cookie_step_ = CookieStep::kReadingBack;
    if (api_->cookies_for_url(store_, ToIvText(initial_url_),
                              &OnInitialCookiesReadStatic, this,
                              &cookie_req_) != IV_WEB_OK) {
      cookie_req_ = 0;
      cookie_reconcile_->OnStoreReadBack(false, {});
      FailActivation(cookie_reconcile_->failure());
    }
  }

  static void OnInitialCookiesReadStatic(void* ctx, iv_web_request req, iv_web_result res,
                                         const iv_web_cookie* cookies, size_t count) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnInitialCookiesRead(req, res, cookies, count);
  }

  void OnInitialCookiesRead(iv_web_request request, iv_web_result result,
                            const iv_web_cookie* cookies, size_t count) {
    if (!attached() || phase_ != Phase::kActivating || !cookie_reconcile_ || request != cookie_req_) return;
    cookie_req_ = 0;
    std::vector<DrmCookieRecord> parsed;
    const bool ok = (result == IV_WEB_OK) && ConvertIvCookies(cookies, count, &parsed);
    if (cookie_step_ == CookieStep::kReadingInitial) {
      if (!cookie_reconcile_->OnStoreRead(ok, parsed)) { FailActivation(cookie_reconcile_->failure()); return; }
      const auto& to_del = cookie_reconcile_->to_delete();
      if (to_del.empty()) {
        if (!cookie_reconcile_->OnDeleted({})) { FailActivation(cookie_reconcile_->failure()); return; }
        StartCookieWriteOrReadBack();
        return;
      }
      // Domain cookies need leading '.' in iv_web_cookie_key.domain (apple_webview.m).
      std::vector<std::string> domain_storage;
      domain_storage.reserve(to_del.size());
      std::vector<std::string> partition_storage;
      partition_storage.reserve(to_del.size());
      for (const DrmCookieRecord& rec : to_del) {
        if (!rec.partition_site.empty() && !IsCanonicalDrmDomain(rec.partition_site)) {
          cookie_reconcile_->OnDeleted(
              std::vector<DrmCookieDeletion>(to_del.size(), DrmCookieDeletion::kStillThere));
          FailActivation(cookie_reconcile_->failure());
          return;
        }
        domain_storage.push_back(rec.host_only ? rec.domain : ("." + rec.domain));
        partition_storage.push_back(
            rec.partition_site.empty() ? std::string{} : ("https://" + rec.partition_site));
      }
      std::vector<iv_web_cookie_key> keys;
      keys.reserve(to_del.size());
      for (size_t i = 0; i < to_del.size(); ++i) {
        iv_web_cookie_key k{};
        k.struct_size = sizeof(k);
        k.name = ToIvText(to_del[i].name);
        k.domain = ToIvText(domain_storage[i]);
        k.path = ToIvText(to_del[i].path);
        if (!partition_storage[i].empty()) {
          k.partition_site = ToIvText(partition_storage[i]);
          k.partition_cross_site_ancestor = to_del[i].partition_cross_site_ancestor ? 1 : 0;
        }
        keys.push_back(k);
      }
      cookie_step_ = CookieStep::kDeleting;
      if (api_->cookies_delete(store_, keys.data(), keys.size(),
                               &OnInitialCookiesDeletedStatic, this, &cookie_req_) != IV_WEB_OK) {
        cookie_req_ = 0;
        cookie_reconcile_->OnDeleted(
            std::vector<DrmCookieDeletion>(to_del.size(), DrmCookieDeletion::kStillThere));
        FailActivation(cookie_reconcile_->failure());
      }
      return;
    }
    if (cookie_step_ == CookieStep::kReadingBack) {
      if (!cookie_reconcile_->OnStoreReadBack(ok, parsed)) { FailActivation(cookie_reconcile_->failure()); return; }
      for (const DrmCookieRecord& given : initial_cookies_) {
        bool value_ok = false;
        for (const DrmCookieRecord& other : parsed) {
          if (IsSameDrmCookie(given, other)) { value_ok = (other.value == given.value); break; }
        }
        if (!value_ok) { FailActivation(kDrmCookieNotWrittenFailure); return; }
      }
      const std::optional<double> saved_zoom = pending_zoom_;
      ClearCookieReconcile();
      pending_zoom_ = saved_zoom;
      if (!CreateView()) FailActivation("create_failed");
    }
  }

  static void OnInitialCookiesDeletedStatic(void* ctx, iv_web_request req, iv_web_result res) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnInitialCookiesDeleted(req, res);
  }
  void OnInitialCookiesDeleted(iv_web_request request, iv_web_result result) {
    if (!attached() || phase_ != Phase::kActivating || !cookie_reconcile_ ||
        cookie_step_ != CookieStep::kDeleting || request != cookie_req_) return;
    cookie_req_ = 0;
    const size_t n = cookie_reconcile_->to_delete().size();
    if (!cookie_reconcile_->OnDeleted(std::vector<DrmCookieDeletion>(
            n, result == IV_WEB_OK ? DrmCookieDeletion::kDeleted : DrmCookieDeletion::kStillThere))) {
      FailActivation(cookie_reconcile_->failure());
      return;
    }
    StartCookieWriteOrReadBack();
  }

  static void OnInitialCookiesWrittenStatic(void* ctx, iv_web_request req, iv_web_result res) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnInitialCookiesWritten(req, res);
  }
  void OnInitialCookiesWritten(iv_web_request request, iv_web_result result) {
    if (!attached() || phase_ != Phase::kActivating || !cookie_reconcile_ ||
        cookie_step_ != CookieStep::kWriting || request != cookie_req_) return;
    cookie_req_ = 0;
    const size_t n = cookie_reconcile_->to_write().size();
    if (!cookie_reconcile_->OnWritten(std::vector<DrmCookieWrite>(
            n, result == IV_WEB_OK ? DrmCookieWrite::kWritten : DrmCookieWrite::kNotWritten))) {
      FailActivation(cookie_reconcile_->failure());
      return;
    }
    StartCookieReadBack();
  }

  void MaybeStartCookieWriteback(std::string_view url, bool force) {
    if (!attached() || phase_ != Phase::kActive ||
        !storage_.allow_cookie_writeback_to_profile || store_ == 0 || url.empty()) {
      return;
    }
    const std::string host = detail::ExtractCookieThrottleHost(url);
    if (host.empty()) return;
    if (writeback_req_ != 0) {
      if (!force && host == writeback_inflight_host_) {
        writeback_pending_ = true;
        writeback_pending_url_ = std::string(url);
        return;
      }
      const iv_web_request prev = writeback_req_;
      writeback_req_ = 0;
      writeback_url_.clear();
      writeback_inflight_host_.clear();
      api_->cancel(prev);
    }
    if (!force && has_last_writeback_ && last_writeback_host_ == host) {
      const int64_t elapsed = NowMonotonicSec() - last_writeback_sec_;
      if (elapsed >= 0 && elapsed < kDrmCookieReportMinIntervalSec) {
        writeback_pending_ = true;
        writeback_pending_url_ = std::string(url);
        return;
      }
    }
    writeback_pending_ = false;
    writeback_pending_url_.clear();
    writeback_url_ = std::string(url);
    writeback_inflight_host_ = host;
    if (api_->cookies_for_url(store_, ToIvText(writeback_url_),
                              &OnWritebackCookiesReadStatic, this,
                              &writeback_req_) != IV_WEB_OK) {
      writeback_req_ = 0;
      writeback_url_.clear();
      writeback_inflight_host_.clear();
    }
  }

  static void OnWritebackCookiesReadStatic(void* ctx, iv_web_request req, iv_web_result res,
                                           const iv_web_cookie* cookies, size_t count) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnWritebackCookiesRead(req, res, cookies, count);
  }

  void OnWritebackCookiesRead(iv_web_request request, iv_web_result result,
                              const iv_web_cookie* cookies, size_t count) {
    if (!attached() || phase_ != Phase::kActive || request != writeback_req_ ||
        !storage_.allow_cookie_writeback_to_profile) {
      return;
    }
    writeback_req_ = 0;
    const std::string page_url = std::move(writeback_url_);
    writeback_url_.clear();
    const std::string done_host = std::move(writeback_inflight_host_);
    writeback_inflight_host_.clear();
    const bool url_moved = !state_.url.empty() && state_.url != page_url;
    const bool pending_other_url =
        writeback_pending_ && !writeback_pending_url_.empty() &&
        writeback_pending_url_ != page_url;
    const bool stale_page = url_moved || pending_other_url;
    if (result == IV_WEB_OK) {
      std::vector<DrmCookieRecord> parsed;
      if (ConvertIvCookies(cookies, count, &parsed) && AreWellFormedDrmCookies(parsed)) {
        if (!stale_page) {
          has_last_writeback_ = true;
          last_writeback_host_ = done_host;
          last_writeback_sec_ = NowMonotonicSec();
        }
        delegate_->OnDrmCookiesChanged(page_url, std::move(parsed));
        if (!attached() || phase_ != Phase::kActive) return;
      }
    }
    if (stale_page && !state_.url.empty()) {
      writeback_pending_ = false;
      writeback_pending_url_.clear();
      MaybeStartCookieWriteback(state_.url, /*force=*/false);
      return;
    }
    FlushPendingCookieWritebackIfDue();
  }

  static void OnOpenedStatic(void* ctx, iv_web_view view, int32_t error, iv_web_text why) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnOpened(view, error, why);
  }

  void OnOpened(iv_web_view view, int32_t error, iv_web_text why) {
    if (!attached() || phase_ != Phase::kActivating || view != view_) return;
    if (error == IV_WEB_ERROR_NONE) {
      phase_ = Phase::kActive;
      DrmContainerHostDelegate* d = delegate_;
      const uint64_t gen = generation_;
      d->OnDrmContainerActivated(gen);
      if (!attached() || phase_ != Phase::kActive || view_ != view) return;
      if (pending_focus_) {
        pending_focus_ = false;
        if (visible_ && !focused_) {
          focused_ = true;
          delegate_->OnDrmContainerFocusChanged(true);
          if (!attached() || phase_ != Phase::kActive || view_ != view) return;
        }
      }
      if (has_state_ && !state_.is_loading && !state_.url.empty() &&
          storage_.allow_cookie_writeback_to_profile) {
        MaybeStartCookieWriteback(state_.url, /*force=*/false);
      }
      return;
    }
    const std::string reason = (IsValidIvText(why) && why.length > 0)
                                   ? FromIvText(why) : std::string(ErrorReason(error));
    FailActivation(reason);
  }

  static void OnStateStatic(void* ctx, iv_web_view view, const iv_web_state* st) {
    if (ctx) static_cast<DrmWebViewContainerHost*>(ctx)->OnState(view, st);
  }

  void OnState(iv_web_view view, const iv_web_state* st) {
    if (!attached() || !IsAlive() || view != view_ || !st ||
        st->struct_size < sizeof(iv_web_state)) {
      return;
    }
    if (st->error == IV_WEB_ERROR_RENDERER_GONE ||
        st->error == IV_WEB_ERROR_BROWSER_GONE ||
        st->error == IV_WEB_ERROR_STORE_CLEARED) {
      if (phase_ == Phase::kActivating) {
        FailActivation(ErrorReason(st->error));
        return;
      }
      if (phase_ == Phase::kActive) {
        DrmContainerHostDelegate* d = delegate_;
        const uint64_t gen = generation_;
        phase_ = Phase::kGone;
        focused_ = false;
        if (writeback_req_ != 0) {
          const iv_web_request wreq = writeback_req_;
          writeback_req_ = 0;
          writeback_url_.clear();
          writeback_inflight_host_.clear();
          api_->cancel(wreq);
        }
        writeback_pending_ = false;
        writeback_pending_url_.clear();
        pending_focus_ = false;
        d->OnDrmContainerCrashed(gen);
        return;
      }
    }

    DrmNavigationState next = state_;
    if (IsValidIvText(st->url)) next.url = FromIvText(st->url);
    if (IsValidIvText(st->title)) next.title = FromIvText(st->title);
    if (IsValidIvText(st->icon_url)) next.favicon_url = FromIvText(st->icon_url);
    next.can_go_back = st->can_go_back != 0;
    next.can_go_forward = st->can_go_forward != 0;
    next.is_loading = st->loading != 0;
    next.is_audible = ((caps_ & IV_WEB_CAN_HEAR) != 0) && (st->audible != 0);

    const bool was_loading = has_state_ && state_.is_loading;
    const std::string prev_url = state_.url;
    const bool nav_changed = !has_state_ || !(next == state_);
    const bool load_finished =
        (was_loading && !next.is_loading) ||
        (!next.url.empty() && next.url != prev_url && !next.is_loading);
    const bool new_focused = st->focused != 0;
    const bool focus_event =
        (st->changed & IV_WEB_CHANGED_FOCUS) != 0 || (new_focused != focused_);
    const bool new_fullscreen =
        ((caps_ & IV_WEB_CAN_FULLSCREEN) != 0) && (st->fullscreen != 0);
    const bool fullscreen_event =
        backend_ == DrmContainerBackend::kWebView2 &&
        ((st->changed & IV_WEB_CHANGED_FULLSCREEN) != 0 ||
         new_fullscreen != fullscreen_);

    if (nav_changed) {
      has_state_ = true;
      state_ = next;
      delegate_->OnDrmNavigationStateChanged(state_);
      if (!attached() || !IsAlive() || view_ != view) return;
    }
    if (focus_event) {
      if (phase_ == Phase::kActivating) {
        pending_focus_ = new_focused;
      } else if (new_focused) {
        if (phase_ == Phase::kActive && visible_ && !focused_) {
          focused_ = true;
          delegate_->OnDrmContainerFocusChanged(true);
          if (!attached() || !IsAlive() || view_ != view) return;
        }
      } else if (focused_) {
        focused_ = false;
        delegate_->OnDrmContainerFocusChanged(false);
        if (!attached() || !IsAlive() || view_ != view) return;
      }
    }
    if (fullscreen_event && phase_ == Phase::kActive &&
        new_fullscreen != fullscreen_) {
      fullscreen_ = new_fullscreen;
      delegate_->OnDrmContainerFullscreenChanged(fullscreen_);
      if (!attached() || !IsAlive() || view_ != view) return;
    }
    if (load_finished && phase_ == Phase::kActive &&
        storage_.allow_cookie_writeback_to_profile && !state_.url.empty()) {
      MaybeStartCookieWriteback(state_.url, /*force=*/false);
    }
  }

  static int32_t OnKeyStatic(void* ctx, iv_web_view view, const iv_web_key* ev) {
    return ctx ? static_cast<DrmWebViewContainerHost*>(ctx)->OnKey(view, ev) : 0;
  }

  int32_t OnKey(iv_web_view view, const iv_web_key* ev) {
    if (!attached() || phase_ != Phase::kActive || view != view_ || !ev ||
        ev->struct_size < sizeof(iv_web_key)) {
      return 0;
    }
    const DrmHostShortcut shortcut = ClassifyWebViewDrmKey(backend_, *ev);
    if (shortcut == DrmHostShortcut::kNone) return 0;
    delegate_->OnDrmHostShortcut(shortcut);
    return 1;
  }

  ZAN_DRM_RAW_PTR_EXCLUSION const ZanWebViewApi* api_ = nullptr;
  DrmContainerBackend backend_ = DrmContainerBackend::kWebKitFairPlay;
  std::function<int64_t()> now_sec_fn_;
  PartitionSiteNormalizer partition_site_normalizer_;
  OrderResolver order_resolver_;
  ZAN_DRM_RAW_PTR_EXCLUSION DrmContainerHostDelegate* delegate_ = nullptr;
  ZAN_DRM_RAW_PTR_EXCLUSION void* parent_ = nullptr;

  uint32_t caps_ = 0;
  iv_web_store store_ = 0;
  iv_web_view view_ = 0;
  iv_web_request cookie_req_ = 0;
  iv_web_request writeback_req_ = 0;
  iv_web_callbacks callbacks_{};

  DrmStoragePolicy storage_;
  uint64_t generation_ = 0;
  std::string initial_url_;
  std::string user_agent_;
  DrmContainerBounds bounds_;
  DrmNavigationState state_;

  std::unique_ptr<DrmInitialCookies> cookie_reconcile_;
  std::vector<DrmCookieRecord> initial_cookies_;
  std::optional<double> pending_zoom_;
  CookieStep cookie_step_ = CookieStep::kNone;

  std::string writeback_url_;
  std::string writeback_inflight_host_;
  std::string last_writeback_host_;
  std::string writeback_pending_url_;
  int64_t last_writeback_sec_ = 0;
  bool has_last_writeback_ = false;
  bool writeback_pending_ = false;

  bool attached_once_ = false;
  bool visible_ = false;
  bool muted_ = false;
  bool focused_ = false;
  bool fullscreen_ = false;
  bool pending_focus_ = false;
  bool has_state_ = false;
  Phase phase_ = Phase::kIdle;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_WEBVIEW_HOST_H_
