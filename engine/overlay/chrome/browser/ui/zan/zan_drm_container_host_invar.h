#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_container_partition.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

#if defined(__has_include)
#if __has_include("base/memory/raw_ptr_exclusion.h")
#include "base/memory/raw_ptr_exclusion.h"
#define ZAN_DRM_RAW_PTR_EXCLUSION RAW_PTR_EXCLUSION
#endif
#endif
#ifndef ZAN_DRM_RAW_PTR_EXCLUSION
#define ZAN_DRM_RAW_PTR_EXCLUSION
#endif

namespace zan {

// The Invar-backed `DrmContainerHost` shared by macOS (`kWebKitFairPlay`,
// WKWebView) and Windows (`kWebView2`, WebView2): the system web view Invar
// already hosts (`NativeView::browser`) in an embedded surface of kind
// `drm_container` (`ui/packages/zan_shell/src/drm_container_surface.pion`).
// This file is the whole of the contract's logic and is free of Chromium
// (except the optional `base/memory/raw_ptr_exclusion.h` annotation when
// compiled inside Chromium) and platform headers, so it is compiled and
// tested offline; `DrmInvarSurface` is
// what touches a window and the UI library. (`DrmInvarSurface` is this
// surface's shape, not a platform-neutral one: a move to Invar's C-level web
// view will change it, and the host with it where that view can do more.)

// What Invar's view cannot do at the pinned revision. Left undone and never
// worked around (the requests are with Invar; see `docs/mixed-drm-tab.md`),
// and never passed off as done: `kDrmInvarUnsupported` says all of it to
// whoever decides whether this container may be turned on, and each call
// that asks for one of the first five is told to the surface
// (`DrmInvarSurface::Unsupported`, once a call) and its bit kept in
// `unsupported_used()` (which were asked for, not how many times).
enum DrmInvarUnsupportedBit : uint32_t {
  // `SetMuted(true)` / `initially_muted`: remembered, not applied.
  kDrmInvarNoMute = 1u << 0,
  // `Focus()`: nothing happens; `OnDrmContainerFocusChanged` never comes.
  kDrmInvarNoFocus = 1u << 1,
  // `Reload(true)` reloads without bypassing the cache.
  kDrmInvarNoBypassCacheReload = 1u << 2,
  // A surface that is not visible does not create its web view, so an
  // `Attach` with `initially_visible = false` activates only once shown.
  kDrmInvarNoHiddenLoad = 1u << 3,
  // `DrmNavigationState::url` is the address last asked for after a
  // `Navigate`, not yet the one that committed. Between the asking and the
  // commit it must not be what decides anything by site (which site stays
  // in the container, whose cookies go where).
  kDrmInvarNoCommittedUrl = 1u << 4,
  // `DrmNavigationState::is_audible` is always false.
  kDrmInvarNoAudible = 1u << 5,
  // `OnDrmHostShortcut` never comes: the view hands no key to its host.
  kDrmInvarNoShortcuts = 1u << 6,
  // `OnDrmCookiesChanged` never comes: cookie values cannot be read. With
  // it the host cannot say it reports cookies, so a container is given none
  // of its Profile's and is never signed in: part of the contract's seventh
  // required item, with `kDrmInvarNoUnspecifiedSameSite` and
  // `kDrmInvarNoCookieReconcile`.
  kDrmInvarNoCookieReport = 1u << 7,
  // A renderer that exits after activation is not told apart from a page
  // that did not load: only the web view itself ending is a crash.
  kDrmInvarNoRendererCrash = 1u << 8,
  // An initial cookie whose SameSite is unspecified cannot be written as it
  // is: the surface fails that activation (`cookies_unsupported`) before
  // any cookie is written, and never writes it as another. Until the pinned
  // Invar writes `unspecified` (invar#2603).
  kDrmInvarNoUnspecifiedSameSite = 1u << 9,
  // `DrmNavigationState::can_go_back` / `can_go_forward` are not known to be
  // true to the page: the surface tells both and this host passes on what
  // it is given, but nothing yet fills them in from the surface's words (that
  // is the wiring to a window, not written), and no test has seen either
  // become true on a real web view. Not Invar's to give: cleared with that
  // wiring and its tests.
  kDrmInvarNoBackForward = 1u << 10,
  // At its start a kept store is not made to hold the Profile's cookies and
  // no others: what is there and the Profile does not have is not deleted,
  // and nothing reads the store back to see that it is gone. Depends on
  // Invar's per-cookie delete/write status (invar#2723, invar#2724); writing
  // an expired cookie and reading back does not clear this bit. The other
  // half of the contract's seventh required item: clearing
  // `kDrmInvarNoCookieReport` does not clear this.
  kDrmInvarNoCookieReconcile = 1u << 11,
};
inline constexpr uint32_t kDrmInvarUnsupported = (1u << 12) - 1;
// What the macOS WKWebView host does not yet do on `DrmInvarContainerHost` at
// the `invar` revision pinned in `ui/deps.env`. Strictly follows
// `docs/mixed-drm-tab.md` section 6 ("clear a bit only after end-to-end
// verification"): hidden load, mute, focus, and renderer crash are kept set
// here because they have not been wired and verified end-to-end through
// `DrmInvarContainerHost`, and the macOS production path has moved to
// `DrmWebViewContainerHost` / `iv_webview.h`. `kDrmInvarMacUnsupported`
// therefore keeps `DrmInvarContainerHost` fail-open on macOS.
inline constexpr uint32_t kDrmInvarMacUnsupported =
    kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
    kDrmInvarNoRendererCrash | kDrmInvarNoBypassCacheReload |
    kDrmInvarNoCommittedUrl | kDrmInvarNoAudible | kDrmInvarNoShortcuts |
    kDrmInvarNoCookieReport | kDrmInvarNoUnspecifiedSameSite |
    kDrmInvarNoBackForward | kDrmInvarNoCookieReconcile;
// Blocking bits that must all be 0 for a host to be runtime-ready: while any
// of these is in a platform's unsupported mask, that host fails open to
// Chromium. The remaining bits are lesser service that does not block runtime
// readiness, each documented in the contract as what the user then sees.
inline constexpr uint32_t kDrmInvarBlocksRuntimeReady =
    kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
    kDrmInvarNoBackForward | kDrmInvarNoRendererCrash | kDrmInvarNoShortcuts |
    kDrmInvarNoUnspecifiedSameSite | kDrmInvarNoCookieReport |
    kDrmInvarNoCookieReconcile;

// Classifies a key event forwarded by a Windows web view into a browser
// shortcut. Accepted `key` vocabulary: ASCII/VK-normalized single characters
// (non-Latin layouts must pass the VK-normalized Latin character) and the
// named keys `"Tab"`, `"F5"`, `"PageUp"`, and `"PageDown"`. Rejects anything
// with Alt up front so AltGr combinations (such as Right Alt+E -> `€` on
// German keyboards, which Windows reports as Ctrl+Alt) always stay with the
// page.
inline constexpr DrmHostShortcut ClassifyWindowsDrmKey(std::string_view key,
                                                       bool ctrl,
                                                       bool shift,
                                                       bool alt) {
  if (alt || key.empty()) {
    return DrmHostShortcut::kNone;
  }
  if (key.size() == 1) {
    return ClassifyDrmHostShortcut(DrmPlatform::kWindows, key.front(), ctrl,
                                   shift, false);
  }
  if (key == "Tab") {
    if (!ctrl) {
      return DrmHostShortcut::kNone;
    }
    return shift ? DrmHostShortcut::kPrevTab : DrmHostShortcut::kNextTab;
  }
  if (key == "F5") {
    if (ctrl && shift) {
      return DrmHostShortcut::kNone;
    }
    return (ctrl || shift) ? DrmHostShortcut::kReloadBypassCache
                           : DrmHostShortcut::kReload;
  }
  if (key == "PageDown") {
    return (ctrl && !shift) ? DrmHostShortcut::kNextTab
                            : DrmHostShortcut::kNone;
  }
  if (key == "PageUp") {
    return (ctrl && !shift) ? DrmHostShortcut::kPrevTab
                            : DrmHostShortcut::kNone;
  }
  return DrmHostShortcut::kNone;
}

// Classifies a key event forwarded by a macOS WKWebView into a browser
// shortcut. Accepted `key` vocabulary: AppKit `charactersIgnoringModifiers`
// single characters (non-Latin layouts must pass the Latin character for the
// physical key, e.g. `'w'`/`'t'`/`'l'`/`'r'` for `Cmd+W/T/L/R` under a
// Cyrillic layout; including `0x19` `NSBackTabCharacter` and `'\t'`) and DOM
// `"Tab"`. Cmd+key delegates to `ClassifyDrmHostShortcut`; without Cmd, only
// Ctrl+Tab / Ctrl+Shift+Tab (including `0x19`) switch tabs.
inline constexpr DrmHostShortcut ClassifyMacDrmKey(std::string_view key,
                                                   bool cmd,
                                                   bool ctrl,
                                                   bool shift,
                                                   bool alt) {
  if (alt || key.empty()) {
    return DrmHostShortcut::kNone;
  }
  if (!cmd) {
    if (ctrl) {
      if (key == "\x19") {
        return DrmHostShortcut::kPrevTab;
      }
      if (key == "\t" || key == "Tab") {
        return shift ? DrmHostShortcut::kPrevTab : DrmHostShortcut::kNextTab;
      }
    }
    return DrmHostShortcut::kNone;
  }
  if (ctrl) {
    return DrmHostShortcut::kNone;
  }
  if (key.size() == 1 && key.front() != '\t' && key.front() != '\x19') {
    return ClassifyDrmHostShortcut(DrmPlatform::kMacOS, key.front(), true,
                                   shift, false);
  }
  return DrmHostShortcut::kNone;
}

// An open is named by its generation on the surface too, whose numbers are
// 32-bit: one above this is refused by `Attach`, never truncated.
inline constexpr uint64_t kDrmInvarMaxGeneration = 2147483646;

// What one open of the surface is asked for.
struct DrmInvarOpen {
  uint64_t generation = 0;
  std::string url;
  // Invar's cookie partition: one per browser Profile, or one of this host's
  // own that is never kept on the device.
  std::string partition;
  bool persistent = false;
  int corner_radius_dip = 0;
  DrmCornerRadii corner_radii_dip{};
  bool initially_muted = false;
  bool report_cookies = false;
  std::vector<DrmCookieRecord> cookies;

