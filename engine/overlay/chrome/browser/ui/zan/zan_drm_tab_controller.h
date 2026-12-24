#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_state.h"

namespace zan {

// One tab's Mixed DRM Tab controller (docs/mixed-drm-tab.md). It owns the
// tab's state machine and its system container, and is the only place that
// decides when a container is created, shown, and destroyed. It is the same
// code on every platform and knows neither Chromium nor AppKit nor Win32:
// everything it needs from the browser around it comes through
// `DrmTabControllerClient`.
//
// A tab that never needs the container costs this one object: no host is
// created and no client method that touches a native view is called.
//
// How it acts. What the state machine decides only changes what the tab
// should be: whether it has a container and which, whether Chromium's page
// is parked, which prompt shows, what the tab displays, whether the
// container is visible. One function, `Reconcile`, compares that with what
// the browser and the container were last told and makes one call for the
// first difference it finds, then looks again from the start, until there is
// none. A call may come back into the controller before it returns (the user
// closes the tab from a notification, new settings are reported, the client
// deletes the controller): whatever that changes is what the tab should be
// now, and the loop that is already running goes on from there. Nothing that
// was interrupted has anything of its own left to finish. A closed tab is
// final: its container is destroyed and nothing else is done.
//
// The loop ends because each look settles one difference and nothing the
// controller does creates another: a host only moves forward through its
// stages, a failed one is not started again. That holds as long as what comes
// back from a call stops changing the tab at some point. A client that
// answered every call by changing it back would keep the loop going, so the
// loop gives up after `kDrmReconcileMaxSteps` and the next event takes it up
// again: a tab left behind for a moment, never a browser that hangs.
//
// What this controller does not do yet. Each of these is absent from the
// interfaces below, not half done, and each is a change of its own:
//   - Addresses. Leaving a container loads nothing in Chromium: the tab is
//     back on the page Chromium had parked, and a navigation the browser
//     starts while the container shows goes to that parked page.
//   - The keyboard. `DrmContainerHost::Focus` is never called, and the
//     shortcuts and focus changes a container reports are dropped.
//   - Mute, bounds after attaching, zoom, another parent view. A container
//     starts unmuted, at the bounds of the moment it is attached.
//   - Saving a choice made on the prompt. "Always" and "never for this site"
//     act as "this film only" and "not now".
//   - The Profile's cookies. Nothing is brought into the container from the
//     Profile and nothing the container stores reaches it.
// Wiring this into the browser with the master switch still off needs the
// first and the third of these. Turning the switch on needs all five, and on
// both platforms a container that loads its first page while hidden (see
// "Activation" in zan_drm_container_host.h): one that does not is given up
// on after `kDrmActivationTimeoutSec`, every time.

// What the sidebar and the address bar show for the tab while the container
// has its page, in place of what Chromium's own (parked) page says.
struct DrmTabDisplayState {
  // A container is being started for the tab. Chromium's parked page is
  // still what shows, for as long as a cold system engine takes (seconds),
  // so the browser says that the tab is switching.
  bool activating = false;
  bool in_container = false;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmNavigationState navigation;
  DrmFallbackReason last_fallback_reason = DrmFallbackReason::kNone;

  bool operator==(const DrmTabDisplayState&) const = default;
};

struct DrmPromptRequest {
  uint64_t prompt_id = 0;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmUrl url;
};

// How long an activation may take before the tab is given back to Chromium:
// about twice the slowest cold start measured for a system engine (10.2 s,
// WebView2), on both platforms.
inline constexpr int kDrmActivationTimeoutSec = 20;

// More calls than one `Reconcile` can owe: a whole activation or a whole
// leaving is under twenty.
inline constexpr int kDrmReconcileMaxSteps = 256;

// The browser's side of one tab. Whoever owns the controller owns it through
// this object or beside it and destroys the controller first: the controller
// keeps a plain pointer and calls it until its own destructor has returned.
// Every method is called on the browser UI thread. The getters (`GetDrm*`,
// `CanonicalizeDrmUrl`) answer without calling into the controller; every
// other method may, and may delete it.
class DrmTabControllerClient {
 public:
  virtual ~DrmTabControllerClient() = default;

