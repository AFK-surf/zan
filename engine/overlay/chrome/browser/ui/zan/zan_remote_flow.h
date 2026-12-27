#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_FLOW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_FLOW_H_

#include <deque>
#include <optional>
#include <utility>

#include "zan_remote_api.h"

namespace zan {

// The pending draw can already describe a different size. Keep the last
// installed full frame anchored until its replacement actually arrives.
// Cropped targets have their own origin and surrounding shade bands.
struct RemoteFramePlacement {
  int width = 0;
  int height = 0;
  bool align_right = false;

  int OriginX(int host_width) const {
    return align_right && width > 0 && host_width > 0 ? host_width - width : 0;
  }

  int InstallFullFrame(int w, int h, int host_width) {
    width = w;
    height = h;
    return OriginX(host_width);
  }

  template <class Rect, class Size, class Layer>
  void Install(const Rect& target, Size frame, Size host, Layer& layer) {
    const bool full = target == Rect(frame);
    const int x = InstallFullFrame(full ? frame.width() : 0,
                                   full ? frame.height() : 0, host.width());
    layer.SetBounds(x ? Rect(x, 0, width, height) : target);
  }

  template <class Rect, class Layer>
  void Sync(bool right, int host_width, Layer& layer) {
    const bool reposition = right || align_right;
    align_right = right;
    if (reposition && width > 0)
      layer.SetBounds(Rect(OriginX(host_width), 0, width, height));
  }
};

// Only one draw can await a reply. All three leases may be queued when
// the compositor holds every buffer and no draw is in flight.
template <class Packet>
class RemoteFlow {
 public:
  struct Frame {
    ZanRemoteLease key;
    Packet packet;
    uint8_t shade;
    uint64_t ticket;
  };

  bool Push(ZanRemoteLease key, bool full, Packet packet,
            uint8_t shade, uint64_t ticket) {
    if (pending_.size() + (busy() ? 1 : 0) >= 3 || !key.serial ||
        !key.generation || !key.epoch || !key.surface || key.slot >= 3)
      return false;
    if (busy() && active_->key.slot == key.slot)
      return false;
    for (const auto& frame : pending_) {
      if (frame.key.slot == key.slot)
        return false;
    }
    if (last_.serial) {
      if (key.epoch != last_.epoch || key.surface != last_.surface ||
          key.generation != last_.generation ||
          (key.serial != last_.serial + 1 &&
           !(full && key.serial > last_.serial)))
        return false;
    } else if (!full || key.serial != 1) {
      return false;
    }
    last_ = key;
    pending_.push_back({key, std::move(packet), shade, ticket});
    return true;
  }

  bool ready() const { return !busy() && !pending_.empty(); }
  bool busy() const { return active_.has_value(); }
  bool has_pending() const { return !pending_.empty(); }

  Frame& Start() {
    active_.emplace(std::move(pending_.front()));
    pending_.pop_front();
    return *active_;
  }

  // The packet moves to the GPU at Start. Keep its metadata until Done.
  std::optional<Frame> Finish(ZanRemoteLease key) {
    if (!busy() || key.epoch != active_->key.epoch ||
        key.generation != active_->key.generation ||
        key.serial != active_->key.serial || key.surface != active_->key.surface ||
        key.slot != active_->key.slot)
      return std::nullopt;
    return std::exchange(active_, std::nullopt);
  }

  void DiscardPending(auto retire) {
    for (auto& frame : pending_)
      retire(frame.key);
    pending_.clear();
    last_ = {};
  }

 private:
  ZanRemoteLease last_ = {};
  std::optional<Frame> active_;
  std::deque<Frame> pending_;
};

// Pure pre-show compositor lock policy for macOS remote GPU surfaces.
// Holding a bounded fail-open ui::CompositorLock during PrepareRemoteLayer()
// prevents an empty Frame #0 from claiming VSync #1 before the first texture
// resolves, while immediately releasing the lock if no GPU work is in flight.
inline bool CanRemoteSurfaceProduceFrame(bool parked,
                                         bool has_parent,
                                         bool layout_empty,
                                         bool has_compositor,
                                         bool compositor_visible,
                                         bool layer_visible,
                                         bool preparing) {
  return !parked && has_parent && !layout_empty && has_compositor &&
         ((compositor_visible && layer_visible) || preparing);
}

inline bool ShouldHoldShowLockOnPrepare(bool already_showing,
                                        bool has_host,
                                        bool has_parent,
                                        bool layout_empty,
                                        bool has_compositor) {
  return !already_showing && has_host && has_parent && !layout_empty &&
         has_compositor;
}

inline bool ShouldReleaseShowLockAfterPrepareTick(bool preparing,
                                                  bool draw_in_flight,
                                                  bool unbinding,
                                                  bool needs_bind) {
  return preparing && !draw_in_flight && !unbinding && !needs_bind;
}

inline bool ShouldSkipVisibilityDirtyWhilePreparing(bool is_visible,
                                                    bool preparing) {
  return is_visible && preparing;
}

inline bool ShouldReleaseShowLockOnUnbindDone(bool preparing,
                                              bool can_produce_frame) {
  return !preparing || !can_produce_frame;
}

// Win32 ShowWindow() immediately exposes a reused hidden HWND's previous DComp
// swapchain to DWM even while ui::CompositorLock is held. Keep the HWND cloaked
// across Prepare() -> ShowInactive() -> Resolve() until Viz confirms presentation
// of the fresh frame, failing open whenever no fresh frame is coming.
inline constexpr int kWinRemotePreShowCloakTimeoutMs = 120;

inline bool ShouldKeepPreShowCloakOnDirtyResolve(bool cloaked_waiting_frame,
                                                 bool dirty,
                                                 bool can_produce_frame) {
  return cloaked_waiting_frame && dirty && can_produce_frame;
}

inline bool ShouldReleasePreShowCloakAfterTick(bool cloaked_waiting_frame,
                                               bool needs_bind,
                                               bool draw_in_flight,
                                               bool unbinding) {
  return cloaked_waiting_frame && !needs_bind && !draw_in_flight && !unbinding;
}

}  // namespace zan

#endif