  constexpr DrmCornerRadii EffectiveCornerRadii() const {
    if (!corner_radii_dip.IsEmpty()) {
      return corner_radii_dip;
    }
    if (corner_radius_dip > 0) {
      return DrmCornerRadii::Uniform(static_cast<float>(corner_radius_dip));
    }
    return DrmCornerRadii{};
  }
};

enum class DrmInvarCommand {
  kLoad,
  kBack,
  kForward,
  kReload,
  kStop,
  kZoom,
  kCornerRadius,
  kMute,
  kFocus,
  kReloadBypassCache,
  kReportCookies,
};

// Why the surface's web view is gone for good.
enum class DrmInvarFailure {
  // The web view's own browser process ended.
  kBrowserExited,
  // The page's web content / renderer process exited.
  kRendererExited,
};

// The embedded surface and the window it sits in. The browser's
// implementation drives `zan_invar_abi.h` and the platform window; tests use
// a fake.
class DrmInvarSurface {
 public:
  virtual ~DrmInvarSurface() = default;

  // Attaches the surface under `native_parent_view`. False: nothing was
  // created (the UI library is not loaded, or has no system web view).
  virtual bool Create(void* native_parent_view) = 0;
  // Synchronous: when it returns the surface is out of the window and its
  // web view is closed. Nothing is heard from it afterwards.
  virtual void Destroy() = 0;
  // Synchronous delivery prerequisite: called after `Close` and before
  // `Destroy`, and only for a partition that is not kept. Must deliver the
  // drop synchronously over the still-mounted surface channel before `Destroy`
  // tears the channel down (never queued past `Destroy`, or the non-persistent
  // store would remain resident in process memory), so no separate
  // process-level C ABI is needed. Never asked for a Profile's partition,
  // whose store it would delete from the device.
  virtual void DropPartition(std::string_view partition) = 0;
  virtual void Place(const DrmContainerBounds& bounds, bool visible) = 0;
  virtual void Open(const DrmInvarOpen& open) = 0;
  // Synchronous caller-side prerequisite: immediately marks `generation`
  // closed on the surface side before returning, blocking any in-flight open,
  // cookie reconciliation, or web view creation for that generation.
  virtual void Close(uint64_t generation) = 0;
  virtual void Command(uint64_t generation,
                       DrmInvarCommand command,
                       std::string_view url,
                       double number) = 0;
  // Updates per-corner visual radii (DIP, clockwise from top-left). Default
  // forwards uniform radii (or 0 for asymmetric radii) via `kCornerRadius` so
  // legacy fake surfaces keep working unchanged.
  virtual void SetCornerRadii(uint64_t generation,
                              const DrmCornerRadii& radii) {
    const double fallback =
        radii.IsUniform() ? static_cast<double>(radii.top_left) : 0.0;
    Command(generation, DrmInvarCommand::kCornerRadius, {}, fallback);
  }
  // Initial-cookie reconciliation steps, each tagged with `generation` and a
  // monotonic `req_id`. Reads are scoped to `url` (only the cookies the store
  // would send to that first page) so no other site's cookies in the same
  // Profile store are touched. Pure virtual so any surface missing cookie
  // reconciliation wiring fails at compile time instead of timing out at run
  // time.
  virtual void ReadCookiesForUrl(uint64_t generation,
                                 uint64_t req_id,
                                 std::string_view partition,
                                 bool persistent,
                                 std::string_view url) = 0;
  virtual void DeleteCookies(uint64_t generation,
                             uint64_t req_id,
                             std::string_view partition,
                             bool persistent,
                             const std::vector<DrmCookieRecord>& cookies) = 0;
  virtual void WriteCookies(uint64_t generation,
                            uint64_t req_id,
                            std::string_view partition,
                            bool persistent,
                            const std::vector<DrmCookieRecord>& cookies) = 0;
  // A call asked for something this container cannot do (one
  // `DrmInvarUnsupportedBit`): for a log line or a counter, so that it is
  // seen. Nothing else is to be done about it here.
  virtual void Unsupported(uint32_t what) = 0;
  // Runs `task` from the UI thread's event loop, never inside this call.
  virtual void Post(std::function<void()> task) = 0;
};

class DrmInvarContainerHost final : public DrmContainerHost {
 public:
  explicit DrmInvarContainerHost(
      std::unique_ptr<DrmInvarSurface> surface,
      DrmContainerBackend backend = DrmContainerBackend::kWebView2,
      uint32_t unsupported = kDrmInvarUnsupported,
      std::function<int64_t()> now_sec_fn = {})
      : surface_(std::move(surface)),
        backend_(backend),
        unsupported_(unsupported),
        now_sec_fn_(std::move(now_sec_fn)) {}