  // --- The platform's container -------------------------------------------
  // A new, unattached host for `backend`; null when the system engine is not
  // there (the tab then stays in Chromium).
  virtual std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend backend) = 0;
  // The view to attach under and where, as `DrmContainerHost::Attach` and
  // `DrmContainerBounds` define them for the platform. A null parent fails
  // the activation.
  virtual void* GetDrmNativeParentView() = 0;
  virtual DrmContainerBounds GetDrmContainerBounds() = 0;
  // Empty: the system engine's own.
  virtual std::string GetDrmUserAgent(DrmContainerBackend backend) = 0;
  // A host is never deleted inside one of its own delegate calls. The
  // controller detaches it at once and hands the object here; delete it
  // after the current call stack has unwound.
  virtual void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) = 0;
  // Call `OnDrmActivationTimeout(generation)` after
  // `kDrmActivationTimeoutSec`. One pending call per controller is enough; a
  // later request replaces an earlier one, and one that arrives for an
  // activation the tab has left is ignored, so there is nothing to cancel.
  virtual void ScheduleDrmActivationTimeout(uint64_t generation) = 0;
  // The canonical parts of an address the container reported (GURL).
  virtual DrmUrl CanonicalizeDrmUrl(std::string_view url) = 0;

  // --- Chromium's own page under the container ----------------------------
  // Parked: muted, loading and media stopped, taking no input; it stays in
  // place and keeps its entry in the tab. Unparked: as any page.
  virtual void SetChromiumPageParked(bool parked) = 0;
  // --- Browser UI (Pion + Invar, through the snapshot) --------------------
  virtual void ShowDrmPrompt(const DrmPromptRequest& request) = 0;
  virtual void HideDrmPrompt() = 0;
  // `display_state()` changed: rebuild what shows the tab.
  virtual void OnDrmDisplayStateChanged() = 0;
};

class DrmTabController final : public DrmContainerHostDelegate {
 public:
  // `shown`: whether the tab is the one its window shows, as of now; changes
  // come through `OnTabShownChanged`. A tab created in the background says
  // so here, or its container would be shown over another tab's page.
  DrmTabController(DrmTabControllerClient* client,
                   DrmPlatform platform,
                   bool system_drm_available,
                   bool is_otr,
                   std::string_view profile_id,
                   DrmRoutingConfig config,
                   bool shown)
      : client_(client),
        machine_(platform, system_drm_available),
        is_otr_(is_otr),
        profile_id_(profile_id),
        config_(std::move(config)),
        shown_(shown),
        alive_(std::make_shared<bool>(true)) {}

  DrmTabController(const DrmTabController&) = delete;
  DrmTabController& operator=(const DrmTabController&) = delete;

  // Destroys the container the tab has, as closing the tab does, and tells
  // the browser nothing else.
  ~DrmTabController() override {
    *alive_ = false;  // A `Reconcile` under way stops at its next look.
    if (host_) {
      Destroy(client_, std::move(host_));
    }
  }

  // --- Queries. None calls out. -------------------------------------------
  DrmTabState state() const { return machine_.state(); }
  // What the tab should display; the client is told whenever it changes.
  const DrmTabDisplayState& display_state() const { return display_; }
  bool has_host() const { return host_ != nullptr; }
  // Names the document Chromium's page is on, for `OnEmePlaybackFailure`.
  uint64_t navigation_serial() const { return machine_.navigation_serial(); }

  // --- Chromium's page ----------------------------------------------------
  // The tab's own page committed a main-frame navigation. `source` is
  // `kPage` when the page did it by itself (renderer-initiated, no user
  // gesture) and `kBrowser` for everything the browser or the user started.
  void OnChromiumNavigationCommitted(const DrmUrl& url,
                                     DrmNavigationSource source) {
    Apply(machine_.OnChromiumNavigationCommitted(url, source, config_));
  }
  // Protected playback failed in the document that was current at
  // `navigation_serial`.
  void OnEmePlaybackFailure(uint64_t navigation_serial) {
    Apply(machine_.OnEmePlaybackFailure(navigation_serial, config_));
  }

  // --- The user -----------------------------------------------------------
  // Nothing is saved yet: "always" acts as "this film only" and "never for
  // this site" as "not now", because `Take` drops what the state machine
  // asks to have saved.
  void OnPromptDecision(DrmPromptChoice choice, uint64_t prompt_id) {
    Apply(machine_.OnPromptDecision(choice, prompt_id, config_));
  }
  void OnUserSwitchToChromium() { Apply(machine_.OnUserSwitchToChromium()); }
  void OnUserRequestContainer() {
    Apply(machine_.OnUserRequestContainer(config_));
  }

  // The master switch and every other settings change.
  void OnConfigChanged(DrmRoutingConfig config) {
    config_ = std::move(config);
    Apply(machine_.OnPolicyConfigChanged(config_));
  }
  void OnRuntimeUnavailable() { Apply(machine_.OnRuntimeUnavailable()); }

