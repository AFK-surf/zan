#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_container_partition.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

namespace zan {

// The Windows `DrmContainerHost`: the system web view Invar already hosts
// (`NativeView::browser`, WebView2) in an embedded surface of kind
// `drm_container` (`ui/packages/zan_shell/src/drm_container_surface.pion`).
// This file is the whole of the contract's logic and is free of Chromium and
// Win32 headers, so it is compiled and tested offline; `DrmInvarSurface` is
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
  // and nothing reads the store back to see that it is gone. The other half
  // of the contract's seventh required item: clearing
  // `kDrmInvarNoCookieReport` does not clear this.
  kDrmInvarNoCookieReconcile = 1u << 11,
};
inline constexpr uint32_t kDrmInvarUnsupported = (1u << 12) - 1;
// Those of them the container may not be turned on with: while any of these
// is in `kDrmInvarUnsupported`, the master switch stays off. The rest are
// lesser service the switch may be on with, each said in the contract as
// what its user then sees.
inline constexpr uint32_t kDrmInvarBlocksMasterSwitch =
    kDrmInvarNoHiddenLoad | kDrmInvarNoMute | kDrmInvarNoFocus |
    kDrmInvarNoBackForward | kDrmInvarNoRendererCrash | kDrmInvarNoShortcuts |
    kDrmInvarNoUnspecifiedSameSite | kDrmInvarNoCookieReport |
    kDrmInvarNoCookieReconcile;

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
  std::vector<DrmCookieRecord> cookies;
};

enum class DrmInvarCommand {
  kLoad,
  kBack,
  kForward,
  kReload,
  kStop,
  kZoom,
  kCornerRadius,
};

// Why the surface's web view is gone for good.
enum class DrmInvarFailure {
  // The web view's own browser process ended.
  kBrowserExited,
};

// The embedded surface and the window it sits in. The browser's
// implementation drives `zan_invar_abi.h` and Win32; tests use a fake.
class DrmInvarSurface {
 public:
  virtual ~DrmInvarSurface() = default;

  // Attaches the surface under `native_parent_view`. False: nothing was
  // created (the UI library is not loaded, or has no system web view).
  virtual bool Create(void* native_parent_view) = 0;
  // Synchronous: when it returns the surface is out of the window and its
  // web view is closed. Nothing is heard from it afterwards.
  virtual void Destroy() = 0;
  // After `Destroy`, and only for a partition that is not kept: removes its
  // store (cookies, storage) from the process. Never asked for a Profile's
  // partition, whose store it would delete from the device.
  virtual void DropPartition(std::string_view partition) = 0;
  virtual void Place(const DrmContainerBounds& bounds, bool visible) = 0;
  virtual void Open(const DrmInvarOpen& open) = 0;
  virtual void Close(uint64_t generation) = 0;
  virtual void Command(uint64_t generation,
                       DrmInvarCommand command,
                       std::string_view url,
                       double number) = 0;
  // A call asked for something this container cannot do (one
  // `DrmInvarUnsupportedBit`): for a log line or a counter, so that it is
  // seen. Nothing else is to be done about it here.
  virtual void Unsupported(uint32_t what) = 0;
  // Runs `task` from the UI thread's event loop, never inside this call.
  virtual void Post(std::function<void()> task) = 0;
};

class DrmInvarContainerHost final : public DrmContainerHost {
 public:
  explicit DrmInvarContainerHost(std::unique_ptr<DrmInvarSurface> surface)
      : surface_(std::move(surface)) {}

  DrmInvarContainerHost(const DrmInvarContainerHost&) = delete;
  DrmInvarContainerHost& operator=(const DrmInvarContainerHost&) = delete;

  ~DrmInvarContainerHost() override { DetachAndDestroy(); }

  bool ReportsCookies() const override {
    return !(kDrmInvarUnsupported & kDrmInvarNoCookieReport);
  }
  DrmContainerBackend backend() const override {
    return DrmContainerBackend::kWebView2;
  }