  DrmInvarContainerHost(const DrmInvarContainerHost&) = delete;
  DrmInvarContainerHost& operator=(const DrmInvarContainerHost&) = delete;

  ~DrmInvarContainerHost() override { DetachAndDestroy(); }

  bool ReportsCookies() const override {
    return !HasUnsupported(kDrmInvarNoCookieReport);
  }
  DrmContainerBackend backend() const override { return backend_; }
  uint32_t unsupported() const { return unsupported_; }

  bool Attach(void* native_parent_view,
              const DrmContainerCreateParams& params,
              DrmContainerHostDelegate* delegate) override {
    if (attached_once_ || !surface_ || !native_parent_view || !delegate ||
        (backend_ != DrmContainerBackend::kWebView2 &&
         backend_ != DrmContainerBackend::kWebKitFairPlay) ||
        params.backend != backend_ || params.generation == 0 ||
        params.generation > kDrmInvarMaxGeneration ||
        params.initial_url.empty()) {
      return false;
    }
    // A store that may not take the Profile's cookies is never handed any:
    // a caller that passes some anyway is refused, not trimmed.
    if (!params.storage.allow_cookie_sync_from_profile &&
        !params.initial_cookies.empty()) {
      return false;
    }
    attached_once_ = true;
    if (!surface_->Create(native_parent_view)) {
      return false;
    }
    // Asked once: whether the store is kept has this one answer, here and
    // when the container closes.
    DrmContainerPartition partition = DrmContainerPartitionFor(params.storage);
    link_ = std::make_shared<Link>();
    link_->host = this;
    delegate_ = delegate;
    storage_ = params.storage;
    generation_ = params.generation;
    bounds_ = params.bounds;
    visible_ = params.initially_visible;
    muted_ = params.initially_muted;
    focused_ = false;
    fullscreen_ = false;
    phase_ = Phase::kActivating;
    surface_->Place(bounds_, visible_);

    DrmInvarOpen open;
    open.generation = generation_;
    open.url = params.initial_url;
    open.persistent = partition.persistent;
    open.partition = partition.name;
    if (!partition.persistent) {
      dropped_partition_ = std::move(partition.name);
    }
    open.corner_radius_dip = bounds_.corner_radius_dip;
    open.corner_radii_dip = bounds_.EffectiveCornerRadii();
    open.initially_muted = muted_;
    open.report_cookies =
        ReportsCookies() && params.storage.allow_cookie_writeback_to_profile;

    const bool reconcile_cookies =
        params.storage.allow_cookie_sync_from_profile &&
        !HasUnsupported(kDrmInvarNoCookieReconcile);
    if (reconcile_cookies) {
      pending_open_ = std::move(open);
      cookie_reconcile_ =
          std::make_unique<DrmInitialCookies>(params.initial_cookies);
      cookie_step_ = CookieStep::kReadingInitial;
      cookie_req_id_ = ++next_cookie_req_id_;
      surface_->ReadCookiesForUrl(generation_, cookie_req_id_,
                                  pending_open_->partition,
                                  pending_open_->persistent,
                                  pending_open_->url);
    } else {
      open.cookies = params.initial_cookies;
      open_sent_ = true;
      surface_->Open(open);
    }
    if (muted_ && HasUnsupported(kDrmInvarNoMute)) {
      NotDone(kDrmInvarNoMute);
    }
    if (!visible_ && HasUnsupported(kDrmInvarNoHiddenLoad)) {
      NotDone(kDrmInvarNoHiddenLoad);
    }
    return true;
  }