  // --- The tab's life -----------------------------------------------------
  // Shown: the selected tab of a window that is not minimized.
  void OnTabShownChanged(bool shown) {
    shown_ = shown;
    Reconcile();
  }
  // Final, whatever the state machine still had to say about it.
  void OnTabClosed() {
    closed_ = true;
    Apply(machine_.OnTabClosed());
  }
  // The deadline asked for with `ScheduleDrmActivationTimeout` passed.
  void OnDrmActivationTimeout(uint64_t generation) {
    Apply(machine_.OnContainerActivationFailed(generation));
  }

  // --- DrmContainerHostDelegate -------------------------------------------
  // A host the tab should no longer have may still call until `Reconcile`
  // has destroyed it. It is not heard: the state machine knows its
  // generation is over, and its page is not the tab's to display.
  void OnDrmContainerActivated(uint64_t generation) override {
    if (!machine_.OnContainerActivated(generation)) {
      return;
    }
    display_.in_container = true;
    display_.activating = false;
    Reconcile();
  }
  void OnDrmContainerActivationFailed(uint64_t generation,
                                      std::string_view) override {
    Apply(machine_.OnContainerActivationFailed(generation));
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    Apply(machine_.OnContainerCrashed(generation));
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& state) override {
    if (!HostIsCurrent()) {
      return;
    }
    display_.navigation = state;
    // An address that is no page of any site (empty, about:blank) is
    // displayed and says nothing about where the tab is. Any other one off
    // the site takes the tab back to Chromium.
    const DrmUrl url = client_->CanonicalizeDrmUrl(state.url);
    Apply(url.host.empty() ? DrmTabAction{}
                           : machine_.OnContainerNavigationCommitted(
                                 want_.generation, url, config_));
  }
  // Not passed on yet; see "What this controller does not do yet".
  void OnDrmHostShortcut(DrmHostShortcut) override {}
  void OnDrmCookiesChanged(std::string_view,
                           std::vector<DrmCookieRecord>) override {}
  void OnDrmContainerFocusChanged(bool) override {}

 private:
  // The container the tab should have.
  struct Wanted {
    bool host = false;
    uint64_t generation = 0;
    DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
    DrmUrl url;
  };
  // How far the host the tab has was taken.
  enum class HostStage { kCreated, kDeadlineSet, kAttached };

  // `host_` is the one the tab should have.
  bool HostIsCurrent() const {
    return host_ && !closed_ && want_.host &&
           host_generation_ == want_.generation;
  }
  bool ContainerHasPage() const {
    return HostIsCurrent() && machine_.state() == DrmTabState::kSystemContainer;
  }

  void Apply(const DrmTabAction& action) {
    Take(action);
    Reconcile();
  }

  // What the state machine decided becomes what the tab should be. Nothing
  // is called from here.
  void Take(const DrmTabAction& action) {
    switch (action.kind) {
      case DrmTabActionKind::kNone:
        return;
      case DrmTabActionKind::kShowPrompt:
        prompt_ = DrmPromptRequest{action.prompt_id, action.backend,
                                   action.target_url};
        return;
      case DrmTabActionKind::kHidePrompt:
        prompt_ = DrmPromptRequest{};
        return;
      case DrmTabActionKind::kActivateContainer:
        prompt_ = DrmPromptRequest{};
        want_ = Wanted{true, action.generation, action.backend,
                       action.target_url};
        // Nothing an earlier container reported carries over; until this
        // one reports its own page, the tab is at the address it was sent
        // to.
        display_ = DrmTabDisplayState{};
        display_.activating = true;
        display_.backend = action.backend;
        display_.navigation.url = action.target_url.spec;
        return;
      case DrmTabActionKind::kLeaveContainer:
        // Chromium's page is where it was parked; `action.target_url` is
        // not loaded yet.
        want_ = Wanted{};
        display_ = DrmTabDisplayState{};
        display_.last_fallback_reason = action.fallback_reason;
        return;
    }
  }

  // See "How it acts". The only place the controller calls out from.
  void Reconcile() {
    if (reconciling_) {
      return;  // The loop that is running sees whatever changed.
    }
    reconciling_ = true;
    const std::shared_ptr<bool> alive = alive_;
    for (int steps = 0;
         *alive && steps < kDrmReconcileMaxSteps && Step(); ++steps) {
    }
    if (*alive) {
      reconciling_ = false;
    }
  }