  bool Attach(void* native_parent_view,
              const DrmContainerCreateParams& params,
              DrmContainerHostDelegate* delegate) override {
    if (attached_once_ || !surface_ || !native_parent_view || !delegate ||
        params.backend != DrmContainerBackend::kWebView2 ||
        params.generation == 0 ||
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
    open.cookies = params.initial_cookies;
    surface_->Open(open);
    if (muted_) {
      NotDone(kDrmInvarNoMute);
    }
    if (!visible_) {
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
    phase_ = Phase::kGone;
    if (surface_) {
      // Moved out first: a surface that calls back while it is destroyed
      // finds a host that is already detached.
      std::unique_ptr<DrmInvarSurface> surface = std::move(surface_);
      // Closed by name first: what of this open is still on its way inside
      // the surface (its cookies being written) then finds it closed, and
      // makes no view after the container is gone.
      if (generation_ != 0) {
        surface->Close(generation_);
      }
      surface->Destroy();
      // Last, the view closed: a store that is not kept goes with its
      // container, so nothing of it stays in the process.
      if (!dropped_partition_.empty()) {
        surface->DropPartition(dropped_partition_);
      }
    }
  }

  void SetBounds(const DrmContainerBounds& bounds) override {
    if (!attached() || !IsAlive() || bounds == bounds_) {
      return;
    }
    const bool corner_changed =
        bounds.corner_radius_dip != bounds_.corner_radius_dip;
    bounds_ = bounds;
    surface_->Place(bounds_, visible_);
    if (corner_changed) {
      surface_->Command(generation_, DrmInvarCommand::kCornerRadius, {},
                        static_cast<double>(bounds_.corner_radius_dip));
    }
  }

  void SetVisible(bool visible) override {
    if (!attached() || !IsAlive() || visible == visible_) {
      return;
    }
    visible_ = visible;
    surface_->Place(bounds_, visible_);
  }

  void SetMuted(bool muted) override {
    muted_ = muted;
    if (muted) {
      NotDone(kDrmInvarNoMute);
    }
  }
  void Focus() override { NotDone(kDrmInvarNoFocus); }

  void Navigate(std::string_view url) override {
    NotDone(kDrmInvarNoCommittedUrl);
    Send(DrmInvarCommand::kLoad, url, 0.0);
  }
  void GoBack() override { Send(DrmInvarCommand::kBack, {}, 0.0); }
  void GoForward() override { Send(DrmInvarCommand::kForward, {}, 0.0); }
  void Reload(bool bypass_cache) override {
    if (bypass_cache) {
      NotDone(kDrmInvarNoBypassCacheReload);
    }
    Send(DrmInvarCommand::kReload, {}, 0.0);
  }
  void Stop() override { Send(DrmInvarCommand::kStop, {}, 0.0); }
  void SetZoomFactor(double zoom_factor) override {
    if (zoom_factor > 0.0) {
      Send(DrmInvarCommand::kZoom, {}, zoom_factor);
    }
  }

  bool IsAlive() const override {
    return phase_ == Phase::kActivating || phase_ == Phase::kActive;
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
    PostToHost(generation,
               [ok, reason = std::string(reason)](DrmInvarContainerHost& h) {
                 if (h.phase_ != Phase::kActivating) {
                   return;
                 }
                 DrmContainerHostDelegate* delegate = h.delegate_;
                 const uint64_t gen = h.generation_;
                 if (ok) {
                   h.phase_ = Phase::kActive;
                   delegate->OnDrmContainerActivated(gen);
                 } else {
                   h.phase_ = Phase::kGone;
                   delegate->OnDrmContainerActivationFailed(gen, reason);
                 }
               });
  }

  void OnSurfaceNavigationState(uint64_t generation,
                                DrmNavigationState state) {
    state.is_audible = false;
    PostToHost(generation,
               [state = std::move(state)](DrmInvarContainerHost& h) {
                 if (h.has_state_ && h.state_ == state) {
                   return;
                 }
                 h.has_state_ = true;
                 h.state_ = state;
                 h.delegate_->OnDrmNavigationStateChanged(state);
               });
  }

  void OnSurfaceFailed(uint64_t generation, DrmInvarFailure /*failure*/) {
    PostToHost(generation, [](DrmInvarContainerHost& h) {
      // A crash is only ever one of an activated container; one that goes
      // before its first page is an activation that failed, and one that
      // already failed or crashed has nothing more to say.
      const Phase was = h.phase_;
      if (was != Phase::kActivating && was != Phase::kActive) {
        return;
      }
      h.phase_ = Phase::kGone;
      DrmContainerHostDelegate* delegate = h.delegate_;
      const uint64_t gen = h.generation_;
      if (was == Phase::kActivating) {
        delegate->OnDrmContainerActivationFailed(gen, "web_view_exited");
      } else {
        delegate->OnDrmContainerCrashed(gen);
      }
    });
  }

  void OnSurfaceShortcut(uint64_t generation, DrmHostShortcut shortcut) {
    if (shortcut == DrmHostShortcut::kNone) {
      return;
    }
    PostToHost(generation, [shortcut](DrmInvarContainerHost& h) {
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

  // The store's cookies for the container's page. Dropped here, before they
  // are copied anywhere, unless this container may write back to its Profile.
  void OnSurfaceCookies(uint64_t generation,
                        std::string_view page_url,
                        std::vector<DrmCookieRecord> cookies) {
    if (!attached() || !storage_.allow_cookie_writeback_to_profile) {
      return;
    }
    PostToHost(generation, [page_url = std::string(page_url),
                            cookies = std::move(cookies)](
                               DrmInvarContainerHost& h) mutable {
      if (!h.storage_.allow_cookie_writeback_to_profile) {
        return;
      }
      h.delegate_->OnDrmCookiesChanged(page_url, std::move(cookies));
    });
  }

 private:
  // What a posted task holds instead of the host: cleared by
  // `DetachAndDestroy`, so a task that runs later finds nobody.
  struct Link {
    DrmInvarContainerHost* host = nullptr;
  };

  // One state, so that an activation's result and a crash can never both be
  // told: `kActivating` until the one activation result, `kActive` after a
  // success, `kGone` after a failure, a crash or a detach (nothing more is
  // told from there, and no navigation is forwarded).
  enum class Phase { kIdle, kActivating, kActive, kGone };

  bool attached() const { return link_ != nullptr && surface_ != nullptr; }

  void NotDone(uint32_t what) {
    if (attached() && IsAlive()) {
      unsupported_used_ |= what;
      surface_->Unsupported(what);
    }
  }

  void Send(DrmInvarCommand command, std::string_view url, double number) {
    if (attached() && IsAlive()) {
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
  std::shared_ptr<Link> link_;
  DrmContainerHostDelegate* delegate_ = nullptr;
  DrmStoragePolicy storage_;
  DrmContainerBounds bounds_;
  DrmNavigationState state_;
  uint64_t generation_ = 0;
  uint32_t unsupported_used_ = 0;
  // The partition to drop once the view is closed: this host's own, never a
  // Profile's. Empty: none.
  std::string dropped_partition_;
  bool attached_once_ = false;
  bool visible_ = false;
  bool muted_ = false;
  Phase phase_ = Phase::kIdle;
  bool has_state_ = false;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_INVAR_H_