  void DetachAndDestroy() override {
    if (link_) {
      link_->host = nullptr;
      link_.reset();
    }
    delegate_ = nullptr;
    focused_ = false;
    fullscreen_ = false;
    phase_ = Phase::kGone;
    ClearCookieReconcile();
    DestroySurface();
  }

  void SetBounds(const DrmContainerBounds& bounds) override {
    if (!attached() || !IsAlive() || bounds == bounds_) {
      return;
    }
    const DrmCornerRadii prev_corners = bounds_.EffectiveCornerRadii();
    const DrmCornerRadii next_corners = bounds.EffectiveCornerRadii();
    const bool corner_changed = next_corners != prev_corners;
    bounds_ = bounds;
    if (pending_open_) {
      pending_open_->corner_radius_dip = bounds_.corner_radius_dip;
      pending_open_->corner_radii_dip = next_corners;
    }
    surface_->Place(bounds_, visible_);
    if (corner_changed && open_sent_) {
      surface_->SetCornerRadii(generation_, next_corners);
    }
  }

  void SetVisible(bool visible) override {
    if (!attached() || !IsAlive() || visible == visible_) {
      return;
    }
    if (!visible && phase_ == Phase::kActive && open_sent_ &&
        ReportsCookies() && storage_.allow_cookie_writeback_to_profile) {
      NoteCookieReportSent(NowMonotonicSec(), state_.url);
      Send(DrmInvarCommand::kReportCookies, {}, 0.0);
    }
    visible_ = visible;
    if (!visible_) {
      focused_ = false;
      fullscreen_ = false;
    }
    surface_->Place(bounds_, visible_);
  }