  // Makes the call for the first difference there is and returns true, or
  // returns false when there is none. What the call puts right is recorded
  // before it is made, what is passed to it is a copy, and nothing of the
  // controller is touched after it (the two calls that answer check `alive_`
  // first).
  bool Step() {
    if (host_ && !HostIsCurrent()) {
      Destroy(client_, std::move(host_));
      return true;
    }
    if (closed_) {
      return false;  // Nothing of the tab is left to put right.
    }
    if (prompt_shown_ != prompt_.prompt_id) {
      prompt_shown_ = prompt_.prompt_id;
      if (prompt_shown_ != 0) {
        const DrmPromptRequest request = prompt_;
        client_->ShowDrmPrompt(request);
      } else {
        client_->HideDrmPrompt();
      }
      return true;
    }
    if (want_.host && !host_) {
      return CreateHost();
    }
    // Chromium's page stays in view until the container has its own, but it
    // must not play or move on meanwhile.
    if (parked_ != want_.host) {
      parked_ = want_.host;
      client_->SetChromiumPageParked(parked_);
      return true;
    }
    if (host_ && stage_ == HostStage::kCreated) {
      stage_ = HostStage::kDeadlineSet;
      client_->ScheduleDrmActivationTimeout(host_generation_);
      return true;
    }
    if (display_told_ != display_) {
      display_told_ = display_;
      client_->OnDrmDisplayStateChanged();
      return true;
    }
    if (host_ && stage_ == HostStage::kDeadlineSet) {
      return AttachHost();
    }
    if (host_ && stage_ == HostStage::kAttached) {
      // Shown once it has a page, in a tab that is shown.
      const bool visible = shown_ && ContainerHasPage();
      if (host_visible_ != visible) {
        host_visible_ = visible;
        host_->SetVisible(visible);
        return true;
      }
    }
    return false;
  }

  bool CreateHost() {
    const std::shared_ptr<bool> alive = alive_;
    const uint64_t generation = want_.generation;
    std::unique_ptr<DrmContainerHost> host =
        client_->CreateDrmContainerHost(want_.backend);
    if (!*alive) {
      return false;
    }
    if (!host) {
      // Ignored by the state machine if the tab has moved on meanwhile.
      Take(machine_.OnContainerActivationFailed(generation));
      return true;
    }
    // If the tab has moved on meanwhile, the next look destroys this host as
    // it would any other that is not the one the tab should have.
    host_ = std::move(host);
    host_generation_ = generation;
    stage_ = HostStage::kCreated;
    return true;
  }

  // Once per host. It is attached hidden and loads its first page hidden.
  bool AttachHost() {
    stage_ = HostStage::kAttached;
    DrmContainerCreateParams params;
    params.backend = want_.backend;
    params.storage = ComputeDrmStoragePolicy(is_otr_, profile_id_);
    params.generation = host_generation_;
    params.initial_url = want_.url.spec;
    params.user_agent = client_->GetDrmUserAgent(params.backend);
    params.bounds = client_->GetDrmContainerBounds();
    params.initially_muted = false;
    host_visible_ = params.initially_visible = false;
    void* parent = client_->GetDrmNativeParentView();
    const std::shared_ptr<bool> alive = alive_;
    const bool attached = parent && host_->Attach(parent, params, this);
    if (!*alive) {
      return false;
    }
    if (!attached) {
      // Ignored by the state machine if the tab has moved on meanwhile.
      Take(machine_.OnContainerActivationFailed(params.generation));
    }
    return true;
  }

  // A host is never deleted inside one of its own calls, and may be the
  // last thing a controller that is being deleted hands over.
  static void Destroy(DrmTabControllerClient* client,
                      std::unique_ptr<DrmContainerHost> host) {
    host->DetachAndDestroy();
    client->DeleteDrmContainerHostSoon(std::move(host));
  }

  // See `DrmTabControllerClient` for who keeps it alive.
  DrmTabControllerClient* const client_;
  DrmTabStateMachine machine_;
  const bool is_otr_;
  const std::string profile_id_;
  DrmRoutingConfig config_;

  // --- What the tab should be ---------------------------------------------
  Wanted want_;
  DrmPromptRequest prompt_;  // `prompt_id` 0: none.
  DrmTabDisplayState display_;
  bool shown_;
  bool closed_ = false;

  // --- What the browser and the container were last told -------------------
  std::unique_ptr<DrmContainerHost> host_;
  uint64_t host_generation_ = 0;
  HostStage stage_ = HostStage::kCreated;
  bool host_visible_ = false;
  bool parked_ = false;
  uint64_t prompt_shown_ = 0;
  DrmTabDisplayState display_told_;

  bool reconciling_ = false;
  // Outlives the controller in a `Reconcile` that it was deleted from.
  std::shared_ptr<bool> alive_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_