  void SetMuted(bool muted) override {
    if (!attached() || !IsAlive() || muted == muted_) {
      return;
    }
    muted_ = muted;
    if (pending_open_) {
      pending_open_->initially_muted = muted_;
    }
    if (HasUnsupported(kDrmInvarNoMute)) {
      if (muted) {
        NotDone(kDrmInvarNoMute);
      }
      return;
    }
    if (open_sent_) {
      Send(DrmInvarCommand::kMute, {}, muted ? 1.0 : 0.0);
    }
  }

  void Focus() override {
    if (!attached() || phase_ != Phase::kActive || !visible_) {
      return;
    }
    if (HasUnsupported(kDrmInvarNoFocus)) {
      NotDone(kDrmInvarNoFocus);
      return;
    }
    Send(DrmInvarCommand::kFocus, {}, 0.0);
  }

  void Navigate(std::string_view url) override {
    if (!attached() || !IsAlive() || !open_sent_) {
      return;
    }
    if (HasUnsupported(kDrmInvarNoCommittedUrl)) {
      NotDone(kDrmInvarNoCommittedUrl);
    }
    Send(DrmInvarCommand::kLoad, url, 0.0);
  }
  void GoBack() override { Send(DrmInvarCommand::kBack, {}, 0.0); }
  void GoForward() override { Send(DrmInvarCommand::kForward, {}, 0.0); }
  void Reload(bool bypass_cache) override {
    if (!attached() || !IsAlive() || !open_sent_) {
      return;
    }
    if (bypass_cache) {
      if (HasUnsupported(kDrmInvarNoBypassCacheReload)) {
        NotDone(kDrmInvarNoBypassCacheReload);
        Send(DrmInvarCommand::kReload, {}, 0.0);
      } else {
        Send(DrmInvarCommand::kReloadBypassCache, {}, 0.0);
      }
      return;
    }
    Send(DrmInvarCommand::kReload, {}, 0.0);
  }
  void Stop() override { Send(DrmInvarCommand::kStop, {}, 0.0); }
  void SetZoomFactor(double zoom_factor) override {
    if (!attached() || !IsAlive() || !(zoom_factor > 0.0)) {
      return;
    }
    if (!open_sent_) {
      pending_zoom_ = zoom_factor;
      return;
    }
    Send(DrmInvarCommand::kZoom, {}, zoom_factor);
  }

  bool IsAlive() const override {
    return phase_ == Phase::kActivating || phase_ == Phase::kActive;
  }

  bool NeedsPeriodicCookieWriteback() const override {
    return attached() && IsAlive() && ReportsCookies() &&
           storage_.allow_cookie_writeback_to_profile;
  }

  void PollPeriodicCookieWriteback() override {
    if (!attached() || phase_ != Phase::kActive || !open_sent_ ||
        !ReportsCookies() || !storage_.allow_cookie_writeback_to_profile) {
      return;
    }
    const int64_t now = NowMonotonicSec();
    if (has_last_cookie_report_ && last_cookie_report_url_ == state_.url) {
      const int64_t elapsed = now - last_cookie_report_sec_;
      if (elapsed >= 0 && elapsed < kDrmCookieReportMinIntervalSec) {
        return;
      }
    }
    NoteCookieReportSent(now, state_.url);
    Send(DrmInvarCommand::kReportCookies, {}, 0.0);
  }

  bool muted_for_test() const { return muted_; }

  // The `DrmInvarUnsupportedBit`s calls have asked for so far: which, not
  // how many times.
  uint32_t unsupported_used() const { return unsupported_used_; }

  // What the surface says, as its implementation hears it (possibly inside
  // a call this host made into the surface): each is posted, and reaches the
  // delegate only if this host is still attached to the same open by then.

  void OnSurfaceActivated(uint64_t generation,
                          bool ok,
                          std::string_view reason) {
    if (!open_sent_) {
      return;
    }
    PostToHost(generation,
               [ok, reason = std::string(reason)](DrmInvarContainerHost& h) {
                 if (h.phase_ != Phase::kActivating || !h.open_sent_) {
                   return;
                 }
                 DrmContainerHostDelegate* delegate = h.delegate_;
                 const uint64_t gen = h.generation_;
                 if (ok) {
                   h.phase_ = Phase::kActive;
                   delegate->OnDrmContainerActivated(gen);
                 } else {
                   h.phase_ = Phase::kGone;
                   h.focused_ = false;
                   h.fullscreen_ = false;
                   delegate->OnDrmContainerActivationFailed(gen, reason);
                 }
               });
  }

  void OnSurfaceNavigationState(uint64_t generation,
                                DrmNavigationState state) {
    if (!open_sent_) {
      return;
    }
    if (HasUnsupported(kDrmInvarNoAudible)) {
      state.is_audible = false;
    }
    PostToHost(generation,
               [state = std::move(state)](DrmInvarContainerHost& h) {
                 if (!h.open_sent_ || (h.has_state_ && h.state_ == state)) {
                   return;
                 }
                 h.has_state_ = true;
                 h.state_ = state;
                 h.delegate_->OnDrmNavigationStateChanged(state);
               });
  }

  void OnSurfaceFailed(uint64_t generation, DrmInvarFailure failure) {
    PostToHost(generation, [failure](DrmInvarContainerHost& h) {
      // A crash is only ever one of an activated container; one that goes
      // before its first page is an activation that failed, and one that
      // already failed or crashed has nothing more to say.
      const Phase was = h.phase_;
      if (was != Phase::kActivating && was != Phase::kActive) {
        return;
      }
      h.phase_ = Phase::kGone;
      h.focused_ = false;
      h.fullscreen_ = false;
      h.ClearCookieReconcile();
      DrmContainerHostDelegate* delegate = h.delegate_;
      const uint64_t gen = h.generation_;
      if (was == Phase::kActivating) {
        const std::string_view reason =
            failure == DrmInvarFailure::kRendererExited ? "renderer_exited"
                                                        : "web_view_exited";
        delegate->OnDrmContainerActivationFailed(gen, reason);
      } else {
        delegate->OnDrmContainerCrashed(gen);
      }
    });
  }

  void OnSurfaceFocusChanged(uint64_t generation, bool focused) {
    PostToHost(generation, [focused](DrmInvarContainerHost& h) {
      if (focused && (h.phase_ != Phase::kActive || !h.visible_)) {
        return;
      }
      if (h.focused_ == focused) {
        return;
      }
      h.focused_ = focused;
      h.delegate_->OnDrmContainerFocusChanged(focused);
    });
  }

  void OnSurfaceFullscreenChanged(uint64_t generation, bool fullscreen) {
    PostToHost(generation, [fullscreen](DrmInvarContainerHost& h) {
      if (fullscreen && (h.phase_ != Phase::kActive || !h.visible_)) {
        return;
      }
      if (h.fullscreen_ == fullscreen) {
        return;
      }
      h.fullscreen_ = fullscreen;
      h.delegate_->OnDrmContainerFullscreenChanged(fullscreen);
    });
  }

  void OnSurfaceShortcut(uint64_t generation, DrmHostShortcut shortcut) {
    if (shortcut == DrmHostShortcut::kNone) {
      return;
    }
    PostToHost(generation, [shortcut](DrmInvarContainerHost& h) {
      if (h.phase_ != Phase::kActive) {
        return;
      }
      h.delegate_->OnDrmHostShortcut(shortcut);
    });
  }

  // The page asked for a new window: none is opened in the container. To be
  // told as `OnDrmOpenUrlInNewTab(url, user_gesture)` once the contract has
  // it (the controller then opens an ordinary tab, and drops one asked
  // without a user gesture); until then it goes nowhere.
  void OnSurfaceOpenTab(uint64_t /*generation*/,
                        std::string_view /*url*/,
                        bool /*user_gesture*/) {}

  // Runtime cookie report from the surface while active. Dropped before any
  // copy unless this host reports cookies, has sent Open, and may write back
  // to its Profile; malformed lists are dropped whole per
  // `DrmContainerHostDelegate`.
  void OnSurfaceCookiesChanged(uint64_t generation,
                               std::string_view page_url,
                               std::vector<DrmCookieRecord> cookies) {
    if (!attached() || !open_sent_ ||
        !storage_.allow_cookie_writeback_to_profile || !ReportsCookies() ||
        !AreWellFormedDrmCookies(cookies)) {
      return;
    }
    PostToHost(generation, [page_url = std::string(page_url),
                            cookies = std::move(cookies)](
                               DrmInvarContainerHost& h) mutable {
      if (h.phase_ != Phase::kActive ||
          !h.storage_.allow_cookie_writeback_to_profile ||
          !h.ReportsCookies()) {
        return;
      }
      const int64_t now = h.NowMonotonicSec();
      const bool within_recent_poll =
          h.has_last_cookie_report_ && h.last_cookie_report_url_ == page_url &&
          (now - h.last_cookie_report_sec_) >= 0 &&
          (now - h.last_cookie_report_sec_) < kDrmCookieReportMinIntervalSec;
      if (!within_recent_poll) {
        h.NoteCookieReportSent(now, page_url);
      }
      h.delegate_->OnDrmCookiesChanged(page_url, std::move(cookies));
    });
  }

  // Step 1 (`kReadingInitial`) and step 4 (`kReadingBack`) of initial-cookie
  // reconciliation. Dispatched by the pending step and `req_id`; stale or
  // post-detach callbacks are safely dropped.
  void OnSurfaceCookiesRead(uint64_t generation,
                            uint64_t req_id,
                            bool ok,
                            std::vector<DrmCookieRecord> cookies) {
    PostToHost(generation, [req_id, ok, cookies = std::move(cookies)](
                               DrmInvarContainerHost& h) {
      if (h.phase_ != Phase::kActivating || !h.cookie_reconcile_ ||
          !h.pending_open_ || req_id != h.cookie_req_id_) {
        return;
      }
      if (h.cookie_step_ == CookieStep::kReadingInitial) {
        if (!h.cookie_reconcile_->OnStoreRead(ok, cookies)) {
          h.FailCookieReconcile(h.cookie_reconcile_->failure());
          return;
        }
        if (h.cookie_reconcile_->to_delete().empty()) {
          if (!h.cookie_reconcile_->OnDeleted({})) {
            h.FailCookieReconcile(h.cookie_reconcile_->failure());
            return;
          }
          h.AdvanceToCookieWriteOrReadBack();
          return;
        }
        h.cookie_step_ = CookieStep::kDeleting;
        h.cookie_req_id_ = ++h.next_cookie_req_id_;
        h.surface_->DeleteCookies(h.generation_, h.cookie_req_id_,
                                  h.pending_open_->partition,
                                  h.pending_open_->persistent,
                                  h.cookie_reconcile_->to_delete());
        return;
      }
      if (h.cookie_step_ == CookieStep::kReadingBack) {
        if (!h.cookie_reconcile_->OnStoreReadBack(ok, cookies)) {
          h.FailCookieReconcile(h.cookie_reconcile_->failure());
          return;
        }
        DrmInvarOpen open = std::move(*h.pending_open_);
        const std::optional<double> pending_zoom = h.pending_zoom_;
        h.ClearCookieReconcile();
        h.open_sent_ = true;
        h.surface_->Open(open);
        if (pending_zoom) {
          h.Send(DrmInvarCommand::kZoom, {}, *pending_zoom);
        }
      }
    });
  }

  // Step 2 of initial-cookie reconciliation.
  void OnSurfaceCookiesDeleted(uint64_t generation,
                               uint64_t req_id,
                               bool ok,
                               std::vector<DrmCookieDeletion> statuses) {
    PostToHost(generation, [req_id, ok, statuses = std::move(statuses)](
                               DrmInvarContainerHost& h) {
      if (h.phase_ != Phase::kActivating || !h.cookie_reconcile_ ||
          !h.pending_open_ || h.cookie_step_ != CookieStep::kDeleting ||
          req_id != h.cookie_req_id_) {
        return;
      }
      if (!ok) {
        h.FailCookieReconcile(kDrmStaleCookieFailure);
        return;
      }
      if (!h.cookie_reconcile_->OnDeleted(statuses)) {
        h.FailCookieReconcile(h.cookie_reconcile_->failure());
        return;
      }
      h.AdvanceToCookieWriteOrReadBack();
    });
  }

  // Step 3 of initial-cookie reconciliation.
  void OnSurfaceCookiesWritten(uint64_t generation,
                               uint64_t req_id,
                               bool ok,
                               std::vector<DrmCookieWrite> statuses) {
    PostToHost(generation, [req_id, ok, statuses = std::move(statuses)](
                               DrmInvarContainerHost& h) {
      if (h.phase_ != Phase::kActivating || !h.cookie_reconcile_ ||
          !h.pending_open_ || h.cookie_step_ != CookieStep::kWriting ||
          req_id != h.cookie_req_id_) {
        return;
      }
      if (!ok) {
        h.FailCookieReconcile(kDrmCookieNotWrittenFailure);
        return;
      }
      if (!h.cookie_reconcile_->OnWritten(statuses)) {
        h.FailCookieReconcile(h.cookie_reconcile_->failure());
        return;
      }
      h.StartCookieReadBack();
    });
  }

 private:
  // What a posted task holds instead of the host: cleared by
  // `DetachAndDestroy`, so a task that runs later finds nobody.
  struct Link {
    // Non-owning back-pointer cleared by DetachAndDestroy; header stays
    // offline-compilable outside Chromium.
    ZAN_DRM_RAW_PTR_EXCLUSION DrmInvarContainerHost* host = nullptr;
  };

  // One state, so that an activation's result and a crash can never both be
  // told: `kActivating` until the one activation result, `kActive` after a
  // success, `kGone` after a failure, a crash or a detach (nothing more is
  // told from there, and no navigation is forwarded).
  enum class Phase { kIdle, kActivating, kActive, kGone };

  enum class CookieStep {
    kNone,
    kReadingInitial,
    kDeleting,
    kWriting,
    kReadingBack,
  };

  bool attached() const { return link_ != nullptr && surface_ != nullptr; }
  bool HasUnsupported(uint32_t bit) const { return (unsupported_ & bit) != 0; }
  int64_t NowMonotonicSec() const {
    if (now_sec_fn_) {
      return now_sec_fn_();
    }
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  void NoteCookieReportSent(int64_t now_sec, std::string_view url) {
    has_last_cookie_report_ = true;
    last_cookie_report_sec_ = now_sec;
    last_cookie_report_url_.assign(url);
  }

  void ClearCookieReconcile() {
    cookie_reconcile_.reset();
    pending_open_.reset();
    pending_zoom_.reset();
    cookie_step_ = CookieStep::kNone;
    cookie_req_id_ = 0;
  }

  void DestroySurface() {
    if (!surface_) {
      return;
    }
    // Moved out first: a surface that calls back while it is destroyed
    // finds a host that is already detached.
    std::unique_ptr<DrmInvarSurface> surface = std::move(surface_);
    // Closed by name first: what of this open is still on its way inside
    // the surface (pre-open cookie reconciliation or cookies being written)
    // then finds it closed, and makes no view after the container is gone.
    if (generation_ != 0) {
      surface->Close(generation_);
    }
    // After `Close` and before `Destroy`: drop any non-persistent partition
    // over the still-mounted surface channel so no extra process-level C ABI
    // export is required.
    if (!dropped_partition_.empty()) {
      surface->DropPartition(dropped_partition_);
    }
    surface->Destroy();
  }

  void AdvanceToCookieWriteOrReadBack() {
    if (cookie_reconcile_->to_write().empty()) {
      if (!cookie_reconcile_->OnWritten({})) {
        FailCookieReconcile(cookie_reconcile_->failure());
        return;
      }
      StartCookieReadBack();
      return;
    }
    cookie_step_ = CookieStep::kWriting;
    cookie_req_id_ = ++next_cookie_req_id_;
    surface_->WriteCookies(generation_, cookie_req_id_,
                           pending_open_->partition, pending_open_->persistent,
                           cookie_reconcile_->to_write());
  }

  void StartCookieReadBack() {
    cookie_step_ = CookieStep::kReadingBack;
    cookie_req_id_ = ++next_cookie_req_id_;
    surface_->ReadCookiesForUrl(generation_, cookie_req_id_,
                                pending_open_->partition,
                                pending_open_->persistent, pending_open_->url);
  }

  void FailCookieReconcile(std::string_view reason) {
    DrmContainerHostDelegate* delegate = delegate_;
    const uint64_t gen = generation_;
    if (link_) {
      link_->host = nullptr;
      link_.reset();
    }
    delegate_ = nullptr;
    focused_ = false;
    fullscreen_ = false;
    phase_ = Phase::kGone;
    ClearCookieReconcile();
    DestroySurface();
    if (delegate) {
      delegate->OnDrmContainerActivationFailed(gen, reason);
    }
  }

  void NotDone(uint32_t what) {
    if (attached() && IsAlive()) {
      unsupported_used_ |= what;
      surface_->Unsupported(what);
    }
  }

  void Send(DrmInvarCommand command, std::string_view url, double number) {
    if (attached() && IsAlive() && open_sent_) {
      surface_->Command(generation_, command, url, number);
    }
  }

  template <typename Fn>
  void PostToHost(uint64_t generation, Fn fn) {
    if (!attached() || generation != generation_) {
      return;
    }
    std::weak_ptr<Link> weak = link_;
    surface_->Post([weak, generation, fn = std::move(fn)]() mutable {
      const std::shared_ptr<Link> link = weak.lock();
      if (!link || !link->host || link->host->generation_ != generation ||
          !link->host->delegate_ || !link->host->IsAlive()) {
        return;
      }
      // The delegate may detach this host inside `fn`; nothing is read from
      // the host after it returns.
      fn(*link->host);
    });
  }

  std::unique_ptr<DrmInvarSurface> surface_;
  DrmContainerBackend backend_ = DrmContainerBackend::kWebView2;
  uint32_t unsupported_ = kDrmInvarUnsupported;
  std::function<int64_t()> now_sec_fn_;
  std::shared_ptr<Link> link_;
  // Non-owning delegate cleared by DetachAndDestroy / FailCookieReconcile;
  // header stays offline-compilable outside Chromium.
  ZAN_DRM_RAW_PTR_EXCLUSION DrmContainerHostDelegate* delegate_ = nullptr;
  DrmStoragePolicy storage_;
  DrmContainerBounds bounds_;
  DrmNavigationState state_;
  uint64_t generation_ = 0;
  uint32_t unsupported_used_ = 0;
  // The partition to drop once the view is closed: this host's own, never a
  // Profile's. Empty: none.
  std::string dropped_partition_;
  std::unique_ptr<DrmInitialCookies> cookie_reconcile_;
  std::optional<DrmInvarOpen> pending_open_;
  std::optional<double> pending_zoom_;
  CookieStep cookie_step_ = CookieStep::kNone;
  uint64_t cookie_req_id_ = 0;
  uint64_t next_cookie_req_id_ = 0;
  bool attached_once_ = false;
  bool open_sent_ = false;
  bool visible_ = false;
  bool muted_ = false;
  bool focused_ = false;
  bool fullscreen_ = false;
  Phase phase_ = Phase::kIdle;
  bool has_state_ = false;
  bool has_last_cookie_report_ = false;
  int64_t last_cookie_report_sec_ = 0;
  std::string last_cookie_report_url_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_
